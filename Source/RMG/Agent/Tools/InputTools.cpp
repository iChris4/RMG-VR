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

// N64 controller input: the agent's own controller, merged by the core after the input plugin and
// the VR controllers (Agent_SetPad).

#include "../CallGate.hpp"
#include "../Server.hpp"
#include "../ToolHelpers.hpp"

#include <RMG-Core/Agent.hpp>
#include <RMG-Core/Error.hpp>
#include <RMG-Core/Settings.hpp>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <format>
#include <string_view>

namespace Agent
{
namespace
{
constexpr int MAX_STEPS = 64;
constexpr s64 MAX_STEP_VIS = 600;
constexpr s64 MAX_TOTAL_VIS = 3600;
constexpr s64 DEFAULT_PRESS_VIS = 6;
constexpr s64 DEFAULT_WAIT_VIS = 10;
// RMG-Input's full stick: 85 along the axes, 69 on the diagonals (an octagonal gate)
constexpr double STICK_PEAK = 85.0;
constexpr double STICK_DIAGONAL = 69.0;

struct Button
{
    std::string_view name;
    u32 bit;
};

// The BUTTONS layout of m64p_plugin.h
constexpr Button BUTTONS[] = {
    {"A", 1u << 7},        {"B", 1u << 6},        {"Z", 1u << 5},        {"Start", 1u << 4},
    {"L", 1u << 13},       {"R", 1u << 12},       {"C-Up", 1u << 11},    {"C-Down", 1u << 10},
    {"C-Left", 1u << 9},   {"C-Right", 1u << 8},  {"D-Up", 1u << 3},     {"D-Down", 1u << 2},
    {"D-Left", 1u << 1},   {"D-Right", 1u << 0},
};

std::string Simplify(std::string_view text)
{
    std::string simple;
    for (const char c : text)
    {
        if (c != '-' && c != '_' && c != ' ' && c != '/')
        {
            simple += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        }
    }
    return simple;
}

u32 ButtonBit(const std::string& name)
{
    std::string wanted = Simplify(name);
    // a few spellings: "Dpad Up", "C Up", "Z-Trig"
    if (wanted.starts_with("dpad"))
    {
        wanted = "d" + wanted.substr(4);
    }
    if (wanted == "ztrig" || wanted == "ztrigger")
    {
        wanted = "z";
    }
    for (const Button& button : BUTTONS)
    {
        if (Simplify(button.name) == wanted)
        {
            return button.bit;
        }
    }
    std::string names;
    for (const Button& button : BUTTONS)
    {
        names += (names.empty() ? "" : ", ") + std::string(button.name);
    }
    throw ToolError(std::format("Unknown N64 button {}: {}.", name, names));
}

// -1..1 to the N64 stick, inside RMG-Input's octagonal gate.
void StickValues(double x, double y, int* out_x, int* out_y)
{
    x = std::clamp(x, -1.0, 1.0) * STICK_PEAK;
    y = std::clamp(y, -1.0, 1.0) * STICK_PEAK;
    // the octagon's edge from (85, 0) to (69, 69): major + k * minor <= 85
    const double k = (STICK_PEAK - STICK_DIAGONAL) / STICK_DIAGONAL;
    const double major = std::max(std::fabs(x), std::fabs(y));
    const double minor = std::min(std::fabs(x), std::fabs(y));
    const double reach = major + k * minor;
    if (reach > STICK_PEAK)
    {
        x *= STICK_PEAK / reach;
        y *= STICK_PEAK / reach;
    }
    *out_x = static_cast<int>(std::lround(x));
    *out_y = static_cast<int>(std::lround(y));
}

u32 MakeKeys(u32 buttons, int x, int y)
{
    return (buttons & 0x3FFFu) | (static_cast<u32>(static_cast<u8>(x)) << 16) |
           (static_cast<u32>(static_cast<u8>(y)) << 24);
}

struct Step
{
    u32 keys = 0;
    u64 vis = 0;
    std::string text;
};

std::vector<Step> ParseSteps(const ToolArgs& args)
{
    const picojson::array* list = args.GetArray("steps");
    if (list == nullptr || list->empty())
    {
        throw ToolError("steps is a list of 1 to 64 steps.");
    }
    if (list->size() > MAX_STEPS)
    {
        throw ToolError(std::format("At most {} steps per call.", MAX_STEPS));
    }
    std::vector<Step> steps;
    s64 total = 0;
    for (size_t i = 0; i < list->size(); i++)
    {
        if (!(*list)[i].is<picojson::object>())
        {
            throw ToolError(std::format("Step {} is not an object.", i + 1));
        }
        const ToolArgs step_args((*list)[i].get<picojson::object>());
        Step step;
        u32 buttons = 0;
        std::string pressed;
        for (const std::string& name : step_args.GetStringArray("press"))
        {
            buttons |= ButtonBit(name);
            pressed += (pressed.empty() ? "" : "+") + name;
        }
        int x = 0;
        int y = 0;
        if (const picojson::object* stick = step_args.GetObject("stick"))
        {
            const ToolArgs stick_args(*stick);
            StickValues(stick_args.GetNumber("x", 0.0), stick_args.GetNumber("y", 0.0), &x, &y);
        }
        const bool input = buttons != 0 || x != 0 || y != 0;
        const s64 vis = step_args.GetInt("frames", input ? DEFAULT_PRESS_VIS : DEFAULT_WAIT_VIS);
        if (vis < 1 || vis > MAX_STEP_VIS)
        {
            throw ToolError(std::format("Step {}: frames goes from 1 to {}.", i + 1, MAX_STEP_VIS));
        }
        total += vis;
        step.keys = MakeKeys(buttons, x, y);
        step.vis = static_cast<u64>(vis);
        if (!input)
        {
            step.text = std::format("wait {}", vis);
        }
        else
        {
            step.text = pressed;
            if (x != 0 || y != 0)
            {
                step.text += std::format("{}stick ({}, {})", pressed.empty() ? "" : " ", x, y);
            }
            step.text += std::format(" {}", vis);
        }
        steps.push_back(std::move(step));
    }
    if (total > MAX_TOTAL_VIS)
    {
        throw ToolError(std::format("The steps last {} VIs; at most {} per call.", total, MAX_TOTAL_VIS));
    }
    return steps;
}

int RequirePort(const ToolArgs& args)
{
    const s64 port = args.GetInt("port", 1);
    if (port < 1 || port > 4)
    {
        throw ToolError("port is the N64 controller, 1 to 4.");
    }
    return static_cast<int>(port);
}

// Releases the agent's controller when the call ends, however it ends.
class PadRelease final
{
  public:
    explicit PadRelease(int port) : m_port(port) {}
    ~PadRelease() { CoreAgentSetPad(m_port, false, 0); }
    PadRelease(const PadRelease&) = delete;
    PadRelease& operator=(const PadRelease&) = delete;

  private:
    int m_port;
};

ToolResult PressInput(const ToolArgs& args)
{
    RequireGame();
    RequireAgentCore();
    const int port = RequirePort(args);
    const std::vector<Step> steps = ParseSteps(args);
    const s64 settle = std::clamp<s64>(args.GetInt("settle_frames", 10), 0, 600);
    const bool screenshot = args.GetBool("screenshot", true);
    const int max_width = static_cast<int>(std::clamp<s64>(args.GetInt("max_width", 480), 64, 1280));
    const std::string eyes = args.GetString("eyes", "auto");

    // checked before anything runs
    if (!CoreAgentSetPad(port, false, 0))
    {
        throw ToolError(CoreGetError());
    }

    const bool was_paused = IsPaused();
    if (was_paused)
    {
        ResumeEmulation();
    }

    std::string played;
    u64 vis_played = 0;
    bool cancelled = false;
    {
        PadRelease release(port);
        for (const Step& step : steps)
        {
            // set at a VI, so that each step lasts whole VIs
            const u64 start = RunOnEmuThread<u64>([&] {
                CoreAgentSetPad(port, true, step.keys);
                return GetCounters().vis;
            });
            const auto timeout = std::chrono::milliseconds(2000 + 100 * step.vis);
            if (!WaitForEmulation([&] { return GetCounters().vis >= start + step.vis; }, timeout))
            {
                if (IsCallCancelled())
                {
                    cancelled = true;
                    break;
                }
                throw ToolError(std::format("Emulation did not run {} VIs within {} ms (played so far: {}).",
                                            step.vis, timeout.count(), played.empty() ? "nothing" : played));
            }
            vis_played += step.vis;
            played += (played.empty() ? "" : ", ") + step.text;
        }
        RunOnEmuThread<bool>([&] { return CoreAgentSetPad(port, false, 0); });
    }

    if (!cancelled && settle > 0)
    {
        const u64 start = GetCounters().vis;
        WaitForEmulation([&] { return GetCounters().vis >= start + static_cast<u64>(settle); },
                         std::chrono::milliseconds(2000 + 100 * settle));
    }
    if (was_paused)
    {
        PauseEmulation();
    }

    std::string text = std::format("Controller {}: {} ({} VIs){}; released{}.", port, played.empty() ? "nothing" : played,
                                   vis_played, cancelled ? ", cancelled" : "",
                                   settle > 0 && !cancelled ? std::format(", then {} VIs", settle) : "");
    if (was_paused)
    {
        text += " Emulation ran for the steps and is paused again.";
    }
    if (screenshot && !cancelled)
    {
        return TakeScreenshot(eyes, max_width, text);
    }
    return ToolResult::Text(text + "\n" + DescribeEmulationState());
}

ToolResult ListInputControls(const ToolArgs&)
{
    std::string names;
    for (const Button& button : BUTTONS)
    {
        names += (names.empty() ? "" : ", ") + std::string(button.name);
    }
    std::string text = std::format(
        "N64 controller (press_input, port 1 to 4):\n"
        "  buttons: {}\n"
        "  stick: x and y from -1 to 1 (right and up positive); 1 is RMG-Input's full stick (85), inside its "
        "octagonal gate (69 on the diagonals).\n"
        "The agent's controller is added to the input plugin's and the VR controllers' (buttons added, its stick "
        "replacing theirs) and plugs the controller in while a step holds it. Steps last whole VIs (60 per second "
        "NTSC, 50 PAL); a game reads input once per frame, every 2 or 3 VIs at 20 to 30 fps, so hold a press for "
        "4 VIs or more, and put a wait between two presses of the same button.",
        names);
    const int vr_port = RunOnUiThread<int>([] { return CoreSettingsGetIntValue(SettingsID::VR_ControllerPort); });
    if (vr_port > 0)
    {
        text += std::format("\nThe VR controllers play controller {} ([VR] ControllerPort); set_vr_controls holds "
                            "their inputs.",
                            vr_port);
    }
    return ToolResult::Text(text);
}
} // namespace

void ClearAgentInputs()
{
    if (CoreHasAgent())
    {
        for (int port = 1; port <= 4; port++)
        {
            CoreAgentSetPad(port, false, 0);
        }
    }
}

void RegisterInputTools(ToolRegistry& registry)
{
    registry.Add({.name = "list_input_controls",
                  .title = "List the N64 controller's controls",
                  .description = "The N64 buttons and stick with the names press_input takes, and how input "
                                 "timing works.",
                  .input_schema = Schema().Build(),
                  .read_only = true,
                  .idempotent = true,
                  .handler = ListInputControls});

    const picojson::object stick_schema = Schema()
                                              .Number("x", "-1 (left) to 1 (right).")
                                              .Number("y", "-1 (down) to 1 (up).")
                                              .Build();
    const picojson::object step_schema =
        Schema()
            .StringArray("press", "Buttons held during the step, e.g. [\"A\"] or [\"Start\"], [\"C-Up\", \"Z\"].")
            .Object("stick", "The stick held at a position.", stick_schema)
            .Integer("frames",
                     "VIs the step lasts (default 6 with input, 10 for a wait). A game reads input once per "
                     "frame (every 2 or 3 VIs): hold 4 or more.",
                     1, MAX_STEP_VIS)
            .Build();

    registry.Add({.name = "press_input",
                  .title = "Press N64 controller input",
                  .description = "Plays a sequence of input on an N64 controller to navigate menus or move: each "
                                 "step holds its buttons and stick for some VIs; a step with only frames is a "
                                 "wait with everything released. Between two presses of the same button, add a "
                                 "wait step, or the game sees one long press. Runs emulation for the duration "
                                 "(paused: resumes, then pauses again), releases everything at the end, waits "
                                 "settle_frames and takes a screenshot (both eyes in a VR session). The user's "
                                 "own controller keeps working for the other buttons.",
                  .input_schema = Schema()
                                      .ArrayOf("steps", "1 to 64 steps.", step_schema)
                                      .Integer("port", "N64 controller, 1 to 4 (default 1).", 1, 4)
                                      .Integer("settle_frames", "VIs after the last step, before the screenshot "
                                                                "(default 10).",
                                               0, 600)
                                      .Boolean("screenshot", "Screenshot at the end (default true).")
                                      .String("eyes", "The screenshot: auto (default: both eyes in a VR session), "
                                                      "desktop, left, right or both.",
                                              {"auto", "desktop", "left", "right", "both"})
                                      .Integer("max_width", "Screenshot width per picture (default 480).", 64, 1280)
                                      .Required({"steps"})
                                      .Build(),
                  .handler = PressInput});
}
} // namespace Agent
