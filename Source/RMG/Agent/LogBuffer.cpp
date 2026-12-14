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
#include "LogBuffer.hpp"

namespace Agent
{
LogBuffer& LogBuffer::Get()
{
    static LogBuffer buffer;
    return buffer;
}

void LogBuffer::Add(int level, const std::string& context, const std::string& message)
{
    Level lineLevel = Level::Info;
    if (level >= static_cast<int>(Level::Error) && level <= static_cast<int>(Level::Verbose))
    {
        lineLevel = static_cast<Level>(level);
    }

    // the contexts are padded ("[CORE]   "): one space is enough
    std::string text(StripWhitespace(context));
    if (!text.empty())
    {
        text += ' ';
    }
    text += message;
    while (!text.empty() && (text.back() == '\n' || text.back() == '\r'))
    {
        text.pop_back();
    }
    this->Push(lineLevel, std::move(text));
}

void LogBuffer::AddServerLine(const std::string& message)
{
    this->Push(Level::Info, "[Agent] " + message);
}

void LogBuffer::Push(Level level, std::string text)
{
    std::lock_guard lock(m_mutex);
    m_lines.push_back({m_next_sequence++, level, std::move(text)});
    while (m_lines.size() > CAPACITY)
    {
        m_lines.pop_front();
    }
}

std::vector<LogBuffer::Line> LogBuffer::GetLines(u64 after_sequence) const
{
    std::lock_guard lock(m_mutex);
    std::vector<Line> lines;
    for (const Line& line : m_lines)
    {
        if (line.sequence > after_sequence)
        {
            lines.push_back(line);
        }
    }
    return lines;
}

u64 LogBuffer::GetLastSequence() const
{
    std::lock_guard lock(m_mutex);
    return m_next_sequence - 1;
}

const char* LevelName(LogBuffer::Level level)
{
    switch (level)
    {
    case LogBuffer::Level::Error:
        return "error";
    case LogBuffer::Level::Warning:
        return "warning";
    case LogBuffer::Level::Info:
        return "info";
    case LogBuffer::Level::Status:
        return "status";
    case LogBuffer::Level::Verbose:
        return "verbose";
    }
    return "info";
}
} // namespace Agent
