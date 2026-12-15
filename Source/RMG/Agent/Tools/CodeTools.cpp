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

// GameShark codes: the user's codes (RMG's cheat files and settings, through RMG-Core's Cheats on
// the UI thread), the agent's temporary codes (in the core's cheat engine only), and
// test_memory_write, which measures the game with and without writes.

#include "../CallGate.hpp"
#include "../LogBuffer.hpp"
#include "../Server.hpp"
#include "../ToolHelpers.hpp"

#include <RMG-Core/Agent.hpp>
#include <RMG-Core/Cheats.hpp>
#include <RMG-Core/Error.hpp>
#include <RMG-Core/Settings.hpp>
#include <RMG-Core/SpeedLimiter.hpp>

#include <algorithm>
#include <bit>
#include <chrono>
#include <cmath>
#include <format>
#include <map>
#include <mutex>
#include <optional>
#include <string_view>
#include <utility>
#include <vector>

namespace Agent
{
namespace
{
constexpr auto CODE_TIMEOUT = 10s;

std::string Trim(std::string_view text)
{
    return std::string(StripWhitespace(text));
}

std::string Lines(const std::vector<std::string>& lines, std::string_view separator)
{
    std::string text;
    for (const std::string& line : lines)
    {
        text += (text.empty() ? "" : std::string(separator)) + line;
    }
    return text;
}

// ---- The user's codes (UI thread) ----

struct CodeInfo
{
    std::string name;
    std::string author;
    std::string note;
    bool user = false;
    bool enabled = false;
    std::vector<std::string> code_lines;
    std::vector<std::string> option_lines;
    // the chosen option, for a code with ?? in it
    std::optional<std::string> option;
};

[[noreturn]] void ThrowCheats(const std::string& what)
{
    const std::string error = CoreGetError();
    throw ToolError(what + (error.empty() ? "" : ": " + error));
}

// The game's codes. RMG-Core writes the user file from its copy of the files, which this loads
// again, except when the game has no cheat file: the copy may then be another game's. `writing`:
// empty it then (CoreApplyCheats ends with an empty copy, and re-adds nothing for a game without
// codes; for one with enabled codes it would make the core forget what they replaced).
std::vector<CoreCheat> LoadCheats(bool writing)
{
    std::vector<CoreCheat> cheats;
    if (!CoreGetCurrentCheats("", cheats))
    {
        ThrowCheats("RMG could not read this game's cheat files");
    }
    if (writing && cheats.empty() && !CoreApplyCheats())
    {
        ThrowCheats("RMG could not apply the cheats");
    }
    return cheats;
}

const CoreCheat& FindCheat(const std::vector<CoreCheat>& cheats, const std::string& name)
{
    for (const CoreCheat& cheat : cheats)
    {
        if (cheat.Name == name)
        {
            return cheat;
        }
    }
    const CoreCheat* found = nullptr;
    for (const CoreCheat& cheat : cheats)
    {
        if (CaseInsensitiveEquals(cheat.Name, name))
        {
            if (found != nullptr)
            {
                throw ToolError(std::format("\"{}\" matches several codes: give the exact name.", name));
            }
            found = &cheat;
        }
    }
    if (found == nullptr)
    {
        throw ToolError(std::format("This game has no code named \"{}\" (list_codes shows them).", name));
    }
    return *found;
}

CodeInfo Describe(const CoreCheat& cheat)
{
    CodeInfo info;
    info.name = cheat.Name;
    info.author = cheat.Author;
    info.note = cheat.Note;
    info.user = CoreCanRemoveCheat(cheat);
    info.enabled = CoreIsCheatEnabled("", cheat);
    CoreGetCheatLines(cheat, info.code_lines, info.option_lines);
    CoreCheatOption option;
    if (cheat.HasOptions && CoreHasCheatOptionSet("", cheat) && CoreGetCheatOption("", cheat, option))
    {
        info.option = std::format("{:0{}X} {}", option.Value, option.Size, option.Name);
    }
    return info;
}

// Selects the option whose value is `value` (hex, as list_codes shows it).
void SetOption(const CoreCheat& cheat, const std::string& value)
{
    const std::optional<u64> wanted = ParseHexString(value);
    for (const CoreCheatOption& option : cheat.CheatOptions)
    {
        if (wanted && option.Value == *wanted)
        {
            if (!CoreSetCheatOption("", cheat, option))
            {
                ThrowCheats("RMG did not set the option");
            }
            return;
        }
    }
    std::vector<std::string> codes;
    std::vector<std::string> options;
    CoreGetCheatLines(cheat, codes, options);
    throw ToolError(std::format("\"{}\" is not an option of \"{}\": {}.", value, cheat.Name, Lines(options, "; ")));
}

// Saves the enabled states and options (RMG's settings file) and applies the enabled codes now.
void SaveAndApply()
{
    if (!CoreSettingsSave())
    {
        ThrowCheats("RMG could not save its settings");
    }
    if (!CoreApplyCheats())
    {
        ThrowCheats("RMG could not apply the cheats");
    }
}

std::string ShowCode(const CodeInfo& code, bool lines)
{
    std::string text = std::format("  [{}] {}{}{}", code.enabled ? "on " : "off", code.name,
                                   code.user ? "  (user code)" : "", code.option ? "  option " + *code.option : "");
    if (!code.note.empty())
    {
        text += " - " + code.note;
    }
    text += "\n";
    if (lines)
    {
        for (const std::string& line : code.code_lines)
        {
            text += "      " + line + "\n";
        }
        for (const std::string& line : code.option_lines)
        {
            text += "      option " + line + "\n";
        }
    }
    return text;
}

// ---- The agent's temporary codes (the core's cheat engine) ----

struct TemporaryCode
{
    std::string rom;
    // the cheat's name in the core: a new one at each change, so that the core puts back what the
    // previous codes replaced before the new ones save the values they replace
    std::string core_name;
    std::vector<std::string> lines;
    bool enabled = false;
};

std::mutex s_temporary_mutex;
std::map<std::string, TemporaryCode> s_temporary;
u32 s_serial = 0;

std::string NextCoreName(const std::string& label)
{
    std::lock_guard lock(s_temporary_mutex);
    return std::format("Agent {} #{}", label, ++s_serial);
}

// The codes of `writes` ([{address, type, value}]): 80 codes for bytes, 81 codes for halfwords;
// a word is two 81 codes.
std::vector<GameSharkCode> WritesToCodes(const picojson::array& writes, const RdramInfo& rdram,
                                         std::vector<std::string>* lines)
{
    std::vector<GameSharkCode> codes;
    for (const picojson::value& item : writes)
    {
        if (!item.is<picojson::object>())
        {
            throw ToolError("Each write is an object {address, type, value}.");
        }
        const ToolArgs write(item.get<picojson::object>());
        const u32 address = write.RequireAddress("address");
        const std::string type = write.GetString("type", "u32");
        const u32 size = type == "u8" ? 1 : type == "u16" ? 2 : (type == "u32" || type == "f32") ? 4 : 0;
        if (size == 0)
        {
            throw ToolError("A write's type is u8, u16, u32 or f32.");
        }
        const u32 physical = ToPhysical(address, size, rdram);
        if (size > 1 && (physical & 1) != 0)
        {
            throw ToolError(std::format("{:08X}: a {} write needs an even address (GameShark 81 codes write "
                                        "halfwords).",
                                        address, type));
        }
        u32 value = 0;
        if (type == "f32")
        {
            const std::optional<double> number = write.GetOptionalNumber("value");
            if (!number || !std::isfinite(*number))
            {
                throw ToolError("An f32 write's value is a number, e.g. 1.5.");
            }
            value = std::bit_cast<u32>(static_cast<float>(*number));
        }
        else
        {
            const std::optional<u64> hex = write.GetHex("value");
            if (!hex || (size < 8 && *hex >> (8 * size) != 0))
            {
                throw ToolError(std::format("A {} write's value is hex that fits it, e.g. \"0x{}\".", type,
                                            std::string(size * 2, 'F')));
            }
            value = static_cast<u32>(*hex);
        }
        const u32 kseg0 = 0x80000000u | physical;
        if (size == 1)
        {
            codes.push_back({0x80000000u | physical, static_cast<s32>(value & 0xFF)});
        }
        else if (size == 2)
        {
            codes.push_back({0x81000000u | physical, static_cast<s32>(value & 0xFFFF)});
        }
        else
        {
            codes.push_back({0x81000000u | physical, static_cast<s32>(value >> 16)});
            codes.push_back({0x81000000u | (physical + 2), static_cast<s32>(value & 0xFFFF)});
        }
        lines->push_back(type == "f32" ? std::format("{:08X} = {} (f32)", kseg0, std::bit_cast<float>(value))
                                       : std::format("{:08X} = {:0{}X} ({})", kseg0, value, size * 2, type));
    }
    return codes;
}

std::vector<GameSharkCode> LinesToCodes(const std::vector<std::string>& lines)
{
    std::vector<GameSharkCode> codes;
    for (const std::string& line : lines)
    {
        codes.push_back(ParseGameSharkLine(line));
    }
    return codes;
}

std::vector<CoreAgentCheatCode> ToCore(const std::vector<GameSharkCode>& codes)
{
    std::vector<CoreAgentCheatCode> list;
    for (const GameSharkCode& code : codes)
    {
        list.push_back({code.address, code.value});
    }
    return list;
}

std::string FormatCodes(const std::vector<GameSharkCode>& codes)
{
    std::vector<std::string> lines;
    for (const GameSharkCode& code : codes)
    {
        lines.push_back(std::format("{:08X} {:04X}", code.address, static_cast<u32>(code.value) & 0xFFFF));
    }
    return Lines(lines, ", ");
}

// ---- list_codes ----

ToolResult ListCodes(const ToolArgs& args)
{
    RequireGame();
    const std::optional<std::regex> filter = MakeToolRegex(args.GetString("filter"));
    const bool enabled_only = args.GetBool("enabled_only", false);
    const bool lines = args.GetBool("codes", filter.has_value());
    const size_t max = static_cast<size_t>(std::clamp<s64>(args.GetInt("max", 100), 1, 1000));

    const std::vector<CodeInfo> codes = RunOnUiThread<std::vector<CodeInfo>>(
        [] {
            std::vector<CodeInfo> infos;
            for (const CoreCheat& cheat : LoadCheats(false))
            {
                infos.push_back(Describe(cheat));
            }
            return infos;
        },
        CODE_TIMEOUT);

    size_t enabled = 0;
    size_t user = 0;
    for (const CodeInfo& code : codes)
    {
        enabled += code.enabled ? 1 : 0;
        user += code.user ? 1 : 0;
    }
    std::string text = std::format("{} GameShark code(s) for this game: {} enabled, {} user code(s) (the others come "
                                   "from RMG's database).\n",
                                   codes.size(), enabled, user);
    size_t shown = 0;
    size_t matching = 0;
    picojson::array json;
    for (const CodeInfo& code : codes)
    {
        if ((enabled_only && !code.enabled) || (filter && !std::regex_search(code.name, *filter)))
        {
            continue;
        }
        matching++;
        if (shown >= max)
        {
            continue;
        }
        shown++;
        text += ShowCode(code, lines);
        picojson::object entry;
        entry["name"] = JsonString(code.name);
        entry["enabled"] = JsonBool(code.enabled);
        entry["user"] = JsonBool(code.user);
        picojson::array code_lines;
        for (const std::string& line : code.code_lines)
        {
            code_lines.push_back(JsonString(line));
        }
        entry["codes"] = picojson::value(std::move(code_lines));
        if (!code.option_lines.empty())
        {
            picojson::array options;
            for (const std::string& line : code.option_lines)
            {
                options.push_back(JsonString(line));
            }
            entry["options"] = picojson::value(std::move(options));
        }
        if (code.option)
        {
            entry["option"] = JsonString(*code.option);
        }
        json.push_back(picojson::value(std::move(entry)));
    }
    if (shown < matching)
    {
        text += std::format("  ... and {} more (filter, or raise max).\n", matching - shown);
    }

    std::string temporary;
    {
        const std::string rom = GetRomKey();
        std::lock_guard lock(s_temporary_mutex);
        for (const auto& [label, code] : s_temporary)
        {
            if (code.rom == rom)
            {
                temporary += std::format("  [{}] {}: {}\n", code.enabled ? "on " : "off", label, Lines(code.lines, ", "));
            }
        }
    }
    if (!temporary.empty())
    {
        text += "The agent's temporary codes (in the core only, until the game stops):\n" + temporary;
    }
    picojson::object structured;
    structured["codes"] = picojson::value(std::move(json));
    return ToolResult::Text(std::move(text)).SetStructured(std::move(structured));
}

// ---- add_code, set_code_enabled, remove_code ----

std::string AddCheatLines(const std::string& name, const std::vector<std::string>& lines, bool enable,
                          const std::string& option);

ToolResult AddCode(const ToolArgs& args)
{
    RequireGame();
    const std::string name = Trim(args.RequireString("name"));
    if (name.empty() || name.find('\n') != std::string::npos || name.find('"') != std::string::npos)
    {
        throw ToolError("name is one line without quotes.");
    }
    std::vector<std::string> lines = {"$" + name};
    for (const auto& [key, field] : {std::pair<const char*, const char*>{"author", "Author="}, {"note", "Note="}})
    {
        const std::string value = Trim(args.GetString(key));
        if (value.find('\n') != std::string::npos)
        {
            throw ToolError(std::format("{} is one line.", key));
        }
        if (!value.empty())
        {
            lines.push_back(field + value);
        }
    }
    const std::vector<std::string> code_lines = args.GetStringArray("codes");
    if (code_lines.empty())
    {
        throw ToolError("codes is a list of GameShark lines, e.g. [\"8033B21E 0008\"].");
    }
    for (const std::string& line : code_lines)
    {
        lines.push_back(Trim(line));
    }
    for (const std::string& line : args.GetStringArray("options"))
    {
        lines.push_back(Trim(line));
    }
    const bool enable = args.GetBool("enabled", true);
    const std::string option = args.GetString("option");
    return ToolResult::Text(AddCheatLines(name, lines, enable, option));
}

// Adds the parsed lines ("$name", fields, codes, options) to the user cheat file on the UI thread.
std::string AddCheatLines(const std::string& name, const std::vector<std::string>& lines, bool enable,
                          const std::string& option)
{
    // by value: a job the UI runs after the call gave up must not use the call's variables
    return RunOnUiThread<std::string>(
        [name, lines, enable, option] {
            std::vector<CoreCheat> cheats = LoadCheats(true);
            for (const CoreCheat& cheat : cheats)
            {
                if (CaseInsensitiveEquals(cheat.Name, name))
                {
                    throw ToolError(std::format("This game already has a code named \"{}\": pick another name, or "
                                                "set_code_enabled it.",
                                                cheat.Name));
                }
            }
            CoreCheat cheat;
            if (!CoreParseCheat(lines, cheat))
            {
                ThrowCheats("The code does not parse (lines \"XXXXXXXX YYYY\", ?? for an option's digits, options "
                            "\"XX Name\")");
            }
            if (!CoreAddCheat("", cheat))
            {
                ThrowCheats("RMG did not add the code to the user cheat file");
            }
            std::string result = std::format("Added \"{}\" to this game's user cheat file", name);
            if (enable)
            {
                if (!option.empty())
                {
                    SetOption(cheat, option);
                }
                if (cheat.HasOptions && !CoreHasCheatOptionSet("", cheat))
                {
                    result += "; not enabled: it has options, give option=<value> to set_code_enabled";
                }
                else if (!CoreEnableCheat("", cheat, true))
                {
                    ThrowCheats("RMG did not enable it");
                }
                else
                {
                    result += ", enabled it";
                }
            }
            SaveAndApply();
            LogBuffer::Get().AddServerLine("added the code \"" + name + "\"");
            return result + ". The core applies the enabled codes at each VI.";
        },
        CODE_TIMEOUT);
}

ToolResult SetCodeEnabled(const ToolArgs& args)
{
    RequireGame();
    const std::string name = args.RequireString("name");
    const bool enable = args.GetBool("enabled", true);
    const std::string option = args.GetString("option");

    const std::string text = RunOnUiThread<std::string>(
        [name, enable, option] {
            const std::vector<CoreCheat> cheats = LoadCheats(false);
            const CoreCheat& cheat = FindCheat(cheats, name);
            if (!option.empty())
            {
                SetOption(cheat, option);
            }
            if (enable && cheat.HasOptions && !CoreHasCheatOptionSet("", cheat))
            {
                std::vector<std::string> codes;
                std::vector<std::string> options;
                CoreGetCheatLines(cheat, codes, options);
                throw ToolError(std::format("\"{}\" has options: give option=<value>, one of {}.", cheat.Name,
                                            Lines(options, "; ")));
            }
            if (!CoreEnableCheat("", cheat, enable))
            {
                ThrowCheats("RMG did not change the code");
            }
            SaveAndApply();
            LogBuffer::Get().AddServerLine(std::format("{} the code \"{}\"", enable ? "enabled" : "disabled", cheat.Name));
            const CodeInfo info = Describe(cheat);
            return std::format("\"{}\" is {}{} (saved in RMG's settings, applied now). {}", cheat.Name,
                               enable ? "enabled" : "disabled", info.option ? ", option " + *info.option : "",
                               enable ? "The core writes it at each VI."
                                      : "The core stops writing it, and puts back what its 80/81 codes replaced "
                                        "if RMG did not apply the codes again in between (load a savestate for a "
                                        "clean state).");
        },
        CODE_TIMEOUT);
    return ToolResult::Text(text);
}

ToolResult RemoveCode(const ToolArgs& args)
{
    RequireGame();
    const std::string name = args.RequireString("name");
    const std::string text = RunOnUiThread<std::string>(
        [name] {
            const std::vector<CoreCheat> cheats = LoadCheats(true);
            const CoreCheat cheat = FindCheat(cheats, name);
            if (!CoreCanRemoveCheat(cheat))
            {
                throw ToolError(std::format("\"{}\" comes from RMG's database, not the user cheat file: it can only "
                                            "be disabled (set_code_enabled enabled=false).",
                                            cheat.Name));
            }
            CoreEnableCheat("", cheat, false);
            if (cheat.HasOptions)
            {
                CoreResetCheatOption("", cheat);
            }
            if (!CoreRemoveCheat("", cheat))
            {
                ThrowCheats("RMG did not remove the code");
            }
            SaveAndApply();
            LogBuffer::Get().AddServerLine("removed the code \"" + cheat.Name + "\"");
            return std::format("Removed \"{}\" from this game's user cheat file.", cheat.Name);
        },
        CODE_TIMEOUT);
    return ToolResult::Text(text);
}

// ---- set_temporary_code ----

ToolResult SetTemporaryCode(const ToolArgs& args)
{
    const RdramInfo rdram = RequireRdram();
    const std::string label = Trim(args.GetString("label", "agent"));
    if (label.empty() || label.size() > 40)
    {
        throw ToolError("label is 1 to 40 characters.");
    }
    const bool enable = args.GetBool("enabled", true);
    const std::string rom = GetRomKey();

    std::optional<TemporaryCode> previous;
    {
        std::lock_guard lock(s_temporary_mutex);
        const auto it = s_temporary.find(label);
        if (it != s_temporary.end() && it->second.rom == rom)
        {
            previous = it->second;
        }
    }

    std::vector<std::string> lines;
    std::vector<GameSharkCode> codes;
    if (const picojson::array* writes = args.GetArray("writes"))
    {
        codes = WritesToCodes(*writes, rdram, &lines);
    }
    const std::vector<std::string> code_lines = args.GetStringArray("codes");
    const std::vector<GameSharkCode> parsed = LinesToCodes(code_lines);
    codes.insert(codes.end(), parsed.begin(), parsed.end());
    lines.insert(lines.end(), code_lines.begin(), code_lines.end());

    if (codes.empty())
    {
        // on or off again
        if (!previous)
        {
            throw ToolError(std::format("There is no temporary code \"{}\": give codes or writes.", label));
        }
        if (!CoreAgentEnableCheat(previous->core_name, enable))
        {
            throw ToolError(CoreGetError());
        }
        {
            std::lock_guard lock(s_temporary_mutex);
            s_temporary[label].enabled = enable;
        }
        return ToolResult::Text(std::format("The temporary code \"{}\" is {}.{}", label, enable ? "on" : "off",
                                            enable ? "" : " The core puts back what its 80/81 codes replaced at the "
                                                          "next VI."));
    }

    TemporaryCode code{rom, NextCoreName(label), lines, enable};
    if (previous && !CoreAgentEnableCheat(previous->core_name, false))
    {
        throw ToolError(CoreGetError());
    }
    if (!CoreAgentSetCheat(code.core_name, ToCore(codes)) || (!enable && !CoreAgentEnableCheat(code.core_name, false)))
    {
        throw ToolError("The core did not take the code: " + CoreGetError());
    }
    {
        std::lock_guard lock(s_temporary_mutex);
        s_temporary[label] = code;
    }
    LogBuffer::Get().AddServerLine(std::format("temporary code \"{}\": {}", label, FormatCodes(codes)));
    return ToolResult::Text(std::format(
        "The temporary code \"{}\" is {} ({}): the core's cheat engine writes it at each VI, until set_temporary_code "
        "enabled=false, the server stops or the game stops (no cheat file or setting changes). Disabled, the core "
        "puts back what its 80/81 codes replaced.{}",
        label, enable ? "on" : "set but off", FormatCodes(codes),
        IsPaused() ? " Emulation is paused: it applies at the next VI." : ""));
}

// ---- test_memory_write ----
} // namespace

Measure RunMeasure(u32 settle, u32 measure, std::chrono::milliseconds hang)
{
    Measure m;
    const auto wait_frames = [&](u64 count) {
        const u64 target = GetCounters().frames + count;
        u64 last = 0;
        auto last_change = std::chrono::steady_clock::now();
        bool hung = false;
        const bool reached = WaitForEmulation(
            [&] {
                const u64 frames = GetCounters().frames;
                const auto now = std::chrono::steady_clock::now();
                if (frames != last)
                {
                    last = frames;
                    last_change = now;
                }
                else if (now - last_change > hang)
                {
                    hung = true;
                    return true;
                }
                return frames >= target;
            },
            120s, 5ms);
        if (hung || !reached)
        {
            m.cancelled = !hung && IsCallCancelled();
            m.hung = !m.cancelled;
            return false;
        }
        return true;
    };
    if (!wait_frames(settle))
    {
        return m;
    }
    const Counters start = GetCounters();
    const auto start_time = std::chrono::steady_clock::now();
    wait_frames(measure);
    const Counters end = GetCounters();
    m.frames = end.frames - start.frames;
    m.vis = end.vis - start.vis;
    m.seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start_time).count();
    return m;
}

std::string FormatMeasure(const Measure& m, const std::optional<Measure>& baseline)
{
    if (m.cancelled)
    {
        return std::format("CANCELLED after {} frame(s).", m.frames);
    }
    std::string text;
    if (m.hung)
    {
        text = std::format("HUNG: no new frame for the hang timeout (the game froze or stopped drawing); {} frame(s) "
                           "measured before.",
                           m.frames);
    }
    else
    {
        text = std::format("{} frames in {} VIs: {:.2f} frames per VI ({:.1f} s).", m.frames, m.vis,
                           m.vis ? static_cast<double>(m.frames) / static_cast<double>(m.vis) : 0.0, m.seconds);
    }
    if (m.draws)
    {
        text += std::format(" Draws in one frame: {}", *m.draws);
        if (baseline && baseline->draws && *baseline->draws > 0)
        {
            text += std::format(" ({:+.0f}% vs baseline)",
                                (static_cast<double>(*m.draws) / *baseline->draws - 1.0) * 100.0);
        }
        text += ".";
    }
    else if (!m.draws_note.empty())
    {
        text += " No draw count: " + m.draws_note + ".";
    }
    return text;
}

std::string AddUserCode(const std::string& name, const std::vector<std::string>& lines, const std::string& note)
{
    RequireGame();
    if (name.empty() || name.find('\n') != std::string::npos || name.find('"') != std::string::npos)
    {
        throw ToolError("name is one line without quotes.");
    }
    std::vector<std::string> all = {"$" + name};
    if (!note.empty())
    {
        all.push_back("Note=" + note);
    }
    all.insert(all.end(), lines.begin(), lines.end());
    return AddCheatLines(name, all, true, {});
}

namespace
{
ToolResult TestMemoryWrite(const ToolArgs& args)
{
    const RdramInfo rdram = RequireRdram();
    std::vector<std::string> lines;
    std::vector<GameSharkCode> codes;
    if (const picojson::array* writes = args.GetArray("writes"))
    {
        codes = WritesToCodes(*writes, rdram, &lines);
    }
    const std::vector<std::string> code_lines = args.GetStringArray("codes");
    const bool every_vi = args.GetBool("every_vi", true);
    if (!code_lines.empty() && !every_vi)
    {
        throw ToolError("GameShark codes run at every VI: every_vi=false is for writes only.");
    }
    const std::vector<GameSharkCode> parsed = LinesToCodes(code_lines);
    codes.insert(codes.end(), parsed.begin(), parsed.end());
    lines.insert(lines.end(), code_lines.begin(), code_lines.end());
    if (codes.empty())
    {
        throw ToolError("Give writes ([{address, type, value}]) or codes ([\"8033B21E 0008\"]).");
    }

    const std::string reference = args.GetString("reference");
    if (!reference.empty() && !HasAgentState(reference))
    {
        throw ToolError(std::format("There is no agent savestate \"{}\" for this game: make one with save_state "
                                    "label={} first.",
                                    reference, reference));
    }
    const bool reload_after = args.GetBool("reload_after", true);
    const bool baseline = args.GetBool("baseline", !reference.empty());
    const u32 settle = static_cast<u32>(std::clamp<s64>(args.GetInt("settle_frames", 10), 0, 600));
    const u32 measure = static_cast<u32>(std::clamp<s64>(args.GetInt("measure_frames", 30), 1, 1200));
    const auto hang = std::chrono::milliseconds(std::clamp<s64>(args.GetInt("hang_ms", 3000), 500, 30000));
    const bool turbo = args.GetBool("turbo", true);
    const bool screenshot = args.GetBool("screenshot", true);
    const bool count_draws = args.GetBool("count_draws", true);
    const std::string eyes = args.GetString("eyes", "auto");
    const int max_width = static_cast<int>(std::clamp<s64>(args.GetInt("max_width", 320), 64, 1280));

    MarkCallRunsEmulation();
    const bool was_paused = IsPaused();
    const bool limiter = CoreIsSpeedLimiterEnabled();
    const std::string core_name = NextCoreName("test");
    bool code_set = false;
    // (caption, screenshot)
    std::vector<std::pair<std::string, ToolResult>> shots;
    std::vector<std::string> notes;

    const auto restore = [&] {
        if (code_set)
        {
            CoreAgentEnableCheat(core_name, false);
            code_set = false;
        }
        if (IsGameRunning())
        {
            PauseEmulation();
            if (!reference.empty() && reload_after)
            {
                try
                {
                    LoadAgentState(reference);
                    notes.push_back(std::format("the reference \"{}\" was loaded again", reference));
                }
                catch (const ToolError& e)
                {
                    notes.push_back(std::string("the reference did not load again: ") + e.what());
                }
            }
        }
        if (turbo)
        {
            CoreSetSpeedLimiterState(limiter);
        }
        if (IsGameRunning() && !was_paused)
        {
            ResumeEmulation();
        }
    };

    const auto run = [&](bool with_writes) {
        PauseEmulation();
        if (!reference.empty())
        {
            LoadAgentState(reference);
        }
        if (with_writes)
        {
            if (every_vi)
            {
                if (!CoreAgentSetCheat(core_name, ToCore(codes)))
                {
                    throw ToolError("The core did not take the codes: " + CoreGetError());
                }
                code_set = true;
            }
            else
            {
                const bool ok = RunOnEmuThread<bool>([codes] {
                    // the writes' 80/81 codes, written once
                    for (const GameSharkCode& code : codes)
                    {
                        const bool byte = (code.address >> 24) == 0x80;
                        u8 bytes[2] = {static_cast<u8>(code.value >> 8), static_cast<u8>(code.value)};
                        if (!CoreAgentWriteMemory(code.address & 0x00FFFFFF, byte ? bytes + 1 : bytes, byte ? 1 : 2))
                        {
                            return false;
                        }
                    }
                    return true;
                });
                if (!ok)
                {
                    throw ToolError("The writes failed: " + CoreGetError());
                }
            }
        }
        if (turbo)
        {
            CoreSetSpeedLimiterState(false);
        }
        ResumeEmulation();
        Measure m = RunMeasure(settle, measure, hang);
        if (!m.hung && !m.cancelled)
        {
            if (count_draws)
            {
                m.draws = CountDrawsOfOneFrame(&m.draws_note);
            }
            if (screenshot)
            {
                try
                {
                    const std::string caption = with_writes ? "With the writes:" : "Baseline:";
                    shots.emplace_back(caption, TakeScreenshot(eyes, max_width, caption));
                }
                catch (const ToolError& e)
                {
                    notes.push_back(std::string("no screenshot: ") + e.what());
                }
            }
        }
        PauseEmulation();
        if (code_set)
        {
            CoreAgentEnableCheat(core_name, false);
            code_set = false;
        }
        return m;
    };

    std::optional<Measure> base;
    Measure test;
    try
    {
        if (baseline)
        {
            base = run(false);
        }
        if (!base || !base->cancelled)
        {
            test = run(true);
        }
        else
        {
            test.cancelled = true;
        }
        restore();
    }
    catch (...)
    {
        restore();
        throw;
    }

    std::string text = std::format("{} write(s){}: {}.\n", lines.size(),
                                   every_vi ? " at every VI (the core's cheat engine, as GameShark 80/81 codes)"
                                            : " once",
                                   Lines(lines, ", "));
    if (base)
    {
        text += "Baseline (no write): " + FormatMeasure(*base, std::nullopt) + "\n";
    }
    text += "With the writes: " + FormatMeasure(test, base) + "\n";
    std::vector<std::string> after;
    if (every_vi)
    {
        after.push_back("the codes were disabled (the core put back what they replaced)");
    }
    else if (reference.empty() || !reload_after)
    {
        after.push_back("the writes stay in memory");
    }
    after.insert(after.end(), notes.begin(), notes.end());
    text += std::format("Then {}; emulation {}.", Lines(after, ", "), was_paused ? "is paused" : "runs again");
    if (reference.empty())
    {
        text += " Without a reference savestate the game went on from where it was: compare with care.";
    }
    text += " Check frames per VI against the baseline: a code that doubles them may run the game at double speed.";

    ToolResult result = ToolResult::Text(std::move(text));
    // the pictures with a short caption (the screenshot's own text repeats the state)
    for (const auto& [caption, shot] : shots)
    {
        result.AddText(caption);
        for (const picojson::value& block : shot.content)
        {
            if (block.is<picojson::object>() && block.contains("type") && block.get("type").to_str() == "image")
            {
                result.content.push_back(block);
            }
        }
    }
    picojson::object structured;
    structured["hung"] = JsonBool(test.hung);
    structured["frames_per_vi"] = JsonNumber(test.vis ? static_cast<double>(test.frames) / test.vis : 0.0);
    if (test.draws)
    {
        structured["draws"] = JsonNumber(*test.draws);
    }
    if (base)
    {
        structured["baseline_frames_per_vi"] = JsonNumber(base->vis ? static_cast<double>(base->frames) / base->vis : 0.0);
        if (base->draws)
        {
            structured["baseline_draws"] = JsonNumber(*base->draws);
        }
    }
    return result.SetStructured(std::move(structured));
}
} // namespace

GameSharkCode ParseGameSharkLine(std::string_view line)
{
    const std::string_view text = StripWhitespace(line);
    const size_t space = text.find_first_of(" \t");
    const std::string_view address = text.substr(0, space);
    const std::string_view value = space == std::string_view::npos ? std::string_view() : StripWhitespace(text.substr(space));
    const std::optional<u64> parsed_address = address.size() == 8 ? ParseHexString(address) : std::nullopt;
    const std::optional<u64> parsed_value = value.size() == 4 ? ParseHexString(value) : std::nullopt;
    if (!parsed_address || !parsed_value)
    {
        throw ToolError(std::format("\"{}\" is not a GameShark line such as \"8033B21E 0008\" (8 and 4 hex digits).",
                                    line));
    }
    return {static_cast<u32>(*parsed_address), static_cast<s32>(*parsed_value)};
}

void ForgetAgentCodes()
{
    std::lock_guard lock(s_temporary_mutex);
    s_temporary.clear();
}

void ClearAgentCodes()
{
    std::map<std::string, TemporaryCode> codes;
    {
        std::lock_guard lock(s_temporary_mutex);
        codes.swap(s_temporary);
    }
    if (!IsGameRunning())
    {
        return;
    }
    for (const auto& [label, code] : codes)
    {
        if (code.enabled)
        {
            CoreAgentEnableCheat(code.core_name, false);
        }
    }
}

void RegisterCodeTools(ToolRegistry& registry)
{
    registry.Add({.name = "list_codes",
                  .title = "List GameShark codes",
                  .description = "The game's GameShark codes as RMG's Cheats dialog shows them: the user's codes "
                                 "(their user cheat file) and RMG's database, each enabled or not with its chosen "
                                 "option, and the agent's temporary codes. codes=true (the default with a filter) "
                                 "shows the code lines. structuredContent: {codes: [{name, enabled, user, codes, "
                                 "options?, option?}]}.",
                  .input_schema = Schema()
                                      .String("filter", "Regex on the names (case-insensitive).")
                                      .Boolean("enabled_only", "Only the enabled codes.")
                                      .Boolean("codes", "Show the code lines.")
                                      .Integer("max", "Codes listed, default 100.", 1, 1000)
                                      .Build(),
                  .read_only = true,
                  .idempotent = true,
                  .handler = ListCodes});

    registry.Add({.name = "add_code",
                  .title = "Add a GameShark code",
                  .description = "Adds a code to the user's cheat file for this game (RMG's Cheats-User folder), as "
                                 "RMG's Add Cheat dialog does, and enables it (saved in RMG's settings, applied now). "
                                 "This changes the user's files: ask the user first. To try a code, use "
                                 "test_memory_write or set_temporary_code instead.",
                  .input_schema =
                      Schema()
                          .String("name", "The code's name, unique for the game.")
                          .StringArray("codes", "GameShark lines \"XXXXXXXX YYYY\"; ?? for the digits an option sets, "
                                                "e.g. \"8033B21E 00??\".")
                          .StringArray("options", "For a code with ??: lines \"XX Name\", e.g. \"08 Eight lives\".")
                          .String("option", "The option to select (its hex value).")
                          .String("note", "One line.")
                          .String("author", "One line.")
                          .Boolean("enabled", "Enable it (default true).")
                          .Required({"name", "codes"})
                          .Build(),
                  .destructive = true,
                  .handler = AddCode});

    registry.Add({.name = "set_code_enabled",
                  .title = "Enable or disable a GameShark code",
                  .description = "Enables or disables one of the game's codes, as ticking it in RMG's Cheats dialog: "
                                 "saved in RMG's settings and applied now. Disabled, the core stops writing it; what "
                                 "it replaced comes back only if RMG did not apply the codes again in between, so "
                                 "load a savestate for a clean state. option selects the value of a code with ??. Tell the user "
                                 "which codes you leave enabled.",
                  .input_schema = Schema()
                                      .String("name", "The code's name, as list_codes shows it.")
                                      .Boolean("enabled", "Default true.")
                                      .String("option", "For a code with options: the option's hex value.")
                                      .Required({"name"})
                                      .Build(),
                  .idempotent = true,
                  .handler = SetCodeEnabled});

    registry.Add({.name = "remove_code",
                  .title = "Remove a GameShark code",
                  .description = "Removes a code from the user's cheat file (RMG's database codes can only be "
                                 "disabled). This changes the user's files: ask the user first.",
                  .input_schema =
                      Schema().String("name", "The code's name, as list_codes shows it.").Required({"name"}).Build(),
                  .destructive = true,
                  .handler = RemoveCode});

    const picojson::object write_schema = Schema()
                                              .Hex("address", "KSEG0 address, e.g. 8033B21E.")
                                              .String("type", "Default u32.", {"u8", "u16", "u32", "f32"})
                                              .String("value", "Hex, e.g. \"0x0008\"; a number for f32.")
                                              .Required({"address", "value"})
                                              .Build();

    registry.Add({.name = "set_temporary_code",
                  .title = "Set a temporary code",
                  .description = "Holds values in memory with the core's cheat engine, which writes them at every VI, "
                                 "without touching the user's cheat file or settings: GameShark lines (codes, any "
                                 "kind the core knows: 80/81 writes, D0/D1 conditions, 50 patches...) or plain writes. "
                                 "Each label is one code; setting it again replaces it; enabled=false without codes "
                                 "turns it off (the core puts back what its 80/81 codes replaced). They end when the "
                                 "game or the server stops. Use it to play with a value held (press_input, "
                                 "screenshot); test_memory_write measures the effect.",
                  .input_schema = Schema()
                                      .String("label", "Default \"agent\".")
                                      .StringArray("codes", "GameShark lines \"XXXXXXXX YYYY\".")
                                      .ArrayOf("writes", "Values to hold: {address, type, value}.", write_schema)
                                      .Boolean("enabled", "Default true.")
                                      .Build(),
                  .handler = SetTemporaryCode});

    registry.Add({.name = "test_memory_write",
                  .title = "Test memory writes",
                  .description =
                      "Measures the game with memory writes held at every VI (the core's cheat engine, as GameShark "
                      "codes; every_vi=false writes once): optionally from a reference agent savestate (save_state "
                      "label=...), first without the writes (baseline, the default with a reference), then with "
                      "them. Each run settles settle_frames game frames, measures measure_frames (frames per VI, "
                      "hang detection), counts the draws of one frame in a VR session, and takes a screenshot. "
                      "Then the writes are undone and the reference loaded again. turbo runs unthrottled. For "
                      "culling, LOD and frame-rate codes: draws that grow, frames per VI that change, or a hang. "
                      "structuredContent: {hung, frames_per_vi, draws?, baseline_frames_per_vi?, baseline_draws?}.",
                  .input_schema =
                      Schema()
                          .ArrayOf("writes", "Writes {address, type, value}.", write_schema)
                          .StringArray("codes", "Or GameShark lines \"XXXXXXXX YYYY\".")
                          .Boolean("every_vi", "Hold the writes at every VI (default true); false writes them once.")
                          .String("reference", "An agent savestate label to start each run from.")
                          .Boolean("baseline", "Measure without the writes first (default true with a reference).")
                          .Boolean("reload_after", "Load the reference again at the end (default true).")
                          .Integer("settle_frames", "Game frames before measuring, default 10.", 0, 600)
                          .Integer("measure_frames", "Game frames measured, default 30.", 1, 1200)
                          .Integer("hang_ms", "A run is hung after this long without a new frame, default 3000.",
                                   500, 30000)
                          .Boolean("turbo", "Unthrottled while measuring (default true).")
                          .Boolean("count_draws", "Count the draws of one frame (VR session; default true).")
                          .Boolean("screenshot", "Screenshot each run (default true).")
                          .String("eyes", "Screenshots: auto (default), desktop, left, right or both.",
                                  {"auto", "desktop", "left", "right", "both"})
                          .Integer("max_width", "Screenshot width per picture (default 320).", 64, 1280)
                          .Build(),
                  .handler = TestMemoryWrite});
}
} // namespace Agent
