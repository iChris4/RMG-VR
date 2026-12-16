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

// The issue report tools: list, read and load the user's reports (System > Issue Report, F6), make one,
// record the inputs before one (Shift+F6), play a recording back and draw its frames, and follow a
// report's status.

#include "../CallGate.hpp"
#include "../IssueReport/InputRecorder.hpp"
#include "../IssueReport/Paths.hpp"
#include "../IssueReport/RecordingFrames.hpp"
#include "../IssueReport/Report.hpp"
#include "../IssueReport/ReportCapture.hpp"
#include "../LogBuffer.hpp"
#include "../Server.hpp"
#include "../ToolHelpers.hpp"
#include "Elements.hpp"

#include <RMG-Core/Agent.hpp>
#include <RMG-Core/Error.hpp>

#include <QImage>
#include <QString>

#include <algorithm>
#include <cstring>
#include <format>
#include <optional>
#include <string>
#include <vector>

namespace Agent
{
namespace
{
// A report by its number in list_reports (1: the newest) or its folder (absolute, or relative to Reports/).
IssueReport::Report ResolveReport(const ToolArgs& args)
{
    const std::string key(StripWhitespace(args.RequireString("report")));
    const std::vector<IssueReport::Report> reports = IssueReport::ListReports();
    u64 number = 0;
    if (TryParse(key, &number))
    {
        if (number < 1 || number > reports.size())
        {
            throw ToolError(std::format("There are {} reports: give a number from 1 (the newest) to {}.", reports.size(),
                                        reports.size()));
        }
        return reports[number - 1];
    }
    std::string folder = key;
    std::ranges::replace(folder, '\\', '/');
    while (!folder.empty() && folder.back() == '/')
    {
        folder.pop_back();
    }
    if (folder.ends_with("/report.json") || folder.ends_with("/report.md"))
    {
        folder = folder.substr(0, folder.find_last_of('/'));
    }
    std::error_code error;
    if (!std::filesystem::is_directory(IssueReport::ToPath(folder), error))
    {
        folder = IssueReport::GetReportsDirectory() + folder;
    }
    std::string load_error;
    std::optional<IssueReport::Report> report = IssueReport::LoadReport(folder, &load_error);
    if (!report)
    {
        throw ToolError(load_error);
    }
    return std::move(*report);
}

// A report's picture, scaled down to max_width
void AddPicture(ToolResult& result, const std::string& path, int max_width)
{
    QImage image(QString::fromUtf8(path.data(), static_cast<qsizetype>(path.size())));
    if (image.isNull())
    {
        return;
    }
    image = image.convertToFormat(QImage::Format_RGB888);
    std::vector<u8> rgb(static_cast<size_t>(image.width()) * static_cast<size_t>(image.height()) * 3);
    for (int y = 0; y < image.height(); y++)
    {
        std::memcpy(rgb.data() + static_cast<size_t>(y) * image.width() * 3, image.constScanLine(y),
                    static_cast<size_t>(image.width()) * 3);
    }
    int width = 0;
    int height = 0;
    result.AddImagePng(EncodePng(rgb, image.width(), image.height(), max_width, &width, &height));
}

void AddScreenshots(ToolResult& result, const IssueReport::Report& report, int max_width, bool with_pins = true)
{
    for (u32 eye = 0; eye < (report.vr ? 2u : 1u); eye++)
    {
        const std::string marked = report.folder + "/" + IssueReport::GetMarkedScreenshotFile(report.vr, eye);
        AddPicture(result, with_pins && IssueReport::FileExists(marked)
                               ? marked
                               : report.folder + "/" + IssueReport::GetScreenshotFile(report.vr, eye),
                   max_width);
    }
}

std::string StatusText(const IssueReport::Report& report)
{
    std::string text = IssueReport::GetStatusName(report.status);
    if (report.needs_notes)
    {
        text += ", needs notes";
    }
    return text;
}

// Makes the report's capture the agent's last one: e<n> and f0#<i> as in its files. The element tools
// compare a capture's game with GLideN64's ROM name (the header's), which the report doesn't keep:
// running_rom is the running game's, which load_report has just checked is the report's.
bool UseReportCapture(const IssueReport::Report& report, const std::string& running_rom)
{
    std::string error;
    const std::shared_ptr<IssueReport::Capture> capture = IssueReport::LoadCapture(report, &error);
    if (!capture || !capture->draws)
    {
        return false;
    }
    ElementCapture elements = *capture->draws;
    if (!running_rom.empty())
    {
        elements.rom = running_rom;
    }
    SetLastElementCapture(std::move(elements));
    return true;
}

ToolResult ListReportsTool(const ToolArgs& args)
{
    const std::string game = ToLower(args.GetString("game"));
    const std::string status = args.GetString("status");
    std::optional<IssueReport::Status> wanted;
    const bool needs_notes = status == "needs notes" || status == "needs_notes";
    if (!status.empty() && !needs_notes)
    {
        wanted = IssueReport::ParseStatus(status);
        if (!wanted)
        {
            throw ToolError("status is open, fix ready, confirmed, still there or needs notes.");
        }
    }
    const std::vector<IssueReport::Report> reports = IssueReport::ListReports();
    IssueReport::RefreshIndex(reports);
    std::string text = std::format("{} report(s) in {} (newest first; the number is what get_report, load_report and "
                                   "set_report_status take).\n",
                                   reports.size(), IssueReport::GetReportsDirectory());
    size_t shown = 0;
    for (size_t i = 0; i < reports.size(); ++i)
    {
        const IssueReport::Report& report = reports[i];
        if (!game.empty() && !ToLower(report.game_id).starts_with(game) &&
            ToLower(IssueReport::GetGameTitle(report)).find(game) == std::string::npos)
        {
            continue;
        }
        if ((wanted && report.status != *wanted) || (needs_notes && !report.needs_notes))
        {
            continue;
        }
        text += std::format("{}. {} | {} | {} {} | {} | {} | {} pin(s){} | {}\n", i + 1, report.created.substr(0, 16),
                            StatusText(report), report.game_id, IssueReport::GetGameTitle(report),
                            report.where.empty() ? "-" : report.where, report.title, report.pins.size(),
                            report.has_recording ? ", recording" : "", report.folder);
        ++shown;
    }
    if (shown == 0)
    {
        text += "None match.\n";
    }
    return ToolResult::Text(text);
}

// What get_report says about a report's recording.
std::string RecordingText(const IssueReport::Report& report)
{
    if (!report.has_recording && !IssueReport::HasRecording(report.folder))
    {
        return {};
    }
    std::string text = "\nThe report has a recording of the controllers' input before it (recording/): play_report "
                       "replays it from recording/start.sav. ";
    if (const std::optional<IssueReport::FramesSummary> frames = IssueReport::LoadFramesSummary(report.folder))
    {
        text += std::format("Its frames: {}; recording/frames/frames.jsonl lists them (one line per picture: its "
                            "file, time and the commands played before it), and play_report frame=<n> stops on one.",
                            IssueReport::DescribeFrames(*frames));
    }
    else
    {
        text += "render_report_frames draws its frames into recording/frames/.";
    }
    return text;
}

ToolResult GetReportTool(const ToolArgs& args)
{
    const IssueReport::Report report = ResolveReport(args);
    std::string markdown;
    IssueReport::ReadTextFile(report.folder + "/report.md", &markdown);
    ToolResult result = ToolResult::Text(std::format(
        "{}\n\nFolder: {}\nPins name the draw on top in the eye's draw map of the captured picture; pins/<n>.txt has "
        "the draw, its element and the set_element_rule arguments. load_report loads state.sav into the running game "
        "(start the report's game first) and makes the report's capture the last one, so its e<n> and f0#<i> work.{}",
        markdown, report.folder, RecordingText(report)));
    if (args.GetBool("images", true))
    {
        AddScreenshots(result, report, static_cast<int>(std::clamp<s64>(args.GetInt("max_width", 800), 160, 2048)),
                       args.GetBool("pins", true));
    }
    return result;
}

ToolResult LoadReportTool(const ToolArgs& args)
{
    const IssueReport::Report report = ResolveReport(args);
    RequireGame();
    std::string summary;
    std::string error;
    if (!IssueReport::LoadReportState(report, false, args.GetBool("pose", false), &summary, &error))
    {
        throw ToolError(error);
    }
    std::string text = summary;
    // the settings that change what is seen, then and now
    const std::string md5 = report.md5;
    const auto now = RunOnUiThread<std::vector<std::pair<std::string, std::string>>>(
        [md5] { return IssueReport::CollectSettings(md5); });
    const std::string differences = IssueReport::DescribeSettingDifferences(report, now);
    text += differences.empty() ? "The settings a retest compares match the report's (config/settings.txt has them "
                                  "all).\n"
                                : "Settings that differ (config/settings.txt has the report's):\n" + differences;
    std::string running_rom;
    if (CoreHasAgentGfx())
    {
        struct Info
        {
            bool ok = false;
            vragent_info info{};
        };
        const Info info = RunOnEmuThread<Info>([] {
            Info read;
            read.ok = CoreAgentGfxGetInfo(read.info);
            return read;
        });
        if (info.ok)
        {
            running_rom = info.info.rom_name;
        }
        std::string then;
        std::string current;
        if (info.ok && IssueReport::ReadTextFile(report.folder + "/config/element-rules.ini", &then))
        {
            IssueReport::ReadTextFile(info.info.rules_path, &current);
            text += then == current ? "The element rules file is the report's.\n"
                                    : "The element rules file changed since the report (config/element-rules.ini has "
                                      "the report's).\n";
        }
        if (info.ok && info.info.session_edits > 0)
        {
            text += std::format("{} unsaved element rule edit(s) of yours apply now.\n", info.info.session_edits);
        }
    }
    text += UseReportCapture(report, running_rom)
                ? "The report's capture is now the last capture: its e<n> and f0#<i> (pins/, capture/) work with "
                  "get_draw, set_preview and set_element_rule.\n"
                : "The report has no draw capture (no draw map).\n";
    return TakeScreenshot("auto", static_cast<int>(std::clamp<s64>(args.GetInt("max_width", 640), 160, 2048)), text);
}

ToolResult CreateReportTool(const ToolArgs& args)
{
    IssueReport::CaptureOptions options;
    options.enter_gate = false;
    std::string error;
    if (args.GetBool("recording", false))
    {
        options.recording = IssueReport::StopRecording(&error);
        if (!options.recording)
        {
            throw ToolError(error);
        }
    }
    const std::shared_ptr<IssueReport::Capture> capture = IssueReport::CaptureReport(options, &error);
    if (!capture)
    {
        // nothing would capture the stopped recording again: record again after the error
        if (options.recording)
        {
            IssueReport::DeletePendingFolder(options.recording->folder);
        }
        throw ToolError(error);
    }
    // the recording's frames, as the window draws them before the report is saved
    std::optional<IssueReport::FramesSummary> frames;
    if (options.recording && args.GetBool("frames", true))
    {
        IssueReport::FramesOptions frames_options;
        frames_options.enter_gate = false;
        frames_options.restore_state = capture->folder + "/state.sav";
        frames_options.restore_steps = std::max(capture->frames_to_picture, 0);
        std::string frames_error;
        frames = IssueReport::RenderRecordingFrames(capture->folder, frames_options, {}, {}, nullptr, &frames_error);
        if (!frames)
        {
            capture->warnings.push_back("The recording's frames could not be drawn: " + frames_error);
        }
    }

    IssueReport::Report report;
    report.title = args.GetString("title", "Agent report");
    report.where = args.GetString("where");
    report.what_wrong = args.GetString("what_wrong");
    report.expected = args.GetString("expected");
    report.needs_notes = args.GetBool("needs_notes", false);
    if (const picojson::array* pins = args.GetArray("pins"))
    {
        for (const picojson::value& value : *pins)
        {
            if (!value.is<picojson::object>())
            {
                IssueReport::DiscardCapture(*capture);
                throw ToolError("pins: objects with u, v (and eye, note, u2, v2).");
            }
            const ToolArgs pin_args(value.get<picojson::object>());
            IssueReport::Pin pin;
            pin.number = static_cast<u32>(report.pins.size() + 1);
            pin.eye = capture->vr ? static_cast<u32>(std::clamp<s64>(pin_args.GetInt("eye", 0), 0, 1)) : 0;
            pin.u = static_cast<float>(std::clamp(pin_args.GetNumber("u", 0.5), 0.0, 1.0));
            pin.v = static_cast<float>(std::clamp(pin_args.GetNumber("v", 0.5), 0.0, 1.0));
            if (pin_args.Has("u2") && pin_args.Has("v2"))
            {
                pin.box = true;
                pin.u2 = static_cast<float>(std::clamp(pin_args.GetNumber("u2", pin.u), 0.0, 1.0));
                pin.v2 = static_cast<float>(std::clamp(pin_args.GetNumber("v2", pin.v), 0.0, 1.0));
            }
            pin.note = pin_args.GetString("note");
            if (pin_args.Has("frame"))
            {
                if (!capture->recording)
                {
                    IssueReport::DiscardCapture(*capture);
                    throw ToolError("A pin with frame is on a recording frame: give recording=true.");
                }
                pin.frame = std::max<s64>(pin_args.GetInt("frame", 0), 0);
                pin.eye = 0;
            }
            report.pins.push_back(std::move(pin));
        }
    }
    if (!IssueReport::SaveReport(*capture, report, &error))
    {
        IssueReport::DiscardCapture(*capture);
        throw ToolError(error);
    }
    if (capture->draws)
    {
        SetLastElementCapture(*capture->draws);
    }
    std::string markdown;
    IssueReport::ReadTextFile(report.folder + "/report.md", &markdown);
    ToolResult result = ToolResult::Text(std::format(
        "Saved {}. Emulation is paused.{}{}\n\n{}", report.folder,
        capture->draws ? " The report's capture is now the last capture (its e<n> and f0#<i> work)." : "",
        frames ? std::format(" The recording's frames: {}.", IssueReport::DescribeFrames(*frames)) : std::string(),
        markdown));
    AddScreenshots(result, report, static_cast<int>(std::clamp<s64>(args.GetInt("max_width", 640), 160, 2048)));
    return result;
}

std::string PlaybackText(const IssueReport::PlaybackStatus& status)
{
    return IssueReport::DescribePlayback(status);
}

ToolResult RecordReportTool(const ToolArgs& args)
{
    const std::string action = args.GetString("action", "status");
    if (action == "start")
    {
        std::string error;
        if (!IssueReport::StartRecording(false, &error))
        {
            throw ToolError(error);
        }
        return ToolResult::Text(std::format(
            "Recording from a new savestate (recording/start.sav); emulation runs, up to {:.0f} s of game time. Drive "
            "the game (press_input, set_vr_controls, set_vr_pose), then create_report with recording=true stops the "
            "recording and saves it in the report; record_report action=cancel drops it. A savestate load or a reset "
            "stops it.\n{}",
            IssueReport::MAX_RECORDING_SECONDS, DescribeEmulationState()));
    }
    if (action == "cancel")
    {
        IssueReport::CancelRecording();
        return ToolResult::Text("No recording runs now.\n" + DescribeEmulationState());
    }
    if (action != "status")
    {
        throw ToolError("action is start, cancel or status.");
    }
    std::string text;
    if (IssueReport::IsRecording())
    {
        const std::string stopped = IssueReport::GetRecordingInterruption();
        text = stopped.empty()
                   ? std::format("Recording: {:.1f} s so far.\n", IssueReport::GetRecordingSeconds())
                   : std::format("A recording of {:.1f} s stopped by itself ({}): create_report recording=true saves "
                                 "it, action=cancel drops it.\n",
                                 IssueReport::GetRecordingSeconds(), stopped);
    }
    else
    {
        text = "Not recording.\n";
    }
    const IssueReport::PlaybackStatus playback = IssueReport::GetPlaybackStatus();
    if (playback.total > 0)
    {
        text += std::format("Playback ({}): {}\n", playback.playing ? "running" : "ended", PlaybackText(playback));
    }
    return ToolResult::Text(text + DescribeEmulationState());
}

void RequireRecording(const IssueReport::Report& report)
{
    if (!report.has_recording && !IssueReport::HasRecording(report.folder))
    {
        throw ToolError(std::format("\"{}\" has no recording.", report.title));
    }
}

ToolResult PlayReportTool(const ToolArgs& args)
{
    const IssueReport::Report report = ResolveReport(args);
    RequireRecording(report);
    std::string error;
    if (args.Has("frame"))
    {
        const u32 frame = static_cast<u32>(std::clamp<s64>(args.GetInt("frame", 0), 0, 100000));
        u32 reached = 0;
        if (!IssueReport::PlayRecordingToFrame(report.folder, frame, false, &reached, &error))
        {
            throw ToolError(error);
        }
        const IssueReport::PlaybackStatus status = IssueReport::GetPlaybackStatus();
        std::string text =
            reached == frame
                ? std::format("Played the recording of \"{}\" to its frame {} and paused on it (recording/frames/"
                              "{:06}.jpg when drawn).",
                              report.title, frame, frame)
                : std::format("Paused on frame {} of the recording of \"{}\": {}.", reached, report.title,
                              status.finished ? "the recording ended there" : "the call was cancelled or timed out");
        text += status.finished ? " The controllers have their live input again."
                                : " The playback goes on with advance_frames or resume (the recording's input).";
        return ToolResult::Text(std::format("{} {}\n{}", text, PlaybackText(status), DescribeEmulationState()));
    }

    IssueReport::PlaybackOptions options;
    options.pause_at_end = args.GetBool("pause_at_end", true);
    options.enter_gate = false;
    if (!IssueReport::StartPlayback(report.folder, options, &error))
    {
        throw ToolError(error);
    }
    const IssueReport::PlaybackStatus started = IssueReport::GetPlaybackStatus();
    const double recorded_seconds = static_cast<double>(started.recorded_vis) / started.vi_rate;
    ResumeEmulation();
    if (!args.GetBool("wait", true))
    {
        return ToolResult::Text(std::format("Playing the recording of \"{}\" ({:.1f} s) from its start savestate; "
                                            "record_report shows the progress.\n{}",
                                            report.title, recorded_seconds, DescribeEmulationState()));
    }
    const double timeout_s = std::clamp(args.GetNumber("timeout_s", recorded_seconds * 4.0 + 30.0), 1.0, 600.0);
    const bool finished = WaitForEmulation([] { return IssueReport::GetPlaybackStatus().finished; },
                                           std::chrono::milliseconds(static_cast<s64>(timeout_s * 1000.0)));
    const IssueReport::PlaybackStatus status = IssueReport::GetPlaybackStatus();
    if (!finished)
    {
        return ToolResult::Text(std::format("The playback did not end in time and goes on: {}\n{}", PlaybackText(status),
                                            DescribeEmulationState()));
    }
    if (options.pause_at_end && !WaitUntil([] { return IsPaused() || !IsGameRunning(); }, 2s))
    {
        PauseEmulation();
    }
    return ToolResult::Text(std::format("Played the recording of \"{}\" to its end{}. {}\n{}", report.title,
                                        options.pause_at_end ? " and paused" : "", PlaybackText(status),
                                        DescribeEmulationState()));
}

ToolResult RenderReportFramesTool(const ToolArgs& args)
{
    const IssueReport::Report report = ResolveReport(args);
    RequireRecording(report);
    IssueReport::FramesOptions options;
    options.enter_gate = false;
    options.max_width = static_cast<u32>(std::clamp<s64>(args.GetInt("max_width", options.max_width), 160, 4096));
    options.quality = static_cast<int>(std::clamp<s64>(args.GetInt("quality", options.quality), 10, 95));
    options.restore_state = report.folder + "/state.sav";
    options.restore_steps = std::max(report.frames_to_picture, 0);
    std::string error;
    const std::optional<IssueReport::FramesSummary> summary =
        IssueReport::RenderRecordingFrames(report.folder, options, {}, {}, nullptr, &error);
    if (!summary)
    {
        throw ToolError(error);
    }
    // the pins on frames are drawn on the new frames, and report.md lists the files again
    IssueReport::WriteFramePins(report.folder, report.pins);
    std::string write_error;
    if (!IssueReport::WriteReport(report, &write_error))
    {
        LogBuffer::Get().AddServerLine("render_report_frames: " + write_error);
    }
    return ToolResult::Text(std::format(
        "Drew the recording of \"{}\": {}.\nFiles: {}/recording/frames/: <frame>.jpg (each picture the game showed, "
        "numbered from start.sav's load), frames.jsonl (one line per frame: file, t, the commands played before it), "
        "info.json.\n{}\n{}",
        report.title, IssueReport::DescribeFrames(*summary), report.folder,
        IssueReport::FileExists(options.restore_state) ? "Emulation is back at the report's picture, paused."
                                                       : "Emulation is paused at the recording's end.",
        DescribeEmulationState()));
}

ToolResult SetReportStatusTool(const ToolArgs& args)
{
    IssueReport::Report report = ResolveReport(args);
    const std::optional<IssueReport::Status> status = IssueReport::ParseStatus(args.RequireString("status"));
    if (!status)
    {
        throw ToolError("status is open, fix ready, confirmed or still there.");
    }
    std::string error;
    if (!IssueReport::SetStatus(report, *status, args.GetString("note"), &error))
    {
        throw ToolError(error);
    }
    return ToolResult::Text(std::format("\"{}\" is now {}. report.md and index.md are updated.", report.title,
                                        IssueReport::GetStatusName(*status)));
}
} // namespace

void RegisterReportTools(ToolRegistry& registry)
{
    registry.Add(
        {.name = "list_reports",
         .title = "List issue reports",
         .description =
             "Lists the user's issue reports (System > Issue Report, the F6 hotkey in the headset, create_report), newest "
             "first: number, date, status, game, where, title, pins, folder. Each folder holds report.md (read first), "
             "the eye pictures with numbered pins, a savestate, the pinned draws with their elements (pins/<n>.txt), the "
             "captured picture's draws and draw maps (capture/), the head pose (vr/), the settings, rules file and "
             "cheats (config/) and the log. \"needs notes\": made with the hotkey in the headset, the user has not "
             "described it yet.",
         .input_schema = Schema()
                             .String("game", "Only this game: its ID (or first letters) or part of its name.")
                             .String("status", "Only this status.",
                                     {"open", "fix ready", "confirmed", "still there", "needs notes"})
                             .Build(),
         .read_only = true,
         .idempotent = true,
         .handler = ListReportsTool});

    registry.Add({.name = "get_report",
                  .title = "Read an issue report",
                  .description = "A report's report.md and its pictures with the pins. The folder's other files "
                                 "(pins/<n>.txt, capture/, vr/, config/, log.txt) are plain files to read.",
                  .input_schema = Schema()
                                      .String("report", "Its number in list_reports (1: the newest) or its folder.")
                                      .Boolean("images", "The pictures (default true).")
                                      .Boolean("pins", "The pins drawn on the pictures (default true; false: the "
                                                       "pictures as captured).")
                                      .Integer("max_width", "Each picture at most this wide (default 800).", 160, 2048)
                                      .Required({"report"})
                                      .Build(),
                  .read_only = true,
                  .idempotent = true,
                  .handler = GetReportTool});

    registry.Add(
        {.name = "load_report",
         .title = "Load an issue report's savestate",
         .description =
             "Loads a report's savestate into the running game (start the report's game first: boot_game) and steps to "
             "the report's picture, paused. pose=true first sets your head pose to the report's (vr/head.json), so the "
             "eyes see what the user saw; clear_vr_pose gives the head back. Lists the settings that differ from the "
             "report's, makes the report's capture the last capture (its e<n> and f0#<i>), and returns a screenshot.",
         .input_schema = Schema()
                             .String("report", "Its number in list_reports (1: the newest) or its folder.")
                             .Boolean("pose", "Set the head pose to the report's first (default false).")
                             .Integer("max_width", "The screenshot's width per picture (default 640).", 160, 2048)
                             .Required({"report"})
                             .Build(),
         .handler = LoadReportTool});

    registry.Add(
        {.name = "create_report",
         .title = "Make an issue report",
         .description =
             "Makes an issue report of the running game as System > Issue Report does: pauses, saves a savestate, "
             "steps to a picture whose draws GLideN64 records with a draw map of each eye (in an immersive VR "
             "picture), reads the eye pictures (or RMG's window outside VR), the head pose, the settings, rules file, "
             "cheats and log, and saves it under the reports folder with the notes and pins given. Each pin finds the "
             "draw on top there and its element. Emulation stays paused; the capture becomes the last capture.",
         .input_schema =
             Schema()
                 .String("title", "A short title.")
                 .String("where", "Where in the game.")
                 .String("what_wrong", "What is wrong.")
                 .String("expected", "What was expected.")
                 .ArrayOf("pins", "Points (or boxes with u2, v2) of the eye pictures.",
                          Schema()
                              .Number("u", "Across the picture, 0 (left) to 1 (right).")
                              .Number("v", "Down the picture, 0 (top) to 1 (bottom).")
                              .Number("u2", "A box's other corner.")
                              .Number("v2", "A box's other corner.")
                              .Integer("eye", "0 left (or RMG's window outside VR), 1 right.", 0, 1)
                              .String("note", "What is wrong there.")
                              .Integer("frame", "On this frame of the recording (recording/frames/, with "
                                                "recording=true) rather than the report's picture: no draw.",
                                       0, 100000)
                              .Required({"u", "v"})
                              .Build())
                 .Boolean("recording", "Stop the recording started with record_report and save it in the report "
                                       "(default false).")
                 .Boolean("frames", "With recording: draw the recording's frames into it first "
                                    "(render_report_frames; default true).")
                 .Boolean("needs_notes", "Mark it for the user to describe (default false).")
                 .Integer("max_width", "The pictures' width in the result (default 640).", 160, 2048)
                 .Build(),
         .handler = CreateReportTool});

    registry.Add(
        {.name = "record_report",
         .title = "Record the inputs for an issue report",
         .description =
             "The Record button of System > Issue Report (Shift+F6): start saves a savestate (recording/start.sav) and "
             "records what the game reads from its controllers (gamepads, VR controllers and press_input alike) and "
             "the VR head while emulation runs, up to 60 s of game time; create_report with recording=true stops it "
             "and saves it in the report. cancel drops it; status shows the recording and a playback's progress.",
         .input_schema = Schema()
                             .String("action", "start, cancel or status (default).", {"start", "cancel", "status"})
                             .Build(),
         .handler = RecordReportTool});

    registry.Add(
        {.name = "play_report",
         .title = "Play an issue report's recording",
         .description =
             "Loads the start savestate of a report's recording (its game must run) and gives the game each recorded "
             "controller command in turn until the recording ends, then pauses: to look at the issue as it "
             "happened. Exact when the game reads its controllers as recorded; says how far the commands drifted "
             "(in VIs). The VR head stays live (recording/vr-input.jsonl has the recorded one). frame=<n> instead "
             "stops on the recording's picture n (recording/frames/ numbering, a pin's frame) and pauses there; "
             "advance_frames then goes on with the recording's input.",
         .input_schema = Schema()
                             .String("report", "Its number in list_reports (1: the newest) or its folder.")
                             .Boolean("wait", "Wait for the end (default true); false returns at once.")
                             .Boolean("pause_at_end", "Pause when the recording ends (default true).")
                             .Number("timeout_s", "Most seconds to wait (default 4x the recording + 30).")
                             .Integer("frame", "Stop on this picture of the recording instead (0: the first after "
                                               "start.sav's load).",
                                      0, 100000)
                             .Required({"report"})
                             .Build(),
         .handler = PlayReportTool});

    registry.Add(
        {.name = "render_report_frames",
         .title = "Draw an issue report's recording frame by frame",
         .description =
             "Plays a report's recording from its start savestate (its game must run) and saves each picture the game "
             "shows in recording/frames/ (the left eye in a VR session, else RMG's window; JPEG), then loads the "
             "report's state.sav again and steps to its picture. The Issue Report window draws them when it opens a "
             "recording; this draws them for the agent (again, or at another size). Takes about as long as the "
             "recording.",
         .input_schema = Schema()
                             .String("report", "Its number in list_reports (1: the newest) or its folder.")
                             .Integer("max_width", "The pictures' width at most (default 640).", 160, 4096)
                             .Integer("quality", "Their JPEG quality (default 50).", 10, 95)
                             .Required({"report"})
                             .Build(),
         .handler = RenderReportFramesTool});

    registry.Add({.name = "set_report_status",
                  .title = "Set an issue report's status",
                  .description = "Follows a report: fix ready (note: the commit, or the rule or setting changed), "
                                 "confirmed (the user saw it fixed), still there (note: what the user saw), or open. "
                                 "Adds a dated entry to its history and rewrites report.md and index.md.",
                  .input_schema = Schema()
                                      .String("report", "Its number in list_reports (1: the newest) or its folder.")
                                      .String("status", "The new status.", {"open", "fix ready", "confirmed", "still there"})
                                      .String("note", "The commit or change of a fix, or what was seen.")
                                      .Required({"report", "status"})
                                      .Build(),
                  .handler = SetReportStatusTool});
}
} // namespace Agent
