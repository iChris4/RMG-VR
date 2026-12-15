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
#ifndef AGENT_POINTERSCAN_HPP
#define AGENT_POINTERSCAN_HPP

// find_pointer_paths and dump_struct: pointer paths from fixed addresses to an object (Cheat
// Engine's pointer scan), and the likely meaning of each word of a structure. Pure functions over
// copies of RDRAM.

#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "Common.hpp"

namespace Agent::PointerScan
{
// Big-endian bytes of emulated memory starting at the address `base` (KSEG0: 0x80000000).
struct Region
{
    u32 base = 0;
    std::span<const u8> bytes;
};

// [start, end) with what it is ("boot segment", "bss"...).
struct Range
{
    u32 start = 0;
    u32 end = 0;
    std::string name;

    bool Contains(u32 address) const
    {
        return address >= start && address < end;
    }
};

// A path: read the word at base, add the first offset, read the word there, add the next
// offset... No offsets: the base itself.
struct Path
{
    u32 base = 0;
    std::vector<u32> offsets;

    bool operator==(const Path&) const = default;
};

// "[[8033B1AC]+68]+3C".
std::string FormatPath(const Path& path);
// The bracket notation: hex with an optional "0x", any +/- offsets, e.g. "[[0x8033B1AC]+0x68]+0x3C"
// or "[8033B1AC+10]". Nothing when it does not parse.
std::optional<Path> ParsePath(std::string_view text);

// Reads a big-endian word; nothing when the address is outside RDRAM.
using ReadWordFn = std::function<std::optional<u32>(u32 address)>;

struct Step
{
    // Where the step read, and what it read.
    u32 address = 0;
    std::optional<u32> value;
};
struct Resolution
{
    // The address the path leads to; nothing when a read on the way failed or did not give a
    // pointer (`is_pointer`).
    std::optional<u32> address;
    std::vector<Step> steps;
};
Resolution Resolve(const Path& path, const ReadWordFn& read, const std::function<bool(u32)>& is_pointer);

struct Options
{
    // Pointers followed at most.
    u32 max_depth = 3;
    // Largest offset added after a pointer (the target is at most this far into the object).
    u32 max_offset = 0x1000;
    size_t max_results = 5000;
    // Addresses searched at most over all levels (the search stops there and reports truncated).
    size_t max_nodes = 400000;
};

struct Result
{
    // Fewest pointers first, then smallest offsets.
    std::vector<Path> paths;
    bool truncated = false;
    // The pointer words found in the regions.
    size_t pointers = 0;
};

// Searches `regions` for paths from a word in `static_ranges` to `target`. A pointer is an aligned
// word whose value is an aligned address inside one of `regions`; words inside `excluded` are not
// pointers.
Result Find(std::span<const Region> regions, u32 target, std::span<const Range> static_ranges,
            std::span<const Range> excluded, const Options& options);

// The likely meaning of a word of a structure.
enum class WordKind : u8
{
    Zero,
    Pointer,
    Float,
    Int,
    Text,
    Hex,
};
WordKind Classify(u32 word, const std::function<bool(u32)>& is_pointer);
const char* WordKindName(WordKind kind);
// "1.5", "-3", "'Mari'", "0x00FF00FF"... (pointers are described by the caller).
std::string FormatWord(u32 word, WordKind kind);

// The bss of a game built with libultra, from the code at its entry point (`code`, big-endian, at
// least the first 64 bytes): entry.s clears the bss with t0 = its start and t1 = its size, set by
// lui / addiu / ori. Nothing when the code does not look like that.
std::optional<Range> ParseEntryBss(std::span<const u8> code, u32 entry, u32 rdram_end);
} // namespace Agent::PointerScan

#endif // AGENT_POINTERSCAN_HPP
