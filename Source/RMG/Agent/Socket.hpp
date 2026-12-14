/*
 * Rosalie's Mupen GUI - https://github.com/Rosalie241/RMG
 *  Copyright (C) 2026 iChris4
 *
 *  This program is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License version 3.
 *  You should have received a copy of the GNU General Public License
 *  along with this program. If not, see <https://www.gnu.org/licenses/>.
 */
#ifndef AGENT_SOCKET_HPP
#define AGENT_SOCKET_HPP

// Blocking TCP sockets on the loopback interface, for the Agent Server's HTTP
// endpoint: Winsock on Windows, BSD sockets elsewhere.

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace Agent
{
#ifdef _WIN32
using SocketHandle = std::uintptr_t;
#else
using SocketHandle = int;
#endif

extern const SocketHandle InvalidSocket;

// Listens on 127.0.0.1:port. InvalidSocket (with the reason) when it cannot.
SocketHandle ListenLoopback(std::uint16_t port, std::string* error);
// A new connection, or InvalidSocket.
SocketHandle AcceptConnection(SocketHandle listener);
// > 0: bytes received; 0: the peer closed; < 0: an error.
long ReceiveSome(SocketHandle socket, char* buffer, std::size_t size);
bool SendAll(SocketHandle socket, std::string_view data);
void CloseSocket(SocketHandle socket);

// Waits up to timeout_ms for one of the sockets to have data (or a
// connection). ready[i] tells which; false on timeout or error.
bool WaitReadable(const std::vector<SocketHandle>& sockets, int timeout_ms, std::vector<bool>& ready);
} // namespace Agent

#endif // AGENT_SOCKET_HPP
