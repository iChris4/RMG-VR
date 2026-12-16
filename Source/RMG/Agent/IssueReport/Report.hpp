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
#ifndef ISSUEREPORT_REPORT_HPP
#define ISSUEREPORT_REPORT_HPP

// Issue reports (System > Issue Report, F6, the agent's create_report): one folder per issue under
// <RMG data>/Reports/<GameID> <good name>/<date time> <title>/, with the picture, the pinned draws, a
// savestate, the settings and the log, so the issue can be found and fixed from the folder alone.
// This file is the report itself (report.json, report.md) and the index of all reports
// (Reports/index.md). Design: the core repo's doc/vr/Issue-Report.md.
//
// Built in the Agent library (C++20); this header stays C++17 for RMG's window.

#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace IssueReport
{
// report.json's format version
constexpr int SCHEMA = 1;

enum class Status : std::uint8_t
{
    Open,
    // a fix is ready for the user to try (history: the commit or the change)
    FixReady,
    // the user confirmed the fix
    Confirmed,
    // the user tried the fix: the issue is still there
    StillThere,
};
const char* GetStatusName(Status status);
std::optional<Status> ParseStatus(const std::string& name);

// A point (or a box) the user marked on the picture, with what they say about it.
struct Pin
{
    std::uint32_t number = 0;
    // 0: the left eye (or RMG's window outside VR), 1: the right eye
    std::uint32_t eye = 0;
    // fractions of the picture, 0,0 at the top left
    float u = 0.0f;
    float v = 0.0f;
    // a box dragged from (u, v) to (u2, v2)
    bool box = false;
    float u2 = 0.0f;
    float v2 = 0.0f;
    std::string note;
    // on this frame of the recording (recording/frames/, eye 0) rather than the report's picture: no draw
    // (the draw map is the report picture's); -1: the report's picture
    std::int64_t frame = -1;
    // the draw on top at the point (a box: its centre) in the eye's draw map: its index in the captured
    // picture (-1: none, or no map), its draw line and its element
    std::int64_t draw = -1;
    std::string draw_row;
    std::string element;
};

struct StatusChange
{
    // local time, "YYYY-MM-DD HH:MM"
    std::string date;
    Status status = Status::Open;
    // the fix's commit or change, or what the user saw
    std::string note;
    // RMG's version the change was made with
    std::string build;
};

struct Report
{
    // the report's folder (UTF-8, absolute, no trailing separator); not stored in report.json
    std::string folder;

    // local time of the capture, "YYYY-MM-DD HH:MM:SS"
    std::string created;
    std::string title;
    // where in the game (a level, a menu): the user's words
    std::string where;
    std::string what_wrong;
    std::string expected;

    // the ROM: the header's game ID ("NSME") and name, the ROM database's good name and MD5
    std::string game_id;
    std::string game_name;
    std::string good_name;
    std::string md5;
    // RMG's version (git describe)
    std::string build;

    std::vector<Pin> pins;
    Status status = Status::Open;
    std::vector<StatusChange> history;
    // made with the hotkey in the headset: no notes or pins yet
    bool needs_notes = false;
    // recording/ holds a recording of the inputs (Record Issue)
    bool has_recording = false;
    // the pictures are the eyes' (screenshot-left.png, screenshot-right.png), else RMG's window's
    // (screenshot.png)
    bool vr = false;
    // frame steps from state.sav's load (itself one step) to the picture; -1: unknown
    int frames_to_picture = -1;

    // the key facts for report.md: mode, eye images, resolution, CPU emulator...
    std::vector<std::pair<std::string, std::string>> facts;
    // the settings compared on a retest (DescribeSettingDifferences): "section.key" and value
    std::vector<std::pair<std::string, std::string>> settings;
    // what the capture could not get (no draw map on the virtual screen...)
    std::vector<std::string> warnings;
};

// <RMG data>/Reports/ (UTF-8, with a trailing '/')
std::string GetReportsDirectory();
// A name usable as a file or folder name on every system: no path or reserved characters, no control
// characters, no trailing dots or spaces, at most max_length bytes (UTF-8 kept whole).
std::string SanitizeFileName(const std::string& name, size_t max_length = 60);
// "NSME Super Mario 64 (U) [!]"
std::string GetGameFolderName(const std::string& game_id, const std::string& name);
// "2026-12-06 14-32 Cap disappears" (created is "YYYY-MM-DD HH:MM:SS")
std::string GetReportFolderName(const std::string& created, const std::string& title);
// local time now, "YYYY-MM-DD HH:MM:SS"
std::string GetLocalTimeString();
// the game's name for people: the good name, else the header's
std::string GetGameTitle(const Report& report);

// The picture files of a report: the eye's (or the window's), and with the pins drawn on it.
std::string GetScreenshotFile(bool vr, std::uint32_t eye);
std::string GetMarkedScreenshotFile(bool vr, std::uint32_t eye);

std::string ToJson(const Report& report);
std::optional<Report> FromJson(const std::string& json, std::string* error);
// report.md: what to read first. `files`: the folder's files (relative, '/' separated), listed with
// what they are.
std::string ToMarkdown(const Report& report, const std::vector<std::string>& files = {});
// Reports/index.md: one line per report, newest first
std::string FormatIndex(const std::vector<Report>& reports, const std::string& reports_directory);

// Writes report.json and report.md into report.folder, then index.md. False with *error on failure.
bool WriteReport(const Report& report, std::string* error);
std::optional<Report> LoadReport(const std::string& folder, std::string* error);
// every report under Reports/, newest first
std::vector<Report> ListReports();
bool WriteIndex(std::string* error);
// Rewrites index.md when it does not list these reports (a folder deleted by hand, say).
void RefreshIndex(const std::vector<Report>& reports);
// Adds a status change (now, this build) and rewrites the report and the index.
bool SetStatus(Report& report, Status status, std::string note, std::string* error);

// file helpers (UTF-8 paths)
bool FileExists(const std::string& path);
bool ReadTextFile(const std::string& path, std::string* text);
bool WriteTextFile(const std::string& path, const std::string& text);
} // namespace IssueReport

#endif // ISSUEREPORT_REPORT_HPP
