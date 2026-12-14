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
#ifndef AGENT_LOGBUFFER_HPP
#define AGENT_LOGBUFFER_HPP

#include <deque>
#include <mutex>
#include <string>
#include <vector>

#include "Common.hpp"

namespace Agent
{
// The last log lines, kept for the read_log tool: the core's and the plugins' messages (what
// RMG's log window gets, through the core debug callback) and the agent server's own. Kept
// from RMG's start, whether the server runs or not.
class LogBuffer final
{
  public:
    enum class Level
    {
        Error = 1,
        Warning,
        Info,
        Status,
        Verbose,
    };

    struct Line
    {
        u64 sequence;
        Level level;
        std::string text;
    };

    static constexpr std::size_t CAPACITY = 4000;

    static LogBuffer& Get();

    // level: m64p_msg_level; context: "[CORE]   ", "[GLideN64] "...
    void Add(int level, const std::string& context, const std::string& message);
    // A line of the agent server itself.
    void AddServerLine(const std::string& message);

    // Lines with a sequence number above `after_sequence`, oldest first.
    std::vector<Line> GetLines(u64 after_sequence) const;
    u64 GetLastSequence() const;

  private:
    LogBuffer() = default;
    void Push(Level level, std::string text);

    mutable std::mutex m_mutex;
    std::deque<Line> m_lines;
    u64 m_next_sequence = 1;
};

const char* LevelName(LogBuffer::Level level);
} // namespace Agent

#endif // AGENT_LOGBUFFER_HPP
