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
#ifndef AGENT_SERVER_HPP
#define AGENT_SERVER_HPP

#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>

#include "CallGate.hpp"
#include "Common.hpp"
#include "Frontend.hpp"
#include "HttpServer.hpp"
#include "ToolRegistry.hpp"

namespace Agent
{
class McpServer;

// The Agent Server: an MCP endpoint (Streamable HTTP on 127.0.0.1, see McpServer) through which an
// AI agent such as Claude Code helps the user make games comfortable in VR. Off by default
// (Settings > VR > Agent Server). MainWindow calls ApplySettings() at startup and after the
// settings dialog, and Shutdown() before RMG closes.
//
// Threads: each request is handled on a thread of its own, and the CallGate lets tool calls in
// one at a time (the `anytime` tools excepted). Tools reach the emulation thread through
// EmuThread and the UI thread through the frontend actions, and only wait with timeouts.
class Server final
{
  public:
    static Server& Get();

    Server(const Server&) = delete;
    Server& operator=(const Server&) = delete;

    // Starts, stops or restarts the endpoint to match the settings. UI thread.
    void ApplySettings();
    void Shutdown();

    bool IsRunning() const;
    // One line for the settings dialog: the URL, or why the server is not running.
    std::string GetStatusText() const;

    const ToolRegistry& GetRegistry() const { return m_registry; }
    CallGate& GetCallGate() { return m_call_gate; }
    // Set while the server stops: waits in tool handlers give up.
    bool IsStopping() const { return m_stopping.load(); }

    // What MainWindow does for the lifecycle tools (Frontend.hpp).
    using FrontendActions = ::Agent::FrontendActions;
    void SetFrontendActions(FrontendActions actions);
    FrontendActions GetFrontendActions() const;

    // The ROM started last, for restart_game and boot_game without a path.
    void SetLastRomPath(std::string path);
    std::string GetLastRomPath() const;

    // The core's state callback (any thread): savestate loads and saves end with it.
    void OnCoreStateChanged(int type, int value);
    // Waits until the core reports the savestate job that `start` begins (type: 10 loaded, 11
    // saved, CoreStateCallbackType). Returns the core's result, or nullopt when `start` returned
    // false or no report came in time (*timed_out set).
    std::optional<bool> RunStateJob(int type, const std::function<bool()>& start,
                                    std::chrono::milliseconds timeout, bool* timed_out);

  private:
    Server();
    ~Server();

    void Start(u16 port, const std::string& token);
    void Stop();

    ToolRegistry m_registry;
    CallGate m_call_gate;
    // Shared with the calls in progress: one stuck for good outlives Stop.
    std::shared_ptr<McpServer> m_mcp;
    HttpServer m_http;

    mutable std::mutex m_mutex;
    std::string m_last_error;
    bool m_enabled = false;
    u16 m_port = 0;
    std::string m_token;
    std::atomic<bool> m_stopping{false};
    // the server holds the emulation thread's tick while it runs
    bool m_tick = false;

    mutable std::mutex m_frontend_mutex;
    FrontendActions m_frontend_actions;
    std::string m_last_rom_path;

    // per CoreStateCallbackType: how many reports came, and the last value
    static constexpr size_t STATE_TYPES = 32;
    std::mutex m_state_mutex;
    std::condition_variable m_state_changed;
    std::array<u64, STATE_TYPES> m_state_counts{};
    std::array<int, STATE_TYPES> m_state_values{};
};

// The MCP "instructions": what the server is for and how to use the tools (Instructions.cpp).
std::string GetServerInstructions();

// Tool groups (Tools/*.cpp), registered by the Server constructor.
void RegisterEmulationTools(ToolRegistry& registry);
void RegisterScreenshotTools(ToolRegistry& registry);
void RegisterLogTools(ToolRegistry& registry);
void RegisterVRTools(ToolRegistry& registry);
void RegisterInputTools(ToolRegistry& registry);
void RegisterElementTools(ToolRegistry& registry);
void RegisterMemoryTools(ToolRegistry& registry);
void RegisterCodeTools(ToolRegistry& registry);
void RegisterDebugTools(ToolRegistry& registry);
void RegisterExperimentTools(ToolRegistry& registry);
void RegisterReportTools(ToolRegistry& registry);

// Drop what the agent set in the core when the server stops: its head pose and VR controller
// inputs, the eye copies (VRTools.cpp), and its N64 controller inputs (InputTools.cpp).
void ClearAgentVR();
// Keeps the agent's unsaved VR setting changes out of RMG's settings saves (VRTools.cpp); UI thread.
void InstallSettingsSaveHook();
// Puts back the VR settings the agent changed and did not save, and removes the hook; UI thread.
void PutBackAgentSettings();
void ClearAgentInputs();
// Removes the element preview (ElementTools.cpp); any thread.
void ClearAgentElements();
// Drops the saved dumps, pointer paths and cheat search, and the VI hook (MemoryTools.cpp).
void ClearAgentMemory();
// Turns off the agent's temporary codes in the core (CodeTools.cpp).
void ClearAgentCodes();
// Forgets them when emulation stops: the core drops its cheats then. Any thread.
void ForgetAgentCodes();
// Removes the agent's breakpoints and traces, and puts the game back in the CPU emulator it ran in
// (DebugTools.cpp).
void ClearAgentDebug();
// Forgets them when emulation stops (the core's debugger state goes with the game). Any thread.
void ForgetAgentDebug();
} // namespace Agent

#endif // AGENT_SERVER_HPP
