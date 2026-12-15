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
#include "ToolHelpers.hpp"
#include "CallGate.hpp"
#include "Server.hpp"

#include <RMG-Core/Agent.hpp>
#include <RMG-Core/Emulation.hpp>
#include <RMG-Core/Error.hpp>
#include <RMG-Core/RomHeader.hpp>
#include <RMG-Core/RomSettings.hpp>

#include <QBuffer>
#include <QImage>

#include <format>
#include <thread>

namespace Agent
{
void RequireAgentCore()
{
    if (!CoreHasAgent())
    {
        throw ToolError("This mupen64plus core has no agent functions (Agent_SetTick): the tool needs the core "
                        "built with RMG-VR.");
    }
    if (!EmuThread::Get().IsInstalled())
    {
        throw ToolError("The agent server is not attached to the core: ask the user to turn the Agent Server "
                        "off and on again in Settings > VR.");
    }
}

bool IsGameRunning()
{
    return CoreIsEmulationRunning() || CoreIsEmulationPaused();
}

bool IsPaused()
{
    return CoreIsEmulationPaused();
}

void PostToUiThread(std::function<void()> job)
{
    const Server::FrontendActions actions = Server::Get().GetFrontendActions();
    if (!actions.post)
    {
        throw ToolError("RMG's window is not there to run this (RMG is closing).");
    }
    actions.post(std::move(job));
}

void ThrowUiThreadTimeout(std::chrono::milliseconds timeout)
{
    throw ToolError(std::format("RMG's window did not respond within {} ms (a dialog may be busy): try again.",
                                timeout.count()));
}

void RequireGame()
{
    if (!IsGameRunning())
    {
        throw ToolError("No game is running. Start one with boot_game (the ROM started last, or a path), or ask "
                        "the user to start it, then call the tool again.");
    }
}

Counters GetCounters()
{
    Counters counters;
    CoreAgentGetCounters(counters.vis, counters.frames);
    return counters;
}

bool WaitUntil(const std::function<bool()>& predicate, std::chrono::milliseconds timeout,
               std::chrono::milliseconds poll)
{
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (!predicate())
    {
        if (Server::Get().IsStopping() || std::chrono::steady_clock::now() >= deadline)
        {
            return false;
        }
        std::this_thread::sleep_for(poll);
    }
    return true;
}

bool WaitForEmulation(const std::function<bool()>& predicate, std::chrono::milliseconds timeout,
                      std::chrono::milliseconds poll)
{
    MarkCallRunsEmulation();
    RequireNotStopped("This");
    // a breakpoint may stop the game meanwhile: the wait would never end
    bool stopped = false;
    const bool done = WaitUntil(
                          [&] {
                              if (IsCallCancelled())
                              {
                                  return true;
                              }
                              if (IsStoppedByDebugger())
                              {
                                  stopped = true;
                                  return true;
                              }
                              return predicate();
                          },
                          timeout, poll) &&
                      !IsCallCancelled();
    if (stopped)
    {
        throw ToolError("A breakpoint stopped the game meanwhile. " + DescribeDebugStop() +
                        " continue lets it go on; remove_breakpoint all=true ends the debugging.");
    }
    return done;
}

void ThrowEmuThreadTimeout(std::chrono::milliseconds timeout)
{
    if (!IsGameRunning())
    {
        throw ToolError("Emulation stopped before the request ran.");
    }
    if (Server::Get().IsStopping())
    {
        throw ToolError("The agent server is shutting down.");
    }
    if (const std::string stuck = DescribeStuckEmulation(); !stuck.empty())
    {
        throw ToolError(std::format("The emulation thread did not run the request within {} ms. {}", timeout.count(),
                                    stuck));
    }
    throw ToolError(std::format("The emulation thread did not run the request within {} ms: the game may be "
                                "loading, or emulation is stuck (get_status shows when it last ran).",
                                timeout.count()));
}

std::optional<std::regex> MakeToolRegex(std::string_view pattern)
{
    if (pattern.starts_with("(?i)"))
    {
        pattern.remove_prefix(4);
    }
    if (pattern.empty())
    {
        return std::nullopt;
    }
    try
    {
        return std::regex(pattern.begin(), pattern.end(), std::regex::ECMAScript | std::regex::icase);
    }
    catch (const std::regex_error& e)
    {
        throw ToolError(std::format("Invalid regex (ECMAScript syntax, case is ignored): {}", e.what()));
    }
}

void PauseEmulation()
{
    RequireGame();
    if (IsPaused())
    {
        return;
    }
    // the core pauses at a VI, which a game stopped by the debugger never reaches
    RequireNotStopped("Pausing");
    EmuThread& thread = EmuThread::Get();
    const u64 ticks = thread.GetPausedTicks();
    if (!CorePauseEmulation())
    {
        throw ToolError("Emulation did not pause: " + CoreGetError());
    }
    // the core pauses at the next VI
    if (thread.IsInstalled() &&
        !WaitUntil([&] { return thread.GetPausedTicks() > ticks || !IsGameRunning(); }, 5s, 1ms))
    {
        if (const std::string stuck = DescribeStuckEmulation(); !stuck.empty())
        {
            throw ToolError("Emulation did not reach the pause loop within 5 s. " + stuck);
        }
        throw ToolError("Emulation did not reach the pause loop within 5 s: the emulated machine may be stuck "
                        "(no vertical interrupt). stop_game recovers it.");
    }
}

void ResumeEmulation()
{
    RequireGame();
    if (!IsPaused())
    {
        return;
    }
    if (!CoreResumeEmulation())
    {
        throw ToolError("Emulation did not resume: " + CoreGetError());
    }
}

u32 AdvanceFrames(u32 frames, std::chrono::milliseconds per_frame_timeout)
{
    RequireAgentCore();
    PauseEmulation();
    // one step is quick; more let the game run for a while
    if (frames > 1)
    {
        MarkCallRunsEmulation();
    }
    EmuThread& thread = EmuThread::Get();
    for (u32 i = 0; i < frames; ++i)
    {
        if (IsCallCancelled())
        {
            return i;
        }
        const u64 frames_before = GetCounters().frames;
        if (!CoreAdvanceFrame())
        {
            throw ToolError("The frame step failed: " + CoreGetError());
        }
        // the core pauses after the video plugin's next frame, at the VI that follows
        bool drawn = false;
        u64 ticks = 0;
        const bool done = WaitUntil(
            [&] {
                if (!IsGameRunning())
                {
                    return true;
                }
                if (!drawn)
                {
                    if (GetCounters().frames <= frames_before)
                    {
                        return false;
                    }
                    drawn = true;
                    ticks = thread.GetPausedTicks();
                    return false;
                }
                return thread.GetPausedTicks() > ticks;
            },
            per_frame_timeout, 1ms);
        if (!IsGameRunning())
        {
            throw ToolError("Emulation stopped during the frame step.");
        }
        if (!done)
        {
            // also ends the frame advance, which would pause the game later
            CorePauseEmulation();
            throw ToolError(std::format("Frame {} of {} did not finish within {} ms (the game may be loading or "
                                        "not drawing); emulation was paused again.",
                                        i + 1, frames, per_frame_timeout.count()));
        }
    }
    return frames;
}

std::optional<RomInfo> GetRomInfo()
{
    if (!IsGameRunning())
    {
        return std::nullopt;
    }
    CoreRomHeader header;
    CoreRomSettings settings;
    if (!CoreGetCurrentRomHeader(header))
    {
        return std::nullopt;
    }
    RomInfo info;
    info.name = header.Name;
    info.game_id = header.GameID;
    info.region = header.Region;
    if (CoreGetCurrentRomSettings(settings))
    {
        info.good_name = settings.GoodName;
        info.md5 = settings.MD5;
    }
    return info;
}

std::string GetRomKey()
{
    const std::optional<RomInfo> info = GetRomInfo();
    if (!info)
    {
        throw ToolError("No game is running.");
    }
    std::string key = !info->md5.empty() ? info->md5 : info->name;
    std::string result;
    for (const char c : key)
    {
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_')
        {
            result += c;
        }
    }
    if (result.empty())
    {
        result = "unknown";
    }
    return result;
}

std::string DescribeEmulationState()
{
    const bool running = CoreIsEmulationRunning();
    const bool paused = CoreIsEmulationPaused();
    if (!running && !paused)
    {
        return "Emulation: stopped.";
    }
    std::string text = std::format("Emulation: {}.", paused ? "paused" : "running");
    if (const std::optional<RomInfo> info = GetRomInfo())
    {
        text += std::format(" Game \"{}\"", !info->good_name.empty() ? info->good_name : info->name);
        if (!info->game_id.empty())
        {
            text += std::format(" ({} {})", info->game_id, info->region);
        }
        text += ".";
    }
    if (CoreHasAgent())
    {
        const Counters counters = GetCounters();
        text += std::format(" VIs {}, frames {}.", counters.vis, counters.frames);
    }
    if (const std::string stop = DescribeDebugStop(); !stop.empty())
    {
        text += " " + stop;
    }
    if (const std::string stuck = DescribeStuckEmulation(); !stuck.empty())
    {
        text += " " + stuck;
    }
    return text;
}

std::string DescribeStuckEmulation()
{
    EmuThread& thread = EmuThread::Get();
    if (!thread.IsInstalled() || !IsGameRunning())
    {
        return {};
    }
    const auto last = thread.GetLastTickTime();
    if (last.time_since_epoch().count() == 0)
    {
        return {};
    }
    const auto age = std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now() - last);
    if (age < 5s)
    {
        return {};
    }
    return std::format("The emulation thread has not ticked for {} s (it ticks at every VI, paused or not): it is "
                       "busy or stuck inside the emulator. If that lasts, a common cause is the RSP plugin running "
                       "a broken task forever (the LLE RSP that the HLE plugin hands unknown tasks to), which a bad "
                       "patch or memory write can cause: stop_game and quit_rmg cannot end that, and the user has "
                       "to close RMG (with the Task Manager if it does not close). Tell the user.",
                       age.count());
}

std::vector<u8> EncodePng(const std::vector<u8>& rgb, int width, int height, int max_width, int* out_width,
                          int* out_height)
{
    if (width <= 0 || height <= 0 || rgb.size() < static_cast<size_t>(width) * height * 3)
    {
        throw ToolError("The picture is empty.");
    }
    QImage image(rgb.data(), width, height, width * 3, QImage::Format_RGB888);
    if (max_width > 0 && width > max_width)
    {
        image = image.scaledToWidth(max_width, Qt::SmoothTransformation);
    }
    QByteArray bytes;
    QBuffer buffer(&bytes);
    buffer.open(QIODevice::WriteOnly);
    if (!image.save(&buffer, "PNG"))
    {
        throw ToolError("PNG encoding failed.");
    }
    *out_width = image.width();
    *out_height = image.height();
    return std::vector<u8>(bytes.begin(), bytes.end());
}
} // namespace Agent
