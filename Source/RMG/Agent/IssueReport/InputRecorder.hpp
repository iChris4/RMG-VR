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
#ifndef ISSUEREPORT_INPUTRECORDER_HPP
#define ISSUEREPORT_INPUTRECORDER_HPP

// Record Issue (Shift+F6, the window's Record button, the agent's record_report): records what the
// game reads from its controllers from a savestate on, and plays it back from that savestate, command
// by command. The core's input hook (Agent_SetInputHook) gives each controller command of the game
// after the input plugin, the VR controllers and the agent's controller are merged: that value is what
// the game reads, so a recording replays gamepads and VR controllers alike, without a movie.
//
// A recording is in <report>/recording/: start.sav, inputs.jsonl (each controller command: its VI
// from the start, the controller, whether it is plugged in, the buttons and stick, and the exact
// value), vr-input.jsonl (the head at each VI the game reads its controllers, about once a game frame;
// for reference) and info.json.
//
// Playback gives the n-th command of each controller after start.sav's load the n-th recorded one, so
// it follows the recording exactly when the game reads its controllers as it did; the VI of each
// command says whether it did (the drift). The head stays live: a game that reads back its own
// picture (GLideN64's copies to RDRAM) sees the head-dependent picture in VR and may drift.
//
// Built in the Agent library (C++20); this header stays C++17 for RMG's window.

#include <cstdint>
#include <optional>
#include <string>

namespace IssueReport
{
constexpr double MAX_RECORDING_SECONDS = 60.0;

// One controller command of a recording: what the game read.
struct RecordedPoll
{
    // VIs since the first command after start.sav
    std::uint64_t vi = 0;
    // 0 to 3
    int port = 0;
    // the BUTTONS layout of m64p_plugin.h
    std::uint32_t keys = 0;
    bool plugged = false;
};
// A line of recording/inputs.jsonl (readable values, and the exact ones), and back.
std::string FormatRecordedPoll(const RecordedPoll& poll, double vi_rate);
std::optional<RecordedPoll> ParseRecordedPoll(const std::string& line, std::string* error);

struct RecordingSummary
{
    // the pending report folder that holds recording/
    std::string folder;
    std::string created;
    // emulated time: VIs, and seconds at the game's VI rate
    std::uint64_t vis = 0;
    double seconds = 0.0;
    double vi_rate = 60.0;
    std::uint64_t polls = 0;
    std::uint64_t vr_samples = 0;
    bool limit_reached = false;
    // why it stopped by itself before Stop (a savestate loaded, a reset)
    std::string interrupted;
};
// "12.3 s (740 VIs) from recording/start.sav: 2960 controller commands, 740 head samples" for report.md.
std::string DescribeRecording(const RecordingSummary& summary);

// A worker thread (not RMG's UI thread or the emulation thread), a game running outside netplay: pauses,
// saves recording/start.sav in a new pending report folder, records from that savestate on and lets
// emulation run. False with *error otherwise. In a VR session the headset says so. enter_gate: false for
// the agent's own call, which holds the call gate.
bool StartRecording(bool enter_gate, std::string* error);
// Something records (or recorded and stopped by itself at the limit, waiting for StopRecording).
bool IsRecording();
// Recording now (not stopped by itself).
bool IsRecordingActive();
// Emulated seconds recorded so far (0 when nothing records), and why it stopped by itself.
double GetRecordingSeconds();
std::string GetRecordingInterruption();
// Stops recording and writes the files; emulation goes on as it is. nullopt with *error when nothing
// was recorded.
std::optional<RecordingSummary> StopRecording(std::string* error);
// Stops and deletes a recording (its pending folder too).
void CancelRecording();

struct PlaybackStatus
{
    bool playing = false;
    bool finished = false;
    // start.sav's load was seen: the commands from then on are the recording's
    bool started = false;
    // commands replaced so far, and in the recording
    std::uint64_t played = 0;
    std::uint64_t total = 0;
    // VIs since the load, and the recording's
    std::uint64_t vis = 0;
    std::uint64_t recorded_vis = 0;
    double vi_rate = 60.0;
    // the core's VI count at the first command after the load (CoreAgentGetCounters), when started
    std::uint64_t start_vi = 0;
    // the largest difference in VIs between a replaced command and the recorded one: 0 when the game
    // read its controllers exactly as recorded
    std::uint64_t max_drift_vis = 0;
    // a savestate was loaded (or the game reset) during the playback: it stopped
    std::string interrupted;
};
// "2960 of 2960 recorded commands played over 12.3 s (the recording: 12.3 s). The game read its
// controllers exactly as recorded."
std::string DescribePlayback(const PlaybackStatus& status);

struct PlaybackOptions
{
    // pause when the recording ends
    bool pause_at_end = true;
    // the agent's own call holds the call gate
    bool enter_gate = true;
    // notices in the headset (and RMG's window) when it starts and ends; not while its frames are drawn
    bool notices = true;
};
// A worker thread, the recording's game running: loads <report_folder>/recording/start.sav and gives the
// game the recording's input until it ends. Emulation is paused when this returns (the first frame after
// the load was stepped); the caller resumes it, or steps frames.
bool StartPlayback(const std::string& report_folder, const PlaybackOptions& options, std::string* error);
PlaybackStatus GetPlaybackStatus();
// Ends a playback: the controllers have their live input again.
void StopPlayback();

// Whether recording/inputs.jsonl exists in a report folder.
bool HasRecording(const std::string& report_folder);
} // namespace IssueReport

#endif // ISSUEREPORT_INPUTRECORDER_HPP
