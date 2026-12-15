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
#ifndef AGENT_TOOLHELPERS_HPP
#define AGENT_TOOLHELPERS_HPP

// Helpers shared by the tool groups (Tools/*.cpp).

#include <chrono>
#include <condition_variable>
#include <exception>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <regex>
#include <string>
#include <string_view>
#include <vector>

#include "Common.hpp"
#include "EmuThread.hpp"
#include "ToolRegistry.hpp"

struct CoreAgentVRInfo;

namespace Agent
{
using namespace std::chrono_literals;

constexpr auto EMU_JOB_TIMEOUT = 5s;
constexpr auto FRAME_STEP_TIMEOUT = 3s;

// Throw ToolError with a message the agent can act on.
// The core has the agent functions (a core without them runs, but most tools cannot work).
void RequireAgentCore();
// A game runs (or is paused).
void RequireGame();

bool IsGameRunning();
bool IsPaused();

struct Counters
{
    u64 vis = 0;
    u64 frames = 0;
};
Counters GetCounters();

// Polls `predicate` until it is true. False on timeout or when the server stops.
bool WaitUntil(const std::function<bool()>& predicate, std::chrono::milliseconds timeout,
               std::chrono::milliseconds poll = 5ms);
// The same for a wait on the running game: it marks the call as one that runs emulation
// (MarkCallRunsEmulation), and is also false when the call is cancelled.
bool WaitForEmulation(const std::function<bool()>& predicate, std::chrono::milliseconds timeout,
                      std::chrono::milliseconds poll = 2ms);

// Runs `job` on the emulation thread (EmuThread) and returns its result. Throws ToolError when no
// tick ran it in time.
[[noreturn]] void ThrowEmuThreadTimeout(std::chrono::milliseconds timeout);
template <typename T>
T RunOnEmuThread(std::function<T()> job, std::chrono::milliseconds timeout = EMU_JOB_TIMEOUT,
                 EmuThread::When when = EmuThread::When::AnyTick)
{
    RequireAgentCore();
    std::optional<T> result = EmuThread::Get().Run<T>(std::move(job), timeout, when);
    if (!result)
    {
        ThrowEmuThreadTimeout(timeout);
    }
    return std::move(*result);
}

// Queues `job` on RMG's UI thread (FrontendActions::post). Throws ToolError without a UI.
void PostToUiThread(std::function<void()> job);
// Runs `job` on RMG's UI thread and returns its result, or rethrows what it threw: RMG-Core's
// settings functions are only safe there. Throws ToolError when the UI does not run it in time.
[[noreturn]] void ThrowUiThreadTimeout(std::chrono::milliseconds timeout);
template <typename T>
T RunOnUiThread(std::function<T()> job, std::chrono::milliseconds timeout = EMU_JOB_TIMEOUT)
{
    struct State
    {
        std::mutex mutex;
        std::condition_variable done;
        bool finished = false;
        std::optional<T> result;
        std::exception_ptr error;
    };
    auto state = std::make_shared<State>();
    PostToUiThread([state, job = std::move(job)] {
        std::optional<T> result;
        std::exception_ptr error;
        try
        {
            result.emplace(job());
        }
        catch (...)
        {
            error = std::current_exception();
        }
        {
            std::lock_guard lock(state->mutex);
            state->result = std::move(result);
            state->error = error;
            state->finished = true;
        }
        state->done.notify_all();
    });
    std::unique_lock lock(state->mutex);
    if (!state->done.wait_for(lock, timeout, [&] { return state->finished; }))
    {
        ThrowUiThreadTimeout(timeout);
    }
    if (state->error)
    {
        std::rethrow_exception(state->error);
    }
    return std::move(*state->result);
}

// The VR session in a few lines for get_status (VRTools.cpp); empty without the core's agent VR
// functions.
std::string DescribeVRSession();
// A VR session shows pictures (the simulated headset or a runtime): eye screenshots work.
bool HasVRPictures();
// A game in a VR session (VRTools.cpp). Throws ToolError without one.
CoreAgentVRInfo RequireVRSession();
// After a change of what the eyes see, until the headset shows it (VRTools.cpp): running, waits for
// such a picture; paused with `advance`, steps the frames needed. `settings`: first lets the core
// and the video plugin read the settings again. A sentence for the tool's result.
std::string ShowVRChange(bool advance, bool settings);

// A screenshot (ScreenshotTools.cpp): eyes "auto", "desktop", "left", "right" or "both"; each
// picture at most max_width wide. For press_input's final screenshot too.
ToolResult TakeScreenshot(const std::string& eyes, int max_width, const std::string& caption);

// A case-insensitive ECMAScript regex from a tool argument; nullopt when the pattern is empty. A
// leading "(?i)", which ECMAScript lacks, is accepted. Throws ToolError for a bad pattern.
std::optional<std::regex> MakeToolRegex(std::string_view pattern);

// Pauses and waits until emulation sits in the pause loop.
void PauseEmulation();
void ResumeEmulation();
// Steps `frames` frames the video plugin draws, pausing first. Returns the frames stepped, fewer
// when the call is cancelled; throws ToolError when a step does not finish in time.
u32 AdvanceFrames(u32 frames, std::chrono::milliseconds per_frame_timeout = FRAME_STEP_TIMEOUT);

struct RomInfo
{
    // from the ROM header
    std::string name;
    std::string game_id;
    std::string region;
    // from the ROM database
    std::string good_name;
    std::string md5;
};
std::optional<RomInfo> GetRomInfo();
// For the savestate file names: the MD5, or the header's name when there is none.
std::string GetRomKey();

// The state shown to the agent after most actions: state, game, counters.
std::string DescribeEmulationState();

// ---- RDRAM (MemoryTools.cpp) ----

struct RdramInfo
{
    u32 size = 0;  // bytes: 4 or 8 MB
    u32 entry = 0; // the ROM header's boot address
};
// A game runs and the core has the agent's memory functions. Throws ToolError.
RdramInfo RequireRdram();
// A KSEG0 (0x80000000), KSEG1 (0xA0000000) or physical address of `size` bytes in RDRAM to its
// physical address. Throws ToolError for anything else (TLB-mapped addresses are not translated).
u32 ToPhysical(u32 address, u32 size, const RdramInfo& rdram);
// A word the game could use as a pointer to RDRAM (KSEG0 or KSEG1).
bool IsRdramPointer(u32 value, const RdramInfo& rdram);
// The "address" argument, or the end of the "path" argument ([[8033B1AC]+68]+3C); `how` (may be
// null) gets "[[8033B1AC]+68]+3C = 80345678" for a path. Throws ToolError.
u32 ResolveAddressOrPath(const ToolArgs& args, const RdramInfo& rdram, std::string* how);
// Bytes of RDRAM in the N64's byte order (big-endian), read on the emulation thread.
std::vector<u8> ReadRdram(u32 physical, u32 size);

// A GameShark line such as "8033B21E 0008" (CodeTools.cpp). Throws ToolError.
struct GameSharkCode
{
    u32 address = 0;
    s32 value = 0;
};
GameSharkCode ParseGameSharkLine(std::string_view line);

// A count of the draws of one game frame from a capture (ElementTools.cpp); nullopt outside a VR
// session or without the video plugin's agent functions, with the reason in `why`.
std::optional<u32> CountDrawsOfOneFrame(std::string* why);

// Loads the agent savestate `label` (EmulationTools.cpp); paused, one frame is stepped. Throws
// ToolError when it does not exist or does not load.
void LoadAgentState(const std::string& label);
// Whether the agent savestate `label` exists for this game.
bool HasAgentState(const std::string& label);

// PNG of top-down RGB rows, scaled down to at most `max_width` pixels wide. Throws ToolError.
std::vector<u8> EncodePng(const std::vector<u8>& rgb, int width, int height, int max_width, int* out_width,
                          int* out_height);
} // namespace Agent

#endif // AGENT_TOOLHELPERS_HPP
