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

// The log: what the core and the plugins report (RMG's log window), and the server's own lines.

#include "../LogBuffer.hpp"
#include "../Server.hpp"
#include "../ToolHelpers.hpp"

#include <algorithm>
#include <format>

namespace Agent
{
namespace
{
std::optional<LogBuffer::Level> ParseLevel(const std::string& name)
{
    if (name.empty() || name == "verbose")
    {
        return LogBuffer::Level::Verbose;
    }
    if (name == "error")
    {
        return LogBuffer::Level::Error;
    }
    if (name == "warning")
    {
        return LogBuffer::Level::Warning;
    }
    if (name == "info")
    {
        return LogBuffer::Level::Info;
    }
    if (name == "status")
    {
        return LogBuffer::Level::Status;
    }
    return std::nullopt;
}

ToolResult ReadLog(const ToolArgs& args)
{
    const LogBuffer& buffer = LogBuffer::Get();
    const u64 since = static_cast<u64>(std::max<s64>(0, args.GetInt("since_seq", 0)));
    const size_t max_lines = static_cast<size_t>(std::clamp<s64>(args.GetInt("max_lines", 100), 1, 500));
    const std::optional<std::regex> regex = MakeToolRegex(args.GetString("regex"));
    const std::optional<LogBuffer::Level> level = ParseLevel(args.GetString("level"));
    if (!level)
    {
        throw ToolError("level is error, warning, info, status or verbose.");
    }

    const std::vector<LogBuffer::Line> lines = buffer.GetLines(since);
    std::vector<const LogBuffer::Line*> matches;
    for (const LogBuffer::Line& line : lines)
    {
        if (line.level <= *level && (!regex || std::regex_search(line.text, *regex)))
        {
            matches.push_back(&line);
        }
    }

    // the newest lines when there are too many
    const size_t first = matches.size() > max_lines ? matches.size() - max_lines : 0;
    std::string text;
    for (size_t i = first; i < matches.size(); ++i)
    {
        text += std::format("[{}] {} {}\n", matches[i]->sequence, LevelName(matches[i]->level), matches[i]->text);
    }
    text += std::format("({} matching line(s), {} shown; last sequence {}. Pass since_seq to read only newer "
                        "lines. Verbose messages reach the log only when RMG's \"Show verbose log messages\" "
                        "setting is on.)",
                        matches.size(), matches.size() - first, buffer.GetLastSequence());
    return ToolResult::Text(std::move(text));
}
} // namespace

void RegisterLogTools(ToolRegistry& registry)
{
    registry.Add({.name = "read_log",
                  .title = "Read the log",
                  .description = "The last lines of the log: the core's and the plugins' messages (what RMG's log "
                                 "window shows: [CORE], [GLideN64], the VR lines...) and the agent server's own, "
                                 "newest last, optionally filtered by a case-insensitive regex. Works while "
                                 "another call runs.",
                  .input_schema =
                      Schema()
                          .Integer("max_lines", "Default 100, at most 500.", 1, 500)
                          .String("regex", "ECMAScript regex, e.g. \"VR|OpenXR\".")
                          .String("level", "The least important level shown (default verbose: all).",
                                  {"error", "warning", "info", "status", "verbose"})
                          .Integer("since_seq", "Only lines after this sequence number.")
                          .Build(),
                  .read_only = true,
                  .anytime = true,
                  .handler = ReadLog});
}
} // namespace Agent
