/*
 * Rosalie's Mupen GUI - https://github.com/Rosalie241/RMG
 *  Copyright (C) 2026 iChris4
 *
 *  This program is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License version 3.
 *  You should have received a copy of the GNU General Public License
 *  along with this program. If not, see <https://www.gnu.org/licenses/>.
 */
#ifndef AGENT_FRONTEND_HPP
#define AGENT_FRONTEND_HPP

// What RMG's UI uses of the Agent Server (Server.hpp). The server is built as C++20 in its own
// library; this header stays C++17 for the rest of RMG.

#include <functional>
#include <string>

namespace Agent
{
// What MainWindow does for the lifecycle tools. The tools call them on their call's thread; they
// queue the work on the UI thread and return at once.
struct FrontendActions
{
    // starts a ROM as the ROM browser does
    std::function<void(const std::string& path)> boot;
    // stops emulation, as System > Shutdown
    std::function<void()> stop;
    // stops emulation without asking, then closes RMG
    std::function<void()> quit;
    // whether RMG's emulation thread runs (a game starts, runs or stops); any thread
    std::function<bool()> busy;
    // runs a job on the UI thread (RMG-Core's settings functions are not thread-safe)
    std::function<void(std::function<void()> job)> post;
};

// Starts, stops or restarts the server to match its settings. UI thread: at startup and after
// the settings dialog.
void ApplyServerSettings();
// Before RMG closes.
void ShutdownServer();
// One line for the settings dialog: the URL, or why the server is not running.
std::string GetServerStatusText();

void SetFrontendActions(FrontendActions actions);
// The ROM started last, for restart_game and boot_game without a path.
void SetLastRomPath(const std::string& path);

// RMG's core callbacks (any thread): the log for read_log, and the state changes savestate jobs
// end with.
void OnCoreDebugMessage(int level, const std::string& context, const std::string& message);
void OnCoreStateChanged(int type, int value);
} // namespace Agent

#endif // AGENT_FRONTEND_HPP
