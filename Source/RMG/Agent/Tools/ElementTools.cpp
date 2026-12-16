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

// VR elements: captures of the draws GLideN64 places in the headset's pictures, previews that hide
// some of them, and the game's element rules, edited in a session (GLideN64's VR/VRAgentApi.h).

#include "../CallGate.hpp"
#include "../Server.hpp"
#include "../ToolHelpers.hpp"
#include "Elements.hpp"

#include <RMG-Core/Agent.hpp>
#include <RMG-Core/Error.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <limits>
#include <optional>
#include <string_view>
#include <utility>
#include <vector>

namespace Agent
{
namespace
{
constexpr int KIND_COUNT = 6;
constexpr int PLACEMENT_COUNT = ELEMENT_PLACEMENT_COUNT;
constexpr int MATCH_COUNT = 3;
constexpr std::array<const char*, KIND_COUNT> KIND_NAMES = {"none", "scene", "inset", "flat", "texrect", "fillrect"};
constexpr std::array<const char*, PLACEMENT_COUNT> PLACEMENT_NAMES = {
    "auto", "scene", "screen", "background", "whole_view", "hidden", "backdrop"};
constexpr std::array<const char*, MATCH_COUNT> MATCH_NAMES = {"texture_combiner", "texture", "combiner"};
constexpr int DEPTH_COUNT = 3;
constexpr std::array<const char*, DEPTH_COUNT> DEPTH_NAMES = {"any", "on", "off"};
constexpr u32 OTHER_MODE_L_Z_CMP = 0x10; // the render mode's depth compare

constexpr u64 FILL_COLOR_MARK = 0x8000000000000000ull;
constexpr u64 COPY_MODE_MARK = 0x4000000000000000ull;
constexpr u64 FRAME_BUFFER_MARK = 0xFB00000000000000ull;

constexpr u32 MAX_CAPTURE_FRAMES = 60;
constexpr s64 DEFAULT_PAGE_SIZE = 80;
constexpr s64 MAX_PAGE_SIZE = 300;

const char* KindName(int kind)
{
    return kind >= 0 && kind < KIND_COUNT ? KIND_NAMES[kind] : "?";
}

const char* PlacementName(int placement)
{
    return placement >= 0 && placement < PLACEMENT_COUNT ? PLACEMENT_NAMES[placement] : "?";
}

const char* MatchName(int match)
{
    return match >= 0 && match < MATCH_COUNT ? MATCH_NAMES[match] : "?";
}

// ", depth compare on" for a rule with a depth filter
std::string DepthFilterText(int depth)
{
    return depth == VRAGENT_DEPTH_ON || depth == VRAGENT_DEPTH_OFF
               ? std::format(", depth compare {}", DEPTH_NAMES[depth])
               : std::string();
}

bool DrawComparesDepth(const vragent_draw& draw)
{
    return (draw.other_mode_l & OTHER_MODE_L_Z_CMP) != 0;
}

template <size_t N>
int ParseName(const std::string& text, const std::array<const char*, N>& names, int first, const char* what)
{
    for (int i = first; i < static_cast<int>(N); i++)
    {
        if (CaseInsensitiveEquals(text, names[i]))
        {
            return i;
        }
    }
    std::string choices;
    for (int i = first; i < static_cast<int>(N); i++)
    {
        choices += (choices.empty() ? "" : ", ") + std::string(names[i]);
    }
    throw ToolError(std::format("Unknown {} \"{}\": {}.", what, text, choices));
}

// An argument that is present and not null
const picojson::value* FindArg(const ToolArgs& args, const std::string& key)
{
    const auto it = args.Raw().find(key);
    return it == args.Raw().end() || it->second.is<picojson::null>() ? nullptr : &it->second;
}

bool SameSignature(const vragent_signature& a, const vragent_signature& b)
{
    return a.kind == b.kind && (a.after_3d != 0) == (b.after_3d != 0) && a.texture == b.texture &&
           a.combiner == b.combiner;
}

// What a rule (vr::Signature::matches) applies to
bool RuleMatches(const vragent_signature& rule, int match, const vragent_signature& draw)
{
    if (rule.kind != draw.kind || (rule.after_3d != 0) != (draw.after_3d != 0))
    {
        return false;
    }
    switch (match)
    {
    case VRAGENT_MATCH_TEXTURE:
        return rule.texture == draw.texture;
    case VRAGENT_MATCH_COMBINER:
        return rule.combiner == draw.combiner;
    default:
        return rule.texture == draw.texture && rule.combiner == draw.combiner;
    }
}

std::string FormatTexture(u64 texture)
{
    if (texture == 0)
    {
        return "none";
    }
    if ((texture & 0xFF00000000000000ull) == FRAME_BUFFER_MARK)
    {
        return std::format("{:016X} (a frame buffer {}x{})", texture, (texture >> 16) & 0xFFFF, texture & 0xFFFF);
    }
    return std::format("{:016X}", texture);
}

std::string FormatCombiner(u64 combiner)
{
    if ((combiner & FILL_COLOR_MARK) != 0)
    {
        return std::format("{:016X} (fill colour {:08X})", combiner, static_cast<u32>(combiner));
    }
    if (combiner == COPY_MODE_MARK)
    {
        return std::format("{:016X} (copy mode)", combiner);
    }
    return std::format("{:016X}", combiner);
}

std::string FormatSignature(const vragent_signature& signature)
{
    return std::format("{} {} texture {} combiner {}", KindName(signature.kind),
                       signature.after_3d != 0 ? "after-3D" : "before-3D", FormatTexture(signature.texture),
                       FormatCombiner(signature.combiner));
}

bool ValidBounds(const float bounds[4])
{
    return bounds[0] <= bounds[2] && bounds[1] <= bounds[3] && std::isfinite(bounds[0]) &&
           std::isfinite(bounds[3]);
}

std::string FormatBounds(const float bounds[4])
{
    if (!ValidBounds(bounds))
    {
        return "(no bounds)";
    }
    return std::format("({:.0f},{:.0f})-({:.0f},{:.0f})", bounds[0], bounds[1], bounds[2], bounds[3]);
}

std::string FormatTextureInfo(const vragent_draw& draw)
{
    if (draw.tex_tile < 0)
    {
        return "";
    }
    static const char* const formats[] = {"RGBA", "YUV", "CI", "IA", "I"};
    static const char* const bits[] = {"4", "8", "16", "32"};
    return std::format("tile {} at 0x{:08X}, {}x{} {}{}{}", draw.tex_tile, draw.tex_address, draw.tex_width,
                       draw.tex_height, draw.tex_format < 5 ? formats[draw.tex_format] : "?",
                       draw.tex_bits < 4 ? bits[draw.tex_bits] : "?",
                       draw.tex_frame_buffer != 0 ? ", a frame buffer the game drew" : "");
}

// ------------------------------------------------------------------------------------- capture

using Element = CapturedElement;
// The last capture, as fetched
using Capture = ElementCapture;

Capture g_capture;

void RequireAgentGfx()
{
    RequireAgentCore();
    if (!CoreHasAgentGfx())
    {
        throw ToolError("The video plugin has no VR element functions (VRAgent_GetVersion): the tool needs "
                        "RMG-VR's GLideN64 as the video plugin.");
    }
}

// A game in a VR session, with RMG-VR's GLideN64
void RequireElements()
{
    RequireVRSession();
    RequireAgentGfx();
}

vragent_info GetGfxInfo()
{
    struct Result
    {
        bool ok = false;
        vragent_info info{};
        std::string error;
    };
    const Result result = RunOnEmuThread<Result>([] {
        Result r;
        r.ok = CoreAgentGfxGetInfo(r.info);
        if (!r.ok)
        {
            r.error = CoreGetError();
        }
        return r;
    });
    if (!result.ok)
    {
        throw ToolError(result.error);
    }
    return result.info;
}

const Capture& RequireCapture()
{
    if (!g_capture.valid)
    {
        throw ToolError("No capture yet: capture_frame first.");
    }
    return g_capture;
}

// The capture's elements apply to the running game only
const Capture& RequireCaptureOfGame(const vragent_info& info)
{
    const Capture& capture = RequireCapture();
    if (capture.rom != info.rom_name)
    {
        throw ToolError(std::format("The last capture is of {}, and {} runs: capture_frame again.", capture.rom,
                                    info.rom_name));
    }
    return capture;
}

void BuildElements(Capture& capture)
{
    capture.element_of.assign(capture.draws.size(), 0);
    capture.elements.clear();
    for (u32 i = 0; i < capture.draws.size(); i++)
    {
        const vragent_draw& draw = capture.draws[i];
        u32 index = 0;
        while (index < capture.elements.size() && !SameSignature(capture.elements[index].signature, draw.signature))
        {
            index++;
        }
        if (index == capture.elements.size())
        {
            Element added;
            added.signature = draw.signature;
            added.first_draw = i;
            capture.elements.push_back(added);
        }
        Element& element = capture.elements[index];
        capture.element_of[i] = index;
        element.draws++;
        if (element.last_frame != static_cast<s64>(draw.frame))
        {
            element.frames++;
            element.last_frame = draw.frame;
        }
        if (ValidBounds(draw.bounds))
        {
            element.bounds[0] = std::min(element.bounds[0], draw.bounds[0]);
            element.bounds[1] = std::min(element.bounds[1], draw.bounds[1]);
            element.bounds[2] = std::max(element.bounds[2], draw.bounds[2]);
            element.bounds[3] = std::max(element.bounds[3], draw.bounds[3]);
        }
        if (draw.automatic >= 0 && draw.automatic < PLACEMENT_COUNT)
        {
            element.automatic[draw.automatic]++;
        }
        if (draw.placement >= 0 && draw.placement < PLACEMENT_COUNT)
        {
            element.placed[draw.placement]++;
        }
        if (draw.previewed != 0)
        {
            element.previewed++;
        }
    }
}

// "screen", or "screen 3, hidden 1" when the draws differ
std::string FormatPlacements(const std::array<u32, PLACEMENT_COUNT>& counts)
{
    std::string text;
    int kinds = 0;
    for (int i = 0; i < PLACEMENT_COUNT; i++)
    {
        kinds += counts[i] > 0 ? 1 : 0;
    }
    for (int i = 0; i < PLACEMENT_COUNT; i++)
    {
        if (counts[i] == 0)
        {
            continue;
        }
        text += (text.empty() ? "" : ", ") + std::string(PLACEMENT_NAMES[i]);
        if (kinds > 1)
        {
            text += std::format(" {}", counts[i]);
        }
    }
    return text.empty() ? "?" : text;
}

std::string RuleText(const vragent_draw& draw)
{
    if (draw.rule == VRAGENT_PLACE_AUTO)
    {
        return "no rule";
    }
    return std::format("rule {} ({}{})", PlacementName(draw.rule), MatchName(draw.rule_match),
                       draw.rule_session != 0 ? ", unsaved session edit" : "");
}

std::string ElementLine(const Capture& capture, u32 index)
{
    const Element& element = capture.elements[index];
    const vragent_draw& first = capture.draws[element.first_draw];
    std::string line = std::format("e{} {}: {} draw(s) in {}/{} frame(s), {}; automatic {}, {} -> {}", index + 1,
                                   FormatSignature(element.signature), element.draws, element.frames,
                                   capture.recorded, FormatBounds(element.bounds), FormatPlacements(element.automatic),
                                   RuleText(first), FormatPlacements(element.placed));
    if (element.previewed > 0)
    {
        line += " (hidden by the preview)";
    }
    if (const std::string texture = FormatTextureInfo(first); !texture.empty())
    {
        line += "; texture " + texture;
    }
    return line;
}

std::string DrawLine(const Capture& capture, u32 index)
{
    const vragent_draw& draw = capture.draws[index];
    std::string line = std::format("f{}#{} e{} {} {} {} {} vertices; automatic {}, {} -> {}", draw.frame, draw.index,
                                   capture.element_of[index] + 1, KindName(draw.signature.kind),
                                   draw.signature.after_3d != 0 ? "after-3D" : "before-3D", FormatBounds(draw.bounds),
                                   draw.vertices, PlacementName(draw.automatic), RuleText(draw),
                                   PlacementName(draw.placement));
    if (draw.previewed != 0)
    {
        line += " (preview)";
    }
    return line;
}

std::string Summary(const Capture& capture)
{
    std::string text = std::format(
        "Capture {} of {}: {} of {} game frame(s) recorded{}, {} with draws placed in the headset's pictures; {} "
        "draws{}, {} elements.",
        capture.id, capture.rom, capture.recorded, capture.asked,
        capture.complete ? "" : " (incomplete: the game did not start enough frames in time)", capture.immersive,
        capture.draws.size(),
        capture.dropped > 0 ? std::format(" (and {} past the limit, not recorded)", capture.dropped) : "",
        capture.elements.size());
    if (capture.draws.empty())
    {
        text += "\nNo draw was placed in the headset's pictures: the game shows on the virtual screen (a menu or "
                "2D scene, or the Mode setting), or it did not draw in time.";
        return text;
    }

    std::array<u32, KIND_COUNT> kind_draws{};
    std::array<u32, KIND_COUNT> kind_elements{};
    std::array<u32, PLACEMENT_COUNT> placed{};
    u32 ruled = 0, previewed = 0;
    for (const vragent_draw& draw : capture.draws)
    {
        if (draw.signature.kind >= 0 && draw.signature.kind < KIND_COUNT)
        {
            kind_draws[draw.signature.kind]++;
        }
        if (draw.placement >= 0 && draw.placement < PLACEMENT_COUNT)
        {
            placed[draw.placement]++;
        }
        ruled += draw.rule != VRAGENT_PLACE_AUTO ? 1 : 0;
        previewed += draw.previewed != 0 ? 1 : 0;
    }
    for (const Element& element : capture.elements)
    {
        if (element.signature.kind >= 0 && element.signature.kind < KIND_COUNT)
        {
            kind_elements[element.signature.kind]++;
        }
    }
    std::string kinds;
    for (int i = 1; i < KIND_COUNT; i++)
    {
        if (kind_draws[i] > 0)
        {
            kinds += std::format("{}{} {}/{}", kinds.empty() ? "" : ", ", KIND_NAMES[i], kind_draws[i],
                                 kind_elements[i]);
        }
    }
    text += "\nBy kind (draws/elements): " + kinds + ".";
    text += std::format("\nPlaced (draws): {}; {} draw(s) by a rule, {} hidden by the preview.",
                        FormatPlacements(placed), ruled, previewed);

    u32 listed = 0, flat = 0;
    std::string lines;
    for (u32 i = 0; i < capture.elements.size(); i++)
    {
        if (capture.elements[i].signature.kind == VRAGENT_KIND_SCENE)
        {
            continue;
        }
        flat++;
        if (listed < 24)
        {
            lines += "\n" + ElementLine(capture, i);
            listed++;
        }
    }
    if (flat == 0)
    {
        text += "\nNo 2D or inset element: only the 3D scene.";
    }
    else
    {
        text += std::format("\nThe {} element(s) other than the 3D scene{}:", flat,
                            listed < flat ? std::format(" (the first {})", listed) : "");
        text += lines;
    }
    text += "\nBounds are in N64 pixels of the game's picture. Next: list_elements (all=true adds the 3D scene's), "
            "list_draws, get_draw; set_preview hides elements to see which is which; set_element_rule places one.";
    return text;
}

ToolResult CaptureFrame(const ToolArgs& args)
{
    RequireElements();
    const u32 frames = static_cast<u32>(std::clamp<s64>(args.GetInt("frames", 1), 1, MAX_CAPTURE_FRAMES));
    const auto timeout = std::chrono::milliseconds(
        std::clamp<s64>(args.GetInt("timeout_ms", 5000 + 50 * static_cast<s64>(frames)), 500, 30000));

    const int id = RunOnEmuThread<int>([frames] { return CoreAgentGfxCapture(frames); });
    if (id < 0)
    {
        throw ToolError(CoreGetError());
    }
    vragent_info info{};
    const auto done = [&] {
        info = GetGfxInfo();
        return info.capture_id != static_cast<u32>(id) || info.capture_state == 3;
    };
    u32 stepped = 0;
    if (IsPaused())
    {
        if (frames > 1)
        {
            MarkCallRunsEmulation();
        }
        // recording starts with the next game frame and ends when the one after the last starts
        const u32 max_steps = frames + 8;
        while (!done() && stepped < max_steps && !IsCallCancelled())
        {
            if (AdvanceFrames(1) == 0)
            {
                break;
            }
            stepped++;
        }
    }
    else
    {
        WaitForEmulation(done, timeout, 20ms);
    }
    info = GetGfxInfo();
    if (info.capture_id != static_cast<u32>(id))
    {
        throw ToolError("Another capture replaced this one.");
    }

    Capture capture;
    capture.valid = true;
    capture.id = info.capture_id;
    capture.rom = info.rom_name;
    capture.asked = frames;
    capture.recorded = info.captured_frames;
    capture.immersive = info.immersive_frames;
    capture.dropped = info.dropped;
    capture.complete = info.capture_state == 3;
    const u32 count = info.draws;
    struct Fetched
    {
        bool ok = false;
        std::vector<vragent_draw> draws;
        std::string error;
    };
    Fetched fetched = RunOnEmuThread<Fetched>([count, complete = capture.complete] {
        Fetched f;
        f.ok = CoreAgentGfxGetDraws(0, count, f.draws);
        if (!f.ok)
        {
            f.error = CoreGetError();
        }
        if (!complete)
        {
            CoreAgentGfxCapture(0); // stop recording
        }
        return f;
    });
    if (!fetched.ok)
    {
        throw ToolError(fetched.error);
    }
    capture.draws = std::move(fetched.draws);
    BuildElements(capture);
    g_capture = std::move(capture);

    std::string text = Summary(g_capture);
    if (stepped > 0)
    {
        text += std::format("\nStepped {} frame(s) (paused).", stepped);
    }
    text += "\n" + DescribeEmulationState();
    return ToolResult::Text(text);
}

ToolResult FrameSummary(const ToolArgs&)
{
    return ToolResult::Text(Summary(RequireCapture()));
}

// --------------------------------------------------------------------------------- inspection

struct Page
{
    size_t first = 0;
    size_t end = 0;
    std::string footer;
};

// what: "Draws", "Elements"
Page Paginate(size_t total, const ToolArgs& args, const char* what)
{
    const s64 size = std::clamp<s64>(args.GetInt("page_size", DEFAULT_PAGE_SIZE), 1, MAX_PAGE_SIZE);
    const s64 pages = std::max<s64>(1, (static_cast<s64>(total) + size - 1) / size);
    const s64 page = std::clamp<s64>(args.GetInt("page", 1), 1, pages);
    Page result;
    result.first = static_cast<size_t>((page - 1) * size);
    result.end = std::min(total, result.first + static_cast<size_t>(size));
    if (total == 0)
    {
        result.footer = std::format("{}: none match.", what);
    }
    else
    {
        result.footer = std::format("{} {}-{} of {} (page {}/{}).", what, result.first + 1, result.end, total, page,
                                    pages);
    }
    return result;
}

// "e12", "12" or 12: the element's index in the capture
u32 ParseElementId(const picojson::value& value, const Capture& capture)
{
    s64 number = -1;
    if (value.is<double>())
    {
        number = static_cast<s64>(value.get<double>());
    }
    else if (value.is<std::string>())
    {
        std::string_view text = StripWhitespace(value.get<std::string>());
        if (!text.empty() && (text[0] == 'e' || text[0] == 'E'))
        {
            text.remove_prefix(1);
        }
        if (!TryParse(text, &number))
        {
            number = -1;
        }
    }
    if (number < 1 || number > static_cast<s64>(capture.elements.size()))
    {
        throw ToolError(std::format("No element {} in capture {}: e1 to e{} (list_elements).", value.to_str(),
                                    capture.id, capture.elements.size()));
    }
    return static_cast<u32>(number - 1);
}

// "f1#12", "#12", "12" or 12 (frame 0): the draw's index in the capture
u32 ParseDrawId(const picojson::value& value, const Capture& capture)
{
    s64 frame = 0, index = -1;
    if (value.is<double>())
    {
        index = static_cast<s64>(value.get<double>());
    }
    else if (value.is<std::string>())
    {
        std::string_view text = StripWhitespace(value.get<std::string>());
        const size_t hash = text.find('#');
        if (hash != std::string_view::npos)
        {
            std::string_view head = text.substr(0, hash);
            if (!head.empty() && (head[0] == 'f' || head[0] == 'F'))
            {
                head.remove_prefix(1);
            }
            if (!head.empty() && !TryParse(head, &frame))
            {
                frame = -1;
            }
            text = text.substr(hash + 1);
        }
        if (!TryParse(text, &index))
        {
            index = -1;
        }
    }
    for (u32 i = 0; i < capture.draws.size() && frame >= 0 && index >= 0; i++)
    {
        if (capture.draws[i].frame == frame && capture.draws[i].index == index)
        {
            return i;
        }
    }
    throw ToolError(std::format("No draw {} in capture {} (draws are f<frame>#<index>: list_draws).",
                                value.to_str(), capture.id));
}

u32 FindDraw(const Capture& capture, s64 frame, s64 index)
{
    for (u32 i = 0; i < capture.draws.size(); i++)
    {
        if (capture.draws[i].frame == frame && capture.draws[i].index == index)
        {
            return i;
        }
    }
    throw ToolError(std::format("No draw f{}#{} in capture {} (list_draws).", frame, index, capture.id));
}

struct Filter
{
    int kind = -1;
    int placement = -1;
    int after_3d = -1;
    std::optional<u64> texture;
    std::optional<u64> combiner;
    std::optional<std::pair<double, double>> point;

    explicit Filter(const ToolArgs& args)
    {
        if (const std::string text = args.GetString("kind"); !text.empty() && text != "any")
        {
            kind = ParseName(text, KIND_NAMES, 1, "kind");
        }
        if (const std::string text = args.GetString("placement"); !text.empty() && text != "any")
        {
            placement = ParseName(text, PLACEMENT_NAMES, 1, "placement");
        }
        if (args.Has("after_3d"))
        {
            after_3d = args.GetBool("after_3d", false) ? 1 : 0;
        }
        texture = args.GetHex("texture");
        combiner = args.GetHex("combiner");
        const std::optional<double> x = args.GetOptionalNumber("x");
        const std::optional<double> y = args.GetOptionalNumber("y");
        if (x.has_value() != y.has_value())
        {
            throw ToolError("x and y go together: a point in N64 pixels of the game's picture.");
        }
        if (x)
        {
            point = std::make_pair(*x, *y);
        }
    }

    bool Matches(const vragent_signature& signature, const float bounds[4], const std::array<u32, PLACEMENT_COUNT>* placed,
                 int draw_placement) const
    {
        if (kind >= 0 && signature.kind != kind)
        {
            return false;
        }
        if (after_3d >= 0 && (signature.after_3d != 0) != (after_3d != 0))
        {
            return false;
        }
        if (texture && signature.texture != *texture)
        {
            return false;
        }
        if (combiner && signature.combiner != *combiner)
        {
            return false;
        }
        if (placement >= 0)
        {
            if (placed != nullptr ? (*placed)[placement] == 0 : draw_placement != placement)
            {
                return false;
            }
        }
        if (point)
        {
            if (!ValidBounds(bounds) || point->first < bounds[0] || point->first > bounds[2] ||
                point->second < bounds[1] || point->second > bounds[3])
            {
                return false;
            }
        }
        return true;
    }
};

ToolResult ListElements(const ToolArgs& args)
{
    const Capture& capture = RequireCapture();
    const Filter filter(args);
    const bool all = args.GetBool("all", false) || filter.kind == VRAGENT_KIND_SCENE;
    std::vector<u32> rows;
    for (u32 i = 0; i < capture.elements.size(); i++)
    {
        const Element& element = capture.elements[i];
        if (!all && element.signature.kind == VRAGENT_KIND_SCENE)
        {
            continue;
        }
        if (filter.Matches(element.signature, element.bounds, &element.placed, -1))
        {
            rows.push_back(i);
        }
    }
    const Page page = Paginate(rows.size(), args, "Elements");
    std::string text = std::format("Capture {} of {} ({} frame(s)){}:", capture.id, capture.rom, capture.recorded,
                                   all ? "" : ", without the 3D scene's elements (all=true)");
    for (size_t i = page.first; i < page.end; i++)
    {
        text += "\n" + ElementLine(capture, rows[i]);
    }
    text += "\n" + page.footer;
    return ToolResult::Text(text);
}

ToolResult ListDraws(const ToolArgs& args)
{
    const Capture& capture = RequireCapture();
    const Filter filter(args);
    const s64 frame = args.GetInt("frame", -1);
    std::optional<u32> element;
    if (const picojson::value* value = FindArg(args, "element"))
    {
        element = ParseElementId(*value, capture);
    }
    const s64 index_min = args.GetInt("index_min", 0);
    const s64 index_max = args.GetInt("index_max", std::numeric_limits<s64>::max());
    std::vector<u32> rows;
    for (u32 i = 0; i < capture.draws.size(); i++)
    {
        const vragent_draw& draw = capture.draws[i];
        if ((frame >= 0 && draw.frame != frame) || (element && capture.element_of[i] != *element) ||
            draw.index < index_min || draw.index > index_max)
        {
            continue;
        }
        if (filter.Matches(draw.signature, draw.bounds, nullptr, draw.placement))
        {
            rows.push_back(i);
        }
    }
    const Page page = Paginate(rows.size(), args, "Draws");
    std::string text = std::format("Capture {} of {}: draws f<frame>#<index> in drawing order, e<element>:",
                                   capture.id, capture.rom);
    for (size_t i = page.first; i < page.end; i++)
    {
        text += "\n" + DrawLine(capture, rows[i]);
    }
    text += "\n" + page.footer;
    return ToolResult::Text(text);
}

std::string DrawDetails(const Capture& capture, u32 i)
{
    const vragent_draw& draw = capture.draws[i];
    const u32 element = capture.element_of[i];
    static const char* const cycles[] = {"1-cycle", "2-cycle", "copy", "fill"};
    std::string text = std::format("Draw f{}#{} of capture {} ({}), element e{} ({} draw(s) in the capture).\n",
                                   draw.frame, draw.index, capture.id, capture.rom, element + 1,
                                   capture.elements[element].draws);
    text += std::format("Signature: {}.\n", FormatSignature(draw.signature));
    text += std::format("Bounds {} in N64 pixels of the picture at 0x{:08X} ({} wide); viewport ({:.0f},{:.0f}) "
                        "{:.0f}x{:.0f}; {} vertices.\n",
                        FormatBounds(draw.bounds), draw.color_image, draw.color_width, draw.viewport[0],
                        draw.viewport[1], draw.viewport[2], draw.viewport[3], draw.vertices);
    text += std::format("Placement: automatic {}, {}, {}result {}.\n", PlacementName(draw.automatic), RuleText(draw),
                        draw.previewed != 0 ? "hidden by the preview, " : "", PlacementName(draw.placement));
    text += std::format("RDP: {} mode, combiner mux {:016X}, other mode H {:08X} L {:08X} (depth compare {}), fill "
                        "colour {:08X}.\n",
                        draw.cycle_type < 4 ? cycles[draw.cycle_type] : "?", draw.mux, draw.other_mode_h,
                        draw.other_mode_l, DrawComparesDepth(draw) ? "on" : "off", draw.fill_color);
    const std::string texture = FormatTextureInfo(draw);
    text += "Texture: " + (texture.empty() ? std::string("none") : texture) + ".\n";
    text += std::format("Rules for it (set_element_rule, with placement screen, background, backdrop, whole_view or "
                        "hidden):\n"
                        "  element=e{0} placement=...                 this element only (its texture and combiner)\n",
                        element + 1);
    if (draw.signature.texture != 0)
    {
        text += std::format("  element=e{} match=texture placement=...   every {} {} draw with this texture\n",
                            element + 1, KindName(draw.signature.kind),
                            draw.signature.after_3d != 0 ? "after-3D" : "before-3D");
    }
    text += std::format("  element=e{} match=combiner placement=...  every {} {} draw with this combiner\n",
                        element + 1, KindName(draw.signature.kind),
                        draw.signature.after_3d != 0 ? "after-3D" : "before-3D");
    const char* depth = DrawComparesDepth(draw) ? "on" : "off";
    text += std::format("  add depth_compare={} to any of them: only the draws whose depth compare is {}, as this "
                        "one's",
                        depth, depth);
    return text;
}

ToolResult GetDraw(const ToolArgs& args)
{
    const Capture& capture = RequireCapture();
    return ToolResult::Text(DrawDetails(capture, FindDraw(capture, args.GetInt("frame", 0), args.RequireInt("index"))));
}

// ------------------------------------------------------------------------------------- preview

ToolResult SetPreview(const ToolArgs& args)
{
    RequireElements();
    const std::string mode_name = ToLower(args.GetString("mode", "skip"));
    int mode = 0;
    if (mode_name == "skip")
    {
        mode = 1;
    }
    else if (mode_name == "isolate")
    {
        mode = 2;
    }
    else
    {
        throw ToolError("mode: skip (hide the selected draws) or isolate (hide all the others).");
    }

    std::vector<vragent_matcher> matchers;
    std::vector<std::string> selected;
    const auto add = [&](u32 fields, const vragent_signature& signature, std::string label) {
        vragent_matcher matcher{};
        matcher.fields = fields;
        matcher.signature = signature;
        matchers.push_back(matcher);
        selected.push_back(std::move(label));
    };
    constexpr u32 ALL_FIELDS =
        VRAGENT_FIELD_KIND | VRAGENT_FIELD_AFTER_3D | VRAGENT_FIELD_TEXTURE | VRAGENT_FIELD_COMBINER;
    const auto items = [&](const char* key) -> std::vector<picojson::value> {
        const picojson::value* value = FindArg(args, key);
        if (value == nullptr)
        {
            return {};
        }
        if (value->is<picojson::array>())
        {
            return value->get<picojson::array>();
        }
        return {*value};
    };
    const std::vector<picojson::value> elements = items("elements");
    const std::vector<picojson::value> draws = items("draws");
    if (!elements.empty() || !draws.empty())
    {
        const Capture& capture = RequireCaptureOfGame(GetGfxInfo());
        for (const picojson::value& value : elements)
        {
            const u32 element = ParseElementId(value, capture);
            add(ALL_FIELDS, capture.elements[element].signature, std::format("e{}", element + 1));
        }
        for (const picojson::value& value : draws)
        {
            const u32 draw = ParseDrawId(value, capture);
            add(ALL_FIELDS, capture.draws[draw].signature,
                std::format("f{}#{} (e{})", capture.draws[draw].frame, capture.draws[draw].index,
                            capture.element_of[draw] + 1));
        }
    }
    for (const u64 texture : args.GetHexArray("textures"))
    {
        vragent_signature signature{};
        signature.texture = texture;
        add(VRAGENT_FIELD_TEXTURE, signature, std::format("texture {:016X}", texture));
    }
    for (const u64 combiner : args.GetHexArray("combiners"))
    {
        vragent_signature signature{};
        signature.combiner = combiner;
        add(VRAGENT_FIELD_COMBINER, signature, std::format("combiner {:016X}", combiner));
    }
    for (const std::string& kind : args.GetStringArray("kinds"))
    {
        vragent_signature signature{};
        signature.kind = ParseName(kind, KIND_NAMES, 1, "kind");
        add(VRAGENT_FIELD_KIND, signature, std::format("every {} draw", KindName(signature.kind)));
    }
    if (matchers.empty())
    {
        throw ToolError("Select draws: elements, draws, textures, combiners or kinds.");
    }

    const bool ok = RunOnEmuThread<bool>([mode, matchers] { return CoreAgentGfxSetPreview(mode, matchers); });
    if (!ok)
    {
        throw ToolError(CoreGetError());
    }
    std::string list;
    for (const std::string& label : selected)
    {
        list += (list.empty() ? "" : ", ") + label;
    }
    const std::string shown = ShowVRChange(args.GetBool("advance", true), false);
    return ToolResult::Text(std::format("Preview: {} {}. Nothing is saved; it lasts until clear_preview, another "
                                        "set_preview or the game closes. screenshot to see it.{}",
                                        mode == 1 ? "hides" : "shows only", list, shown));
}

ToolResult ClearPreview(const ToolArgs& args)
{
    RequireAgentGfx();
    if (!CoreAgentGfxSetPreview(0, {}))
    {
        throw ToolError(CoreGetError());
    }
    return ToolResult::Text("No preview: every draw is placed by the rules again." +
                            ShowVRChange(args.GetBool("advance", true), false));
}

// --------------------------------------------------------------------------------------- rules

struct RulesState
{
    bool ok = false;
    std::string error;
    vragent_info info{};
    std::vector<vragent_rule> rules;
};

RulesState GetRules()
{
    RulesState state = RunOnEmuThread<RulesState>([] {
        RulesState s;
        s.ok = CoreAgentGfxGetInfo(s.info) && CoreAgentGfxGetRules(s.rules);
        if (!s.ok)
        {
            s.error = CoreGetError();
        }
        return s;
    });
    if (!state.ok)
    {
        throw ToolError(state.error);
    }
    return state;
}

std::string RulesHeader(const vragent_info& info)
{
    std::string text = std::format("{}: {} rule(s) in effect, {} in the rules file{}", info.rom_name, info.rules,
                                   info.file_rules,
                                   info.rules_path[0] != 0 ? std::format(" ({})", info.rules_path) : "");
    if (info.session_edits > 0)
    {
        text += std::format("; {} unsaved agent edit(s): save_element_rules writes them (ask the user first), "
                            "discard_element_rules drops them",
                            info.session_edits);
    }
    text += ".";
    if (info.session_dropped > 0)
    {
        text += std::format(" The user's headset picker dropped the agent's unsaved edits {} time(s) this game: a "
                            "picker change wins.",
                            info.session_dropped);
    }
    return text;
}

// What the captured elements a rule matches are (with a depth filter, the
// elements with a draw it matches)
std::string MatchedElements(const vragent_signature& signature, int match, int depth)
{
    if (!g_capture.valid)
    {
        return "";
    }
    std::vector<u32> element_draws(g_capture.elements.size(), 0);
    for (u32 i = 0; i < g_capture.draws.size(); i++)
    {
        const vragent_draw& draw = g_capture.draws[i];
        if (RuleMatches(signature, match, draw.signature) &&
            (depth == VRAGENT_DEPTH_ANY || (depth == VRAGENT_DEPTH_ON) == DrawComparesDepth(draw)))
        {
            element_draws[g_capture.element_of[i]]++;
        }
    }
    std::string list;
    u32 count = 0, draws = 0;
    for (u32 i = 0; i < g_capture.elements.size(); i++)
    {
        if (element_draws[i] > 0)
        {
            if (count < 12)
            {
                list += std::format("{}e{}", list.empty() ? "" : " ", i + 1);
            }
            count++;
            draws += element_draws[i];
        }
    }
    if (count == 0)
    {
        return std::format("; no element of capture {}", g_capture.id);
    }
    return std::format("; capture {}: {}{} ({} draw(s))", g_capture.id, list, count > 12 ? " ..." : "", draws);
}

ToolResult ListElementRules(const ToolArgs&)
{
    RequireGame();
    RequireAgentGfx();
    const RulesState state = GetRules();
    std::string text = RulesHeader(state.info);
    static const char* const origins[] = {"file", "unsaved edit", "removed in the session (file rule)"};
    for (size_t i = 0; i < state.rules.size(); i++)
    {
        const vragent_rule& rule = state.rules[i];
        const bool removed = rule.origin == 2;
        text += std::format("\nr{} {} match {}{} -> {} [{}]{}", i + 1, FormatSignature(rule.signature),
                            MatchName(rule.match), DepthFilterText(rule.depth),
                            removed ? "auto" : PlacementName(rule.placement),
                            rule.origin >= 0 && rule.origin <= 2 ? origins[rule.origin] : "?",
                            removed || !g_capture.valid || g_capture.rom != state.info.rom_name
                                ? ""
                                : MatchedElements(rule.signature, rule.match, rule.depth));
    }
    if (state.rules.empty())
    {
        text += "\nNo rules: every draw has its automatic placement.";
    }
    text += "\nRules apply in this order (the most specific first); a draw takes the first that matches it.";
    return ToolResult::Text(text);
}

// The signature a rule tool works on: element, draw, rule or explicit fields
struct Target
{
    vragent_signature signature{};
    std::string label;
    int match = -1; // the rule's, for rule=
};

Target ResolveTarget(const ToolArgs& args, const vragent_info& info, const std::vector<vragent_rule>* rules)
{
    Target target;
    int given = 0;
    if (const picojson::value* value = FindArg(args, "element"))
    {
        const Capture& capture = RequireCaptureOfGame(info);
        const u32 element = ParseElementId(*value, capture);
        target.signature = capture.elements[element].signature;
        target.label = std::format("e{}", element + 1);
        given++;
    }
    if (const picojson::value* value = FindArg(args, "draw"))
    {
        const Capture& capture = RequireCaptureOfGame(info);
        const u32 draw = ParseDrawId(*value, capture);
        target.signature = capture.draws[draw].signature;
        target.label = std::format("f{}#{} (e{})", capture.draws[draw].frame, capture.draws[draw].index,
                                   capture.element_of[draw] + 1);
        given++;
    }
    if (rules != nullptr && args.Has("rule"))
    {
        s64 number = -1;
        const picojson::value* value = FindArg(args, "rule");
        if (value->is<double>())
        {
            number = static_cast<s64>(value->get<double>());
        }
        else if (value->is<std::string>())
        {
            std::string_view text = StripWhitespace(value->get<std::string>());
            if (!text.empty() && (text[0] == 'r' || text[0] == 'R'))
            {
                text.remove_prefix(1);
            }
            if (!TryParse(text, &number))
            {
                number = -1;
            }
        }
        if (number < 1 || number > static_cast<s64>(rules->size()))
        {
            throw ToolError(std::format("No rule {}: r1 to r{} (list_element_rules).", value->to_str(), rules->size()));
        }
        const vragent_rule& rule = (*rules)[static_cast<size_t>(number - 1)];
        target.signature = rule.signature;
        target.match = rule.match;
        target.label = std::format("r{}", number);
        given++;
    }
    if (args.Has("kind"))
    {
        target.signature.kind = ParseName(args.GetString("kind"), KIND_NAMES, 1, "kind");
        target.signature.after_3d = args.GetBool("after_3d", false) ? 1 : 0;
        target.signature.texture = args.GetHex("texture").value_or(0);
        target.signature.combiner = args.GetHex("combiner").value_or(0);
        target.label = "the signature";
        given++;
    }
    if (given != 1)
    {
        throw ToolError(std::format("Name one draw signature: element (e<n> of the last capture), draw "
                                    "(f<frame>#<index>){}, or kind with after_3d, texture and combiner.",
                                    rules != nullptr ? ", rule (r<n> of list_element_rules)" : ""));
    }
    return target;
}

ToolResult ApplyRule(const Target& target, int match, int placement, int depth, bool advance)
{
    const vragent_signature signature = target.signature;
    struct Result
    {
        bool ok = false;
        std::string error;
        vragent_info info{};
    };
    const Result result = RunOnEmuThread<Result>([signature, match, placement, depth] {
        Result r;
        r.ok = CoreAgentGfxSetRule(signature, match, placement, depth) && CoreAgentGfxGetInfo(r.info);
        if (!r.ok)
        {
            r.error = CoreGetError();
        }
        return r;
    });
    if (!result.ok)
    {
        throw ToolError(result.error);
    }
    std::string text;
    if (placement == VRAGENT_PLACE_AUTO)
    {
        text = std::format("Removed the rule of {} ({}): its draws take the automatic placement, unless a broader "
                           "rule matches them.",
                           target.label, FormatSignature(signature));
    }
    else
    {
        text = std::format("Rule: {} ({}), match {}{} -> {}{}.", target.label, FormatSignature(signature),
                           MatchName(match), DepthFilterText(depth), PlacementName(placement),
                           g_capture.valid && g_capture.rom == result.info.rom_name
                               ? MatchedElements(signature, match, depth)
                               : "");
    }
    text += " " + RulesHeader(result.info);
    text += ShowVRChange(advance, false);
    return ToolResult::Text(text);
}

ToolResult SetElementRule(const ToolArgs& args)
{
    RequireElements();
    const vragent_info info = GetGfxInfo();
    const Target target = ResolveTarget(args, info, nullptr);
    const int match = ParseName(args.GetString("match", "texture_combiner"), MATCH_NAMES, 0, "match");
    const std::string placement_name = args.RequireString("placement");
    const int placement = ParseName(placement_name, PLACEMENT_NAMES, 0, "placement");
    if (placement == VRAGENT_PLACE_SCENE)
    {
        throw ToolError("placement scene is automatic only (3D in the world): screen, background, backdrop, "
                        "whole_view, hidden, or auto to remove the rule.");
    }
    const int depth = ParseName(args.GetString("depth_compare", "any"), DEPTH_NAMES, 0, "depth_compare");
    return ApplyRule(target, match, placement, depth, args.GetBool("advance", true));
}

ToolResult RemoveElementRule(const ToolArgs& args)
{
    RequireElements();
    const RulesState state = GetRules();
    const Target target = ResolveTarget(args, state.info, &state.rules);
    bool found = false;
    for (const vragent_rule& rule : state.rules)
    {
        found = found || (rule.origin != 2 && SameSignature(rule.signature, target.signature));
    }
    if (!found)
    {
        throw ToolError(std::format("No rule for exactly {} ({}): list_element_rules. A broader rule (match texture "
                                    "or combiner) is removed by its own signature: rule=r<n>.",
                                    target.label, FormatSignature(target.signature)));
    }
    return ApplyRule(target, target.match >= 0 ? target.match : VRAGENT_MATCH_TEXTURE_COMBINER, VRAGENT_PLACE_AUTO,
                     VRAGENT_DEPTH_ANY, args.GetBool("advance", true));
}

ToolResult SaveElementRules(const ToolArgs&)
{
    RequireGame();
    RequireAgentGfx();
    struct Result
    {
        bool ok = false;
        std::string error;
        vragent_info info{};
    };
    const Result result = RunOnEmuThread<Result>([] {
        Result r;
        r.ok = CoreAgentGfxSaveRules() && CoreAgentGfxGetInfo(r.info);
        if (!r.ok)
        {
            r.error = CoreGetError();
        }
        return r;
    });
    if (!result.ok)
    {
        throw ToolError(result.error);
    }
    return ToolResult::Text(std::format("Saved {} rule(s) for {} to {}. The headset picker edits this file too.",
                                        result.info.file_rules, result.info.rom_name, result.info.rules_path));
}

ToolResult DiscardElementRules(const ToolArgs& args)
{
    RequireGame();
    RequireAgentGfx();
    struct Result
    {
        bool ok = false;
        std::string error;
        vragent_info before{}, after{};
    };
    const Result result = RunOnEmuThread<Result>([] {
        Result r;
        r.ok = CoreAgentGfxGetInfo(r.before) && CoreAgentGfxDiscardRules() && CoreAgentGfxGetInfo(r.after);
        if (!r.ok)
        {
            r.error = CoreGetError();
        }
        return r;
    });
    if (!result.ok)
    {
        throw ToolError(result.error);
    }
    if (result.before.session_edits == 0)
    {
        return ToolResult::Text("No unsaved agent edits: the rules are the file's. " + RulesHeader(result.after));
    }
    return ToolResult::Text(std::format("Dropped {} unsaved agent edit(s): the file's rules apply again. {}{}",
                                        result.before.session_edits, RulesHeader(result.after),
                                        HasVRPictures() ? ShowVRChange(args.GetBool("advance", true), false) : ""));
}

picojson::object IdItemSchema()
{
    picojson::array types;
    types.push_back(JsonString("string"));
    types.push_back(JsonString("integer"));
    picojson::object item;
    item["type"] = picojson::value(types);
    return item;
}

picojson::object IdSchema(const char* description)
{
    picojson::array types;
    types.push_back(JsonString("string"));
    types.push_back(JsonString("integer"));
    picojson::object schema;
    schema["type"] = picojson::value(types);
    schema["description"] = JsonString(description);
    return schema;
}

Schema& FilterSchema(Schema& schema)
{
    return schema.String("kind", "scene, inset, flat, texrect, fillrect or any.",
                         {"any", "scene", "inset", "flat", "texrect", "fillrect"})
        .String("placement", "The final placement: scene, screen, background, backdrop, whole_view, hidden or any.",
                {"any", "scene", "screen", "background", "backdrop", "whole_view", "hidden"})
        .Boolean("after_3d", "Only draws after the frame's 3D (true: HUDs) or before it (false: backgrounds).")
        .Hex("texture", "A texture key.")
        .Hex("combiner", "A combiner key.")
        .Number("x", "With y: only draws whose bounds hold this point, in N64 pixels of the game's picture.")
        .Number("y", "See x.")
        .Integer("page", "1-based page.", 1)
        .Integer("page_size", "Rows per page (default 80, at most 300).", 1, MAX_PAGE_SIZE);
}

Schema& TargetSchema(Schema& schema, bool rule)
{
    schema.Object("element", "An element of the last capture: e<n>.", IdSchema("e<n>"))
        .Object("draw", "A draw of the last capture, f<frame>#<index>: its element.", IdSchema("f<frame>#<index>"));
    if (rule)
    {
        schema.Object("rule", "A rule as list_element_rules numbers it now: r<n>.", IdSchema("r<n>"));
    }
    return schema.String("kind", "Instead: the signature's kind.", {"scene", "inset", "flat", "texrect", "fillrect"})
        .Boolean("after_3d", "With kind: drawn after the frame's 3D (default false).")
        .Hex("texture", "With kind: the texture key (default 0, none).")
        .Hex("combiner", "With kind: the combiner key (default 0).")
        .Boolean("advance", "When paused, step frames until the headset shows the change (default true).");
}
} // namespace

std::optional<u32> CountDrawsOfOneFrame(std::string* why)
{
    try
    {
        RequireElements();
    }
    catch (const ToolError& e)
    {
        *why = e.what();
        return std::nullopt;
    }
    struct Started
    {
        int id = -1;
        std::string error;
    };
    const Started started = RunOnEmuThread<Started>([] {
        Started s;
        s.id = CoreAgentGfxCapture(1);
        if (s.id < 0)
        {
            s.error = CoreGetError();
        }
        return s;
    });
    if (started.id < 0)
    {
        *why = "the capture did not start: " + started.error;
        return std::nullopt;
    }
    vragent_info info{};
    const auto done = [&] {
        info = GetGfxInfo();
        return info.capture_id != static_cast<u32>(started.id) || info.capture_state == 3;
    };
    if (IsPaused())
    {
        for (int step = 0; step < 8 && !done() && !IsCallCancelled(); step++)
        {
            if (AdvanceFrames(1) == 0)
            {
                break;
            }
        }
    }
    else
    {
        WaitForEmulation(done, 3s, 10ms);
    }
    if (info.capture_id != static_cast<u32>(started.id) || info.capture_state != 3)
    {
        RunOnEmuThread<bool>([] { return CoreAgentGfxCapture(0); });
        *why = "the capture did not finish in time";
        return std::nullopt;
    }
    return info.draws + info.dropped;
}

void ClearAgentElements()
{
    // any thread: the preview has its own lock in the plugin
    if (CoreHasAgentGfx())
    {
        CoreAgentGfxSetPreview(0, {});
    }
}

ElementCapture MakeElementCapture(u32 id, std::string rom, std::vector<vragent_draw> draws, u32 dropped)
{
    ElementCapture capture;
    capture.valid = true;
    capture.id = id;
    capture.rom = std::move(rom);
    capture.asked = 1;
    capture.recorded = 1;
    capture.immersive = draws.empty() ? 0 : 1;
    capture.dropped = dropped;
    capture.complete = true;
    capture.draws = std::move(draws);
    BuildElements(capture);
    return capture;
}

std::string SummarizeElementCapture(const ElementCapture& capture)
{
    return Summary(capture);
}

std::string FormatDrawLine(const ElementCapture& capture, u32 index)
{
    return index < capture.draws.size() ? DrawLine(capture, index) : std::string();
}

std::string FormatElementLine(const ElementCapture& capture, u32 element)
{
    return element < capture.elements.size() ? ElementLine(capture, element) : std::string();
}

std::string DescribeElementDraw(const ElementCapture& capture, u32 index)
{
    return index < capture.draws.size() ? DrawDetails(capture, index) : std::string();
}

std::optional<u32> FindElementDraw(const ElementCapture& capture, u32 frame, u32 index)
{
    for (u32 i = 0; i < capture.draws.size(); i++)
    {
        if (capture.draws[i].frame == frame && capture.draws[i].index == index)
        {
            return i;
        }
    }
    return std::nullopt;
}

void SetLastElementCapture(ElementCapture capture)
{
    g_capture = std::move(capture);
}

void RegisterElementTools(ToolRegistry& registry)
{
    registry.Add(
        {.name = "capture_frame",
         .title = "Capture the draws of a frame",
         .description =
             "Records every draw GLideN64 places in the headset's pictures during the next game frame(s): its "
             "signature (kind, before or after the frame's 3D, texture key, combiner key), bounds, vertices, RDP "
             "state and texture, the placement VR would give it, the rule that matched and the result. Returns a "
             "summary with the elements (distinct signatures, numbered e1, e2... in drawing order); then "
             "list_elements, list_draws and get_draw. When paused it steps the frames it needs. Kinds: scene (3D in "
             "the game camera's view), inset (3D in a small viewport), flat (orthographic triangles), texrect "
             "(texture rectangles: most HUDs and text), fillrect (fill rectangles). Nothing is recorded while the "
             "game shows on the virtual screen.",
         .input_schema = Schema()
                             .Integer("frames", "Game frames to record (default 1, at most 60); draws are numbered "
                                                "f<frame>#<index>.",
                                      1, MAX_CAPTURE_FRAMES)
                             .Integer("timeout_ms", "When running (default 5000, plus 50 per frame).", 500, 30000)
                             .Build(),
         .handler = CaptureFrame});

    registry.Add({.name = "frame_summary",
                  .title = "Summary of the capture",
                  .description = "The capture_frame summary of the last capture again.",
                  .input_schema = Schema().Build(),
                  .read_only = true,
                  .idempotent = true,
                  .handler = FrameSummary});

    {
        Schema schema;
        schema.Boolean("all", "Also the 3D scene's elements (default false, as the headset picker).");
        registry.Add({.name = "list_elements",
                      .title = "List the captured elements",
                      .description =
                          "The elements of the last capture (the draws grouped by signature, as the headset picker "
                          "lists them), filtered and paged: e<n>, signature, draws and frames, bounds (N64 pixels), "
                          "automatic placement, rule, result, texture. The HUD is usually texrect or flat "
                          "elements after the 3D; skies and backgrounds come before it.",
                      .input_schema = FilterSchema(schema).Build(),
                      .read_only = true,
                      .idempotent = true,
                      .handler = ListElements});
    }

    {
        Schema schema;
        schema.Integer("frame", "Only this frame of the capture (f0 = 0).", 0)
            .Object("element", "Only this element's draws: e<n>.", IdSchema("e<n>"))
            .Integer("index_min", "First draw index in its frame.", 0)
            .Integer("index_max", "Last draw index in its frame.", 0);
        registry.Add({.name = "list_draws",
                      .title = "List the captured draws",
                      .description = "One line per draw of the last capture in drawing order, filtered and paged: "
                                     "f<frame>#<index>, element, kind, bounds, vertices, automatic placement, rule, "
                                     "result.",
                      .input_schema = FilterSchema(schema).Build(),
                      .read_only = true,
                      .idempotent = true,
                      .handler = ListDraws});
    }

    registry.Add({.name = "get_draw",
                  .title = "One captured draw",
                  .description = "Everything about one draw of the last capture, with the set_element_rule "
                                 "arguments for its element.",
                  .input_schema = Schema()
                                      .Integer("index", "The draw's index in its frame.", 0)
                                      .Integer("frame", "Its frame (default 0).", 0)
                                      .Required({"index"})
                                      .Build(),
                  .read_only = true,
                  .idempotent = true,
                  .handler = GetDraw});

    registry.Add(
        {.name = "set_preview",
         .title = "Hide draws to see which is which",
         .description =
             "Without saving anything: skip hides the selected draws, isolate hides all the others (in the headset "
             "and the eye screenshots). Select by elements or draws (their exact signature), textures, combiners or "
             "kinds; a draw is selected when any of them matches. Replaces the previous preview, and returns once "
             "the headset shows it (paused: it steps the frames needed). Lasts until clear_preview, the game closes "
             "or the server stops.",
         .input_schema = Schema()
                             .String("mode", "skip (default) or isolate.", {"skip", "isolate"})
                             .ArrayOf("elements", "Elements of the last capture: e<n>.", IdItemSchema())
                             .ArrayOf("draws", "Draws of the last capture: f<frame>#<index>.", IdItemSchema())
                             .HexArray("textures", "Texture keys.")
                             .HexArray("combiners", "Combiner keys.")
                             .StringArray("kinds", "Every draw of these kinds.",
                                          {"scene", "inset", "flat", "texrect", "fillrect"})
                             .Boolean("advance", "When paused, step frames until the headset shows it (default "
                                                 "true).")
                             .Build(),
         .idempotent = true,
         .handler = SetPreview});

    registry.Add({.name = "clear_preview",
                  .title = "Remove the preview",
                  .description = "Removes the set_preview preview: the rules place every draw again.",
                  .input_schema = Schema()
                                      .Boolean("advance", "When paused, step frames until the headset shows it "
                                                          "(default true).")
                                      .Build(),
                  .idempotent = true,
                  .handler = ClearPreview});

    registry.Add({.name = "list_element_rules",
                  .title = "List the element rules",
                  .description = "The running game's element rules (from its rules file, which the headset picker "
                                 "also writes, with the agent's unsaved edits), numbered r<n> in the order they "
                                 "apply, with the elements of the last capture each one matches.",
                  .input_schema = Schema().Build(),
                  .read_only = true,
                  .idempotent = true,
                  .handler = ListElementRules});

    {
        Schema schema;
        schema.String("placement",
                      "screen (on the virtual screen), background (at infinity; the game's BackgroundMode fills "
                      "the view around the background), backdrop (at infinity without that fill: a title screen's "
                      "picture behind its 3D), whole_view (over the eye's whole view, as the game drew it), hidden, "
                      "or auto (remove the rule).",
                      {"screen", "background", "backdrop", "whole_view", "hidden", "auto"})
            .String("match",
                    "What the rule compares besides kind and before/after 3D: texture_combiner (default: this "
                    "element only), texture (every draw with the texture) or combiner (every draw with the "
                    "combiner).",
                    {"texture_combiner", "texture", "combiner"})
            .String("depth_compare",
                    "Also only the draws whose depth compare (the render mode's Z_CMP, get_draw shows it) is on "
                    "or off: any (default), on or off. Rules with it apply before those without.",
                    {"any", "on", "off"});
        registry.Add(
            {.name = "set_element_rule",
             .title = "Place an element",
             .description =
                 "Sets the rule for a signature (an element or draw of the last capture, or explicit fields) in "
                 "the session: it applies to the next draws at once, and returns once the headset shows it "
                 "(paused: it steps the frames needed). Nothing is written until save_element_rules, which the "
                 "user should agree to after seeing it in the headset; discard_element_rules drops the edits. A "
                 "change the user makes with the headset picker drops the agent's unsaved edits.",
             .input_schema = TargetSchema(schema, false).Required({"placement"}).Build(),
             .handler = SetElementRule});
    }

    {
        Schema schema;
        registry.Add({.name = "remove_element_rule",
                      .title = "Remove an element rule",
                      .description = "Removes the rule for exactly a signature (an element, a draw, a rule r<n> of "
                                     "list_element_rules, or explicit fields) in the session, as set_element_rule "
                                     "placement=auto. A rule from the file is removed from it when saved.",
                      .input_schema = TargetSchema(schema, true).Build(),
                      .handler = RemoveElementRule});
    }

    registry.Add({.name = "save_element_rules",
                  .title = "Save the element rules",
                  .description = "Writes the rules in effect (the file's with the agent's edits) to the game's "
                                 "rules file. Ask the user first.",
                  .input_schema = Schema().Build(),
                  .handler = SaveElementRules});

    registry.Add({.name = "discard_element_rules",
                  .title = "Drop the unsaved rule edits",
                  .description = "Drops the agent's unsaved rule edits: the rules file's apply again.",
                  .input_schema = Schema()
                                      .Boolean("advance", "When paused, step frames until the headset shows it "
                                                          "(default true).")
                                      .Build(),
                  .idempotent = true,
                  .handler = DiscardElementRules});
}
} // namespace Agent
