/*
 * Rosalie's Mupen GUI - https://github.com/Rosalie241/RMG
 *  Copyright (C) 2026 iChris4
 *
 *  This program is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License version 3.
 *  You should have received a copy of the GNU General Public License
 *  along with this program. If not, see <https://www.gnu.org/licenses/>.
 */
#include "Frontend.hpp"
#include "LogBuffer.hpp"
#include "Server.hpp"

namespace Agent
{
void ApplyServerSettings()
{
    Server::Get().ApplySettings();
}

void ShutdownServer()
{
    Server::Get().Shutdown();
}

std::string GetServerStatusText()
{
    return Server::Get().GetStatusText();
}

void SetFrontendActions(FrontendActions actions)
{
    Server::Get().SetFrontendActions(std::move(actions));
}

void SetLastRomPath(const std::string& path)
{
    Server::Get().SetLastRomPath(path);
}

void OnCoreDebugMessage(int level, const std::string& context, const std::string& message)
{
    LogBuffer::Get().Add(level, context, message);
}

void OnCoreStateChanged(int type, int value)
{
    Server::Get().OnCoreStateChanged(type, value);
}
} // namespace Agent
