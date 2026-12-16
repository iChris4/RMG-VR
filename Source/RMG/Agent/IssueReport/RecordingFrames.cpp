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
#include "RecordingFrames.hpp"
#include "InputRecorder.hpp"
#include "Paths.hpp"
#include "Report.hpp"

#include "../CallGate.hpp"
#include "../EmuThread.hpp"
#include "../LogBuffer.hpp"
#include "../Server.hpp"
#include "../ToolHelpers.hpp"

#include <RMG-Core/Agent.hpp>
#include <RMG-Core/Emulation.hpp>
#include <RMG-Core/Error.hpp>

#include <picojson.h>

#include <QImage>
#include <QString>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <deque>
#include <filesystem>
#include <format>
#include <fstream>
#include <mutex>
#include <sstream>

namespace IssueReport
{
namespace
{
using namespace std::chrono_literals;
using Agent::EmuThread;
using Agent::ToolError;
using Agent::u32;
using Agent::u64;

constexpr int SCHEMA = 1;
constexpr const char* FRAMES_DIR = "/recording/frames/";
// Pictures waiting to be written: the emulation thread waits beyond (a window picture is a few MB).
constexpr size_t MAX_QUEUED = 8;
// With no new picture for so long while the game runs, the playback is given up.
constexpr auto NO_FRAME_TIMEOUT = 20s;
// Paused by someone else for so long: stopped.
constexpr auto PAUSED_TIMEOUT = 2s;
// After the recording's last command, the VIs to wait for the picture of its frame.
constexpr u64 END_VIS = 4;
// The eye copies are renewed this often (CoreAgentSetEyeCapture keeps them for 60 s).
constexpr auto EYE_CAPTURE_RENEW = 10s;

// A picture from the emulation thread.
struct Item
{
    std::vector<std::uint8_t> rgb;
    int width = 0;
    int height = 0;
    double seconds = 0.0;
    u64 polls = 0;
    std::string error;
};

class ItemQueue final
{
  public:
    // Emulation thread: waits while the queue is full; dropped once it is closed.
    void Push(Item item)
    {
        std::unique_lock lock(m_mutex);
        m_space.wait(lock, [this] { return m_closed || m_items.size() < MAX_QUEUED; });
        if (m_closed)
        {
            return;
        }
        m_items.push_back(std::move(item));
        m_ready.notify_one();
    }

    std::optional<Item> Pop(std::chrono::milliseconds timeout)
    {
        std::unique_lock lock(m_mutex);
        if (!m_ready.wait_for(lock, timeout, [this] { return !m_items.empty(); }))
        {
            return std::nullopt;
        }
        Item item = std::move(m_items.front());
        m_items.pop_front();
        m_space.notify_one();
        return item;
    }

    // No more pictures: the emulation thread no longer waits.
    void Close()
    {
        std::lock_guard lock(m_mutex);
        m_closed = true;
        m_space.notify_all();
    }

  private:
    std::mutex m_mutex;
    std::condition_variable m_ready;
    std::condition_variable m_space;
    std::deque<Item> m_items;
    bool m_closed = false;
};

// The capture job's state: the job runs again at each tick (the emulation thread only reads and writes
// the plain fields).
struct CaptureState
{
    std::shared_ptr<ItemQueue> queue = std::make_shared<ItemQueue>();
    // the left eye's pictures (else the window's)
    bool vr = false;
    int max_width = 640;
    // the savestate loads before the playback's: pictures count once start.sav is loaded
    u64 loads_before = 0;
    // the eye copy read last
    u64 last_captured = 0;
    // the display lists done at the last present: the first picture comes with one after the load
    u64 last_frames = 0;
    // the last picture kept: a picture counts when it differs from it. GLideN64 presents at each VI (a
    // 30 fps game shows each picture twice), games draw a picture over several display lists and swap
    // it in at a VI without one, and some pictures have none (the CPU writes them: Rayman 2's level
    // transitions). The eye images do not change with the head (the compositor turns them).
    std::vector<std::uint8_t> last_rgb;
    // the recording ran out at end_vi: one more picture (its last frame's), then done
    bool ending = false;
    u64 end_vi = 0;
    // >= 0: only counts the pictures and pauses on this one (PlayRecordingToFrame)
    std::int64_t target = -1;
    u32 count = 0;
    // the worker: no more pictures
    std::atomic<bool> stop{false};
    // the job: the recording's end was drawn (emulation pauses)
    std::atomic<bool> done{false};
};

// A picture the CPU wrote changes clearly (Rayman 2's level transition breaks the last frame up); a few
// levels here and there are not a new picture.
bool PicturesDiffer(const std::vector<std::uint8_t>& a, const std::vector<std::uint8_t>& b)
{
    if (a.size() != b.size())
    {
        return true;
    }
    constexpr int LEVELS = 24;
    constexpr size_t PIXELS = 64;
    size_t changed = 0;
    for (size_t i = 0; i + 2 < a.size(); i += 3)
    {
        if (std::abs(a[i] - b[i]) > LEVELS || std::abs(a[i + 1] - b[i + 1]) > LEVELS ||
            std::abs(a[i + 2] - b[i + 2]) > LEVELS)
        {
            if (++changed >= PIXELS)
            {
                return true;
            }
        }
    }
    return false;
}

void FinishCapture(CaptureState& state)
{
    state.done = true;
    // at the next VI, as the recording's end
    if (Agent::IsGameRunning() && !Agent::IsPaused())
    {
        CorePauseEmulation();
    }
}

// Emulation thread, at a tick: the picture presented since the last one, if any.
void CapturePicture(CaptureState& state)
{
    u64 vis = 0;
    u64 frames = 0;
    u64 loads = 0;
    CoreAgentGetCounters(vis, frames, &loads);
    const bool after_load = loads != state.loads_before;
    const PlaybackStatus status = GetPlaybackStatus();
    if (after_load && status.finished && !state.ending)
    {
        state.ending = true;
        state.end_vi = vis;
    }

    bool fresh = false;
    if (state.vr)
    {
        // a copy of each picture submitted to the headset (the copies change once per game picture), read
        // after the VI that presented it, before the core's pause loop
        CoreAgentVRInfo info;
        if (CoreAgentGetVRInfo(info) && info.captured != state.last_captured)
        {
            state.last_captured = info.captured;
            fresh = after_load;
        }
    }
    else
    {
        // the video plugin presents a picture
        fresh = after_load && EmuThread::CurrentPoint() == EmuThread::Point::BeforeSwap;
    }
    Item item;
    if (fresh)
    {
        const bool new_frame = frames != state.last_frames;
        state.last_frames = frames;
        if (state.vr)
        {
            CoreAgentEyePicture picture;
            if (CoreAgentReadEye(0, picture, state.max_width))
            {
                item.rgb = std::move(picture.rgb);
                item.width = picture.width;
                item.height = picture.height;
            }
            else
            {
                item.error = CoreGetError();
            }
        }
        else if (!CoreAgentReadScreen(item.rgb, item.width, item.height))
        {
            item.error = CoreGetError();
        }
        if (item.error.empty())
        {
            // the first picture comes with the first display list after the load; then each picture that
            // differs from the last one kept
            fresh = state.last_rgb.empty() ? new_frame : PicturesDiffer(item.rgb, state.last_rgb);
            if (fresh)
            {
                state.last_rgb = item.rgb;
            }
        }
        else
        {
            fresh = new_frame;
        }
    }

    if (fresh && state.target >= 0)
    {
        // that VI's pause loop stops on it (or on the recording's last picture)
        if (static_cast<std::int64_t>(state.count++) >= state.target || state.ending)
        {
            FinishCapture(state);
        }
        return;
    }
    if (fresh)
    {
        item.seconds = status.started && vis >= status.start_vi
                           ? static_cast<double>(vis - status.start_vi) / status.vi_rate
                           : 0.0;
        item.polls = status.played;
        state.queue->Push(std::move(item));
        if (state.ending)
        {
            FinishCapture(state);
            return;
        }
    }
    if (state.ending && (vis - state.end_vi >= END_VIS || EmuThread::CurrentPoint() == EmuThread::Point::Paused))
    {
        FinishCapture(state);
    }
}

void QueueCapture(const std::shared_ptr<CaptureState>& state)
{
    EmuThread::Get().Queue(
        [state] {
            if (state->stop.load())
            {
                return;
            }
            try
            {
                CapturePicture(*state);
            }
            catch (const std::exception& e)
            {
                Agent::LogBuffer::Get().AddServerLine(std::string("recording frame capture failed: ") + e.what());
                state->done = true;
            }
            if (!state->done.load() && !state->stop.load())
            {
                QueueCapture(state);
            }
        },
        // VR: after each VI (the copy of the picture presented); else before each present
        state->vr ? EmuThread::When::AnyTick : EmuThread::When::Picture);
}

std::string FrameFileName(u32 number)
{
    return std::format("{:06}.jpg", number);
}

// Writes the pictures as JPEG files and their lines in frames.jsonl.
class Writer final
{
  public:
    Writer(std::string dir, const FramesOptions& options, FramesSummary* summary,
           const std::function<void(const RecordedFrame&)>* on_frame)
        : m_dir(std::move(dir)), m_options(options), m_summary(summary), m_on_frame(on_frame),
          m_lines(ToPath(m_dir + "frames.jsonl"), std::ios::binary | std::ios::trunc)
    {
    }

    void Add(Item item)
    {
        RecordedFrame frame;
        frame.number = m_next_number++;
        frame.seconds = item.seconds;
        frame.polls = item.polls;
        const size_t size = static_cast<size_t>(std::max(item.width, 0)) * static_cast<size_t>(std::max(item.height, 0)) * 3;
        if (item.error.empty() && size > 0 && item.rgb.size() >= size)
        {
            QImage image(item.rgb.data(), item.width, item.height, item.width * 3, QImage::Format_RGB888);
            if (item.width > static_cast<int>(m_options.max_width))
            {
                image = image.scaledToWidth(static_cast<int>(m_options.max_width), Qt::SmoothTransformation);
            }
            const std::string file = FrameFileName(frame.number);
            if (image.save(QString::fromStdString(m_dir + file), "JPG", m_options.quality))
            {
                frame.file = file;
            }
            else
            {
                frame.error = "the JPEG file could not be written";
            }
        }
        else
        {
            frame.error = item.error.empty() ? std::string("no picture") : item.error;
        }
        ++m_summary->frames;
        if (frame.file.empty())
        {
            ++m_summary->missing;
        }
        m_lines << FormatRecordedFrame(frame) << '\n';
        m_lines.flush();
        if (*m_on_frame)
        {
            (*m_on_frame)(frame);
        }
    }

    bool Good() const { return m_lines.good(); }

  private:
    std::string m_dir;
    FramesOptions m_options;
    FramesSummary* m_summary = nullptr;
    const std::function<void(const RecordedFrame&)>* m_on_frame = nullptr;
    std::ofstream m_lines;
    u32 m_next_number = 0;
};

picojson::value ToJson(const FramesSummary& summary, const FramesOptions& options)
{
    picojson::object o;
    o["schema"] = picojson::value(static_cast<double>(SCHEMA));
    o["frames"] = picojson::value(static_cast<double>(summary.frames));
    o["missing"] = picojson::value(static_cast<double>(summary.missing));
    o["vr"] = picojson::value(summary.vr);
    o["complete"] = picojson::value(summary.complete);
    o["stopped"] = picojson::value(summary.stopped);
    o["seconds"] = picojson::value(summary.seconds);
    o["max_drift_vis"] = picojson::value(static_cast<double>(summary.max_drift_vis));
    o["max_width"] = picojson::value(static_cast<double>(options.max_width));
    o["quality"] = picojson::value(static_cast<double>(options.quality));
    return picojson::value(o);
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

// The emulation thread's tick, held while the frames are drawn.
class TickHold final
{
  public:
    TickHold() = default;
    TickHold(const TickHold&) = delete;
    TickHold& operator=(const TickHold&) = delete;
    ~TickHold() { Release(); }
    void Require()
    {
        m_held = EmuThread::Get().Acquire();
        if (!m_held)
        {
            throw ToolError("The core has no agent functions (Agent_SetTick): recording frames need RMG-VR's core.");
        }
    }
    void Release()
    {
        if (m_held)
        {
            m_held = false;
            EmuThread::Get().Release();
        }
    }

  private:
    bool m_held = false;
};
} // namespace

std::string FormatRecordedFrame(const RecordedFrame& frame)
{
    std::string line = std::format(R"({{"frame":{},"file":{},"t":{:.3f},"polls":{})", frame.number,
                                   picojson::value(frame.file).serialize(), frame.seconds, frame.polls);
    if (!frame.error.empty())
    {
        line += R"(,"error":)" + picojson::value(frame.error).serialize();
    }
    return line + "}";
}

std::optional<RecordedFrame> ParseRecordedFrame(const std::string& line, std::string* error)
{
    picojson::value value;
    const std::string parse_error = picojson::parse(value, line);
    if (!parse_error.empty() || !value.is<picojson::object>())
    {
        if (error != nullptr)
        {
            *error = parse_error.empty() ? "not a JSON object" : parse_error;
        }
        return std::nullopt;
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
    const auto text = [&o](const char* key) {
        const auto it = o.find(key);
        return it != o.end() && it->second.is<std::string>() ? it->second.get<std::string>() : std::string();
    };
    const std::optional<double> frame_number = number("frame");
    if (!frame_number || *frame_number < 0)
    {
        if (error != nullptr)
        {
            *error = "no frame number";
        }
        return std::nullopt;
    }
    RecordedFrame frame;
    frame.number = static_cast<u32>(*frame_number);
    frame.file = text("file");
    frame.seconds = number("t").value_or(0.0);
    frame.polls = static_cast<u64>(number("polls").value_or(0.0));
    frame.error = text("error");
    // a file name only: never a path out of the frames folder
    if (frame.file.find_first_of("/\\:") != std::string::npos || frame.file.find("..") != std::string::npos)
    {
        frame.file.clear();
    }
    return frame;
}

std::string DescribeFrames(const FramesSummary& summary)
{
    std::string text = std::format("{} frames over {:.1f} s ({})", summary.frames, summary.seconds,
                                   summary.vr ? "the left eye" : "RMG's window");
    if (summary.missing != 0)
    {
        text += std::format(", {} without a picture", summary.missing);
    }
    if (!summary.complete)
    {
        text += std::format(", not to the end ({})", summary.stopped.empty() ? "stopped" : summary.stopped);
    }
    if (summary.max_drift_vis != 0)
    {
        text += std::format(". The playback drifted up to {} VIs from the recording: the frames may differ from what "
                            "was played",
                            summary.max_drift_vis);
    }
    return text;
}

std::optional<FramesSummary> RenderRecordingFrames(const std::string& report_folder, const FramesOptions& options,
                                                   const std::function<void(const RecordedFrame&)>& on_frame,
                                                   const std::function<void(double seconds, double total)>& progress,
                                                   const std::atomic<bool>* stop, std::string* error)
{
    FramesSummary summary;
    auto state = std::make_shared<CaptureState>();
    TickHold tick;
    bool playing = false;
    // the emulation thread no longer waits on the queue, then no longer feeds it
    const auto stop_feeding = [&] {
        state->stop = true;
        state->queue->Close();
    };
    try
    {
        const std::optional<Agent::CallGate::Ticket> ticket = EnterGate(options.enter_gate);
        Agent::RequireGame();
        if (!HasRecording(report_folder))
        {
            throw ToolError("The report has no recording.");
        }
        tick.Require();
        const std::string dir = report_folder + FRAMES_DIR;
        std::error_code fs_error;
        std::filesystem::remove_all(ToPath(dir), fs_error);
        std::filesystem::create_directories(ToPath(dir), fs_error);
        if (fs_error)
        {
            throw ToolError(std::format("Cannot create {}: {}", dir, fs_error.message()));
        }

        Agent::PauseEmulation();
        u64 vis = 0;
        u64 frames = 0;
        CoreAgentGetCounters(vis, frames, &state->loads_before);
        state->last_frames = frames;
        state->vr = Agent::HasVRPictures();
        state->max_width = static_cast<int>(std::clamp<u32>(options.max_width, 64, 8192));
        summary.vr = state->vr;
        auto last_renew = std::chrono::steady_clock::now();
        if (state->vr)
        {
            CoreAgentSetEyeCapture(60);
            CoreAgentVRInfo info;
            if (CoreAgentGetVRInfo(info))
            {
                state->last_captured = info.captured;
            }
        }
        // paused: the job takes the pictures from start.sav's load on
        QueueCapture(state);

        PlaybackOptions play;
        play.pause_at_end = false;
        play.enter_gate = false;
        play.notices = false;
        std::string play_error;
        if (!StartPlayback(report_folder, play, &play_error))
        {
            throw ToolError(play_error);
        }
        playing = true;
        const PlaybackStatus started = GetPlaybackStatus();
        const double total = static_cast<double>(started.recorded_vis) / started.vi_rate;

        Writer writer(dir, options, &summary, &on_frame);
        if (!writer.Good())
        {
            throw ToolError(std::format("Cannot write {}frames.jsonl.", dir));
        }
        Agent::ResumeEmulation();
        // agent calls sent meanwhile are refused (the agent's own call: a no-op otherwise)
        Agent::MarkCallRunsEmulation();
        auto last_frame = std::chrono::steady_clock::now();
        auto last_progress = last_frame;
        std::optional<std::chrono::steady_clock::time_point> paused_since;
        while (true)
        {
            if (stop != nullptr && stop->load())
            {
                summary.stopped = "stopped";
                break;
            }
            if (Agent::IsCallCancelled())
            {
                summary.stopped = "cancelled";
                break;
            }
            if (!Agent::IsGameRunning())
            {
                throw ToolError("Emulation stopped while the recording was playing.");
            }
            std::optional<Item> item = state->queue->Pop(20ms);
            const auto now = std::chrono::steady_clock::now();
            if (item)
            {
                writer.Add(std::move(*item));
                last_frame = now;
            }
            else if (state->done.load())
            {
                summary.complete = true;
                break;
            }
            else if (now - last_frame > NO_FRAME_TIMEOUT)
            {
                summary.stopped = "the game showed no picture for 20 s";
                break;
            }
            if (!state->done.load() && Agent::IsPaused())
            {
                if (!paused_since)
                {
                    paused_since = now;
                }
                else if (now - *paused_since > PAUSED_TIMEOUT)
                {
                    summary.stopped = "emulation was paused";
                    break;
                }
            }
            else
            {
                paused_since.reset();
            }
            if (state->vr && now - last_renew > EYE_CAPTURE_RENEW)
            {
                last_renew = now;
                CoreAgentSetEyeCapture(60);
            }
            if (progress && now - last_progress > 250ms)
            {
                last_progress = now;
                const PlaybackStatus status = GetPlaybackStatus();
                progress(static_cast<double>(status.vis) / status.vi_rate, total);
            }
        }

        // the pictures taken so far are written; the ones after are not taken
        stop_feeding();
        StopPlayback();
        playing = false;
        Agent::PauseEmulation();
        while (std::optional<Item> item = state->queue->Pop(0ms))
        {
            writer.Add(std::move(*item));
        }
        const PlaybackStatus status = GetPlaybackStatus();
        summary.seconds = static_cast<double>(status.vis) / status.vi_rate;
        summary.max_drift_vis = status.max_drift_vis;
        if (!status.interrupted.empty())
        {
            summary.complete = false;
            summary.stopped = status.interrupted;
        }
        if (progress)
        {
            progress(summary.seconds, total);
        }
        WriteTextFile(dir + "info.json", ToJson(summary, options).serialize(true));
        Agent::LogBuffer::Get().AddServerLine("recording frames drawn: " + DescribeFrames(summary));

        if (!options.restore_state.empty() && FileExists(options.restore_state))
        {
            Agent::LoadStateFile(ToPath(options.restore_state));
            if (options.restore_steps > 0)
            {
                Agent::AdvanceFrames(static_cast<u32>(options.restore_steps));
            }
        }
        return summary;
    }
    catch (const std::exception& e)
    {
        stop_feeding();
        if (playing)
        {
            StopPlayback();
        }
        if (error != nullptr)
        {
            *error = e.what();
        }
        return std::nullopt;
    }
}

bool PlayRecordingToFrame(const std::string& report_folder, std::uint32_t frame, bool enter_gate,
                          std::uint32_t* reached, std::string* error)
{
    auto state = std::make_shared<CaptureState>();
    state->target = frame;
    TickHold tick;
    bool playing = false;
    try
    {
        const std::optional<Agent::CallGate::Ticket> ticket = EnterGate(enter_gate);
        Agent::RequireGame();
        if (!HasRecording(report_folder))
        {
            throw ToolError("The report has no recording.");
        }
        tick.Require();
        Agent::PauseEmulation();
        u64 vis = 0;
        u64 frames = 0;
        CoreAgentGetCounters(vis, frames, &state->loads_before);
        state->last_frames = frames;
        state->vr = Agent::HasVRPictures();
        if (state->vr)
        {
            CoreAgentSetEyeCapture(60);
            CoreAgentVRInfo info;
            if (CoreAgentGetVRInfo(info))
            {
                state->last_captured = info.captured;
            }
        }
        // paused: the job counts the pictures from start.sav's load on
        QueueCapture(state);

        PlaybackOptions play;
        play.pause_at_end = false;
        play.enter_gate = false;
        play.notices = false;
        std::string play_error;
        if (!StartPlayback(report_folder, play, &play_error))
        {
            throw ToolError(play_error);
        }
        playing = true;
        // the load's frame step may have shown it
        if (!state->done.load())
        {
            const PlaybackStatus started = GetPlaybackStatus();
            const auto timeout = std::chrono::milliseconds(
                static_cast<std::int64_t>((static_cast<double>(started.recorded_vis) / started.vi_rate * 4.0 + 30.0) * 1000.0));
            const auto deadline = std::chrono::steady_clock::now() + timeout;
            Agent::ResumeEmulation();
            std::optional<std::chrono::steady_clock::time_point> paused_since;
            while (!state->done.load())
            {
                Agent::WaitForEmulation([&] { return state->done.load() || !Agent::IsGameRunning(); }, 500ms);
                if (!Agent::IsGameRunning())
                {
                    throw ToolError("Emulation stopped while the recording was playing.");
                }
                const auto now = std::chrono::steady_clock::now();
                if (state->done.load() || Agent::IsCallCancelled() || now > deadline)
                {
                    break;
                }
                if (Agent::IsPaused())
                {
                    if (!paused_since)
                    {
                        paused_since = now;
                    }
                    else if (now - *paused_since > PAUSED_TIMEOUT)
                    {
                        break; // paused by someone else
                    }
                }
                else
                {
                    paused_since.reset();
                }
                if (state->vr)
                {
                    CoreAgentSetEyeCapture(60);
                }
            }
        }
        state->stop = true;
        Agent::PauseEmulation();
        if (reached != nullptr)
        {
            *reached = state->count == 0 ? 0 : state->count - 1;
        }
        if (state->count == 0)
        {
            throw ToolError("The game showed no picture after the recording's start savestate.");
        }
        return true;
    }
    catch (const std::exception& e)
    {
        state->stop = true;
        if (playing)
        {
            StopPlayback();
        }
        if (error != nullptr)
        {
            *error = e.what();
        }
        return false;
    }
}

std::vector<RecordedFrame> LoadRecordingFrames(const std::string& report_folder)
{
    std::vector<RecordedFrame> frames;
    std::string text;
    if (!ReadTextFile(report_folder + FRAMES_DIR + "frames.jsonl", &text))
    {
        return frames;
    }
    std::istringstream lines(text);
    std::string line;
    while (std::getline(lines, line))
    {
        if (Agent::StripWhitespace(line).empty())
        {
            continue;
        }
        if (std::optional<RecordedFrame> frame = ParseRecordedFrame(line, nullptr))
        {
            frames.push_back(std::move(*frame));
        }
    }
    return frames;
}

std::optional<FramesSummary> LoadFramesSummary(const std::string& report_folder)
{
    std::string text;
    if (!ReadTextFile(report_folder + FRAMES_DIR + "info.json", &text))
    {
        return std::nullopt;
    }
    picojson::value value;
    if (!picojson::parse(value, text).empty() || !value.is<picojson::object>())
    {
        return std::nullopt;
    }
    const picojson::object& o = value.get<picojson::object>();
    const auto number = [&o](const char* key) {
        const auto it = o.find(key);
        return it != o.end() && it->second.is<double>() ? it->second.get<double>() : 0.0;
    };
    const auto flag = [&o](const char* key) {
        const auto it = o.find(key);
        return it != o.end() && it->second.is<bool>() && it->second.get<bool>();
    };
    FramesSummary summary;
    summary.frames = static_cast<u32>(number("frames"));
    summary.missing = static_cast<u32>(number("missing"));
    summary.vr = flag("vr");
    summary.complete = flag("complete");
    summary.seconds = number("seconds");
    summary.max_drift_vis = static_cast<u64>(number("max_drift_vis"));
    if (const auto it = o.find("stopped"); it != o.end() && it->second.is<std::string>())
    {
        summary.stopped = it->second.get<std::string>();
    }
    return summary;
}

std::string GetFrameFile(std::uint32_t number)
{
    return "recording/frames/" + FrameFileName(number);
}
} // namespace IssueReport
