/*
 * Rosalie's Mupen GUI - https://github.com/Rosalie241/RMG
 *  Copyright (C) 2026 iChris4
 *
 *  This program is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License version 3.
 *  You should have received a copy of the GNU General Public License
 *  along with this program. If not, see <https://www.gnu.org/licenses/>.
 */
#include "Socket.hpp"

#include <mutex>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <cerrno>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

namespace Agent
{
#ifdef _WIN32
const SocketHandle InvalidSocket = static_cast<SocketHandle>(INVALID_SOCKET);
#else
const SocketHandle InvalidSocket = -1;
#endif

namespace
{
bool StartSockets(void)
{
#ifdef _WIN32
    static std::once_flag once;
    static bool started = false;
    std::call_once(once, [] {
        WSADATA data;
        started = WSAStartup(MAKEWORD(2, 2), &data) == 0;
    });
    return started;
#else
    return true;
#endif
}

int LastError(void)
{
#ifdef _WIN32
    return WSAGetLastError();
#else
    return errno;
#endif
}
} // namespace

SocketHandle ListenLoopback(std::uint16_t port, std::string* error)
{
    if (!StartSockets())
    {
        if (error != nullptr)
        {
            *error = "Cannot start Windows sockets";
        }
        return InvalidSocket;
    }

    SocketHandle listener = static_cast<SocketHandle>(socket(AF_INET, SOCK_STREAM, IPPROTO_TCP));
    if (listener == InvalidSocket)
    {
        if (error != nullptr)
        {
            *error = "Cannot create a socket (error " + std::to_string(LastError()) + ")";
        }
        return InvalidSocket;
    }

    int yes = 1;
#ifdef _WIN32
    // no other program may take the port while it is ours
    setsockopt(listener, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, reinterpret_cast<const char*>(&yes), sizeof(yes));
#else
    // a restart binds again while the old connections linger
    setsockopt(listener, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
#endif

    sockaddr_in address = {};
    address.sin_family = AF_INET;
    address.sin_port = htons(port);
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (bind(listener, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) != 0 ||
        listen(listener, 16) != 0)
    {
        if (error != nullptr)
        {
            *error = "Cannot listen on 127.0.0.1:" + std::to_string(port) + " (port in use?)";
        }
        CloseSocket(listener);
        return InvalidSocket;
    }
    return listener;
}

SocketHandle AcceptConnection(SocketHandle listener)
{
    SocketHandle socket = static_cast<SocketHandle>(accept(listener, nullptr, nullptr));
    if (socket == InvalidSocket)
    {
        return InvalidSocket;
    }
    int yes = 1;
    setsockopt(socket, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&yes), sizeof(yes));
    return socket;
}

long ReceiveSome(SocketHandle socket, char* buffer, std::size_t size)
{
#ifdef _WIN32
    return recv(socket, buffer, static_cast<int>(size), 0);
#else
    ssize_t received;
    do
    {
        received = recv(socket, buffer, size, 0);
    } while (received < 0 && errno == EINTR);
    return static_cast<long>(received);
#endif
}

bool SendAll(SocketHandle socket, std::string_view data)
{
    while (!data.empty())
    {
#ifdef _WIN32
        const int chunk = data.size() > 0x10000000 ? 0x10000000 : static_cast<int>(data.size());
        const int sent = send(socket, data.data(), chunk, 0);
#else
        const ssize_t sent = send(socket, data.data(), data.size(), MSG_NOSIGNAL);
        if (sent < 0 && errno == EINTR)
        {
            continue;
        }
#endif
        if (sent <= 0)
        {
            return false;
        }
        data.remove_prefix(static_cast<std::size_t>(sent));
    }
    return true;
}

void CloseSocket(SocketHandle socket)
{
    if (socket == InvalidSocket)
    {
        return;
    }
#ifdef _WIN32
    shutdown(socket, SD_BOTH);
    closesocket(socket);
#else
    shutdown(socket, SHUT_RDWR);
    close(socket);
#endif
}

bool WaitReadable(const std::vector<SocketHandle>& sockets, int timeout_ms, std::vector<bool>& ready)
{
    ready.assign(sockets.size(), false);
    fd_set set;
    FD_ZERO(&set);
    SocketHandle highest = 0;
    for (SocketHandle socket : sockets)
    {
        FD_SET(socket, &set);
        if (socket > highest)
        {
            highest = socket;
        }
    }
    timeval timeout;
    timeout.tv_sec = timeout_ms / 1000;
    timeout.tv_usec = (timeout_ms % 1000) * 1000;
    const int count = select(static_cast<int>(highest + 1), &set, nullptr, nullptr, &timeout);
    if (count <= 0)
    {
        return false;
    }
    for (std::size_t i = 0; i < sockets.size(); i++)
    {
        ready[i] = FD_ISSET(sockets[i], &set) != 0;
    }
    return true;
}
} // namespace Agent
