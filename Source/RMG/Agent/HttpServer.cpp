/*
 * Rosalie's Mupen GUI - https://github.com/Rosalie241/RMG
 *  Copyright (C) 2026 iChris4
 *  Agent Server ported from DolphinXR (Copyright 2026 Dolphin Emulator Project, GPL-2.0-or-later)
 *
 *  This program is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License version 3.
 *  You should have received a copy of the GNU General Public License
 *  along with this program. If not, see <https://www.gnu.org/licenses/>.
 */
#include "HttpServer.hpp"
#include "LogBuffer.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <exception>
#include <format>
#include <memory>

namespace Agent
{
namespace
{
constexpr std::size_t MAX_CLIENTS = 8;
// A keep-alive connection the client has not used for this long is closed.
constexpr auto CLIENT_IDLE_TIMEOUT = std::chrono::minutes(15);
// How long Stop waits for the calls in progress.
constexpr auto WORKER_STOP_TIMEOUT = std::chrono::seconds(10);
} // namespace

std::optional<std::string> HttpRequest::GetHeader(std::string_view name) const
{
    for (const auto& [key, value] : headers)
    {
        if (CaseInsensitiveEquals(key, name))
        {
            return value;
        }
    }
    return std::nullopt;
}

HttpParseStatus ParseHttpRequest(std::string_view buffer, HttpRequest* out, std::size_t* consumed)
{
    const std::size_t header_end = buffer.find("\r\n\r\n");
    if (header_end == std::string_view::npos)
    {
        return buffer.size() > MAX_HTTP_HEADER_BYTES ? HttpParseStatus::TooLarge : HttpParseStatus::NeedHeaders;
    }
    if (header_end > MAX_HTTP_HEADER_BYTES)
    {
        return HttpParseStatus::TooLarge;
    }

    *out = HttpRequest{};
    const std::string_view head = buffer.substr(0, header_end);
    std::size_t line_end = head.find("\r\n");
    const std::string_view request_line = head.substr(0, line_end);

    const std::size_t first_space = request_line.find(' ');
    const std::size_t last_space = request_line.rfind(' ');
    if (first_space == std::string_view::npos || last_space == first_space)
    {
        return HttpParseStatus::BadRequest;
    }
    out->method = std::string(request_line.substr(0, first_space));
    std::string_view target = request_line.substr(first_space + 1, last_space - first_space - 1);
    out->version = std::string(request_line.substr(last_space + 1));
    if (out->method.empty() || target.empty() || !out->version.starts_with("HTTP/1."))
    {
        return HttpParseStatus::BadRequest;
    }
    const std::size_t query = target.find_first_of("?#");
    if (query != std::string_view::npos)
    {
        target = target.substr(0, query);
    }
    out->path = std::string(target);

    while (line_end != std::string_view::npos)
    {
        const std::size_t start = line_end + 2;
        line_end = head.find("\r\n", start);
        const std::string_view line =
            head.substr(start, line_end == std::string_view::npos ? std::string_view::npos : line_end - start);
        if (line.empty())
        {
            continue;
        }
        // Obsolete line folding is not supported.
        if (line.front() == ' ' || line.front() == '\t')
        {
            return HttpParseStatus::BadRequest;
        }
        const std::size_t colon = line.find(':');
        if (colon == std::string_view::npos || colon == 0)
        {
            return HttpParseStatus::BadRequest;
        }
        out->headers.emplace_back(ToLower(StripWhitespace(line.substr(0, colon))),
                                  std::string(StripWhitespace(line.substr(colon + 1))));
    }

    if (out->GetHeader("transfer-encoding"))
    {
        return HttpParseStatus::BadRequest;
    }

    std::size_t content_length = 0;
    if (const auto length_header = out->GetHeader("content-length"))
    {
        u64 parsed;
        if (!TryParse(*length_header, &parsed))
        {
            return HttpParseStatus::BadRequest;
        }
        if (parsed > MAX_HTTP_BODY_BYTES)
        {
            return HttpParseStatus::TooLarge;
        }
        content_length = static_cast<std::size_t>(parsed);
    }

    const std::string connection = ToLower(out->GetHeader("connection").value_or(""));
    if (out->version == "HTTP/1.0")
    {
        out->keep_alive = connection.find("keep-alive") != std::string::npos;
    }
    else
    {
        out->keep_alive = connection.find("close") == std::string::npos;
    }
    out->expect_continue = CaseInsensitiveEquals(out->GetHeader("expect").value_or(""), "100-continue");

    const std::size_t body_start = header_end + 4;
    if (buffer.size() - body_start < content_length)
    {
        return HttpParseStatus::NeedBody;
    }

    out->body = std::string(buffer.substr(body_start, content_length));
    *consumed = body_start + content_length;
    return HttpParseStatus::Ok;
}

std::string_view GetHttpStatusText(int status)
{
    switch (status)
    {
    case 100:
        return "Continue";
    case 200:
        return "OK";
    case 202:
        return "Accepted";
    case 400:
        return "Bad Request";
    case 401:
        return "Unauthorized";
    case 403:
        return "Forbidden";
    case 404:
        return "Not Found";
    case 405:
        return "Method Not Allowed";
    case 413:
        return "Content Too Large";
    case 500:
        return "Internal Server Error";
    default:
        return "Unknown";
    }
}

std::string SerializeHttpResponse(const HttpResponse& response, bool keep_alive)
{
    std::string out = std::format("HTTP/1.1 {} {}\r\n", response.status, GetHttpStatusText(response.status));
    if (!response.content_type.empty())
    {
        out += std::format("Content-Type: {}\r\n", response.content_type);
    }
    out += std::format("Content-Length: {}\r\n", response.body.size());
    out += keep_alive ? "Connection: keep-alive\r\n" : "Connection: close\r\n";
    out += "Cache-Control: no-store\r\n";
    for (const auto& [name, value] : response.headers)
    {
        out += std::format("{}: {}\r\n", name, value);
    }
    out += "\r\n";
    out += response.body;
    return out;
}

HttpServer::~HttpServer()
{
    Stop();
}

bool HttpServer::Start(u16 port, Handler handler, std::string* error)
{
    Stop();

    SocketHandle listener = ListenLoopback(port, error);
    if (listener == InvalidSocket)
    {
        return false;
    }

    m_listener = listener;
    m_handler = std::move(handler);
    m_port = port;
    m_running.store(true);
    m_thread = std::thread(&HttpServer::ThreadFunc, this);
    return true;
}

void HttpServer::Stop()
{
    if (!m_thread.joinable())
    {
        return;
    }
    m_running.store(false);
    m_thread.join();
    CloseSocket(m_listener);
    m_listener = InvalidSocket;
    m_handler = nullptr;
}

void HttpServer::ThreadFunc()
{
    // A connection. Its requests are handled one at a time on a worker thread; meanwhile the socket
    // is not waited on and only the worker uses it.
    struct Client
    {
        SocketHandle socket = InvalidSocket;
        std::string buffer;
        bool sent_continue = false;
        std::chrono::steady_clock::time_point last_activity;
        std::thread worker;
        std::atomic<bool> worker_done{false};
        // Written by the worker before worker_done.
        bool keep_open = false;

        // The last owner closes the connection: the server, or a call left behind at Stop.
        ~Client() { CloseSocket(socket); }
        bool IsBusy() const { return worker.joinable(); }
    };
    std::vector<std::shared_ptr<Client>> clients;
    std::array<char, 64 * 1024> chunk;

    // Starts the next complete request in the client's buffer on a worker thread. Returns false to
    // close the connection.
    const auto serve = [&](const std::shared_ptr<Client>& client) {
        HttpRequest request;
        std::size_t consumed = 0;
        switch (ParseHttpRequest(client->buffer, &request, &consumed))
        {
        case HttpParseStatus::NeedHeaders:
            return true;
        case HttpParseStatus::NeedBody:
            if (request.expect_continue && !client->sent_continue)
            {
                client->sent_continue = true;
                return SendAll(client->socket, "HTTP/1.1 100 Continue\r\n\r\n");
            }
            return true;
        case HttpParseStatus::BadRequest:
            SendAll(client->socket, SerializeHttpResponse({.status = 400}, false));
            return false;
        case HttpParseStatus::TooLarge:
            SendAll(client->socket, SerializeHttpResponse({.status = 413}, false));
            return false;
        case HttpParseStatus::Ok:
            break;
        }

        client->buffer.erase(0, consumed);
        client->sent_continue = false;
        client->worker_done.store(false);
        client->worker = std::thread([client, handler = m_handler, request = std::move(request)] {
            HttpResponse response;
            try
            {
                response = handler(request);
            }
            catch (const std::exception& e)
            {
                LogBuffer::Get().AddServerLine(std::format("request handler failed: {}", e.what()));
                response = {.status = 500, .content_type = "text/plain", .body = e.what()};
            }
            catch (...)
            {
                LogBuffer::Get().AddServerLine("request handler failed");
                response = {.status = 500, .content_type = "text/plain", .body = "Internal error"};
            }
            client->keep_open = SendAll(client->socket, SerializeHttpResponse(response, request.keep_alive)) &&
                                request.keep_alive;
            client->worker_done.store(true, std::memory_order_release);
        });
        return true;
    };

    const auto close_client = [&](std::size_t index) {
        clients.erase(clients.begin() + static_cast<std::ptrdiff_t>(index));
    };

    std::vector<SocketHandle> waited;
    std::vector<bool> ready;
    while (m_running.load())
    {
        // Connections whose request was answered take requests again, starting with what the client
        // sent meanwhile.
        bool any_busy = false;
        for (std::size_t i = 0; i < clients.size();)
        {
            const std::shared_ptr<Client>& client = clients[i];
            if (client->IsBusy() && client->worker_done.load(std::memory_order_acquire))
            {
                client->worker.join();
                client->last_activity = std::chrono::steady_clock::now();
                bool keep = client->keep_open;
                if (keep)
                {
                    keep = serve(client);
                }
                if (!keep)
                {
                    close_client(i);
                    continue;
                }
            }
            any_busy |= client->IsBusy();
            ++i;
        }

        // The listener and the idle connections; while a call runs, poll often: its connection is
        // served again soon after it answers.
        waited.clear();
        waited.push_back(m_listener);
        for (const std::shared_ptr<Client>& client : clients)
        {
            if (!client->IsBusy())
            {
                waited.push_back(client->socket);
            }
        }
        const auto now = std::chrono::steady_clock::now();
        if (!WaitReadable(waited, any_busy ? 5 : 100, ready))
        {
            for (std::size_t i = clients.size(); i-- > 0;)
            {
                if (!clients[i]->IsBusy() && now - clients[i]->last_activity > CLIENT_IDLE_TIMEOUT)
                {
                    close_client(i);
                }
            }
            continue;
        }

        // The idle connections with data, by socket (accepting below changes the list).
        std::vector<SocketHandle> readable;
        for (std::size_t i = 1; i < waited.size(); i++)
        {
            if (ready[i])
            {
                readable.push_back(waited[i]);
            }
        }

        if (ready[0])
        {
            SocketHandle socket = AcceptConnection(m_listener);
            if (socket != InvalidSocket)
            {
                // Full: the connection idle the longest makes room. A call in progress keeps its own.
                if (clients.size() >= MAX_CLIENTS)
                {
                    std::optional<std::size_t> oldest;
                    for (std::size_t i = 0; i < clients.size(); ++i)
                    {
                        if (!clients[i]->IsBusy() &&
                            (!oldest || clients[i]->last_activity < clients[*oldest]->last_activity))
                        {
                            oldest = i;
                        }
                    }
                    if (oldest)
                    {
                        close_client(*oldest);
                    }
                }
                if (clients.size() < MAX_CLIENTS)
                {
                    auto client = std::make_shared<Client>();
                    client->socket = socket;
                    client->last_activity = now;
                    clients.push_back(std::move(client));
                }
                else
                {
                    CloseSocket(socket);
                }
            }
        }

        for (std::size_t i = 0; i < clients.size();)
        {
            const std::shared_ptr<Client>& client = clients[i];
            bool keep = true;
            if (!client->IsBusy() && std::find(readable.begin(), readable.end(), client->socket) != readable.end())
            {
                const long received = ReceiveSome(client->socket, chunk.data(), chunk.size());
                if (received > 0)
                {
                    client->buffer.append(chunk.data(), static_cast<std::size_t>(received));
                    client->last_activity = std::chrono::steady_clock::now();
                    keep = serve(client);
                }
                else
                {
                    keep = false;
                }
            }

            if (keep)
            {
                ++i;
            }
            else
            {
                close_client(i);
            }
        }
    }

    // Calls still running end soon: their waits give up while the agent server stops. One stuck
    // for good (an emulator deadlock) is left behind rather than keeping RMG from closing; it
    // owns its connection.
    const auto deadline = std::chrono::steady_clock::now() + WORKER_STOP_TIMEOUT;
    for (std::size_t i = clients.size(); i-- > 0;)
    {
        Client& client = *clients[i];
        if (!client.IsBusy())
        {
            continue;
        }
        while (!client.worker_done.load() && std::chrono::steady_clock::now() < deadline)
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        if (client.worker_done.load())
        {
            client.worker.join();
        }
        else
        {
            LogBuffer::Get().AddServerLine("a tool call did not end; leaving it behind");
            client.worker.detach();
            clients.erase(clients.begin() + static_cast<std::ptrdiff_t>(i));
        }
    }
    while (!clients.empty())
    {
        close_client(clients.size() - 1);
    }
}
} // namespace Agent
