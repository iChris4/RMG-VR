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
#include "PointerScan.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cctype>
#include <cmath>
#include <format>
#include <unordered_set>
#include <utility>

namespace Agent::PointerScan
{
namespace
{
u32 ReadBE32(std::span<const u8> bytes, size_t offset)
{
    return (u32{bytes[offset]} << 24) | (u32{bytes[offset + 1]} << 16) | (u32{bytes[offset + 2]} << 8) |
           u32{bytes[offset + 3]};
}

bool InRanges(std::span<const Range> ranges, u32 address)
{
    return std::ranges::any_of(ranges, [address](const Range& range) { return range.Contains(address); });
}

// The bracket notation as a list of operations: a value, then reads and additions.
class Parser final
{
  public:
    explicit Parser(std::string_view text) : m_text(text)
    {
    }

    std::optional<Path> Parse()
    {
        if (!Expression() || (SkipSpaces(), m_pos != m_text.size()) || m_values != 1)
        {
            return std::nullopt;
        }
        return m_path;
    }

  private:
    void SkipSpaces()
    {
        while (m_pos < m_text.size() && std::isspace(static_cast<unsigned char>(m_text[m_pos])))
        {
            ++m_pos;
        }
    }

    std::optional<u32> Hex()
    {
        SkipSpaces();
        if (m_text.substr(m_pos, 2) == "0x" || m_text.substr(m_pos, 2) == "0X")
        {
            m_pos += 2;
        }
        u64 value = 0;
        size_t digits = 0;
        while (m_pos < m_text.size() && std::isxdigit(static_cast<unsigned char>(m_text[m_pos])))
        {
            const int c = std::tolower(static_cast<unsigned char>(m_text[m_pos++]));
            value = value * 16 + static_cast<u64>(c <= '9' ? c - '0' : c - 'a' + 10);
            if (++digits > 8)
            {
                return std::nullopt;
            }
        }
        if (digits == 0)
        {
            return std::nullopt;
        }
        return static_cast<u32>(value);
    }

    void Add(u32 value)
    {
        if (m_path.offsets.empty())
        {
            m_path.base += value;
        }
        else
        {
            m_path.offsets.back() += value;
        }
    }

    // expression := term (('+' | '-') hex)*
    // term := '[' expression ']' | hex
    bool Expression()
    {
        SkipSpaces();
        if (m_pos < m_text.size() && m_text[m_pos] == '[')
        {
            ++m_pos;
            if (!Expression())
            {
                return false;
            }
            SkipSpaces();
            if (m_pos >= m_text.size() || m_text[m_pos] != ']')
            {
                return false;
            }
            ++m_pos;
            m_path.offsets.push_back(0);
        }
        else
        {
            const std::optional<u32> value = Hex();
            if (!value)
            {
                return false;
            }
            m_path.base = *value;
            ++m_values;
        }
        while (true)
        {
            SkipSpaces();
            if (m_pos >= m_text.size() || (m_text[m_pos] != '+' && m_text[m_pos] != '-'))
            {
                return true;
            }
            const bool minus = m_text[m_pos++] == '-';
            const std::optional<u32> value = Hex();
            if (!value)
            {
                return false;
            }
            Add(minus ? 0u - *value : *value);
        }
    }

    std::string_view m_text;
    size_t m_pos = 0;
    // Plain values seen: exactly one, the innermost.
    int m_values = 0;
    Path m_path;
};
} // namespace

std::string FormatPath(const Path& path)
{
    std::string text = std::format("{:08X}", path.base);
    for (const u32 offset : path.offsets)
    {
        text = "[" + text + "]";
        if (offset != 0)
        {
            text += std::format("+{:X}", offset);
        }
    }
    return text;
}

std::optional<Path> ParsePath(std::string_view text)
{
    return Parser(StripWhitespace(text)).Parse();
}

Resolution Resolve(const Path& path, const ReadWordFn& read, const std::function<bool(u32)>& is_pointer)
{
    Resolution resolution;
    u32 address = path.base;
    for (const u32 offset : path.offsets)
    {
        const std::optional<u32> value = read(address);
        resolution.steps.push_back({address, value});
        if (!value || !is_pointer(*value))
        {
            return resolution;
        }
        address = *value + offset;
    }
    resolution.address = address;
    return resolution;
}

Result Find(std::span<const Region> regions, u32 target, std::span<const Range> static_ranges,
            std::span<const Range> excluded, const Options& options)
{
    const auto is_target = [&](u32 value) {
        return std::ranges::any_of(regions, [value](const Region& region) {
            return value >= region.base && value - region.base < region.bytes.size();
        });
    };

    // Every pointer, by the address it points to.
    std::vector<Range> skipped(excluded.begin(), excluded.end());
    std::ranges::sort(skipped, {}, &Range::start);
    std::vector<std::pair<u32, u32>> index; // (value, location)
    for (const Region& region : regions)
    {
        auto skip = skipped.begin();
        for (size_t offset = 0; offset + 4 <= region.bytes.size(); offset += 4)
        {
            const u32 location = region.base + static_cast<u32>(offset);
            while (skip != skipped.end() && skip->end <= location)
            {
                ++skip;
            }
            if (skip != skipped.end() && skip->Contains(location))
            {
                // Jump to the first word past the excluded range.
                offset = ((static_cast<size_t>(skip->end - region.base) + 3) & ~size_t{3}) - 4;
                continue;
            }
            const u32 value = ReadBE32(region.bytes, offset);
            if ((value & 3) == 0 && is_target(value))
            {
                index.emplace_back(value, location);
            }
        }
    }
    std::ranges::sort(index);

    Result result;
    result.pointers = index.size();

    // Breadth first from the target: a node is an address to reach, with the offset to add after
    // reading it to reach its parent.
    struct Node
    {
        u32 address;
        u32 offset;
        s64 parent;
    };
    std::vector<Node> nodes = {{target, 0, -1}};
    std::unordered_set<u32> visited = {target};
    std::vector<size_t> frontier = {0};
    const auto suffix = [&nodes](size_t node) {
        std::vector<u32> offsets;
        for (s64 at = static_cast<s64>(node); nodes[at].parent >= 0; at = nodes[at].parent)
        {
            offsets.push_back(nodes[at].offset);
        }
        return offsets;
    };

    for (u32 depth = 1; depth <= options.max_depth && !frontier.empty(); ++depth)
    {
        std::vector<size_t> next;
        for (const size_t node : frontier)
        {
            const u32 address = nodes[node].address;
            const u32 low = address >= options.max_offset ? address - options.max_offset : 0;
            for (auto it = std::ranges::lower_bound(index, std::pair<u32, u32>{low, 0});
                 it != index.end() && it->first <= address; ++it)
            {
                const auto [value, location] = *it;
                const u32 offset = address - value;
                if (InRanges(static_ranges, location))
                {
                    Path path{location, {offset}};
                    const std::vector<u32> rest = suffix(node);
                    path.offsets.insert(path.offsets.end(), rest.begin(), rest.end());
                    result.paths.push_back(std::move(path));
                    if (result.paths.size() >= options.max_results)
                    {
                        result.truncated = true;
                        break;
                    }
                }
                else if (depth < options.max_depth && visited.insert(location).second)
                {
                    if (nodes.size() >= options.max_nodes)
                    {
                        result.truncated = true;
                        continue;
                    }
                    nodes.push_back({location, offset, static_cast<s64>(node)});
                    next.push_back(nodes.size() - 1);
                }
            }
            if (result.paths.size() >= options.max_results)
            {
                break;
            }
        }
        if (result.paths.size() >= options.max_results)
        {
            break;
        }
        frontier = std::move(next);
    }

    const auto total = [](const Path& path) {
        u64 sum = 0;
        for (const u32 offset : path.offsets)
        {
            sum += offset;
        }
        return sum;
    };
    std::ranges::stable_sort(result.paths, [&](const Path& a, const Path& b) {
        if (a.offsets.size() != b.offsets.size())
        {
            return a.offsets.size() < b.offsets.size();
        }
        return total(a) < total(b);
    });
    return result;
}

WordKind Classify(u32 word, const std::function<bool(u32)>& is_pointer)
{
    if (word == 0)
    {
        return WordKind::Zero;
    }
    if (is_pointer(word))
    {
        return WordKind::Pointer;
    }
    const float as_float = std::bit_cast<float>(word);
    if (std::isfinite(as_float) && std::abs(as_float) >= 1e-4f && std::abs(as_float) <= 1e7f)
    {
        return WordKind::Float;
    }
    const s32 as_int = static_cast<s32>(word);
    if (as_int > -0x10000 && as_int < 0x10000)
    {
        return WordKind::Int;
    }
    int letters = 0;
    bool printable = true;
    for (int shift = 24; shift >= 0; shift -= 8)
    {
        const char c = static_cast<char>((word >> shift) & 0xFF);
        printable &= c >= 0x20 && c <= 0x7E;
        letters += std::isalpha(static_cast<unsigned char>(c)) != 0;
    }
    if (printable && letters >= 2)
    {
        return WordKind::Text;
    }
    return WordKind::Hex;
}

const char* WordKindName(WordKind kind)
{
    switch (kind)
    {
    case WordKind::Zero:
        return "zero";
    case WordKind::Pointer:
        return "pointer";
    case WordKind::Float:
        return "float";
    case WordKind::Int:
        return "int";
    case WordKind::Text:
        return "text";
    case WordKind::Hex:
        return "hex";
    }
    return "hex";
}

std::string FormatWord(u32 word, WordKind kind)
{
    switch (kind)
    {
    case WordKind::Zero:
        return "0";
    case WordKind::Pointer:
        return std::format("{:08X}", word);
    case WordKind::Float:
        return std::format("{:.6g}", std::bit_cast<float>(word));
    case WordKind::Int:
        return std::format("{}", static_cast<s32>(word));
    case WordKind::Text: {
        std::string text = "'";
        for (int shift = 24; shift >= 0; shift -= 8)
        {
            text += static_cast<char>((word >> shift) & 0xFF);
        }
        return text + "'";
    }
    case WordKind::Hex:
        break;
    }
    return std::format("0x{:08X}", word);
}

std::optional<Range> ParseEntryBss(std::span<const u8> code, u32 entry, u32 rdram_end)
{
    constexpr u32 T0 = 8;
    constexpr u32 T1 = 9;
    const size_t count = std::min<size_t>(code.size() / 4, 32);

    // The clearing loop ends with "bnez t1, loop" (or bgtz): its target is where t0 and t1 hold
    // the bss's start and size.
    std::optional<size_t> loop;
    for (size_t i = 0; i < count && !loop; ++i)
    {
        const u32 word = ReadBE32(code, i * 4);
        const u32 op = word >> 26;
        const u32 rs = (word >> 21) & 31;
        const u32 rt = (word >> 16) & 31;
        const s32 offset = static_cast<s16>(word & 0xFFFF);
        if ((op == 5 || op == 7) && rs == T1 && rt == 0 && offset < 0 && static_cast<s64>(i) + 1 + offset >= 0)
        {
            loop = static_cast<size_t>(static_cast<s64>(i) + 1 + offset);
        }
    }
    if (!loop)
    {
        return std::nullopt;
    }

    std::array<std::optional<u32>, 32> regs;
    regs[0] = 0;
    for (size_t i = 0; i < *loop; ++i)
    {
        const u32 word = ReadBE32(code, i * 4);
        const u32 op = word >> 26;
        const u32 rs = (word >> 21) & 31;
        const u32 rt = (word >> 16) & 31;
        const u32 imm = word & 0xFFFF;
        const u32 simm = static_cast<u32>(static_cast<s32>(static_cast<s16>(imm)));
        switch (op)
        {
        case 0x0F: // lui
            regs[rt] = imm << 16;
            break;
        case 0x08: // addi
        case 0x09: // addiu
            regs[rt] = regs[rs] ? std::optional<u32>(*regs[rs] + simm) : std::nullopt;
            break;
        case 0x0D: // ori
            regs[rt] = regs[rs] ? std::optional<u32>(*regs[rs] | imm) : std::nullopt;
            break;
        case 0x00: // SPECIAL: rd changes
            regs[(word >> 11) & 31] = std::nullopt;
            break;
        default:
            // a load or another ALU op changes rt; stores and the rest do not matter here
            if (op >= 0x0A && op <= 0x0E)
            {
                regs[rt] = std::nullopt;
            }
            else if (op >= 0x20 && op <= 0x27)
            {
                regs[rt] = std::nullopt;
            }
            break;
        }
        regs[0] = 0;
    }
    if (!regs[T0] || !regs[T1])
    {
        return std::nullopt;
    }
    const u32 start = *regs[T0];
    const u32 size = *regs[T1];
    if (start < entry || start < 0x80000000u || size == 0 || start >= rdram_end || size > rdram_end - start)
    {
        return std::nullopt;
    }
    return Range{start, start + size, "bss"};
}
} // namespace Agent::PointerScan
