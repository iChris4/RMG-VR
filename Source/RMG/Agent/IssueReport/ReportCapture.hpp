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
#ifndef ISSUEREPORT_REPORTCAPTURE_HPP
#define ISSUEREPORT_REPORTCAPTURE_HPP

// Making an issue report: the capture (savestate, picture, the picture's draws and draw maps, the head
// pose, settings, log) is written into a pending folder at once; the notes and pins come after, and
// SaveReport moves the folder to its place. Shared by RMG's window, the hotkey and the agent's tools.
//
// Built in the Agent library (C++20); this header stays C++17 for RMG's window. The functions that
// pause, step or read emulation run on a worker thread: never on RMG's UI thread, which they wait for.

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "InputRecorder.hpp"
#include "Report.hpp"

namespace Agent
{
struct ElementCapture;
}

namespace IssueReport
{
// A picture of the report, RGB8, rows top to bottom.
struct Image
{
    // "Left eye", "Right eye", "RMG's window"
    std::string label;
    // 0: the left eye (or the window), 1: the right one
    std::uint32_t eye = 0;
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    std::vector<std::uint8_t> rgb;
};

// Which draw is on top in each cell of an eye's picture: its index + 1 (0: none), rows top to bottom.
// The cells cover the whole eye picture.
struct DrawMap
{
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    std::vector<std::uint16_t> cells;

    bool Has() const { return width > 0 && height > 0 && cells.size() == static_cast<size_t>(width) * height; }
};

// The head pose the picture was rendered from (vr/head.json): degrees from home (positive yaw turns
// right, pitch looks up, roll tilts left) and metres (right, up, back).
struct HeadPose
{
    float yaw = 0.0f;
    float pitch = 0.0f;
    float roll = 0.0f;
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
};

struct Capture
{
    // under Reports/.pending/ until the report is saved
    std::string folder;
    bool saved = false;
    std::string created;
    std::string game_id;
    std::string game_name;
    std::string good_name;
    std::string md5;
    // the pictures are the eyes'
    bool vr = false;
    // emulation was paused before the capture (the hotkey resumes only a running game)
    bool was_paused = false;
    // frame steps from state.sav's load to the picture; -1 without a savestate
    int frames_to_picture = -1;
    // eye 0 (the window outside VR), then eye 1
    std::vector<Image> images;
    // the draws of the picture (frame 0), grouped into elements; null without a draw map
    std::shared_ptr<const Agent::ElementCapture> draws;
    DrawMap maps[2];
    std::optional<HeadPose> head;
    std::vector<std::pair<std::string, std::string>> facts;
    std::vector<std::pair<std::string, std::string>> settings;
    std::vector<std::string> warnings;
    // the recording (Record Issue) in recording/ of the folder
    std::optional<RecordingSummary> recording;

    const Image* FindImage(std::uint32_t eye) const;
};

struct CaptureOptions
{
    // Enter the agent server's call gate, so the report and an agent's tool call do not both step frames.
    // False for the agent's create_report, whose call holds it.
    bool enter_gate = true;
    // a recording stopped just before (StopRecording): the capture goes into its folder. When the capture
    // fails, that folder stays (the caller retries or deletes it).
    std::optional<RecordingSummary> recording;
};

// Pauses emulation (it stays paused), saves state.sav, steps to a picture whose draws and draw maps
// GLideN64 records (in a VR session's immersive picture), reads the picture, and writes it all with the
// settings and the log into a pending folder. nullptr with *error when nothing could be captured; what
// is missing otherwise is in warnings. Worker thread.
std::shared_ptr<Capture> CaptureReport(const CaptureOptions& options, std::string* error);

// The hotkey in a VR session: captures, saves the report at once ("Issue at 14:32", needs notes),
// resumes a game that was running and shows a notice in the headset. Worker thread. *message: a line
// for RMG's window.
// `recording`: a recording stopped just before (Record Issue's second press), saved in the report.
bool QuickReport(std::string* message, std::string* error,
                 std::optional<RecordingSummary> recording = std::nullopt);

// A saved report's pictures, draw maps and draws again, to add notes and pins (SaveReport rewrites it).
std::shared_ptr<Capture> LoadCapture(const Report& report, std::string* error);

// Loads the report's state.sav into its running game (the MD5 must match) and steps to the picture;
// emulation stays paused. `head`: first sets the agent's head pose to the report's (the agent's
// load_report pose=true). *summary: what was done. Worker thread.
bool LoadReportState(const Report& report, bool enter_gate, bool head, std::string* summary, std::string* error);
std::optional<HeadPose> ReadReportHead(const Report& report);

// A new empty folder under Reports/.pending/, kept by CleanPendingFolders while this process uses it.
std::string CreatePendingFolder(const std::string& created);
void DeletePendingFolder(const std::string& folder);

// The draw on top at (u, v) of eye `eye`'s picture (fractions, 0,0 top left): its index in the
// captured picture, or -1.
std::int64_t FindDrawAt(const Capture& capture, std::uint32_t eye, float u, float v);
// Fills pin.draw, pin.draw_row and pin.element from the draw map (a box: its centre).
void ResolvePin(const Capture& capture, Pin& pin);
// The draw's line for the window ("f0#12 e3 texrect after-3D ... -> screen"), empty for none.
std::string DescribeDraw(const Capture& capture, std::int64_t draw);
std::string DescribeElementOf(const Capture& capture, std::int64_t draw);

// Where a draw is on top over eye `eye`'s picture: one byte per cell (1: the draw), width x height
// cells covering the picture. Empty without a map.
struct DrawMask
{
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    std::vector<std::uint8_t> cells;
};
DrawMask GetDrawMask(const Capture& capture, std::uint32_t eye, std::int64_t draw);
// The picture with the pins of its eye drawn on it (numbered rings and boxes), RGB8.
std::vector<std::uint8_t> DrawPins(const Image& image, const std::vector<Pin>& pins);

// Saves the report: moves the pending folder to Reports/<game>/<date title>/, writes the pins' files,
// the marked pictures, report.json, report.md and the index. The caller gives the notes and the pins
// (numbered); the rest comes from the capture. Fills report.folder. A saved capture is rewritten in
// place.
bool SaveReport(Capture& capture, Report& report, std::string* error);
// pins/frame-<n>.png of a report folder: the pins on recording frames drawn on their frame (when drawn).
void WriteFramePins(const std::string& folder, const std::vector<Pin>& pins);
// Deletes the pending folder of a capture that is not saved.
void DiscardCapture(Capture& capture);
// Deletes pending folders left behind (RMG closed while a report was open).
void CleanPendingFolders();

// The settings compared on a retest, now: the VR settings (global and the game's under `md5`) and
// GLideN64's main ones. UI thread (RMG's settings).
std::vector<std::pair<std::string, std::string>> CollectSettings(const std::string& md5);
// The settings that differ, one line each: "- VR.UnitsPerMeter: the report had 30, now 40" (empty when
// they match).
std::string DescribeSettingDifferences(const Report& report,
                                       const std::vector<std::pair<std::string, std::string>>& now);

// A VR session shows pictures now: the hotkey makes a quick report.
bool IsVRSessionShowingPictures();
} // namespace IssueReport

#endif // ISSUEREPORT_REPORTCAPTURE_HPP
