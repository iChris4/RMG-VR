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
#ifndef AGENT_TOOLS_ELEMENTS_HPP
#define AGENT_TOOLS_ELEMENTS_HPP

// A capture of the draws GLideN64 placed in the headset's pictures, grouped into elements (ElementTools.cpp),
// for the issue reports: a report's picture is such a capture, and its pins name a draw and its element.

#include <array>
#include <optional>
#include <string>
#include <vector>

#include <RMG-Core/Agent.hpp>

#include "../Common.hpp"

namespace Agent
{
// vragent_placement: auto, scene, screen, background, whole_view, hidden, backdrop
constexpr int ELEMENT_PLACEMENT_COUNT = 7;

struct CapturedElement
{
    vragent_signature signature{};
    u32 first_draw = 0; // in ElementCapture::draws
    u32 draws = 0;
    u32 frames = 0;
    s64 last_frame = -1;
    float bounds[4] = {1e9f, 1e9f, -1e9f, -1e9f};
    std::array<u32, ELEMENT_PLACEMENT_COUNT> automatic{};
    std::array<u32, ELEMENT_PLACEMENT_COUNT> placed{};
    u32 previewed = 0;
};

// A capture as fetched: the elements (signatures) numbered e1, e2... in order of first draw
struct ElementCapture
{
    bool valid = false;
    u32 id = 0;
    std::string rom;
    u32 asked = 0;
    u32 recorded = 0;
    u32 immersive = 0;
    u32 dropped = 0;
    bool complete = false;
    std::vector<vragent_draw> draws;
    std::vector<u32> element_of; // per draw
    std::vector<CapturedElement> elements;
};

// The capture of one picture (a report's): its draws grouped into elements.
ElementCapture MakeElementCapture(u32 id, std::string rom, std::vector<vragent_draw> draws, u32 dropped);
// capture_frame's summary
std::string SummarizeElementCapture(const ElementCapture& capture);
// list_draws' line of draws[index], list_elements' line of elements[element]
std::string FormatDrawLine(const ElementCapture& capture, u32 index);
std::string FormatElementLine(const ElementCapture& capture, u32 element);
// get_draw's text for draws[index], with the set_element_rule arguments for its element
std::string DescribeElementDraw(const ElementCapture& capture, u32 index);
// the draws[] position of draw f<frame>#<index>
std::optional<u32> FindElementDraw(const ElementCapture& capture, u32 frame, u32 index);
// Makes it the agent's last capture: list_elements, get_draw, set_preview and set_element_rule's element= and
// draw= use it.
void SetLastElementCapture(ElementCapture capture);
} // namespace Agent

#endif // AGENT_TOOLS_ELEMENTS_HPP
