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

// Emulation control: status, pause/resume/frame advance, savestates, speed, and the game's
// lifecycle (boot, stop, restart, reset, quit).

#include "../LogBuffer.hpp"
#include "../Server.hpp"
#include "../ToolHelpers.hpp"

#include <RMG-Core/Agent.hpp>
#include <RMG-Core/Directories.hpp>
#include <RMG-Core/Emulation.hpp>
#include <RMG-Core/Error.hpp>
#include <RMG-Core/SaveState.hpp>
#include <RMG-Core/SpeedFactor.hpp>
#include <RMG-Core/SpeedLimiter.hpp>

#include <QFileInfo>
#include <QString>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <format>

namespace Agent
{
namespace
{
// CoreStateCallbackType
constexpr int STATE_LOADED = 10;
constexpr int STATE_SAVED = 11;
// mupen64plus slots
constexpr int FIRST_SLOT = 0;
constexpr int LAST_SLOT = 9;

const char* VRStateName(int state)
{
    switch (state)
    {
    case -1:
        return "the core has no VR";
    case 0:
        return "off (Play in a VR headset is off in Settings > VR)";
    case 1:
        return "on, but no session (no headset or OpenXR runtime, or the game has not started it)";
    case 2:
        return "session idle (headset asleep, or the app in the background)";
    case 3:
        return "session running, frames not shown";
    case 4:
        return "session visible in the headset";
    case 5:
        return "session focused in the headset";
    case 6:
        return "session lost";
    default:
        return "unknown";
    }
}

std::string FormatAge(std::chrono::steady_clock::time_point time)
{
    if (time.time_since_epoch().count() == 0)
    {
        return "never";
    }
    const auto age = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - time);
    return std::format("{} ms ago", age.count());
}

ToolResult GetStatus(const ToolArgs&)
{
    std::string text = DescribeEmulationState();
    picojson::object structured;
    const bool game = IsGameRunning();
    structured["running"] = JsonBool(game);
    structured["paused"] = JsonBool(IsPaused());

    if (game)
    {
        if (const std::optional<RomInfo> info = GetRomInfo())
        {
            text += std::format("\nROM: \"{}\", header name \"{}\", MD5 {}.", info->good_name, info->name,
                                info->md5.empty() ? "unknown" : info->md5);
            structured["good_name"] = JsonString(info->good_name);
            structured["rom_name"] = JsonString(info->name);
            structured["game_id"] = JsonString(info->game_id);
            structured["md5"] = JsonString(info->md5);
        }
        const int speed = CoreGetSpeedFactor();
        const bool limiter = CoreIsSpeedLimiterEnabled();
        text += std::format("\nSpeed factor {}%, speed limiter {}.", speed, limiter ? "on" : "off (turbo)");
        structured["speed_factor"] = JsonNumber(speed);
        structured["speed_limiter"] = JsonBool(limiter);
        if (EmuThread::Get().IsInstalled())
        {
            text += " The emulation thread last ticked " + FormatAge(EmuThread::Get().GetLastTickTime()) + ".";
        }
        if (const std::string cpu = DescribeCpu(); !cpu.empty())
        {
            text += "\n" + cpu;
            structured["cpu_emulator"] = JsonNumber(CoreAgentGetCpuEmulator());
        }
    }

    const int vr_state = CoreGetVRState();
    if (const std::string vr = DescribeVRSession(); !vr.empty())
    {
        text += "\n" + vr;
    }
    else
    {
        text += std::format("\nVR: {}.", VRStateName(vr_state));
    }
    structured["vr_state"] = JsonNumber(vr_state);

    if (CoreHasAgent())
    {
        const Counters counters = GetCounters();
        structured["vis"] = JsonNumber(static_cast<double>(counters.vis));
        structured["frames"] = JsonNumber(static_cast<double>(counters.frames));
    }
    else
    {
        text += "\nThis core has no agent functions: emulation tools (frame steps, screenshots...) do not work.";
    }

    Server& server = Server::Get();
    const std::string last_rom = server.GetLastRomPath();
    if (!last_rom.empty())
    {
        text += "\nROM started last (boot_game, restart_game): " + last_rom;
    }
    if (const auto running = server.GetCallGate().GetRunning())
    {
        text += std::format("\nTool call running: {} for {:.1f} s{}{}.", running->tool, running->seconds,
                            running->runs_emulation ? ", letting emulation run" : "",
                            running->cancel_requested ? ", asked to stop" : "");
        picojson::object call;
        call["tool"] = JsonString(running->tool);
        call["seconds"] = JsonNumber(running->seconds);
        call["runs_emulation"] = JsonBool(running->runs_emulation);
        call["cancel_requested"] = JsonBool(running->cancel_requested);
        structured["running_call"] = picojson::value(std::move(call));
    }
    return ToolResult::Text(std::move(text)).SetStructured(std::move(structured));
}

ToolResult CancelTool(const ToolArgs&)
{
    CallGate& gate = Server::Get().GetCallGate();
    const std::optional<CallGate::RunningCall> running = gate.GetRunning();
    if (!running || !gate.Cancel())
    {
        return ToolResult::Text("No tool call is running.");
    }
    return ToolResult::Text(std::format(
        "Asked {} (running for {:.1f} s) to stop. A call that lets emulation run (frame steps, boots) ends at its "
        "next check, within milliseconds, and returns what it has with a note; a quick call finishes anyway. If "
        "get_status still shows it a few seconds from now, it is stuck: stop_game, or quit_rmg.",
        running->tool, running->seconds));
}

ToolResult Pause(const ToolArgs&)
{
    PauseEmulation();
    return ToolResult::Text(DescribeEmulationState());
}

ToolResult Resume(const ToolArgs&)
{
    ResumeEmulation();
    return ToolResult::Text(DescribeEmulationState());
}

ToolResult AdvanceFramesTool(const ToolArgs& args)
{
    const u32 frames = static_cast<u32>(std::clamp<s64>(args.GetInt("frames", 1), 1, 600));
    const auto timeout =
        std::chrono::milliseconds(std::clamp<s64>(args.GetInt("timeout_ms_per_frame", 3000), 100, 30000));
    const u32 advanced = AdvanceFrames(frames, timeout);
    std::string text = std::format("Advanced {} frame(s); emulation is paused. ", advanced);
    if (advanced < frames)
    {
        text += std::format("The call was cancelled after {} of {} frames. ", advanced, frames);
    }
    return ToolResult::Text(text + DescribeEmulationState());
}

// ---- Savestates ----

std::filesystem::path AgentStateDirectory()
{
    return CoreGetSaveStateDirectory() / "agent";
}

std::string SanitizeLabel(const std::string& label)
{
    std::string result;
    for (const char c : label)
    {
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_')
        {
            result += c;
        }
    }
    if (result.empty() || result.size() > 40 || result.size() != label.size())
    {
        throw ToolError("A savestate label is 1 to 40 letters, digits, '-' or '_'.");
    }
    return result;
}

// <save state directory>/agent/<MD5>-<label>.st
std::filesystem::path AgentStatePath(const std::string& label)
{
    return AgentStateDirectory() / (GetRomKey() + "-" + SanitizeLabel(label) + ".st");
}

// for messages: the save state directory is relative in a portable install
std::string ShowPath(const std::filesystem::path& path)
{
    std::error_code error;
    const std::filesystem::path absolute = std::filesystem::absolute(path, error);
    return (error ? path : absolute).string();
}

std::filesystem::path SlotPath(s64 slot)
{
    if (slot < FIRST_SLOT || slot > LAST_SLOT)
    {
        throw ToolError("slot must be 0 to 9.");
    }
    std::filesystem::path path;
    if (!CoreGetSaveStatePath(static_cast<int>(slot), path))
    {
        throw ToolError("RMG did not give the slot's file: " + CoreGetError());
    }
    return path;
}

std::chrono::milliseconds StateTimeout(const ToolArgs& args)
{
    return std::chrono::milliseconds(std::clamp<s64>(args.GetInt("timeout_ms", 30000), 1000, 120000));
}

// Starts a savestate save or load and waits until the core reports it done. The core runs them
// while emulation runs: paused, one frame is stepped (and emulation stays paused).
bool RunStateCommand(int type, const std::function<bool()>& command, std::chrono::milliseconds timeout,
                     bool* stepped)
{
    RequireGame();
    // the core takes savestates at the end of an interrupt, which a stopped game never reaches
    RequireNotStopped(type == STATE_SAVED ? "A savestate save" : "A savestate load");
    const bool paused = IsPaused();
    if (paused)
    {
        RequireAgentCore();
    }
    *stepped = false;
    bool started = false;
    std::string start_error;
    bool timed_out = false;
    const std::optional<bool> result = Server::Get().RunStateJob(
        type,
        [&] {
            started = command();
            if (!started)
            {
                start_error = CoreGetError();
                return false;
            }
            if (paused)
            {
                AdvanceFrames(1, std::min<std::chrono::milliseconds>(timeout, 10s));
                *stepped = true;
            }
            return true;
        },
        timeout, &timed_out);
    if (!started)
    {
        throw ToolError("The core refused the savestate request: " + start_error);
    }
    if (!result)
    {
        throw ToolError(std::format("The core did not report the savestate {} within {} ms (see read_log).",
                                    type == STATE_SAVED ? "save" : "load", timeout.count()));
    }
    return *result;
}

ToolResult SaveStateTool(const ToolArgs& args)
{
    RequireGame();
    std::filesystem::path path;
    std::string what;
    if (args.Has("label"))
    {
        const std::string label = args.RequireString("label");
        path = AgentStatePath(label);
        what = std::format("the agent savestate \"{}\"", label);
        std::error_code error;
        std::filesystem::create_directories(path.parent_path(), error);
        if (error)
        {
            throw ToolError(std::format("Cannot create {}: {}", ShowPath(path.parent_path()), error.message()));
        }
    }
    else if (args.Has("slot"))
    {
        const s64 slot = args.GetInt("slot", -1);
        if (!args.GetBool("overwrite_user_slot", false))
        {
            throw ToolError(std::format("Slot {} belongs to the user. Use a label for agent savestates, or pass "
                                        "overwrite_user_slot=true if the user asked for it.",
                                        slot));
        }
        path = SlotPath(slot);
        what = std::format("slot {}", slot);
    }
    else
    {
        throw ToolError("Give a \"label\" (agent savestate, recommended) or a \"slot\" (0-9).");
    }

    bool stepped = false;
    if (!RunStateCommand(
            STATE_SAVED, [&] { return CoreSaveState(path); }, StateTimeout(args), &stepped))
    {
        throw ToolError(std::format("The core could not write {} ({}); see read_log.", what, ShowPath(path)));
    }
    LogBuffer::Get().AddServerLine("saved " + ShowPath(path));
    return ToolResult::Text(std::format("Saved {} ({}).{}", what, ShowPath(path),
                                        stepped ? " Emulation was paused: one frame was stepped to save it." : ""));
}

ToolResult LoadStateTool(const ToolArgs& args)
{
    RequireGame();
    std::filesystem::path path;
    std::string what;
    if (args.Has("label"))
    {
        const std::string label = args.RequireString("label");
        path = AgentStatePath(label);
        what = std::format("the agent savestate \"{}\"", label);
    }
    else if (args.Has("slot"))
    {
        const s64 slot = args.GetInt("slot", -1);
        path = SlotPath(slot);
        what = std::format("slot {}", slot);
    }
    else
    {
        throw ToolError("Give a \"label\" or a \"slot\" (0-9).");
    }
    std::error_code error;
    if (!std::filesystem::exists(path, error))
    {
        throw ToolError(std::format("Nothing to load: {} does not exist for this game ({}). list_states shows what "
                                    "there is.",
                                    what, ShowPath(path)));
    }

    bool stepped = false;
    if (!RunStateCommand(
            STATE_LOADED, [&] { return CoreLoadSaveState(path); }, StateTimeout(args), &stepped))
    {
        throw ToolError(std::format("The core could not load {} (another core version, or another ROM?); see "
                                    "read_log.",
                                    what));
    }
    LogBuffer::Get().AddServerLine("loaded " + ShowPath(path));
    return ToolResult::Text(std::format("Loaded {}.{} {}", what,
                                        stepped ? " Emulation was paused: one frame was stepped to load it, and "
                                                  "it is paused on that frame."
                                                : "",
                                        DescribeEmulationState()));
}

std::string FormatFileTime(const std::filesystem::path& path)
{
    std::error_code error;
    const auto time = std::filesystem::last_write_time(path, error);
    if (error)
    {
        return "";
    }
    const auto system_time = std::chrono::clock_cast<std::chrono::system_clock>(time);
    return std::format("{:%Y-%m-%d %H:%M}", std::chrono::floor<std::chrono::minutes>(system_time));
}

ToolResult ListStates(const ToolArgs&)
{
    RequireGame();
    std::string text = "User slots (load only, unless the user asks):\n";
    bool any_slot = false;
    for (int slot = FIRST_SLOT; slot <= LAST_SLOT; ++slot)
    {
        std::filesystem::path path;
        std::error_code error;
        if (CoreGetSaveStatePath(slot, path) && std::filesystem::exists(path, error))
        {
            text += std::format("  {}: saved {} UTC\n", slot, FormatFileTime(path));
            any_slot = true;
        }
    }
    if (!any_slot)
    {
        text += "  (none)\n";
    }

    text += "Agent savestates (labels):\n";
    const std::string prefix = GetRomKey() + "-";
    bool any = false;
    std::error_code error;
    for (const auto& entry : std::filesystem::directory_iterator(AgentStateDirectory(), error))
    {
        const std::string name = entry.path().filename().string();
        if (!name.starts_with(prefix) || !name.ends_with(".st"))
        {
            continue;
        }
        text += std::format("  {}: saved {} UTC\n", name.substr(prefix.size(), name.size() - prefix.size() - 3),
                            FormatFileTime(entry.path()));
        any = true;
    }
    if (!any)
    {
        text += "  (none)\n";
    }
    return ToolResult::Text(std::move(text));
}

ToolResult SetSpeed(const ToolArgs& args)
{
    RequireGame();
    const bool turbo = args.GetBool("turbo", false);
    const int percent = static_cast<int>(std::clamp<s64>(args.GetInt("speed_percent", 100), 10, 300));
    if (!CoreSetSpeedLimiterState(!turbo))
    {
        throw ToolError("The speed limiter did not change: " + CoreGetError());
    }
    if (!CoreSetSpeedFactor(percent))
    {
        throw ToolError("The speed factor did not change: " + CoreGetError());
    }
    return ToolResult::Text(std::format("Turbo {} (speed limiter {}), speed factor {}%. Call set_speed without "
                                        "arguments when the experiment is over.",
                                        turbo ? "on" : "off", turbo ? "off" : "on", percent));
}

// ---- Lifecycle: boot, stop, restart, reset, quit ----

constexpr auto STOP_TIMEOUT = 30s;
constexpr auto BOOT_TIMEOUT = 120s;
// VIs a booted game must run before boot_game returns (it is drawing by then)
constexpr u64 BOOT_SETTLE_VIS = 60;

Server::FrontendActions RequireFrontend()
{
    Server::FrontendActions actions = Server::Get().GetFrontendActions();
    if (!actions.boot || !actions.stop || !actions.quit || !actions.busy)
    {
        throw ToolError("RMG cannot start, stop or close games for the agent right now. Ask the user to do it.");
    }
    return actions;
}

std::chrono::milliseconds TimeoutArg(const ToolArgs& args, std::chrono::milliseconds fallback)
{
    return std::chrono::milliseconds(args.GetInt("timeout_ms", fallback.count()));
}

void StopAndWait(const Server::FrontendActions& actions, std::chrono::milliseconds timeout)
{
    LogBuffer::Get().AddServerLine("stopping emulation");
    MarkCallRunsEmulation();
    actions.stop();
    // RMG's emulation thread ends a little after the core: a new boot needs it gone
    if (!WaitUntil([&] { return !IsGameRunning() && !actions.busy(); }, timeout, 20ms))
    {
        throw ToolError("Emulation did not stop in time: RMG may be stuck or showing a dialog. Ask the user to "
                        "look at its window.");
    }
}

void BootAndWait(const Server::FrontendActions& actions, const std::string& path, std::chrono::milliseconds timeout)
{
    if (!QFileInfo::exists(QString::fromStdString(path)))
    {
        throw ToolError(std::format("{} does not exist.", path));
    }
    LogBuffer::Get().AddServerLine("booting " + path);
    MarkCallRunsEmulation();
    actions.boot(path);
    if (!WaitUntil([&] { return IsGameRunning(); }, timeout, 20ms))
    {
        throw ToolError("The game did not start in time. RMG may be showing a dialog (an error, a missing "
                        "plugin): ask the user to look at its window.");
    }
    // until it has run a second; a game paused meanwhile is left paused
    const u64 start = GetCounters().vis;
    WaitUntil([&] { return !IsGameRunning() || IsPaused() || !CoreHasAgent() ||
                           GetCounters().vis >= start + BOOT_SETTLE_VIS; },
              timeout, 20ms);
}

// stop_game and quit_rmg run alongside other calls, to recover from one that hangs: they ask it
// to stop first, so that it does not wait on a game that is going away.
std::string CancelRunningCall()
{
    CallGate& gate = Server::Get().GetCallGate();
    const std::optional<CallGate::RunningCall> running = gate.GetRunning();
    if (!running || !gate.Cancel())
    {
        return {};
    }
    return std::format(" {} (running for {:.1f} s) was asked to stop first.", running->tool, running->seconds);
}

ToolResult StopGame(const ToolArgs& args)
{
    const Server::FrontendActions actions = RequireFrontend();
    if (!IsGameRunning() && !actions.busy())
    {
        return ToolResult::Text("No game is running.");
    }
    const std::string cancelled = CancelRunningCall();
    StopAndWait(actions, TimeoutArg(args, STOP_TIMEOUT));
    return ToolResult::Text("Emulation stopped." + cancelled +
                            " The agent server keeps running; boot_game or restart_game starts a game again.");
}

ToolResult BootGame(const ToolArgs& args)
{
    const Server::FrontendActions actions = RequireFrontend();
    if (IsGameRunning() || actions.busy())
    {
        throw ToolError("A game is running (or starting, or stopping): call stop_game first, or restart_game to "
                        "start the same ROM again.");
    }
    std::string path = args.GetString("path");
    if (path.empty())
    {
        path = Server::Get().GetLastRomPath();
    }
    if (path.empty())
    {
        throw ToolError("No ROM was started since RMG started: give the \"path\" of the ROM file.");
    }
    BootAndWait(actions, path, TimeoutArg(args, BOOT_TIMEOUT));
    return ToolResult::Text(std::format("Started {}. {}", path, DescribeEmulationState()));
}

ToolResult RestartGame(const ToolArgs& args)
{
    if (!IsGameRunning())
    {
        throw ToolError("No game is running: boot_game starts the ROM started last.");
    }
    const Server::FrontendActions actions = RequireFrontend();
    const std::string path = Server::Get().GetLastRomPath();
    if (path.empty())
    {
        throw ToolError("RMG did not record the running ROM's file: stop it with stop_game and boot it with a "
                        "path.");
    }
    const auto timeout = TimeoutArg(args, BOOT_TIMEOUT);
    StopAndWait(actions, std::min<std::chrono::milliseconds>(timeout, STOP_TIMEOUT));
    BootAndWait(actions, path, timeout);
    return ToolResult::Text(std::format("Restarted {}. {}", path, DescribeEmulationState()));
}

ToolResult ResetGame(const ToolArgs& args)
{
    RequireGame();
    if (IsPaused())
    {
        throw ToolError("Emulation is paused, and RMG resets only a running game: resume first (then pause "
                        "again if needed).");
    }
    const bool hard = args.GetBool("hard", false);
    if (!CoreResetEmulation(hard))
    {
        throw ToolError("The reset failed: " + CoreGetError());
    }
    return ToolResult::Text(hard ? "Hard reset: the console was turned off and on again."
                                 : "Pressed the console's Reset button: the game resets as it would on the console.");
}

ToolResult QuitRMG(const ToolArgs&)
{
    const Server::FrontendActions actions = RequireFrontend();
    const std::string cancelled = CancelRunningCall();
    actions.quit();
    return ToolResult::Text("RMG is closing: emulation stops first, and the agent server stops with RMG." +
                            cancelled);
}
} // namespace

bool HasAgentState(const std::string& label)
{
    std::error_code error;
    return std::filesystem::exists(AgentStatePath(label), error);
}

void LoadAgentState(const std::string& label)
{
    if (!HasAgentState(label))
    {
        throw ToolError(std::format("There is no agent savestate \"{}\" for this game: make one with save_state "
                                    "label={} first.",
                                    label, label));
    }
    const std::filesystem::path path = AgentStatePath(label);
    bool stepped = false;
    if (!RunStateCommand(
            STATE_LOADED, [&] { return CoreLoadSaveState(path); }, 30s, &stepped))
    {
        throw ToolError(std::format("The core could not load the agent savestate \"{}\"; see read_log.", label));
    }
    LogBuffer::Get().AddServerLine("loaded " + ShowPath(path));
}

void SaveAgentState(const std::string& label)
{
    const std::filesystem::path path = AgentStatePath(label);
    std::error_code error;
    std::filesystem::create_directories(path.parent_path(), error);
    if (error)
    {
        throw ToolError(std::format("Cannot create {}: {}", ShowPath(path.parent_path()), error.message()));
    }
    bool stepped = false;
    if (!RunStateCommand(
            STATE_SAVED, [&] { return CoreSaveState(path); }, 30s, &stepped))
    {
        throw ToolError(std::format("The core could not write the agent savestate \"{}\"; see read_log.", label));
    }
    LogBuffer::Get().AddServerLine("saved " + ShowPath(path));
}

void SaveStateFile(const std::filesystem::path& path)
{
    std::error_code error;
    std::filesystem::create_directories(path.parent_path(), error);
    bool stepped = false;
    if (!RunStateCommand(
            STATE_SAVED, [&] { return CoreSaveState(path); }, 30s, &stepped))
    {
        throw ToolError(std::format("The core could not write the savestate {}; see read_log.", ShowPath(path)));
    }
    LogBuffer::Get().AddServerLine("saved " + ShowPath(path));
}

void LoadStateFile(const std::filesystem::path& path)
{
    std::error_code error;
    if (!std::filesystem::exists(path, error))
    {
        throw ToolError(std::format("There is no savestate {}.", ShowPath(path)));
    }
    bool stepped = false;
    if (!RunStateCommand(
            STATE_LOADED, [&] { return CoreLoadSaveState(path); }, 30s, &stepped))
    {
        throw ToolError(std::format("The core could not load the savestate {}; see read_log.", ShowPath(path)));
    }
    LogBuffer::Get().AddServerLine("loaded " + ShowPath(path));
}

void RegisterEmulationTools(ToolRegistry& registry)
{
    registry.Add({.name = "get_status",
                  .title = "Emulation status",
                  .description = "Emulation state, running ROM (name, MD5), speed, VR session state, frame "
                                 "counters, the ROM started last, and the tool call in progress. Works without a "
                                 "game, and while another call runs.",
                  .input_schema = Schema().Build(),
                  .read_only = true,
                  .idempotent = true,
                  .anytime = true,
                  .handler = GetStatus});

    registry.Add({.name = "cancel_tool",
                  .title = "Cancel the running call",
                  .description = "Asks the tool call in progress to stop: frame steps and boots end at their next "
                                 "check and return what they have, with a note. For a call that takes longer than "
                                 "planned, or was sent by mistake. Works while another call runs (that is its "
                                 "point); get_status shows the running call.",
                  .input_schema = Schema().Build(),
                  .idempotent = true,
                  .anytime = true,
                  .handler = CancelTool});

    registry.Add({.name = "pause",
                  .title = "Pause emulation",
                  .description = "Pauses emulation (at the next vertical interrupt) and waits until it is paused. "
                                 "In a VR session the headset keeps showing the paused frame; screenshots still "
                                 "work.",
                  .input_schema = Schema().Build(),
                  .idempotent = true,
                  .handler = Pause});

    registry.Add({.name = "resume",
                  .title = "Resume emulation",
                  .description = "Resumes emulation.",
                  .input_schema = Schema().Build(),
                  .idempotent = true,
                  .handler = Resume});

    registry.Add({.name = "advance_frames",
                  .title = "Advance frames",
                  .description = "Pauses (if needed), then steps the given number of frames (each one ends when "
                                 "the video plugin has drawn a frame) and stays paused. Use after changing a "
                                 "setting while paused, so the next frame is drawn with it.",
                  .input_schema = Schema()
                                      .Integer("frames", "Frames to step (default 1).", 1, 600)
                                      .Integer("timeout_ms_per_frame",
                                               "Give up when one frame takes longer (default 3000).", 100, 30000)
                                      .Build(),
                  .handler = AdvanceFramesTool});

    registry.Add({.name = "save_state",
                  .title = "Save a savestate",
                  .description = "Saves an agent savestate under a label (<save state directory>/agent/"
                                 "<MD5>-<label>.st), the reference point for experiments, and waits until it is "
                                 "written. The user's slots 0-9 are only written with overwrite_user_slot=true, "
                                 "when the user asked for it. While paused, one frame is stepped to save.",
                  .input_schema = Schema()
                                      .String("label", "Agent savestate name: letters, digits, '-' or '_'.")
                                      .Integer("slot", "User slot 0-9 instead of a label.", FIRST_SLOT, LAST_SLOT)
                                      .Boolean("overwrite_user_slot", "Required to write a user slot.")
                                      .Integer("timeout_ms", "Default 30000.", 1000, 120000)
                                      .Build(),
                  .handler = SaveStateTool});

    registry.Add({.name = "load_state",
                  .title = "Load a savestate",
                  .description = "Loads an agent savestate (label) or a user slot (0-9) and waits until it is "
                                 "loaded. The pause state is kept: while paused, one frame is stepped to load it, "
                                 "and emulation pauses on that frame.",
                  .input_schema = Schema()
                                      .String("label", "Agent savestate name.")
                                      .Integer("slot", "User slot 0-9.", FIRST_SLOT, LAST_SLOT)
                                      .Integer("timeout_ms", "Default 30000.", 1000, 120000)
                                      .Build(),
                  .handler = LoadStateTool});

    registry.Add({.name = "list_states",
                  .title = "List savestates",
                  .description = "The user's savestate slots for this game and the agent savestates, with the "
                                 "time they were saved.",
                  .input_schema = Schema().Build(),
                  .read_only = true,
                  .idempotent = true,
                  .handler = ListStates});

    registry.Add({.name = "set_speed",
                  .title = "Turbo and speed",
                  .description = "Runs emulation unthrottled (turbo: the speed limiter off) and/or at a speed "
                                 "factor, to make experiments faster. Without arguments: back to normal speed. "
                                 "Put it back afterwards.",
                  .input_schema = Schema()
                                      .Boolean("turbo", "Speed limiter off (default false).")
                                      .Integer("speed_percent", "Speed factor, 10-300 (default 100).", 10, 300)
                                      .Build(),
                  .idempotent = true,
                  .handler = SetSpeed});

    registry.Add({.name = "stop_game",
                  .title = "Stop emulation",
                  .description = "Stops the game as System > Shutdown does and waits until emulation is shut "
                                 "down. The server keeps running. Works while another call runs, which it cancels "
                                 "first: the way out of a call that hangs. Unsaved game progress is lost: make a "
                                 "savestate first when it matters.",
                  .input_schema = Schema().Integer("timeout_ms", "Default 30000.", 1000, 120000).Build(),
                  .destructive = true,
                  .idempotent = true,
                  .anytime = true,
                  .handler = StopGame});

    registry.Add({.name = "boot_game",
                  .title = "Start a game",
                  .description = "Starts a ROM as the ROM browser does, when no game runs, and waits until it "
                                 "runs. Without a path, starts the ROM started last. The game starts from the "
                                 "beginning: load_state afterwards to go back to a savestate.",
                  .input_schema = Schema()
                                      .String("path", "The ROM file. Default: the ROM started last.")
                                      .Integer("timeout_ms", "Default 120000.", 5000, 600000)
                                      .Build(),
                  .handler = BootGame});

    registry.Add({.name = "restart_game",
                  .title = "Restart the game",
                  .description = "Stops the running game (as stop_game) and starts the same ROM again, then waits "
                                 "until it runs: a clean start after a hang, or to apply settings read when a game "
                                 "starts. Load a savestate afterwards to go back where you were.",
                  .input_schema = Schema().Integer("timeout_ms", "Default 120000.", 5000, 600000).Build(),
                  .destructive = true,
                  .handler = RestartGame});

    registry.Add({.name = "reset_game",
                  .title = "Press Reset",
                  .description = "Presses the console's Reset button (soft reset), or with hard=true turns the "
                                 "console off and on. Emulation must be running, not paused.",
                  .input_schema = Schema().Boolean("hard", "Hard reset (default false).").Build(),
                  .destructive = true,
                  .handler = ResetGame});

    registry.Add({.name = "quit_rmg",
                  .title = "Close RMG",
                  .description = "Stops emulation without the confirmation prompt and closes RMG, and the agent "
                                 "server with it. Only when the user asked for it, or to end a session you started "
                                 "yourself. Works while another call runs, which it cancels first.",
                  .input_schema = Schema().Build(),
                  .destructive = true,
                  .anytime = true,
                  .handler = QuitRMG});
}
} // namespace Agent
