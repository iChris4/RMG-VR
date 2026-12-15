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
#ifndef AGENT_MCPSERVER_HPP
#define AGENT_MCPSERVER_HPP

#include <array>
#include <functional>
#include <string>
#include <string_view>

#include "Common.hpp"
#include "HttpServer.hpp"

namespace Agent
{
class CallGate;
class ToolRegistry;

// The protocol revision served statelessly ("modern": every request carries its version in
// params._meta) and the handshake-based ("legacy") revisions served after an initialize request.
constexpr std::string_view MCP_MODERN_VERSION = "2026-07-28";
constexpr std::array<std::string_view, 3> MCP_LEGACY_VERSIONS = {"2025-11-25", "2025-06-18",
                                                                 "2025-03-26"};
constexpr std::string_view MCP_DEFAULT_LEGACY_VERSION = "2025-06-18";
constexpr std::string_view MCP_ENDPOINT_PATH = "/mcp";

struct McpServerOptions
{
  std::string server_name = "rmg-vr";
  std::string server_version;
  std::string instructions;
  // When not empty, requests must carry "Authorization: Bearer <token>".
  std::string token;
  // Lets tool calls in one at a time, except the `anytime` tools. None: calls are not gated.
  CallGate* gate = nullptr;
  // Called before each tool call runs (any thread): an agent is at work.
  std::function<void()> on_call;
};

// MCP over Streamable HTTP: one POST endpoint, one JSON-RPC message per request, JSON responses
// (no SSE, no sessions). Handle() depends only on the request, the tool registry and the gate,
// which keeps the protocol logic unit-testable; tool handlers do the real work. It is called from
// several threads at once.
class McpServer final
{
public:
  McpServer(const ToolRegistry& registry, McpServerOptions options);

  HttpResponse Handle(const HttpRequest& request) const;

private:
  const ToolRegistry& m_registry;
  McpServerOptions m_options;
};

// Host and Origin checks against DNS rebinding: only loopback names are accepted.
bool IsLoopbackHost(std::string_view host_header);
bool IsLoopbackOrigin(std::string_view origin_header);
}  // namespace Agent

#endif // AGENT_MCPSERVER_HPP
