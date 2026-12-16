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
#include "Server.hpp"
#include "EmuThread.hpp"
#include "LogBuffer.hpp"
#include "McpServer.hpp"

#include <RMG-Core/Agent.hpp>
#include <RMG-Core/Settings.hpp>
#include <RMG-Core/Version.hpp>

#include <format>

namespace Agent
{
Server& Server::Get()
{
    static Server server;
    return server;
}

Server::Server()
{
    RegisterEmulationTools(m_registry);
    RegisterScreenshotTools(m_registry);
    RegisterLogTools(m_registry);
    RegisterVRTools(m_registry);
    RegisterInputTools(m_registry);
    RegisterElementTools(m_registry);
    RegisterMemoryTools(m_registry);
    RegisterCodeTools(m_registry);
    RegisterDebugTools(m_registry);
    RegisterExperimentTools(m_registry);
    RegisterReportTools(m_registry);
}

Server::~Server() = default;

void Server::ApplySettings()
{
    const bool enabled = CoreSettingsGetBoolValue(SettingsID::Agent_Enabled);
    const int port = CoreSettingsGetIntValue(SettingsID::Agent_Port);
    const std::string token = CoreSettingsGetStringValue(SettingsID::Agent_Token);

    if (!enabled)
    {
        this->Stop();
        std::lock_guard lock(m_mutex);
        m_enabled = false;
        m_last_error.clear();
        return;
    }

    if (port < 1 || port > 65535)
    {
        this->Stop();
        std::lock_guard lock(m_mutex);
        m_enabled = true;
        m_last_error = std::format("Port {} is not valid", port);
        return;
    }

    {
        std::lock_guard lock(m_mutex);
        if (m_enabled && m_http.IsRunning() && m_port == port && m_token == token)
        {
            return;
        }
    }
    this->Stop();
    this->Start(static_cast<u16>(port), token);
}

void Server::Shutdown()
{
    this->Stop();
}

void Server::Start(u16 port, const std::string& token)
{
    McpServerOptions options;
    options.server_name = "rmg-vr";
    options.server_version = CoreGetVersion();
    options.instructions = GetServerInstructions();
    options.token = token;
    options.gate = &m_call_gate;
    // The core copies the eye pictures for screenshots only while an agent works: each call
    // renews ten minutes of copies (one GL copy per eye and picture).
    options.on_call = [] {
        if (CoreHasAgentVR())
        {
            CoreAgentSetEyeCapture(600);
        }
    };
    auto mcp = std::make_shared<McpServer>(m_registry, std::move(options));

    std::string error;
    m_stopping.store(false);
    const bool started = m_http.Start(
        port, [mcp](const HttpRequest& request) { return mcp->Handle(request); }, &error);

    std::lock_guard lock(m_mutex);
    m_enabled = true;
    m_port = port;
    m_token = token;
    if (!started)
    {
        m_last_error = error;
        LogBuffer::Get().AddServerLine("not started: " + error);
        return;
    }
    m_mcp = std::move(mcp);
    m_last_error.clear();
    InstallSettingsSaveHook();

    m_tick = EmuThread::Get().Acquire();
    if (!m_tick)
    {
        LogBuffer::Get().AddServerLine("the core has no agent functions: emulation tools will not work");
    }
    LogBuffer::Get().AddServerLine(std::format("listening on http://127.0.0.1:{}/mcp", port));
}

void Server::Stop()
{
    if (!m_http.IsRunning())
    {
        return;
    }
    m_stopping.store(true);
    m_call_gate.Cancel();
    m_http.Stop();
    ClearAgentVR();
    PutBackAgentSettings();
    ClearAgentInputs();
    ClearAgentElements();
    ClearAgentMemory();
    ClearAgentCodes();
    ClearAgentDebug();
    if (m_tick)
    {
        EmuThread::Get().Release();
        m_tick = false;
    }
    m_stopping.store(false);

    std::lock_guard lock(m_mutex);
    m_mcp.reset();
    LogBuffer::Get().AddServerLine("stopped");
}

bool Server::IsRunning() const
{
    return m_http.IsRunning();
}

std::string Server::GetStatusText() const
{
    std::lock_guard lock(m_mutex);
    if (!m_enabled)
    {
        return "Off";
    }
    if (!m_last_error.empty())
    {
        return "Not running: " + m_last_error;
    }
    if (!m_http.IsRunning())
    {
        return "Not running";
    }
    std::string text = std::format("Running on http://127.0.0.1:{}/mcp", m_port);
    if (!CoreHasAgent())
    {
        text += " (the core has no agent functions)";
    }
    return text;
}

void Server::SetFrontendActions(FrontendActions actions)
{
    std::lock_guard lock(m_frontend_mutex);
    m_frontend_actions = std::move(actions);
}

Server::FrontendActions Server::GetFrontendActions() const
{
    std::lock_guard lock(m_frontend_mutex);
    return m_frontend_actions;
}

void Server::SetLastRomPath(std::string path)
{
    std::lock_guard lock(m_frontend_mutex);
    m_last_rom_path = std::move(path);
}

std::string Server::GetLastRomPath() const
{
    std::lock_guard lock(m_frontend_mutex);
    return m_last_rom_path;
}

void Server::OnCoreStateChanged(int type, int value)
{
    if (type < 0 || static_cast<size_t>(type) >= STATE_TYPES)
    {
        return;
    }
    // CoreStateCallbackType::EmulationState, M64EMU_STOPPED
    if (type == 1 && value == 1)
    {
        ForgetAgentCodes();
        ForgetAgentDebug();
    }
    {
        std::lock_guard lock(m_state_mutex);
        m_state_counts[type]++;
        m_state_values[type] = value;
    }
    m_state_changed.notify_all();
}

std::optional<bool> Server::RunStateJob(int type, const std::function<bool()>& start,
                                        std::chrono::milliseconds timeout, bool* timed_out)
{
    *timed_out = false;
    if (type < 0 || static_cast<size_t>(type) >= STATE_TYPES)
    {
        return std::nullopt;
    }
    u64 count;
    {
        std::lock_guard lock(m_state_mutex);
        count = m_state_counts[type];
    }
    if (!start())
    {
        return std::nullopt;
    }

    std::unique_lock lock(m_state_mutex);
    if (!m_state_changed.wait_for(lock, timeout, [&] { return m_state_counts[type] != count || m_stopping.load(); }) ||
        m_state_counts[type] == count)
    {
        *timed_out = true;
        return std::nullopt;
    }
    return m_state_values[type] != 0;
}
} // namespace Agent
