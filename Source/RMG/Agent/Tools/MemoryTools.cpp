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

// RDRAM: read_memory, write_memory, dump_struct, find_pointer_paths, watch_memory and cheat_search.
// Reads and writes run on the emulation thread (the core's Agent_ReadMemory / Agent_WriteMemory);
// the searches work on copies of RDRAM.

#include "../CallGate.hpp"
#include "../PointerScan.hpp"
#include "../Server.hpp"
#include "../ToolHelpers.hpp"

#include <RMG-Core/Agent.hpp>
#include <RMG-Core/Error.hpp>

#include <algorithm>
#include <bit>
#include <chrono>
#include <cmath>
#include <span>
#include <format>
#include <limits>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <string_view>
#include <utility>
#include <vector>

namespace Agent
{
namespace
{
using PointerScan::Path;
using PointerScan::Range;
using PointerScan::WordKind;

constexpr u32 KSEG0 = 0x80000000u;
constexpr u32 KSEG1 = 0xA0000000u;
constexpr u32 KSEG2 = 0xC0000000u;
constexpr size_t MAX_SAVED_PATHS = 5000;
constexpr size_t MAX_LISTED_CANDIDATES = 200;
constexpr size_t MANY_CANDIDATES = 5000;

std::optional<u32> TryPhysical(u32 address, u32 size, const RdramInfo& rdram)
{
    u32 physical = address;
    if (address >= KSEG0 && address < KSEG2)
    {
        physical = address & 0x1FFFFFFFu;
    }
    else if (address >= KSEG2)
    {
        return std::nullopt;
    }
    if (physical >= rdram.size || size > rdram.size - physical)
    {
        return std::nullopt;
    }
    return physical;
}

u32 ReadBE(const u8* bytes, u32 size)
{
    u32 value = 0;
    for (u32 i = 0; i < size; i++)
    {
        value = (value << 8) | bytes[i];
    }
    return value;
}

void WriteBE(u8* bytes, u32 size, u64 value)
{
    for (u32 i = 0; i < size; i++)
    {
        bytes[i] = static_cast<u8>(value >> (8 * (size - 1 - i)));
    }
}

// In an emulation-thread job.
std::optional<u32> ReadWordInJob(u32 address, const RdramInfo& rdram)
{
    const std::optional<u32> physical = TryPhysical(address, 4, rdram);
    u8 bytes[4];
    if (!physical || !CoreAgentReadMemory(*physical, bytes, 4))
    {
        return std::nullopt;
    }
    return ReadBE(bytes, 4);
}

// A word of a copy of RDRAM.
std::optional<u32> ReadWordIn(const std::vector<u8>& snapshot, u32 address, const RdramInfo& rdram)
{
    const std::optional<u32> physical = TryPhysical(address, 4, rdram);
    if (!physical || *physical + 4 > snapshot.size())
    {
        return std::nullopt;
    }
    return ReadBE(snapshot.data() + *physical, 4);
}

std::vector<u8> ReadAllRdram(const RdramInfo& rdram)
{
    return ReadRdram(0, rdram.size);
}

// ---- The game's fixed data: its boot segment and bss ----

struct Layout
{
    std::vector<Range> fixed;
    std::string source;
};

const Range* FindRange(const std::vector<Range>& ranges, u32 address)
{
    for (const Range& range : ranges)
    {
        if (range.Contains(address))
        {
            return &range;
        }
    }
    return nullptr;
}

std::vector<Range> ParseRanges(const std::vector<std::string>& texts)
{
    std::vector<Range> ranges;
    for (const std::string& text : texts)
    {
        const size_t dash = text.find('-');
        const std::optional<u64> start = dash == std::string::npos ? std::nullopt : ParseHexString(text.substr(0, dash));
        const std::optional<u64> end = dash == std::string::npos ? std::nullopt : ParseHexString(text.substr(dash + 1));
        if (!start || !end || *start >= *end || *end > 0xFFFFFFFFull)
        {
            throw ToolError(std::format("static_ranges: \"{}\" is not a range such as \"80246000-80367460\".", text));
        }
        ranges.push_back({static_cast<u32>(*start), static_cast<u32>(*end), "given range " + text});
    }
    return ranges;
}

constexpr u32 ENTRY_CODE_SIZE = 128;
// below this, the boot segment is a loader
constexpr u32 SMALL_BOOT_SEGMENT = 0x40000;

// From the code at the entry point (ENTRY_CODE_SIZE bytes, or none), or the ranges the agent gave.
Layout MakeLayout(std::span<const u8> entry_code, const RdramInfo& rdram, const std::vector<std::string>& given)
{
    Layout layout;
    if (!given.empty())
    {
        layout.fixed = ParseRanges(given);
        layout.source = "the given ranges";
        return layout;
    }
    const u32 end = KSEG0 + rdram.size;
    if (rdram.entry < KSEG0 || rdram.entry >= end || entry_code.size() < ENTRY_CODE_SIZE)
    {
        throw ToolError(std::format("The entry point {:08X} is not in RDRAM: give static_ranges.", rdram.entry));
    }
    if (const std::optional<Range> bss = PointerScan::ParseEntryBss(entry_code, rdram.entry, end))
    {
        layout.fixed.push_back({rdram.entry, bss->start, "boot segment"});
        layout.fixed.push_back({bss->start, bss->end, "bss"});
        layout.source = std::format("the boot segment {:08X}-{:08X} and its bss {:08X}-{:08X} (from the entry code)",
                                    rdram.entry, bss->start, bss->start, bss->end);
        if (bss->end - rdram.entry < SMALL_BOOT_SEGMENT)
        {
            // Zelda: a boot segment of 43 KB loads the code segment at 800110A0
            layout.source += std::format(". That is only {} KB: the game probably loads its main code and data later, "
                                         "after it (paths from the boot segment are then thread and OS structures, "
                                         "found by chance). Give static_ranges for the main code's range, from the "
                                         "end of this bss",
                                         (bss->end - rdram.entry) >> 10);
        }
    }
    else
    {
        const u32 stop = rdram.entry + std::min<u32>(0x100000, end - rdram.entry);
        layout.fixed.push_back({rdram.entry, stop, "boot segment (estimated)"});
        layout.source = std::format("{:08X}-{:08X}, the megabyte the boot code copies from the ROM (the entry code "
                                    "does not show the bss's size; give static_ranges when the game's data and bss "
                                    "are known)",
                                    rdram.entry, stop);
    }
    return layout;
}

// ---- Saved results, per label ----

struct PathSet
{
    std::string rom;
    u32 target = 0;
    std::vector<Path> paths;
};

struct Dump
{
    std::string rom;
    u32 address = 0;
    std::vector<u32> words;
};

std::mutex s_mutex;
std::map<std::string, PathSet> s_path_sets;
std::map<std::string, Dump> s_dumps;

// ---- read_memory ----

struct Format
{
    std::string_view name;
    u32 size;
};
constexpr Format FORMATS[] = {{"u8", 1},  {"u16", 2}, {"u32", 4}, {"s8", 1},  {"s16", 2},
                              {"s32", 4}, {"u64", 8}, {"f32", 4}, {"f64", 8}, {"string", 1}};

u32 FormatSize(const std::string& format)
{
    for (const Format& f : FORMATS)
    {
        if (f.name == format)
        {
            return f.size;
        }
    }
    throw ToolError("format is u8, u16, u32, s8, s16, s32, u64, f32, f64 or string.");
}

std::string ShowString(const std::vector<u8>& bytes)
{
    std::string text;
    for (const u8 c : bytes)
    {
        if (c == 0)
        {
            break;
        }
        if (c >= 0x20 && c < 0x7F && c != '"' && c != '\\')
        {
            text += static_cast<char>(c);
        }
        else
        {
            text += std::format("\\x{:02X}", c);
        }
    }
    return text;
}

ToolResult ReadMemoryTool(const ToolArgs& args)
{
    const RdramInfo rdram = RequireRdram();
    const std::string format = args.GetString("format", "u32");
    const u32 size = FormatSize(format);
    const u32 count = static_cast<u32>(std::clamp<s64>(args.GetInt("count", format == "string" ? 64 : 16), 1, 1024));
    std::string how;
    const u32 address = ResolveAddressOrPath(args, rdram, &how);
    const u32 physical = ToPhysical(address, size * count, rdram);
    const std::vector<u8> bytes = ReadRdram(physical, size * count);
    const bool tlb = !TryPhysical(address, size * count, rdram);

    std::string text = std::format("{} at {:08X}{}{}:\n", format, address, how.empty() ? "" : " (" + how + ")",
                                   tlb ? std::format(" (TLB-mapped, now at physical {:08X})", physical) : "");
    picojson::object structured;
    structured["address"] = JsonNumber(address);
    if (tlb)
    {
        structured["physical"] = JsonNumber(physical);
    }
    structured["format"] = JsonString(format);
    if (format == "string")
    {
        const std::string value = ShowString(bytes);
        structured["value"] = JsonString(value);
        return ToolResult::Text(text + "\"" + value + "\"").SetStructured(std::move(structured));
    }

    const u32 per_line = size == 1 ? 16 : size == 2 ? 8 : size == 4 ? 4 : 2;
    picojson::array values;
    for (u32 i = 0; i < count; i++)
    {
        const u8* at = bytes.data() + i * size;
        if (i % per_line == 0)
        {
            text += std::format("{}{:08X}:", i == 0 ? "" : "\n", address + i * size);
        }
        std::string value;
        picojson::value json;
        if (size == 8)
        {
            const u64 word = (u64{ReadBE(at, 4)} << 32) | ReadBE(at + 4, 4);
            if (format == "f64")
            {
                value = std::format("{}", std::bit_cast<double>(word));
                json = JsonFloat(std::bit_cast<double>(word));
            }
            else
            {
                // a u64 does not fit a JSON number exactly: hex string
                value = std::format("{:016X}", word);
                json = JsonString(value);
            }
        }
        else
        {
            const u32 raw = ReadBE(at, size);
            if (format == "f32")
            {
                value = std::format("{}", std::bit_cast<float>(raw));
                json = JsonFloat(std::bit_cast<float>(raw));
            }
            else if (format[0] == 's')
            {
                const s32 signed_value = size == 1 ? static_cast<s8>(raw) : size == 2 ? static_cast<s16>(raw) : static_cast<s32>(raw);
                value = std::format("{}", signed_value);
                json = JsonNumber(signed_value);
            }
            else
            {
                value = std::format("{:0{}X}", raw, size * 2);
                json = JsonNumber(raw);
            }
        }
        text += " " + value;
        values.push_back(std::move(json));
    }
    structured["values"] = picojson::value(std::move(values));
    return ToolResult::Text(std::move(text)).SetStructured(std::move(structured));
}

// ---- write_memory ----

ToolResult WriteMemoryTool(const ToolArgs& args)
{
    const RdramInfo rdram = RequireRdram();
    const u32 address = args.RequireAddress("address");
    const std::string type = args.GetString("type", "u32");
    u32 size = 0;
    std::vector<u8> bytes;
    if (type == "f32" || type == "f64")
    {
        size = type == "f64" ? 8 : 4;
        const picojson::array* floats = args.GetArray("floats");
        if (floats == nullptr || floats->empty())
        {
            throw ToolError("For f32 and f64, floats is a list of numbers, e.g. [1.0, 0.5].");
        }
        for (const picojson::value& value : *floats)
        {
            if (!value.is<double>() || !std::isfinite(value.get<double>()))
            {
                throw ToolError("floats holds finite numbers only.");
            }
            u8 buffer[8];
            if (size == 8)
            {
                WriteBE(buffer, 8, std::bit_cast<u64>(value.get<double>()));
            }
            else
            {
                WriteBE(buffer, 4, std::bit_cast<u32>(static_cast<float>(value.get<double>())));
            }
            bytes.insert(bytes.end(), buffer, buffer + size);
        }
    }
    else
    {
        size = type == "u8" ? 1 : type == "u16" ? 2 : type == "u32" ? 4 : 0;
        if (size == 0)
        {
            throw ToolError("type is u8, u16, u32, f32 or f64.");
        }
        const std::vector<u64> values = args.GetHexArray("values");
        if (values.empty())
        {
            throw ToolError("values is a list of hex values, e.g. [\"0x0008\"] (floats: type f32 with floats).");
        }
        for (const u64 value : values)
        {
            if (size < 8 && value >> (8 * size) != 0)
            {
                throw ToolError(std::format("0x{:X} does not fit a {}.", value, type));
            }
            u8 buffer[4];
            WriteBE(buffer, size, value);
            bytes.insert(bytes.end(), buffer, buffer + size);
        }
    }
    const u32 total = static_cast<u32>(bytes.size());
    const u32 physical = ToPhysical(address, total, rdram);

    struct Written
    {
        bool ok = false;
        std::vector<u8> before;
        std::string error;
    };
    const Written written = RunOnEmuThread<Written>([physical, bytes] {
        Written w;
        w.before.resize(bytes.size());
        w.ok = CoreAgentReadMemory(physical, w.before.data(), w.before.size()) &&
               CoreAgentWriteMemory(physical, bytes.data(), bytes.size());
        if (!w.ok)
        {
            w.error = CoreGetError();
        }
        return w;
    });
    if (!written.ok)
    {
        throw ToolError("The write failed: " + written.error);
    }
    std::string before;
    for (u32 i = 0; i < total; i += size)
    {
        const u8* old = &written.before[i];
        if (type == "f64")
        {
            before += std::format(" {}", std::bit_cast<double>((u64{ReadBE(old, 4)} << 32) | ReadBE(old + 4, 4)));
        }
        else if (type == "f32")
        {
            before += std::format(" {}", std::bit_cast<float>(ReadBE(old, 4)));
        }
        else
        {
            before += std::format(" {:0{}X}", ReadBE(old, size), size * 2);
        }
    }
    return ToolResult::Text(std::format(
        "Wrote {} {} value(s) at {:08X} (before:{}). It is written once: the game may write the address again at "
        "its next frame; to hold a value, use test_memory_write or set_temporary_code (the core's cheat engine "
        "writes it at every VI). A savestate load undoes it.",
        total / size, type, address, before));
}

// ---- dump_struct ----

std::string DescribePointee(u32 pointer, std::optional<u32> first, const Layout& layout, const RdramInfo& rdram)
{
    std::string text;
    if (const Range* range = FindRange(layout.fixed, pointer))
    {
        text = range->name + ", ";
    }
    if (!first)
    {
        return text + "unreadable";
    }
    const WordKind kind = PointerScan::Classify(*first, [&rdram](u32 v) { return IsRdramPointer(v, rdram); });
    return text + std::format("first word {} {}", PointerScan::WordKindName(kind), PointerScan::FormatWord(*first, kind));
}

ToolResult DumpStruct(const ToolArgs& args)
{
    const RdramInfo rdram = RequireRdram();
    u32 size = static_cast<u32>(std::clamp<s64>(args.GetInt("size", 0x80), 4, 0x800)) & ~3u;
    const std::string label = args.GetString("label");
    const std::string compare_to = args.GetString("compare_to");
    const bool changed_only = args.GetBool("changed_only", false);
    const std::string rom = GetRomKey();

    std::optional<Dump> old;
    if (!compare_to.empty())
    {
        std::lock_guard lock(s_mutex);
        const auto it = s_dumps.find(compare_to);
        if (it == s_dumps.end() || it->second.rom != rom)
        {
            throw ToolError(std::format("There is no dump saved as \"{}\" for this game.", compare_to));
        }
        old = it->second;
    }

    std::string how;
    const u32 address = ResolveAddressOrPath(args, rdram, &how);
    u32 physical = ToPhysical(address, 4, rdram);
    size = std::min(size, (rdram.size - physical) & ~3u);
    physical = ToPhysical(address, size, rdram); // a TLB-mapped block: all its pages

    struct Read
    {
        bool ok = false;
        std::vector<u32> words;
        std::vector<std::optional<u32>> firsts;
        std::vector<u8> entry_code;
        std::string error;
    };
    const Read read = RunOnEmuThread<Read>([physical, size, rdram] {
        Read r;
        std::vector<u8> bytes(size);
        if (!CoreAgentReadMemory(physical, bytes.data(), size))
        {
            r.error = CoreGetError();
            return r;
        }
        for (u32 i = 0; i < size; i += 4)
        {
            const u32 word = ReadBE(&bytes[i], 4);
            r.words.push_back(word);
            r.firsts.push_back(IsRdramPointer(word, rdram) ? ReadWordInJob(word, rdram) : std::nullopt);
        }
        if (const std::optional<u32> entry = TryPhysical(rdram.entry, ENTRY_CODE_SIZE, rdram))
        {
            r.entry_code.resize(ENTRY_CODE_SIZE);
            if (!CoreAgentReadMemory(*entry, r.entry_code.data(), ENTRY_CODE_SIZE))
            {
                r.entry_code.clear();
            }
        }
        r.ok = true;
        return r;
    });
    if (!read.ok)
    {
        throw ToolError("The read failed: " + read.error);
    }

    Layout layout;
    try
    {
        layout = MakeLayout(read.entry_code, rdram, {});
    }
    catch (const ToolError&)
    {
        // no names for the fixed data
    }

    const auto is_pointer = [&rdram](u32 v) { return IsRdramPointer(v, rdram); };
    std::string lines;
    picojson::array words_json;
    size_t changed = 0;
    for (size_t i = 0; i < read.words.size(); i++)
    {
        const u32 offset = static_cast<u32>(i * 4);
        const u32 word = read.words[i];
        const WordKind kind = PointerScan::Classify(word, is_pointer);
        const bool has_old = old && i < old->words.size();
        const bool differs = has_old && old->words[i] != word;
        changed += differs ? 1 : 0;

        picojson::object entry;
        entry["offset"] = JsonNumber(offset);
        entry["word"] = JsonNumber(word);
        entry["kind"] = JsonString(PointerScan::WordKindName(kind));
        std::string meaning;
        if (kind == WordKind::Pointer)
        {
            const std::string pointee = DescribePointee(word, read.firsts[i], layout, rdram);
            meaning = "-> " + pointee;
            entry["points_to"] = JsonString(pointee);
        }
        else
        {
            meaning = PointerScan::FormatWord(word, kind);
            if (kind == WordKind::Float)
            {
                entry["value"] = JsonFloat(std::bit_cast<float>(word));
            }
            else if (kind == WordKind::Int)
            {
                entry["value"] = JsonNumber(static_cast<s32>(word));
            }
            else if (kind == WordKind::Text)
            {
                entry["value"] = JsonString(meaning.substr(1, 4));
            }
        }
        std::string was;
        if (has_old)
        {
            entry["changed"] = JsonBool(differs);
            if (differs)
            {
                const WordKind old_kind = PointerScan::Classify(old->words[i], is_pointer);
                was = std::format("  (was {:08X} {})", old->words[i], PointerScan::FormatWord(old->words[i], old_kind));
                entry["previous"] = JsonNumber(old->words[i]);
            }
        }
        if (changed_only && !differs)
        {
            continue;
        }
        lines += std::format("{}+{:03X}  {:08X}  {:<7} {}{}\n", differs ? '*' : ' ', offset, word,
                             PointerScan::WordKindName(kind), meaning, was);
        words_json.push_back(picojson::value(std::move(entry)));
    }

    std::string text = std::format("{} bytes at {:08X}{}", size, address, how.empty() ? "" : " (" + how + ")");
    if (old)
    {
        text += std::format(", compared with \"{}\" (taken at {:08X}, compared by offset): {} word(s) changed (*)",
                            compare_to, old->address, changed);
    }
    text += ":\n" + lines;
    text += "Kinds are guesses: a float can be an integer that looks like one, a pointer an ID.";
    if (!label.empty())
    {
        {
            std::lock_guard lock(s_mutex);
            s_dumps[label] = {rom, address, read.words};
        }
        text += std::format(" Saved as \"{}\": change the game, then dump again with compare_to={} to see which fields "
                            "moved.",
                            label, label);
    }

    picojson::object structured;
    structured["address"] = JsonNumber(address);
    structured["size"] = JsonNumber(size);
    if (old)
    {
        structured["changed"] = JsonNumber(static_cast<double>(changed));
    }
    structured["words"] = picojson::value(std::move(words_json));
    return ToolResult::Text(std::move(text)).SetStructured(std::move(structured));
}

// ---- find_pointer_paths ----

ToolResult CheckPaths(const ToolArgs& args, const RdramInfo& rdram, const std::string& check)
{
    const std::string rom = GetRomKey();
    PathSet set;
    {
        std::lock_guard lock(s_mutex);
        const auto it = s_path_sets.find(check);
        if (it == s_path_sets.end() || it->second.rom != rom)
        {
            throw ToolError(std::format("There are no paths saved as \"{}\" for this game.", check));
        }
        set = it->second;
    }
    const size_t show = static_cast<size_t>(std::clamp<s64>(args.GetInt("show", 25), 1, 200));
    std::optional<u32> target;
    if (args.Has("address") || args.Has("path"))
    {
        target = KSEG0 | ToPhysical(ResolveAddressOrPath(args, rdram, nullptr), 1, rdram);
    }

    const std::vector<u8> snapshot = ReadAllRdram(rdram);
    const auto read = [&](u32 address) { return ReadWordIn(snapshot, address, rdram); };
    const auto is_pointer = [&rdram](u32 v) { return IsRdramPointer(v, rdram); };
    std::vector<std::optional<u32>> destinations;
    for (const Path& path : set.paths)
    {
        std::optional<u32> destination = PointerScan::Resolve(path, read, is_pointer).address;
        // through KSEG1, the same memory
        if (destination && *destination >= KSEG1 && *destination < KSEG2)
        {
            *destination -= KSEG1 - KSEG0;
        }
        destinations.push_back(destination);
    }

    std::string text;
    picojson::array kept_json;
    picojson::object structured;
    structured["checked"] = JsonNumber(static_cast<double>(set.paths.size()));
    if (target)
    {
        PathSet kept{rom, *target, {}};
        for (size_t i = 0; i < set.paths.size(); i++)
        {
            if (destinations[i] == target)
            {
                kept.paths.push_back(set.paths[i]);
            }
        }
        const std::string label = args.GetString("label", check);
        text += std::format("{} of the {} paths saved as \"{}\" (to {:08X}) lead to {:08X} now. Saved as \"{}\".\n",
                            kept.paths.size(), set.paths.size(), check, set.target, *target, label);
        for (size_t i = 0; i < std::min(show, kept.paths.size()); i++)
        {
            const std::string path_text = PointerScan::FormatPath(kept.paths[i]);
            text += "  " + path_text + "\n";
            kept_json.push_back(JsonString(path_text));
        }
        if (kept.paths.empty())
        {
            text += "None: the object is reached another way in this state, or the address is not the same object. "
                    "Search again here with find_pointer_paths address=<it>.";
        }
        else if (kept.paths.size() > 1)
        {
            text += "Check them in one more state (another level, after a reload) to keep the ones that always work.";
        }
        {
            std::lock_guard lock(s_mutex);
            s_path_sets[label] = std::move(kept);
        }
        structured["paths"] = picojson::value(std::move(kept_json));
    }
    else
    {
        // where the paths lead now, most common first
        std::map<u32, size_t> counts;
        size_t broken = 0;
        for (const std::optional<u32>& destination : destinations)
        {
            if (destination)
            {
                ++counts[*destination];
            }
            else
            {
                ++broken;
            }
        }
        std::vector<std::pair<u32, size_t>> sorted(counts.begin(), counts.end());
        std::ranges::stable_sort(sorted, [](const auto& a, const auto& b) { return a.second > b.second; });
        text += std::format("Where the {} paths saved as \"{}\" (to {:08X}) lead now ({} broken):\n", set.paths.size(),
                            check, set.target, broken);
        for (size_t i = 0; i < std::min(show, sorted.size()); i++)
        {
            text += std::format("  {:08X} x{}\n", sorted[i].first, sorted[i].second);
            picojson::object entry;
            entry["address"] = JsonNumber(sorted[i].first);
            entry["paths"] = JsonNumber(static_cast<double>(sorted[i].second));
            kept_json.push_back(picojson::value(std::move(entry)));
        }
        text += "Pass address=<where the object is now> to keep the paths that reach it.";
        structured["destinations"] = picojson::value(std::move(kept_json));
    }
    return ToolResult::Text(std::move(text)).SetStructured(std::move(structured));
}

ToolResult FindPointerPaths(const ToolArgs& args)
{
    const RdramInfo rdram = RequireRdram();
    if (const std::string check = args.GetString("check"); !check.empty())
    {
        return CheckPaths(args, rdram, check);
    }

    PointerScan::Options options;
    options.max_depth = static_cast<u32>(std::clamp<s64>(args.GetInt("max_depth", 3), 1, 5));
    options.max_offset = static_cast<u32>(std::clamp<s64>(args.GetInt("max_offset", 0x1000), 4, 0x10000));
    options.max_results = MAX_SAVED_PATHS;
    const size_t show = static_cast<size_t>(std::clamp<s64>(args.GetInt("show", 25), 1, 200));
    const std::string label = args.GetString("label", "paths");
    const std::string rom = GetRomKey();

    std::string how;
    const u32 target = KSEG0 | ToPhysical(ResolveAddressOrPath(args, rdram, &how), 1, rdram);
    // a copy of RDRAM: the game only waits for the copy
    const std::vector<u8> snapshot = ReadAllRdram(rdram);
    const std::optional<u32> entry = TryPhysical(rdram.entry, ENTRY_CODE_SIZE, rdram);
    const Layout layout =
        MakeLayout(entry ? std::span<const u8>(snapshot.data() + *entry, ENTRY_CODE_SIZE) : std::span<const u8>(),
                   rdram, args.GetStringArray("static_ranges"));
    if (const Range* range = FindRange(layout.fixed, target))
    {
        return ToolResult::Text(std::format("{:08X} is itself at a fixed address ({}): read it there, no pointer "
                                            "needed. Fixed addresses: {}.",
                                            target, range->name, layout.source));
    }

    const std::vector<PointerScan::Region> regions = {{KSEG0, snapshot}};
    const auto start = std::chrono::steady_clock::now();
    PointerScan::Result result = PointerScan::Find(regions, target, layout.fixed, {}, options);
    const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();

    std::string text = std::format("Pointer paths to {:08X}{} (at most {} pointers, offsets up to 0x{:X}): {}{} found "
                                   "in {:.1f} s among {} pointers in RDRAM.\n",
                                   target, how.empty() ? "" : " (" + how + ")", options.max_depth, options.max_offset,
                                   result.paths.size(), result.truncated ? "+" : "", seconds, result.pointers);
    text += std::format("Fixed addresses: {}.\n", layout.source);
    picojson::array paths_json;
    for (size_t i = 0; i < std::min(show, result.paths.size()); i++)
    {
        const Path& path = result.paths[i];
        const Range* base_range = FindRange(layout.fixed, path.base);
        const std::string path_text = PointerScan::FormatPath(path);
        text += std::format("  {:<36} {}\n", path_text, base_range ? base_range->name : "");
        picojson::object entry;
        entry["base"] = JsonNumber(path.base);
        picojson::array offsets;
        for (const u32 offset : path.offsets)
        {
            offsets.push_back(JsonNumber(offset));
        }
        entry["offsets"] = picojson::value(std::move(offsets));
        entry["text"] = JsonString(path_text);
        if (base_range)
        {
            entry["base_region"] = JsonString(base_range->name);
        }
        paths_json.push_back(picojson::value(std::move(entry)));
    }
    if (result.paths.empty())
    {
        text += "No path: raise max_offset (the address may be far into a big object) or max_depth, or start from "
                "the object's start rather than a field.";
    }
    else
    {
        text += std::format("Saved as \"{}\". A path that works now can be chance: load another savestate where the "
                            "object is elsewhere (another level, after a reload), find it again (cheat_search on a "
                            "known field, or dump_struct), then find_pointer_paths check={} address=<its new address> "
                            "keeps the paths that reach it there too.",
                            label, label);
    }
    const size_t found = result.paths.size();
    {
        std::lock_guard lock(s_mutex);
        s_path_sets[label] = {rom, target, std::move(result.paths)};
    }

    picojson::object structured;
    structured["target"] = JsonNumber(target);
    structured["found"] = JsonNumber(static_cast<double>(found));
    structured["truncated"] = JsonBool(result.truncated);
    structured["pointers"] = JsonNumber(static_cast<double>(result.pointers));
    structured["fixed"] = JsonString(layout.source);
    structured["paths"] = picojson::value(std::move(paths_json));
    return ToolResult::Text(std::move(text)).SetStructured(std::move(structured));
}

// ---- Typed values (watch_memory, cheat_search) ----

struct ValueType
{
    std::string name;
    u32 size = 4;
    bool is_signed = false;
    bool is_float = false;

    double ToNumber(u32 raw) const
    {
        if (is_float)
        {
            return std::bit_cast<float>(raw);
        }
        if (is_signed)
        {
            return size == 1 ? static_cast<s8>(raw) : size == 2 ? static_cast<s16>(raw) : static_cast<s32>(raw);
        }
        return raw;
    }

    std::string Format(u32 raw) const
    {
        if (is_float)
        {
            return std::format("{}", std::bit_cast<float>(raw));
        }
        if (is_signed)
        {
            return std::format("{}", static_cast<s64>(ToNumber(raw)));
        }
        return std::format("{} (0x{:X})", raw, raw);
    }

    picojson::value Json(u32 raw) const
    {
        return is_float ? JsonFloat(std::bit_cast<float>(raw)) : JsonNumber(ToNumber(raw));
    }
};

ValueType ParseValueType(const std::string& name)
{
    if (name == "u8" || name == "u16" || name == "u32" || name == "s8" || name == "s16" || name == "s32" ||
        name == "f32")
    {
        const u32 size = name.ends_with("8") ? 1 : name.ends_with("16") ? 2 : 4;
        return {name, size, name[0] == 's', name[0] == 'f'};
    }
    throw ToolError("The type is u8, u16, u32, s8, s16, s32 or f32.");
}

// ---- watch_memory ----

std::string Pattern(const std::vector<u32>& series, const ValueType& type)
{
    if (series.size() < 2)
    {
        return series.empty() ? "no sample" : "one sample";
    }
    size_t changes = 0;
    std::set<u32> distinct(series.begin(), series.end());
    std::optional<double> step;
    bool same_step = !type.is_float;
    for (size_t i = 1; i < series.size(); i++)
    {
        changes += series[i] != series[i - 1] ? 1 : 0;
        if (same_step)
        {
            const double delta = type.ToNumber(series[i]) - type.ToNumber(series[i - 1]);
            if (!step)
            {
                step = delta;
            }
            else if (*step != delta)
            {
                same_step = false;
            }
        }
    }
    if (distinct.size() == 1)
    {
        return "constant";
    }
    if (same_step && step && *step != 0)
    {
        if (*step == 1)
        {
            return "counts up by 1 each VI";
        }
        if (*step == -1)
        {
            return "counts down by 1 each VI";
        }
        return std::format("changes by {} each VI", *step);
    }
    return std::format("changes {} times in {} VIs, {} distinct values", changes, series.size(), distinct.size());
}

ToolResult WatchMemory(const ToolArgs& args)
{
    const RdramInfo rdram = RequireRdram();
    const std::vector<u64> addresses = args.GetHexArray("addresses");
    if (addresses.empty() || addresses.size() > 16)
    {
        throw ToolError("addresses is a list of 1 to 16 hex addresses.");
    }
    const ValueType type = ParseValueType(args.GetString("type", "u32"));
    const size_t vis = static_cast<size_t>(std::clamp<s64>(args.GetInt("frames", 60), 2, 600));
    std::vector<u32> physicals;
    for (const u64 address : addresses)
    {
        if (address > 0xFFFFFFFFull)
        {
            throw ToolError(std::format("{:X} is not a 32-bit address.", address));
        }
        physicals.push_back(ToPhysical(static_cast<u32>(address), type.size, rdram));
    }

    struct State
    {
        std::mutex mutex;
        std::vector<std::vector<u32>> rows;
    };
    auto state = std::make_shared<State>();
    const u32 size = type.size;
    EmuThread::Get().SetViHook([state, physicals, size, vis] {
        std::vector<u32> row;
        for (const u32 physical : physicals)
        {
            u8 bytes[4];
            row.push_back(CoreAgentReadMemory(physical, bytes, size) ? ReadBE(bytes, size) : 0xFFFFFFFFu);
        }
        std::lock_guard lock(state->mutex);
        if (state->rows.size() < vis)
        {
            state->rows.push_back(std::move(row));
        }
    });

    const bool was_paused = IsPaused();
    std::vector<std::vector<u32>> rows;
    try
    {
        if (was_paused)
        {
            ResumeEmulation();
        }
        WaitForEmulation(
            [&] {
                std::lock_guard lock(state->mutex);
                return state->rows.size() >= vis;
            },
            std::chrono::milliseconds(5000 + 50 * static_cast<s64>(vis)), 5ms);
        EmuThread::Get().SetViHook(nullptr);
        if (was_paused)
        {
            PauseEmulation();
        }
    }
    catch (...)
    {
        EmuThread::Get().SetViHook(nullptr);
        throw;
    }
    {
        std::lock_guard lock(state->mutex);
        rows = state->rows;
    }

    std::string text = std::format("{} VI(s) sampled{}{}.\n", rows.size(), rows.size() < vis ? " (fewer than asked: "
                                                                                                 "the game stopped, or "
                                                                                                 "the call was cancelled)"
                                                                                               : "",
                                   was_paused ? "; emulation ran for it and is paused again" : "");
    picojson::array addresses_json;
    for (size_t a = 0; a < physicals.size(); a++)
    {
        std::vector<u32> series;
        for (const std::vector<u32>& row : rows)
        {
            series.push_back(row[a]);
        }
        const std::string pattern = Pattern(series, type);
        std::string shown;
        picojson::array values;
        for (size_t i = 0; i < series.size(); i++)
        {
            if (i < 24)
            {
                shown += " " + (type.is_float ? std::format("{:g}", std::bit_cast<float>(series[i]))
                                : type.is_signed ? std::format("{}", static_cast<s64>(type.ToNumber(series[i])))
                                                 : std::format("{:X}", series[i]));
            }
            values.push_back(type.Json(series[i]));
        }
        text += std::format("{:08X}: {}. First values:{}{}\n", static_cast<u32>(addresses[a]), pattern, shown,
                            series.size() > 24 ? " ..." : "");
        picojson::object entry;
        entry["address"] = JsonNumber(static_cast<double>(addresses[a]));
        entry["pattern"] = JsonString(pattern);
        entry["values"] = picojson::value(std::move(values));
        addresses_json.push_back(picojson::value(std::move(entry)));
    }
    text += "A game draws a frame every 2 or 3 VIs at 30 or 20 fps: a value that changes once per frame changes every "
            "2nd or 3rd VI; a timer or frame counter counts up by 1 each VI or each frame.";
    picojson::object structured;
    structured["vis"] = JsonNumber(static_cast<double>(rows.size()));
    structured["type"] = JsonString(type.name);
    structured["addresses"] = picojson::value(std::move(addresses_json));
    return ToolResult::Text(std::move(text)).SetStructured(std::move(structured));
}

// ---- cheat_search ----

struct SearchSession
{
    std::string rom;
    ValueType type;
    bool aligned = true;
    // no filter yet: every position
    bool all = true;
    std::vector<u32> addresses; // physical
    // RDRAM at the last search
    std::vector<u8> snapshot;
    u32 searches = 0;

    u32 Step() const
    {
        return aligned ? type.size : 1;
    }
    size_t Count() const
    {
        return all ? (snapshot.size() - type.size) / Step() + 1 : addresses.size();
    }
    u32 Raw(const std::vector<u8>& memory, u32 physical) const
    {
        return ReadBE(memory.data() + physical, type.size);
    }
};

std::mutex s_search_mutex;
std::optional<SearchSession> s_search;

enum class Compare
{
    Equal,
    NotEqual,
    Less,
    LessOrEqual,
    Greater,
    GreaterOrEqual,
};

Compare ParseCompare(const std::string& text)
{
    if (text == "equal")
        return Compare::Equal;
    if (text == "not_equal")
        return Compare::NotEqual;
    if (text == "less")
        return Compare::Less;
    if (text == "less_or_equal")
        return Compare::LessOrEqual;
    if (text == "greater")
        return Compare::Greater;
    if (text == "greater_or_equal")
        return Compare::GreaterOrEqual;
    throw ToolError("compare is equal, not_equal, less, less_or_equal, greater or greater_or_equal.");
}

bool Matches(Compare compare, double current, double reference)
{
    switch (compare)
    {
    case Compare::Equal:
        return current == reference;
    case Compare::NotEqual:
        return current != reference;
    case Compare::Less:
        return current < reference;
    case Compare::LessOrEqual:
        return current <= reference;
    case Compare::Greater:
        return current > reference;
    case Compare::GreaterOrEqual:
        return current >= reference;
    }
    return false;
}

// The value argument as the type's number.
double ParseSearchValue(const ToolArgs& args, const ValueType& type)
{
    std::string text;
    const picojson::object& raw = args.Raw();
    const auto it = raw.find("value");
    if (it == raw.end())
    {
        throw ToolError("filter=value needs a value.");
    }
    if (it->second.is<double>())
    {
        text = it->second.to_str();
    }
    else if (it->second.is<std::string>())
    {
        text = it->second.get<std::string>();
    }
    else
    {
        throw ToolError("value is a number, or a string such as \"0x1F\" or \"-3\".");
    }
    const std::string_view view = StripWhitespace(text);
    if (type.is_float)
    {
        double value = 0;
        if (!TryParse(view, &value) || !std::isfinite(value))
        {
            throw ToolError(std::format("\"{}\" is not a number.", text));
        }
        // the float the game would hold
        return static_cast<float>(value);
    }
    const bool negative = view.starts_with('-');
    std::string_view digits = negative ? view.substr(1) : view;
    u64 magnitude = 0;
    if (digits.starts_with("0x") || digits.starts_with("0X"))
    {
        const std::optional<u64> hex = ParseHexString(digits);
        if (!hex)
        {
            throw ToolError(std::format("\"{}\" is not an integer.", text));
        }
        magnitude = *hex;
    }
    else if (!TryParse(digits, &magnitude))
    {
        throw ToolError(std::format("\"{}\" is not an integer (decimal, or hex with 0x).", text));
    }
    const double value = negative ? -static_cast<double>(magnitude) : static_cast<double>(magnitude);
    const double bits = 8.0 * type.size;
    const double low = type.is_signed ? -std::pow(2.0, bits - 1) : 0;
    const double high = type.is_signed ? std::pow(2.0, bits - 1) - 1 : std::pow(2.0, bits) - 1;
    if (value < low || value > high)
    {
        throw ToolError(std::format("{} does not fit a {}.", text, type.name));
    }
    return value;
}

std::string ListCandidates(const SearchSession& session, const std::vector<u8>& current, size_t page_size,
                           picojson::array* json)
{
    std::string text;
    const size_t count = session.Count();
    const size_t listed = std::min(count, page_size);
    for (size_t i = 0; i < listed; i++)
    {
        const u32 physical = session.all ? static_cast<u32>(i * session.Step()) : session.addresses[i];
        const u32 now = session.Raw(current, physical);
        const u32 before = session.Raw(session.snapshot, physical);
        text += std::format("  {:08X}: {}{}\n", KSEG0 | physical, session.type.Format(now),
                            now != before ? " (was " + session.type.Format(before) + " at the last search)" : "");
        picojson::object entry;
        entry["address"] = JsonNumber(KSEG0 | physical);
        entry["value"] = session.type.Json(now);
        json->push_back(picojson::value(std::move(entry)));
    }
    return text;
}

ToolResult CheatSearch(const ToolArgs& args)
{
    const RdramInfo rdram = RequireRdram();
    const std::string action = args.GetString("action", "next");
    const size_t page_size = static_cast<size_t>(std::clamp<s64>(args.GetInt("page_size", 50), 1, MAX_LISTED_CANDIDATES));
    const std::string rom = GetRomKey();
    std::lock_guard search_lock(s_search_mutex);

    if (action == "results")
    {
        if (!s_search || s_search->rom != rom)
        {
            throw ToolError("There is no search for this game: start one with action=new.");
        }
        const std::vector<u8> current = ReadAllRdram(rdram);
        picojson::array results;
        std::string text = std::format("{} candidate(s) of {} after {} search(es). Address: value now:\n",
                                       s_search->Count(), s_search->type.name, s_search->searches);
        text += ListCandidates(*s_search, current, page_size, &results);
        picojson::object structured;
        structured["candidates"] = JsonNumber(static_cast<double>(s_search->Count()));
        structured["results"] = picojson::value(std::move(results));
        return ToolResult::Text(std::move(text)).SetStructured(std::move(structured));
    }
    if (action != "new" && action != "next")
    {
        throw ToolError("action is new, next or results.");
    }

    if (action == "new")
    {
        SearchSession session;
        session.rom = rom;
        session.type = ParseValueType(args.GetString("data_type", "u32"));
        session.aligned = args.GetBool("aligned", true);
        s_search = std::move(session);
    }
    else if (!s_search || s_search->rom != rom)
    {
        throw ToolError("There is no search for this game: start one with action=new.");
    }
    SearchSession& session = *s_search;

    const bool has_value = args.Has("value");
    const std::string filter = args.GetString("filter", has_value ? "value" : "previous");
    const Compare compare = ParseCompare(args.GetString("compare", "equal"));
    if (filter == "value" && !has_value)
    {
        throw ToolError("filter=value needs a value.");
    }
    if (filter != "value" && filter != "previous" && filter != "none")
    {
        throw ToolError("filter is value, previous or none.");
    }
    const double value = filter == "value" ? ParseSearchValue(args, session.type) : 0;

    std::vector<u8> current = ReadAllRdram(rdram);
    // the first search compares with nothing: previous keeps everything
    const bool first = session.searches == 0;
    const bool keep_all = filter == "none" || (filter == "previous" && first);
    if (!keep_all)
    {
        std::vector<u32> kept;
        const auto test = [&](u32 physical) {
            const double now = session.type.ToNumber(session.Raw(current, physical));
            const double reference =
                filter == "value" ? value : session.type.ToNumber(session.Raw(session.snapshot, physical));
            return Matches(compare, now, reference);
        };
        if (session.all)
        {
            for (u32 physical = 0; physical + session.type.size <= current.size(); physical += session.Step())
            {
                if (test(physical))
                {
                    kept.push_back(physical);
                }
            }
        }
        else
        {
            for (const u32 physical : session.addresses)
            {
                if (test(physical))
                {
                    kept.push_back(physical);
                }
            }
        }
        session.addresses = std::move(kept);
        session.all = false;
    }
    session.snapshot = std::move(current);
    session.searches++;

    const size_t count = session.Count();
    const std::string compare_name = args.GetString("compare", "equal");
    std::string described;
    if (filter == "value")
    {
        described = std::format("{} {}", compare_name, args.Raw().at("value").to_str());
    }
    else if (keep_all)
    {
        described = first ? "every position kept as the reference" : "filter none: all kept, new reference";
    }
    else
    {
        described = compare_name + " to the last search";
    }
    std::string text = std::format("Search {} ({}, {} {}): {} candidate address(es).", session.searches, described,
                                   session.aligned ? "aligned" : "unaligned", session.type.name, count);
    picojson::array results;
    if (count > 0 && count <= page_size)
    {
        text += " Address: value:\n";
        text += ListCandidates(session, session.snapshot, page_size, &results);
    }
    else if (count > MANY_CANDIDATES)
    {
        text += " Narrow it down with more searches: change the game state between searches (filter=previous with "
                "compare=greater or less), or use filter=previous with compare=equal to keep the values that did not "
                "change.";
    }
    else if (count > 0)
    {
        text += " action=results lists the first ones.";
    }
    picojson::object structured;
    structured["candidates"] = JsonNumber(static_cast<double>(count));
    structured["results"] = picojson::value(std::move(results));
    return ToolResult::Text(std::move(text)).SetStructured(std::move(structured));
}
} // namespace

// ---- Shared with the other tool groups (ToolHelpers.hpp) ----

RdramInfo RequireRdram()
{
    RequireGame();
    RequireAgentCore();
    if (!CoreHasAgentMemory())
    {
        throw ToolError("This mupen64plus core has no agent memory functions (Agent_ReadMemory): the tool needs the "
                        "core built with RMG-VR.");
    }
    CoreAgentMemoryInfo info;
    if (!CoreAgentGetMemoryInfo(info))
    {
        throw ToolError("The core did not describe RDRAM: " + CoreGetError());
    }
    return {info.rdramSize, info.entryPoint};
}

u32 ToPhysical(u32 address, u32 size, const RdramInfo& rdram)
{
    if (const std::optional<u32> physical = TryPhysical(address, size, rdram))
    {
        return *physical;
    }
    const std::string range = std::format("{:08X}{}", address, size > 1 ? std::format(" (+{} bytes)", size) : "");
    const bool direct = (address >= KSEG0 && address < KSEG2) || address < rdram.size;
    if (direct)
    {
        throw ToolError(std::format("{} is not in RDRAM ({} MB): give a KSEG0 address (80000000-{:08X}), a KSEG1 one "
                                    "(A0000000), a physical one below {:08X}, or a TLB-mapped one.",
                                    range, rdram.size >> 20, KSEG0 + rdram.size - 1, rdram.size));
    }

    // TLB-mapped (7Fxxxxxx in some games): each 4 KB page through the game's TLB as it is now; the
    // pages of the range must follow each other in RDRAM
    struct Translation
    {
        bool ok = false;
        bool elsewhere = false; // run from outside RDRAM
        u32 physical = 0;
        u32 page = 0; // the page that failed
    };
    const Translation t = RunOnEmuThread<Translation>([address, size] {
        Translation r;
        const u64 end = u64{address} + std::max<u32>(size, 1);
        for (u64 page = address & ~u64{0xFFF}; page < end; page += 0x1000)
        {
            const u32 vaddr = static_cast<u32>(std::max<u64>(page, address));
            u32 physical = 0;
            r.page = vaddr;
            if (!CoreAgentVirtualToPhysical(vaddr, physical, &r.elsewhere))
            {
                return r;
            }
            if (vaddr == address)
            {
                r.physical = physical;
            }
            else if (physical != r.physical + (vaddr - address))
            {
                return r;
            }
        }
        r.ok = true;
        return r;
    });
    if (!t.ok)
    {
        if (t.page != address && !t.elsewhere)
        {
            throw ToolError(std::format("{} spans TLB pages that are not next to each other in RDRAM ({:08X} is "
                                        "elsewhere or unmapped): read it in parts.",
                                        range, t.page));
        }
        throw ToolError(DescribeUnmapped(t.page, t.elsewhere));
    }
    if (t.physical >= rdram.size || size > rdram.size - t.physical)
    {
        throw ToolError(std::format("{} is mapped to physical {:08X}, outside RDRAM ({} MB).", range, t.physical,
                                    rdram.size >> 20));
    }
    return t.physical;
}

bool IsRdramPointer(u32 value, const RdramInfo& rdram)
{
    return (value >= KSEG0 && value - KSEG0 < rdram.size) || (value >= KSEG1 && value - KSEG1 < rdram.size);
}

u32 ResolveAddressOrPath(const ToolArgs& args, const RdramInfo& rdram, std::string* how)
{
    const std::string text = args.GetString("path");
    if (text.empty())
    {
        if (!args.Has("address"))
        {
            throw ToolError("Give an address (hex, e.g. 8033B1AC) or a path such as [[8033B1AC]+68]+3C.");
        }
        return args.RequireAddress("address");
    }
    const std::optional<Path> path = PointerScan::ParsePath(text);
    if (!path)
    {
        throw ToolError(std::format("Cannot read the path \"{}\": write it as [[8033B1AC]+68]+3C (hex, as "
                                    "find_pointer_paths prints it).",
                                    text));
    }
    const PointerScan::Resolution resolution = RunOnEmuThread<PointerScan::Resolution>([path = *path, rdram] {
        return PointerScan::Resolve(
            path, [&rdram](u32 address) { return ReadWordInJob(address, rdram); },
            [&rdram](u32 value) { return IsRdramPointer(value, rdram); });
    });
    if (!resolution.address)
    {
        const PointerScan::Step& step = resolution.steps.back();
        throw ToolError(std::format("The path {} breaks at its pointer {}: {:08X} holds {}.",
                                    PointerScan::FormatPath(*path), resolution.steps.size(), step.address,
                                    step.value ? std::format("{:08X}, not an address in RDRAM", *step.value)
                                               : std::string("nothing (outside RDRAM)")));
    }
    if (how != nullptr)
    {
        *how = std::format("{} = {:08X}", PointerScan::FormatPath(*path), *resolution.address);
    }
    return *resolution.address;
}

std::vector<u8> ReadRdram(u32 physical, u32 size)
{
    struct Read
    {
        bool ok = false;
        std::vector<u8> bytes;
        std::string error;
    };
    Read read = RunOnEmuThread<Read>([physical, size] {
        Read r;
        r.bytes.resize(size);
        r.ok = CoreAgentReadMemory(physical, r.bytes.data(), size);
        if (!r.ok)
        {
            r.error = CoreGetError();
        }
        return r;
    });
    if (!read.ok)
    {
        throw ToolError("The read failed: " + read.error);
    }
    return std::move(read.bytes);
}

void ClearAgentMemory()
{
    EmuThread::Get().SetViHook(nullptr);
    {
        std::lock_guard lock(s_mutex);
        s_path_sets.clear();
        s_dumps.clear();
    }
    std::lock_guard lock(s_search_mutex);
    s_search.reset();
}

void RegisterMemoryTools(ToolRegistry& registry)
{
    const std::string addresses = "Addresses: KSEG0 (80000000-807FFFFF, as the game's pointers), KSEG1 (A0000000), "
                                  "physical (below 00800000), or TLB-mapped (7Fxxxxxx in some games: translated "
                                  "through the game's TLB as it is now).";

    registry.Add({.name = "read_memory",
                  .title = "Read memory",
                  .description = "Reads RDRAM at an address or at the end of a path through pointers ([[8033B1AC]+68]+"
                                 "3C, as find_pointer_paths prints them). The N64 is big-endian; values are shown as "
                                 "the game sees them. dump_struct reads a block with each word's likely type. " +
                                     addresses +
                                     " structuredContent: {address, physical (TLB-mapped addresses only), format, "
                                     "values: [numbers; floats at full precision, NaN/infinity as strings, u64 as hex "
                                     "strings]} or {address, format, value} for a string.",
                  .input_schema = Schema()
                                      .Hex("address", "Start address.")
                                      .String("path", "Or a path to the start, e.g. [[8033B1AC]+68]+3C.")
                                      .String("format", "Default u32.",
                                              {"u8", "u16", "u32", "s8", "s16", "s32", "u64", "f32", "f64", "string"})
                                      .Integer("count", "Values (or the string's longest length), default 16 (64 for a "
                                                        "string).",
                                               1, 1024)
                                      .Build(),
                  .read_only = true,
                  .idempotent = true,
                  .handler = ReadMemoryTool});

    registry.Add({.name = "write_memory",
                  .title = "Write memory",
                  .description = "Writes RDRAM once, now, on the emulation thread, and invalidates the recompiled code "
                                 "there (as the cheat engine does). Not saved: a savestate load undoes it, and the "
                                 "game may write the address again at its next frame (test_memory_write and "
                                 "set_temporary_code write at every VI). Shows the values it replaced. Floats: type "
                                 "f32 or f64 with floats. " +
                                     addresses,
                  .input_schema = Schema()
                                      .Hex("address", "Start address.")
                                      .String("type", "Default u32.", {"u8", "u16", "u32", "f32", "f64"})
                                      .HexArray("values", "Hex values written one after the other.")
                                      .ArrayOf("floats", "f32 / f64: numbers written one after the other.",
                                               picojson::object{{"type", picojson::value("number")}})
                                      .Required({"address"})
                                      .Build(),
                  .destructive = true,
                  .handler = WriteMemoryTool});

    registry.Add({.name = "dump_struct",
                  .title = "Dump a structure",
                  .description = "Reads a block of RDRAM word by word, each with its likely meaning: a pointer (and "
                                 "where it points: the game's boot segment or bss, and the first word there), a "
                                 "float, an integer, text or hex. Save a dump with label, change the game (move, open "
                                 "a menu, turn), then dump again with compare_to=<label> to see which words changed "
                                 "(changed_only lists only those): the fastest way to find a field. address, or path "
                                 "through pointers. structuredContent: {address, size, changed?, words: [{offset, "
                                 "word, kind, value?, points_to?, changed?, previous?}]}.",
                  .input_schema = Schema()
                                      .Hex("address", "Start address.")
                                      .String("path", "Or a path to the start, e.g. [[8033B1AC]+68].")
                                      .Integer("size", "Bytes, default 128 (0x80), at most 2048.", 4, 2048)
                                      .String("label", "Save the dump under this name.")
                                      .String("compare_to", "Mark the words that changed since this saved dump.")
                                      .Boolean("changed_only", "With compare_to: list only the changed words.")
                                      .Build(),
                  .read_only = true,
                  .handler = DumpStruct});

    registry.Add({.name = "find_pointer_paths",
                  .title = "Find pointer paths",
                  .description = "Finds how to reach an object or a field from a fixed address, as Cheat Engine's "
                                 "pointer scan does: paths [[base]+o1]+o2 from the game's boot segment (its code and "
                                 "data) or bss, following up to max_depth pointers with offsets up to max_offset. "
                                 "Fewest pointers first, then the smallest offsets. Many N64 games keep their main "
                                 "objects in the bss, at fixed addresses: the tool says so. The paths are saved under "
                                 "label: since some work by chance, check them in another savestate where the object "
                                 "sits elsewhere with check=<label> address=<its new address> (keeps the paths that "
                                 "reach it, and saves them under label, by default the same), or check=<label> alone "
                                 "to see where they lead. The fixed ranges come from the entry code (libultra's bss "
                                 "clear), else the megabyte the boot code copies; static_ranges overrides them. "
                                 "structuredContent: {target, found, truncated, pointers, fixed, paths: [{base, "
                                 "offsets, text, base_region}]}; with check: {checked, paths: [text]} or {checked, "
                                 "destinations: [{address, paths}]}.",
                  .input_schema = Schema()
                                      .Hex("address", "The object or field to reach.")
                                      .String("path", "Or a path to it, e.g. [[8033B1AC]+68]+3C.")
                                      .Integer("max_depth", "Pointers to follow, default 3.", 1, 5)
                                      .Integer("max_offset", "Largest offset after a pointer, default 4096 (0x1000).",
                                               4, 65536)
                                      .String("label", "Name to save the paths under (default \"paths\").")
                                      .String("check", "Check the paths saved under this name instead of searching.")
                                      .Integer("show", "Paths listed, default 25.", 1, 200)
                                      .StringArray("static_ranges", "Fixed ranges to use instead of the game's, e.g. "
                                                                    "[\"80246000-80367460\"].")
                                      .Build(),
                  .read_only = true,
                  .handler = FindPointerPaths});

    registry.Add({.name = "watch_memory",
                  .title = "Watch memory",
                  .description = "Samples up to 16 addresses at every VI while the game runs (paused: it resumes, "
                                 "then pauses again) and tells for each one how it changes: constant, counts up or "
                                 "down by 1 each VI (a timer), changes by the same step, or how often it changes. "
                                 "Finds frame counters, timers and values that move with the game. structuredContent: "
                                 "{vis, type, addresses: [{address, pattern, values}]}.",
                  .input_schema = Schema()
                                      .HexArray("addresses", "1 to 16 addresses.")
                                      .String("type", "Default u32.", {"u8", "u16", "u32", "s8", "s16", "s32", "f32"})
                                      .Integer("frames", "VIs sampled, default 60 (1 s in NTSC).", 2, 600)
                                      .Required({"addresses"})
                                      .Build(),
                  .read_only = true,
                  .handler = WatchMemory});

    registry.Add({.name = "cheat_search",
                  .title = "Search memory values",
                  .description = "A cheat search over RDRAM, as in Cheat Engine: action=new starts one (data_type, "
                                 "aligned) and runs its first search; action=next narrows the candidates; "
                                 "action=results lists them with their values now. A search keeps the candidates "
                                 "whose value compares (compare) with value (filter=value, the default when value is "
                                 "given) or with their value at the last search (filter=previous: compare=less means "
                                 "it went down); filter=none keeps them all and takes a new reference. A new search "
                                 "without value keeps every position, to compare the next one with. Change the game "
                                 "between searches (lose a life, move, wait). Values: decimal, or hex with 0x; floats "
                                 "are compared exactly, so prefer less / greater for them. Candidates are KSEG0 "
                                 "addresses. structuredContent: {candidates, results: [{address, value}]}.",
                  .input_schema = Schema()
                                      .String("action", "Default next.", {"new", "next", "results"})
                                      .String("data_type", "new only; default u32.",
                                              {"u8", "u16", "u32", "s8", "s16", "s32", "f32"})
                                      .Boolean("aligned", "new only: values at multiples of their size (default true).")
                                      .String("compare", "Default equal.",
                                              {"equal", "not_equal", "less", "less_or_equal", "greater",
                                               "greater_or_equal"})
                                      .String("filter", "value (default with value), previous (default without) or "
                                                        "none.",
                                              {"value", "previous", "none"})
                                      .String("value", "The value to compare with, e.g. \"4\", \"-1\", \"0x1F\", "
                                                       "\"1.5\".")
                                      .Integer("page_size", "Candidates listed, default 50.", 1, 200)
                                      .Build(),
                  .read_only = true,
                  .handler = CheatSearch});
}
} // namespace Agent
