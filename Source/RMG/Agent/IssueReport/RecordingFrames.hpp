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
#ifndef ISSUEREPORT_RECORDINGFRAMES_HPP
#define ISSUEREPORT_RECORDINGFRAMES_HPP

// The frames of an issue report's recording, one by one: the recording is played back from its start
// savestate and each new picture is saved in <report>/recording/frames/ (the left eye in a VR session,
// else RMG's window), for the window's timeline and the agent. frames.jsonl lists them.
//
// Built in the Agent library (C++20); this header stays C++17 for RMG's window.

#include <atomic>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace IssueReport
{
// One picture of a recording.
struct RecordedFrame
{
    // 0, 1, 2... in the order they were shown after start.sav's load
    std::uint32_t number = 0;
    // in recording/frames/; empty when the picture could not be read
    std::string file;
    // emulated seconds since the load, and the controller commands played before it
    double seconds = 0.0;
    std::uint64_t polls = 0;
    std::string error;
};
// A line of recording/frames/frames.jsonl, and back.
std::string FormatRecordedFrame(const RecordedFrame& frame);
std::optional<RecordedFrame> ParseRecordedFrame(const std::string& line, std::string* error);

struct FramesOptions
{
    // Enter the agent server's call gate (false for the agent's own call, which holds it).
    bool enter_gate = true;
    // The pictures' width at most (eyes are scaled down on the GPU), and their JPEG quality: about
    // 30 KB a picture at 640 wide, a few MB for a 10 s recording.
    std::uint32_t max_width = 640;
    int quality = 50;
    // Loaded when done, then restore_steps frames stepped (the report's state.sav and frames_to_picture:
    // back at its picture); otherwise emulation stays paused at the recording's end.
    std::string restore_state;
    int restore_steps = 0;
};

struct FramesSummary
{
    std::uint32_t frames = 0;
    // pictures that could not be read or written
    std::uint32_t missing = 0;
    // the eyes' pictures (else RMG's window's)
    bool vr = false;
    // played to the recording's end (not stopped early)
    bool complete = false;
    std::string stopped;
    double seconds = 0.0;
    std::uint64_t max_drift_vis = 0;
};
std::string DescribeFrames(const FramesSummary& summary);

// A worker thread, the recording's game running: plays the recording of `report_folder` from its start
// savestate and saves its pictures (replacing recording/frames/). on_frame is called (on this thread)
// with each frame once written, progress with the emulated seconds played and the recording's. `stop`
// ends it early (the frames so far are kept). nullopt with *error when nothing could be played.
std::optional<FramesSummary> RenderRecordingFrames(const std::string& report_folder, const FramesOptions& options,
                                                   const std::function<void(const RecordedFrame&)>& on_frame,
                                                   const std::function<void(double seconds, double total)>& progress,
                                                   const std::atomic<bool>* stop, std::string* error);

// A worker thread, the recording's game running: plays the recording from its start savestate to its
// picture `frame` (numbered as RenderRecordingFrames numbers them) and pauses on it. The playback goes on
// when emulation does (frame steps). *reached: the picture it paused on (the recording's last one when it
// ends first).
bool PlayRecordingToFrame(const std::string& report_folder, std::uint32_t frame, bool enter_gate,
                          std::uint32_t* reached, std::string* error);

// recording/frames/frames.jsonl of a report; empty when there are none.
std::vector<RecordedFrame> LoadRecordingFrames(const std::string& report_folder);
// recording/frames/info.json, when the frames were drawn.
std::optional<FramesSummary> LoadFramesSummary(const std::string& report_folder);
// "recording/frames/000012.jpg"
std::string GetFrameFile(std::uint32_t number);
} // namespace IssueReport

#endif // ISSUEREPORT_RECORDINGFRAMES_HPP
