/*
 * Rosalie's Mupen GUI - https://github.com/Rosalie241/RMG
 *  Copyright (C) 2026 iChris4
 *  Issue reports ported from DolphinXR (Copyright 2026 Dolphin Emulator Project, GPL-2.0-or-later)
 *
 *  This program is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License version 3.
 *  You should have received a copy of the GNU General Public License
 *  along with this program. If not, see <https://www.gnu.org/licenses/>.
 */
#include "InputRecorder.hpp"
#include "Paths.hpp"
#include "Report.hpp"
#include "ReportCapture.hpp"

#include "../CallGate.hpp"
#include "../EmuThread.hpp"
#include "../LogBuffer.hpp"
#include "../Server.hpp"
#include "../ToolHelpers.hpp"

#include <RMG-Core/Agent.hpp>
#include <RMG-Core/Emulation.hpp>
#include <RMG-Core/Error.hpp>
#include <RMG-Core/Netplay.hpp>
#include <RMG-Core/RomHeader.hpp>
#include <RMG-Core/Version.hpp>

#include <picojson.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <charconv>
#include <cmath>
#include <format>
#include <mutex>
#include <sstream>
#include <vector>

namespace IssueReport
{
namespace
{
using namespace std::chrono_literals;
using Agent::ToolError;
using Agent::u32;
using Agent::u64;

constexpr int SCHEMA = 1;
constexpr int PORTS = 4;
constexpr const char* RECORDING_DIR = "/recording/";

// The BUTTONS layout of m64p_plugin.h, as press_input names them
struct ButtonName
{
    const char* name;
    u32 bit;
};
constexpr std::array<ButtonName, 14> BUTTONS = {{
    {"A", 1u << 7},
    {"B", 1u << 6},
    {"Z", 1u << 5},
    {"Start", 1u << 4},
    {"L", 1u << 13},
    {"R", 1u << 12},
    {"C-Up", 1u << 11},
    {"C-Down", 1u << 10},
    {"C-Left", 1u << 9},
    {"C-Right", 1u << 8},
    {"D-Up", 1u << 3},
    {"D-Down", 1u << 2},
    {"D-Left", 1u << 1},
    {"D-Right", 1u << 0},
}};

enum class Mode
{
    Idle,
    Recording,
    Playing,
};

std::atomic<Mode> s_mode{Mode::Idle};
// Guards s_recorder and s_player: the emulation thread's hook, and the threads that start or stop.
std::mutex s_mutex;
// The core's input hook is installed (it stays: cheap while idle).
bool s_hook_installed = false;
// The emulation thread's tick is held for the recording or playback (queued notices and the pause).
std::mutex s_tick_mutex;
bool s_tick_held = false;

struct HeadSample
{
    u64 vi = 0;
    CoreAgentHead head;
};

struct Recorder
{
    std::string folder;
    std::string created;
    double vi_rate = 60.0;
    u64 limit_vis = 0;
    // armed before start.sav: the commands after its save are recorded
    u64 saves_before = 0;
    bool started = false;
    u64 start_vi = 0;
    u64 start_loads = 0;
    u64 last_vi = 0;
    u64 last_head_vi = UINT64_MAX;
    // stopped by itself (the limit, a load): the data waits for StopRecording
    bool ended = false;
    bool limit_reached = false;
    std::string interrupted;
    std::vector<RecordedPoll> polls;
    std::vector<HeadSample> heads;
};
std::optional<Recorder> s_recorder;

struct Player
{
    double vi_rate = 60.0;
    // armed before start.sav's load: the commands after it are the recording's
    u64 loads_before = 0;
    bool started = false;
    u64 start_vi = 0;
    u64 start_loads = 0;
    std::array<std::vector<RecordedPoll>, PORTS> polls;
    std::array<size_t, PORTS> next{};
    u64 total = 0;
    u64 played = 0;
    u64 last_vi = 0;
    u64 recorded_vis = 0;
    u64 max_drift_vis = 0;
    bool finished = false;
    bool pause_at_end = true;
    bool notices = true;
    std::string interrupted;
};
// kept after the playback ends, for its status
std::optional<Player> s_player;

// A line in the headset (the next tick runs it on the emulation thread). From the hook too.
void QueueNotice(std::string text)
{
    Agent::EmuThread::Get().Queue([text = std::move(text)] {
        if (CoreHasAgentGfxDrawMap())
        {
            CoreAgentGfxNotice(text, 4000);
        }
    });
}

// The same from a worker thread, once shown.
void ShowNotice(const std::string& text)
{
    if (!Agent::HasVRPictures() || !CoreHasAgentGfxDrawMap())
    {
        return;
    }
    try
    {
        Agent::RunOnEmuThread<bool>([text] { return CoreAgentGfxNotice(text, 4000); });
    }
    catch (const std::exception&)
    {
        // a courtesy
    }
}

double GetViRate()
{
    CoreRomHeader header;
    if (CoreGetCurrentRomHeader(header) && header.SystemType == CoreSystemType::PAL)
    {
        return 50.0;
    }
    return 60.0;
}

std::string ButtonText(u32 keys)
{
    std::string text;
    for (const ButtonName& button : BUTTONS)
    {
        if ((keys & button.bit) != 0)
        {
            text += (text.empty() ? "" : " ") + std::string(button.name);
        }
    }
    return text;
}

// s_mutex held, recording. Stops at the hook's command and leaves the data for StopRecording.
void EndRecordingEarly(Recorder& recorder, const std::string& why)
{
    recorder.ended = true;
    s_mode = Mode::Idle;
    QueueNotice(std::format("Issue recording stopped: {}. Stop it to save it.", why));
    Agent::LogBuffer::Get().AddServerLine("issue recording stopped by itself: " + why);
}

// s_mutex held, recording.
void Record(Recorder& recorder, const CoreAgentInput& input)
{
    if (!recorder.started)
    {
        // the commands before start.sav's save belong to the frame before it
        if (input.saves == recorder.saves_before)
        {
            return;
        }
        recorder.started = true;
        recorder.start_vi = input.vi;
        recorder.start_loads = input.loads;
    }
    if (input.loads != recorder.start_loads)
    {
        recorder.interrupted = "a savestate was loaded, or the game was reset";
        EndRecordingEarly(recorder, recorder.interrupted);
        return;
    }
    const u64 vi = input.vi - recorder.start_vi;
    if (vi >= recorder.limit_vis)
    {
        recorder.limit_reached = true;
        EndRecordingEarly(recorder, std::format("{:.0f} s is the most", MAX_RECORDING_SECONDS));
        return;
    }
    recorder.last_vi = vi;
    if (vi != recorder.last_head_vi)
    {
        recorder.last_head_vi = vi;
        CoreAgentVRInfo info;
        if (CoreHasAgentVR() && CoreAgentGetVRInfo(info) && info.headValid)
        {
            recorder.heads.push_back({vi, info.head});
        }
    }
    RecordedPoll poll;
    poll.vi = vi;
    poll.port = input.port - 1;
    poll.keys = input.keys;
    poll.plugged = input.plugged;
    recorder.polls.push_back(poll);
}

// s_mutex held, playing.
void FinishPlayback(Player& player)
{
    player.finished = true;
    s_mode = Mode::Idle;
    if (player.notices)
    {
        QueueNotice(player.max_drift_vis == 0
                        ? std::string("Issue recording played to its end.")
                        : std::format("Issue recording played to its end (drifted up to {} VIs).",
                                      player.max_drift_vis));
    }
    if (player.pause_at_end)
    {
        // at the next VI, before the core's pause loop
        Agent::EmuThread::Get().Queue([] {
            if (Agent::IsGameRunning() && !Agent::IsPaused())
            {
                CorePauseEmulation();
            }
        });
    }
}

// s_mutex held, playing.
void Play(Player& player, CoreAgentInput& input)
{
    if (!player.started)
    {
        // the live input until start.sav's load
        if (input.loads == player.loads_before)
        {
            return;
        }
        player.started = true;
        player.start_vi = input.vi;
        player.start_loads = input.loads;
    }
    if (input.loads != player.start_loads)
    {
        player.interrupted = "a savestate was loaded, or the game was reset";
        player.finished = true;
        s_mode = Mode::Idle;
        if (player.notices)
        {
            QueueNotice("Issue recording playback stopped: " + player.interrupted + ".");
        }
        return;
    }
    const int port = input.port - 1;
    if (port < 0 || port >= PORTS)
    {
        return;
    }
    const u64 vi = input.vi - player.start_vi;
    player.last_vi = vi;
    size_t& next = player.next[static_cast<size_t>(port)];
    const std::vector<RecordedPoll>& polls = player.polls[static_cast<size_t>(port)];
    if (next >= polls.size())
    {
        return; // that controller's commands are used up: its live input
    }
    const RecordedPoll& poll = polls[next++];
    input.keys = poll.keys;
    input.plugged = poll.plugged;
    player.max_drift_vis = std::max(player.max_drift_vis, vi > poll.vi ? vi - poll.vi : poll.vi - vi);
    if (++player.played >= player.total)
    {
        FinishPlayback(player);
    }
}

void InputHook(void*, CoreAgentInput& input)
{
    const Mode mode = s_mode.load(std::memory_order_acquire);
    if (mode == Mode::Idle)
    {
        return;
    }
    std::lock_guard lock(s_mutex);
    if (s_mode == Mode::Recording && s_recorder && !s_recorder->ended)
    {
        Record(*s_recorder, input);
    }
    else if (s_mode == Mode::Playing && s_player && !s_player->finished)
    {
        Play(*s_player, input);
    }
}

// Not under s_mutex: installing waits for a running hook.
void InstallHook()
{
    if (s_hook_installed)
    {
        return;
    }
    if (!CoreHasAgentInputHook())
    {
        throw ToolError("The core has no input hook (Agent_SetInputHook): issue recordings need RMG-VR's core.");
    }
    if (!CoreAgentSetInputHook(&InputHook, nullptr))
    {
        throw ToolError("The input hook could not be set: " + CoreGetError());
    }
    s_hook_installed = true;
}

bool HoldTick()
{
    std::lock_guard lock(s_tick_mutex);
    if (!s_tick_held)
    {
        s_tick_held = Agent::EmuThread::Get().Acquire();
    }
    return s_tick_held;
}

void ReleaseTick()
{
    std::lock_guard lock(s_tick_mutex);
    if (s_tick_held)
    {
        s_tick_held = false;
        Agent::EmuThread::Get().Release();
    }
}

// The guards of StartRecording and StartPlayback.
void RequireRecordableGame()
{
    Agent::RequireGame();
    Agent::RequireAgentCore();
    if (CoreHasInitNetplay())
    {
        throw ToolError("Issue recordings are not available during netplay.");
    }
    if (Agent::IsStoppedByDebugger())
    {
        throw ToolError("The game is stopped by the agent's debugger: let it go on first.");
    }
    if (const std::string stuck = Agent::DescribeStuckEmulation(); !stuck.empty())
    {
        throw ToolError(stuck);
    }
}

std::optional<Agent::CallGate::Ticket> EnterGate(bool enter)
{
    if (!enter)
    {
        return std::nullopt;
    }
    Agent::CallGate::RunningCall busy;
    std::optional<Agent::CallGate::Ticket> ticket =
        Agent::Server::Get().GetCallGate().Enter("issue_report", "", &busy, 5s);
    if (!ticket)
    {
        throw ToolError(std::format("The agent's {} call is running: try again when it is done.", busy.tool));
    }
    return ticket;
}

std::string FormatHead(const HeadSample& sample, double vi_rate)
{
    const CoreAgentHead& h = sample.head;
    return std::format(R"({{"vi":{},"t":{:.3f},"yaw":{:.2f},"pitch":{:.2f},"roll":{:.2f},"x":{:.4f},"y":{:.4f},)"
                       R"("z":{:.4f}}})",
                       sample.vi, static_cast<double>(sample.vi) / vi_rate, h.yaw, h.pitch, h.roll, h.x, h.y, h.z);
}

bool WriteRecordingFiles(const Recorder& recorder, const RecordingSummary& summary, std::string* error)
{
    const std::string dir = recorder.folder + RECORDING_DIR;
    std::string inputs;
    inputs.reserve(recorder.polls.size() * 110);
    for (const RecordedPoll& poll : recorder.polls)
    {
        inputs += FormatRecordedPoll(poll, recorder.vi_rate) + "\n";
    }
    std::string heads;
    for (const HeadSample& sample : recorder.heads)
    {
        heads += FormatHead(sample, recorder.vi_rate) + "\n";
    }

    std::array<u64, PORTS> per_port{};
    for (const RecordedPoll& poll : recorder.polls)
    {
        per_port[static_cast<size_t>(poll.port)]++;
    }
    picojson::object info;
    info["schema"] = picojson::value(static_cast<double>(SCHEMA));
    info["created"] = picojson::value(recorder.created);
    if (const std::optional<Agent::RomInfo> rom = Agent::GetRomInfo())
    {
        info["game_id"] = picojson::value(rom->game_id);
        info["good_name"] = picojson::value(rom->good_name);
        info["md5"] = picojson::value(rom->md5);
    }
    info["build"] = picojson::value(CoreGetVersion());
    info["vi_rate"] = picojson::value(recorder.vi_rate);
    info["vis"] = picojson::value(static_cast<double>(summary.vis));
    info["seconds"] = picojson::value(summary.seconds);
    info["commands"] = picojson::value(static_cast<double>(summary.polls));
    picojson::array ports;
    for (const u64 count : per_port)
    {
        ports.emplace_back(static_cast<double>(count));
    }
    info["commands_per_controller"] = picojson::value(std::move(ports));
    info["head_samples"] = picojson::value(static_cast<double>(summary.vr_samples));
    info["limit_reached"] = picojson::value(summary.limit_reached);
    if (!summary.interrupted.empty())
    {
        info["interrupted"] = picojson::value(summary.interrupted);
    }
    info["cpu_emulator"] = picojson::value(static_cast<double>(CoreAgentGetCpuEmulator()));

    const bool ok = WriteTextFile(dir + "inputs.jsonl", inputs) && WriteTextFile(dir + "vr-input.jsonl", heads) &&
                    WriteTextFile(dir + "info.json", picojson::value(info).serialize(true));
    if (!ok && error != nullptr)
    {
        *error = std::format("Cannot write the recording's files in {}.", dir);
    }
    return ok;
}

// The recording's game: info.json's MD5 (or game ID) and VI rate.
struct RecordingInfo
{
    std::string md5;
    std::string game_id;
    std::string good_name;
    double vi_rate = 60.0;
};

RecordingInfo ReadRecordingInfo(const std::string& dir)
{
    std::string text;
    if (!ReadTextFile(dir + "info.json", &text))
    {
        throw ToolError("The report has no recording (recording/info.json).");
    }
    picojson::value value;
    if (!picojson::parse(value, text).empty() || !value.is<picojson::object>())
    {
        throw ToolError("recording/info.json cannot be read.");
    }
    const picojson::object& o = value.get<picojson::object>();
    const auto text_of = [&o](const char* key) {
        const auto it = o.find(key);
        return it != o.end() && it->second.is<std::string>() ? it->second.get<std::string>() : std::string();
    };
    RecordingInfo info;
    info.md5 = text_of("md5");
    info.game_id = text_of("game_id");
    info.good_name = text_of("good_name");
    if (const auto it = o.find("vi_rate"); it != o.end() && it->second.is<double>() && it->second.get<double>() > 1.0)
    {
        info.vi_rate = it->second.get<double>();
    }
    return info;
}
} // namespace

std::string FormatRecordedPoll(const RecordedPoll& poll, double vi_rate)
{
    const int x = static_cast<std::int8_t>((poll.keys >> 16) & 0xFF);
    const int y = static_cast<std::int8_t>((poll.keys >> 24) & 0xFF);
    return std::format(R"({{"vi":{},"t":{:.3f},"controller":{},"plugged":{},"buttons":"{}","stick":[{},{}],)"
                       R"("keys":"{:08X}"}})",
                       poll.vi, static_cast<double>(poll.vi) / vi_rate, poll.port + 1, poll.plugged ? "true" : "false",
                       ButtonText(poll.keys), x, y, poll.keys);
}

std::optional<RecordedPoll> ParseRecordedPoll(const std::string& line, std::string* error)
{
    const auto fail = [error](std::string message) -> std::optional<RecordedPoll> {
        if (error != nullptr)
        {
            *error = std::move(message);
        }
        return std::nullopt;
    };
    picojson::value value;
    const std::string parse_error = picojson::parse(value, line);
    if (!parse_error.empty() || !value.is<picojson::object>())
    {
        return fail(parse_error.empty() ? "not a JSON object" : parse_error);
    }
    const picojson::object& o = value.get<picojson::object>();
    const auto number = [&o](const char* key) -> std::optional<double> {
        const auto it = o.find(key);
        if (it == o.end() || !it->second.is<double>())
        {
            return std::nullopt;
        }
        return it->second.get<double>();
    };
    RecordedPoll poll;
    const std::optional<double> vi = number("vi");
    const std::optional<double> controller = number("controller");
    if (!vi || *vi < 0)
    {
        return fail("no vi");
    }
    if (!controller || *controller < 1 || *controller > PORTS)
    {
        return fail("no controller from 1 to 4");
    }
    poll.vi = static_cast<u64>(*vi);
    poll.port = static_cast<int>(*controller) - 1;
    const auto plugged = o.find("plugged");
    poll.plugged = plugged != o.end() && plugged->second.is<bool>() && plugged->second.get<bool>();
    const auto keys = o.find("keys");
    const std::string hex = keys != o.end() && keys->second.is<std::string>() ? keys->second.get<std::string>() : "";
    u32 parsed = 0;
    const auto [hex_end, hex_error] = std::from_chars(hex.data(), hex.data() + hex.size(), parsed, 16);
    if (hex.empty() || hex.size() > 8 || hex_error != std::errc() || hex_end != hex.data() + hex.size())
    {
        return fail("no keys (8 hexadecimal digits)");
    }
    poll.keys = parsed;
    return poll;
}

std::string DescribeRecording(const RecordingSummary& summary)
{
    std::string text = std::format("{:.1f} s ({} VIs) from recording/start.sav: {} controller commands, {} head samples",
                                   summary.seconds, summary.vis, summary.polls, summary.vr_samples);
    if (summary.limit_reached)
    {
        text += std::format(" (stopped at the {:.0f} s limit)", MAX_RECORDING_SECONDS);
    }
    if (!summary.interrupted.empty())
    {
        text += std::format(" (stopped there: {})", summary.interrupted);
    }
    return text;
}

bool StartRecording(bool enter_gate, std::string* error)
{
    std::string folder;
    try
    {
        const std::optional<Agent::CallGate::Ticket> ticket = EnterGate(enter_gate);
        RequireRecordableGame();
        {
            std::lock_guard lock(s_mutex);
            if (s_recorder)
            {
                throw ToolError("An issue recording is there already: stop it (or cancel it) first.");
            }
            // a playback ends here
            if (s_mode == Mode::Playing)
            {
                s_mode = Mode::Idle;
            }
            s_player.reset();
        }
        InstallHook();
        if (!HoldTick())
        {
            throw ToolError("The core has no agent functions (Agent_SetTick): issue recordings need RMG-VR's core.");
        }

        const std::string created = GetLocalTimeString();
        folder = CreatePendingFolder(created);
        std::error_code fs_error;
        std::filesystem::create_directories(ToPath(folder + RECORDING_DIR), fs_error);
        if (fs_error)
        {
            throw ToolError(std::format("Cannot create {}{}: {}", folder, RECORDING_DIR, fs_error.message()));
        }

        Agent::PauseEmulation();
        // armed before the save: the commands after it are recorded
        u64 vis = 0;
        u64 frames = 0;
        u64 loads = 0;
        u64 saves = 0;
        CoreAgentGetCounters(vis, frames, &loads, &saves);
        {
            std::lock_guard lock(s_mutex);
            Recorder recorder;
            recorder.folder = folder;
            recorder.created = created;
            recorder.vi_rate = GetViRate();
            recorder.limit_vis = static_cast<u64>(MAX_RECORDING_SECONDS * recorder.vi_rate);
            recorder.saves_before = saves;
            s_recorder = std::move(recorder);
            s_mode = Mode::Recording;
        }
        Agent::SaveStateFile(ToPath(folder + RECORDING_DIR + "start.sav"));
        if (!FileExists(folder + RECORDING_DIR + "start.sav"))
        {
            throw ToolError("The start savestate was not written (see the log).");
        }
        ShowNotice(std::format("Recording an issue (up to {:.0f} s)", MAX_RECORDING_SECONDS));
        Agent::ResumeEmulation();
        Agent::LogBuffer::Get().AddServerLine("issue recording started in " + folder);
        return true;
    }
    catch (const std::exception& e)
    {
        {
            std::lock_guard lock(s_mutex);
            if (s_recorder && s_recorder->folder == folder)
            {
                s_recorder.reset();
                if (s_mode == Mode::Recording)
                {
                    s_mode = Mode::Idle;
                }
            }
        }
        if (!folder.empty())
        {
            DeletePendingFolder(folder);
        }
        ReleaseTick();
        if (error != nullptr)
        {
            *error = e.what();
        }
        return false;
    }
}

bool IsRecording()
{
    std::lock_guard lock(s_mutex);
    return s_recorder.has_value();
}

bool IsRecordingActive()
{
    std::lock_guard lock(s_mutex);
    return s_recorder.has_value() && !s_recorder->ended;
}

double GetRecordingSeconds()
{
    std::lock_guard lock(s_mutex);
    if (!s_recorder)
    {
        return 0.0;
    }
    return static_cast<double>(s_recorder->last_vi) / s_recorder->vi_rate;
}

std::string GetRecordingInterruption()
{
    std::lock_guard lock(s_mutex);
    if (!s_recorder || !s_recorder->ended)
    {
        return {};
    }
    return s_recorder->limit_reached ? std::format("{:.0f} s is the most", MAX_RECORDING_SECONDS)
                                     : s_recorder->interrupted;
}

std::optional<RecordingSummary> StopRecording(std::string* error)
{
    std::optional<Recorder> recorder;
    {
        std::lock_guard lock(s_mutex);
        if (!s_recorder)
        {
            if (error != nullptr)
            {
                *error = "Nothing is being recorded.";
            }
            return std::nullopt;
        }
        if (s_mode == Mode::Recording)
        {
            s_mode = Mode::Idle;
        }
        recorder = std::move(s_recorder);
        s_recorder.reset();
    }
    ReleaseTick();

    RecordingSummary summary;
    summary.folder = recorder->folder;
    summary.created = recorder->created;
    summary.vi_rate = recorder->vi_rate;
    summary.vis = recorder->last_vi;
    summary.seconds = static_cast<double>(recorder->last_vi) / recorder->vi_rate;
    summary.polls = recorder->polls.size();
    summary.vr_samples = recorder->heads.size();
    summary.limit_reached = recorder->limit_reached;
    summary.interrupted = recorder->interrupted;
    if (recorder->polls.empty())
    {
        DeletePendingFolder(recorder->folder);
        if (error != nullptr)
        {
            *error = "The recording is empty: the game read no controller (it was paused all along?).";
        }
        return std::nullopt;
    }
    if (!WriteRecordingFiles(*recorder, summary, error))
    {
        DeletePendingFolder(recorder->folder);
        return std::nullopt;
    }
    Agent::LogBuffer::Get().AddServerLine("issue recording stopped: " + DescribeRecording(summary));
    return summary;
}

void CancelRecording()
{
    std::optional<Recorder> recorder;
    {
        std::lock_guard lock(s_mutex);
        if (!s_recorder)
        {
            return;
        }
        if (s_mode == Mode::Recording)
        {
            s_mode = Mode::Idle;
        }
        recorder = std::move(s_recorder);
        s_recorder.reset();
    }
    ReleaseTick();
    DeletePendingFolder(recorder->folder);
    Agent::LogBuffer::Get().AddServerLine("issue recording cancelled");
}

std::string DescribePlayback(const PlaybackStatus& status)
{
    std::string text = std::format("{} of {} recorded controller commands played over {:.2f} s (the recording: {:.2f} "
                                   "s). ",
                                   status.played, status.total, static_cast<double>(status.vis) / status.vi_rate,
                                   static_cast<double>(status.recorded_vis) / status.vi_rate);
    if (!status.interrupted.empty())
    {
        text += "It stopped: " + status.interrupted + ". ";
    }
    else if (!status.started)
    {
        text += "start.sav's load was not seen yet. ";
    }
    if (status.max_drift_vis == 0)
    {
        text += "The game read its controllers exactly as recorded.";
    }
    else
    {
        text += std::format("The commands drifted up to {} VIs from the recording: the game read its controllers at "
                            "other times (it reads back its own picture, which the head changes in VR, or the "
                            "settings differ).",
                            status.max_drift_vis);
    }
    return text;
}

bool StartPlayback(const std::string& report_folder, const PlaybackOptions& options, std::string* error)
{
    try
    {
        const std::optional<Agent::CallGate::Ticket> ticket = EnterGate(options.enter_gate);
        RequireRecordableGame();
        {
            std::lock_guard lock(s_mutex);
            if (s_recorder)
            {
                throw ToolError("An issue recording is running: stop it first.");
            }
        }

        const std::string dir = report_folder + RECORDING_DIR;
        const RecordingInfo info = ReadRecordingInfo(dir);
        const std::optional<Agent::RomInfo> rom = Agent::GetRomInfo();
        if (rom && !info.md5.empty() && !rom->md5.empty() && rom->md5 != info.md5)
        {
            throw ToolError(std::format("The recording is of {} (MD5 {}), and {} runs: start that game first.",
                                        info.good_name.empty() ? info.game_id : info.good_name, info.md5,
                                        !rom->good_name.empty() ? rom->good_name : rom->name));
        }
        if (!FileExists(dir + "start.sav"))
        {
            throw ToolError("The recording has no start savestate (recording/start.sav).");
        }

        Player player;
        player.vi_rate = info.vi_rate;
        player.pause_at_end = options.pause_at_end;
        player.notices = options.notices;
        std::string inputs;
        if (!ReadTextFile(dir + "inputs.jsonl", &inputs))
        {
            throw ToolError("recording/inputs.jsonl cannot be read.");
        }
        std::istringstream lines(inputs);
        std::string line;
        size_t line_number = 0;
        while (std::getline(lines, line))
        {
            ++line_number;
            if (Agent::StripWhitespace(line).empty())
            {
                continue;
            }
            std::string line_error;
            const std::optional<RecordedPoll> poll = ParseRecordedPoll(line, &line_error);
            if (!poll)
            {
                throw ToolError(std::format("recording/inputs.jsonl line {}: {}", line_number, line_error));
            }
            player.polls[static_cast<size_t>(poll->port)].push_back(*poll);
            player.total++;
            player.recorded_vis = std::max(player.recorded_vis, poll->vi);
        }
        if (player.total == 0)
        {
            throw ToolError("The recording has no controller command.");
        }

        InstallHook();
        if (!HoldTick())
        {
            throw ToolError("The core has no agent functions (Agent_SetTick): issue recordings need RMG-VR's core.");
        }
        Agent::PauseEmulation();
        // armed before the load: the commands after it get the recording's
        u64 vis = 0;
        u64 frames = 0;
        u64 loads = 0;
        CoreAgentGetCounters(vis, frames, &loads);
        player.loads_before = loads;
        {
            std::lock_guard lock(s_mutex);
            s_player = std::move(player);
            s_mode = Mode::Playing;
        }
        Agent::LoadStateFile(ToPath(dir + "start.sav"));
        if (options.notices)
        {
            ShowNotice("Playing an issue recording");
        }
        Agent::LogBuffer::Get().AddServerLine("playing the issue recording of " + report_folder);
        return true;
    }
    catch (const std::exception& e)
    {
        {
            std::lock_guard lock(s_mutex);
            if (s_mode == Mode::Playing)
            {
                s_mode = Mode::Idle;
            }
            if (s_player)
            {
                s_player->finished = true;
                if (s_player->interrupted.empty())
                {
                    s_player->interrupted = e.what();
                }
            }
        }
        // no recording runs (StartPlayback refuses then): the tick was the playback's
        ReleaseTick();
        if (error != nullptr)
        {
            *error = e.what();
        }
        return false;
    }
}

PlaybackStatus GetPlaybackStatus()
{
    std::lock_guard lock(s_mutex);
    PlaybackStatus status;
    if (!s_player)
    {
        return status;
    }
    const Player& player = *s_player;
    status.playing = s_mode == Mode::Playing && !player.finished;
    status.finished = player.finished;
    status.started = player.started;
    status.played = player.played;
    status.total = player.total;
    status.vis = player.last_vi;
    status.recorded_vis = player.recorded_vis;
    status.vi_rate = player.vi_rate;
    status.start_vi = player.start_vi;
    status.max_drift_vis = player.max_drift_vis;
    status.interrupted = player.interrupted;
    return status;
}

void StopPlayback()
{
    {
        std::lock_guard lock(s_mutex);
        if (s_mode == Mode::Playing)
        {
            s_mode = Mode::Idle;
        }
        if (s_player)
        {
            s_player->finished = true;
        }
        if (s_recorder)
        {
            return; // the recording holds the tick
        }
    }
    ReleaseTick();
}

bool HasRecording(const std::string& report_folder)
{
    return FileExists(report_folder + RECORDING_DIR + "inputs.jsonl");
}
} // namespace IssueReport
