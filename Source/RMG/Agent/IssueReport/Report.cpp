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
#include "Report.hpp"
#include "Paths.hpp"

#include "../Common.hpp"

#include <RMG-Core/Directories.hpp>
#include <RMG-Core/Version.hpp>

#include <picojson.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <ctime>
#include <format>
#include <fstream>
#include <mutex>
#include <sstream>
#include <string_view>

namespace IssueReport
{
using Agent::u32;

namespace
{
constexpr std::array<const char*, 4> STATUS_NAMES = {"open", "fix ready", "confirmed", "still there"};

// index.md is written by the window, the hotkey and the agent's tools
std::mutex s_index_mutex;

picojson::value Str(std::string_view text)
{
    return picojson::value(std::string(text));
}

picojson::value Num(double value)
{
    return picojson::value(value);
}

std::string GetString(const picojson::object& object, const char* key)
{
    const auto it = object.find(key);
    return it != object.end() && it->second.is<std::string>() ? it->second.get<std::string>() : "";
}

double GetNumber(const picojson::object& object, const char* key, double fallback = 0.0)
{
    const auto it = object.find(key);
    return it != object.end() && it->second.is<double>() ? it->second.get<double>() : fallback;
}

bool GetBool(const picojson::object& object, const char* key)
{
    const auto it = object.find(key);
    return it != object.end() && it->second.is<bool>() && it->second.get<bool>();
}

const picojson::object* GetObject(const picojson::object& object, const char* key)
{
    const auto it = object.find(key);
    return it != object.end() && it->second.is<picojson::object>() ? &it->second.get<picojson::object>() : nullptr;
}

const picojson::array* GetArray(const picojson::object& object, const char* key)
{
    const auto it = object.find(key);
    return it != object.end() && it->second.is<picojson::array>() ? &it->second.get<picojson::array>() : nullptr;
}

picojson::value Pairs(const std::vector<std::pair<std::string, std::string>>& pairs)
{
    picojson::array array;
    for (const auto& [name, value] : pairs)
    {
        array.emplace_back(picojson::array{Str(name), Str(value)});
    }
    return picojson::value(std::move(array));
}

std::vector<std::pair<std::string, std::string>> ReadPairs(const picojson::object& root, const char* key)
{
    std::vector<std::pair<std::string, std::string>> pairs;
    if (const picojson::array* array = GetArray(root, key))
    {
        for (const picojson::value& entry : *array)
        {
            if (!entry.is<picojson::array>() || entry.get<picojson::array>().size() != 2)
            {
                continue;
            }
            const picojson::array& pair = entry.get<picojson::array>();
            pairs.emplace_back(pair[0].is<std::string>() ? pair[0].get<std::string>() : "",
                               pair[1].is<std::string>() ? pair[1].get<std::string>() : "");
        }
    }
    return pairs;
}

// one table cell of index.md: one line, no column separator
std::string Cell(std::string_view text)
{
    std::string cell;
    for (const char c : text)
    {
        if (c == '|')
        {
            cell += "\\|";
        }
        else if (c == '\n' || c == '\r' || c == '\t')
        {
            cell += ' ';
        }
        else
        {
            cell += c;
        }
    }
    return cell;
}

// text as one Markdown block (kept as written, an empty one marked)
std::string Block(std::string_view text)
{
    const std::string block(Agent::StripWhitespace(text));
    return block.empty() ? "(not filled in)" : block;
}

std::string EyeName(const Report& report, u32 eye)
{
    if (!report.vr)
    {
        return "RMG's window";
    }
    return eye == 0 ? "left eye" : "right eye";
}

// what each file of a report folder is, for report.md
std::string DescribeFile(std::string_view file)
{
    struct Known
    {
        std::string_view prefix;
        std::string_view description;
    };
    // the first that matches: the longer names first
    static constexpr Known KNOWN[] = {
        {"screenshot-left.png", "the left eye's picture, as the headset showed it"},
        {"screenshot-right.png", "the right eye's picture"},
        {"screenshot.png", "RMG's window when the report was made"},
        {"screenshot-marked", "the picture with the numbered pins and boxes"},
        {"state.sav", "savestate, saved first: the picture is `frames_to_picture` frame steps after its load"},
        {"pins/frame-", "a recording frame with the numbered pins put on it"},
        {"pins/", "the pinned draw: its signature, placement, rule, texture, bounds, its element, the "
                  "set_element_rule arguments for it"},
        {"capture/summary.txt", "the captured picture's draws by kind and placement"},
        {"capture/draws.txt", "every draw of the captured picture, one line each"},
        {"capture/elements.txt", "the draws grouped by signature (the elements e<n>)"},
        {"capture/draws.bin", "the draws as GLideN64 gave them (vragent_draw), for the window and load_report"},
        {"capture/drawmap-", "the draw on top in each cell of the eye's picture: its index + 1 as 24-bit RGB "
                             "(R high; 0: none)"},
        {"capture/drawmap.txt", "how the draw maps were made"},
        {"vr/head.json", "the head pose and each eye's field of view at the picture"},
        {"config/settings.txt", "the VR settings (global and the game's), GLideN64's and the core's (no paths)"},
        {"config/element-rules.ini", "the game's GLideN64-VR element rules file then"},
        {"config/cheats.txt", "the cheats enabled then"},
        {"log.txt", "the last log lines"},
        {"recording/start.sav", "the savestate the recording starts from (play_report loads it)"},
        {"recording/inputs.jsonl", "each controller command the game read: its VI from the start, the controller, "
                                   "buttons, stick and the exact value"},
        {"recording/vr-input.jsonl",
         "the head pose at each VI the game read its controllers, for reference (a playback keeps the live head)"},
        {"recording/info.json", "the recording's game, length and counts"},
        {"recording/frames/frames.jsonl", "one line per frame: its picture, time and the commands played before it"},
        {"recording/frames/info.json", "how the frames were drawn"},
        {"recording/frames/", "the recording's pictures, one JPEG per frame (render_report_frames draws them)"},
        {"recording/", "the recording of the inputs before the report"},
        {"report.json", "this report for tools"},
    };
    for (const Known& known : KNOWN)
    {
        if (file.starts_with(known.prefix))
        {
            return std::string(known.description);
        }
    }
    return {};
}

std::vector<std::string> ListFolderFiles(const std::string& folder)
{
    std::vector<std::string> files;
    std::error_code error;
    const std::filesystem::path root = ToPath(folder);
    for (auto it = std::filesystem::recursive_directory_iterator(root, error);
         !error && it != std::filesystem::recursive_directory_iterator(); it.increment(error))
    {
        if (!it->is_regular_file(error))
        {
            continue;
        }
        files.push_back(ToUtf8(std::filesystem::relative(it->path(), root, error)));
        std::replace(files.back().begin(), files.back().end(), '\\', '/');
    }
    std::ranges::sort(files);
    // the recording's frames as one entry: "recording/frames/000000.jpg to 000211.jpg"
    constexpr std::string_view FRAMES = "recording/frames/";
    std::vector<std::string> frames;
    std::erase_if(files, [&](const std::string& file) {
        if (!file.starts_with(FRAMES) || !file.ends_with(".jpg") || file.find('/', FRAMES.size()) != std::string::npos)
        {
            return false;
        }
        frames.push_back(file);
        return true;
    });
    if (!frames.empty())
    {
        const std::string entry = frames.size() == 1
                                      ? frames.front()
                                      : std::format("{} to {}", frames.front(), frames.back().substr(FRAMES.size()));
        files.insert(std::ranges::lower_bound(files, entry), entry);
    }
    return files;
}

std::string StripSeparators(std::string folder)
{
    while (!folder.empty() && (folder.back() == '/' || folder.back() == '\\'))
    {
        folder.pop_back();
    }
    return folder;
}
} // namespace

// ------------------------------------------------------------------------------------------- paths

std::filesystem::path ToPath(const std::string& utf8)
{
    return std::filesystem::path(std::u8string(utf8.begin(), utf8.end()));
}

std::string ToUtf8(const std::filesystem::path& path)
{
    const std::u8string text = path.generic_u8string();
    return std::string(text.begin(), text.end());
}

bool FileExists(const std::string& path)
{
    std::error_code error;
    return std::filesystem::exists(ToPath(path), error);
}

bool ReadTextFile(const std::string& path, std::string* text)
{
    std::ifstream file(ToPath(path), std::ios::binary);
    if (!file)
    {
        return false;
    }
    std::ostringstream stream;
    stream << file.rdbuf();
    *text = stream.str();
    return true;
}

bool WriteTextFile(const std::string& path, const std::string& text)
{
    const std::filesystem::path file_path = ToPath(path);
    std::error_code error;
    std::filesystem::create_directories(file_path.parent_path(), error);
    std::ofstream file(file_path, std::ios::binary | std::ios::trunc);
    if (!file)
    {
        return false;
    }
    file.write(text.data(), static_cast<std::streamsize>(text.size()));
    return static_cast<bool>(file);
}

// ------------------------------------------------------------------------------------------ report

const char* GetStatusName(Status status)
{
    const size_t index = static_cast<size_t>(status);
    return index < STATUS_NAMES.size() ? STATUS_NAMES[index] : "open";
}

std::optional<Status> ParseStatus(const std::string& name)
{
    for (size_t i = 0; i < STATUS_NAMES.size(); ++i)
    {
        if (name == STATUS_NAMES[i])
        {
            return static_cast<Status>(i);
        }
    }
    // also the tools' spelling
    if (name == "fix_ready")
    {
        return Status::FixReady;
    }
    if (name == "still_there")
    {
        return Status::StillThere;
    }
    return std::nullopt;
}

std::string GetReportsDirectory()
{
    std::error_code error;
    std::filesystem::path directory = CoreGetUserDataDirectory() / "Reports";
    const std::filesystem::path absolute = std::filesystem::absolute(directory, error);
    if (!error)
    {
        directory = absolute.lexically_normal();
    }
    return StripSeparators(ToUtf8(directory)) + "/";
}

std::string SanitizeFileName(const std::string& name, size_t max_length)
{
    std::string out;
    bool space = false;
    for (const char c : name)
    {
        const unsigned char u = static_cast<unsigned char>(c);
        const bool bad = u < 0x20 || u == 0x7F || std::string_view("<>:\"/\\|?*").find(c) != std::string_view::npos;
        if (bad || c == ' ')
        {
            space = !out.empty();
            continue;
        }
        if (space)
        {
            out += ' ';
        }
        space = false;
        out += c;
    }
    if (out.size() > max_length)
    {
        size_t cut = max_length;
        // keep a UTF-8 sequence whole
        while (cut > 0 && (static_cast<unsigned char>(out[cut]) & 0xC0) == 0x80)
        {
            --cut;
        }
        out.resize(cut);
    }
    while (!out.empty() && (out.back() == '.' || out.back() == ' '))
    {
        out.pop_back();
    }

    // Windows' reserved device names
    std::string upper = out.substr(0, out.find('.'));
    std::ranges::transform(upper, upper.begin(), [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
    static constexpr std::array<std::string_view, 4> DEVICES = {"CON", "PRN", "AUX", "NUL"};
    const bool numbered = upper.size() == 4 && (upper.starts_with("COM") || upper.starts_with("LPT")) &&
                          upper[3] >= '0' && upper[3] <= '9';
    if (numbered || std::ranges::find(DEVICES, upper) != DEVICES.end())
    {
        out = "_" + out;
    }
    return out;
}

std::string GetGameFolderName(const std::string& game_id, const std::string& name)
{
    std::string folder = SanitizeFileName(std::format("{} {}", game_id, name), 80);
    return folder.empty() ? std::string("Unknown game") : folder;
}

std::string GetReportFolderName(const std::string& created, const std::string& title)
{
    // "YYYY-MM-DD HH:MM:SS" -> "YYYY-MM-DD HH-MM"
    std::string stamp = created.substr(0, std::min<size_t>(created.size(), 16));
    std::ranges::replace(stamp, ':', '-');
    std::string name = SanitizeFileName(std::format("{} {}", stamp, title), 80);
    return name.empty() ? std::string("report") : name;
}

std::string GetLocalTimeString()
{
    const std::time_t now = std::time(nullptr);
    std::tm tm{};
#ifdef _WIN32
    if (localtime_s(&tm, &now) != 0)
#else
    if (localtime_r(&now, &tm) == nullptr)
#endif
    {
        return "1970-01-01 00:00:00";
    }
    return std::format("{:04}-{:02}-{:02} {:02}:{:02}:{:02}", tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday,
                       tm.tm_hour, tm.tm_min, tm.tm_sec);
}

std::string GetGameTitle(const Report& report)
{
    return !report.good_name.empty() ? report.good_name : report.game_name;
}

std::string GetScreenshotFile(bool vr, std::uint32_t eye)
{
    if (!vr)
    {
        return "screenshot.png";
    }
    return eye == 0 ? "screenshot-left.png" : "screenshot-right.png";
}

std::string GetMarkedScreenshotFile(bool vr, std::uint32_t eye)
{
    if (!vr)
    {
        return "screenshot-marked.png";
    }
    return eye == 0 ? "screenshot-marked-left.png" : "screenshot-marked-right.png";
}

std::string ToJson(const Report& report)
{
    picojson::object root;
    root["schema"] = Num(SCHEMA);
    root["created"] = Str(report.created);
    root["title"] = Str(report.title);
    root["where"] = Str(report.where);
    root["what_wrong"] = Str(report.what_wrong);
    root["expected"] = Str(report.expected);

    picojson::object game;
    game["id"] = Str(report.game_id);
    game["name"] = Str(report.game_name);
    game["good_name"] = Str(report.good_name);
    game["md5"] = Str(report.md5);
    root["game"] = picojson::value(std::move(game));
    root["build"] = Str(report.build);

    root["status"] = Str(GetStatusName(report.status));
    picojson::array history;
    for (const StatusChange& change : report.history)
    {
        picojson::object entry;
        entry["date"] = Str(change.date);
        entry["status"] = Str(GetStatusName(change.status));
        entry["note"] = Str(change.note);
        entry["build"] = Str(change.build);
        history.emplace_back(std::move(entry));
    }
    root["history"] = picojson::value(std::move(history));
    root["needs_notes"] = picojson::value(report.needs_notes);
    root["has_recording"] = picojson::value(report.has_recording);
    root["vr"] = picojson::value(report.vr);
    root["frames_to_picture"] = Num(report.frames_to_picture);

    picojson::array pins;
    for (const Pin& pin : report.pins)
    {
        picojson::object entry;
        entry["number"] = Num(pin.number);
        entry["eye"] = Num(pin.eye);
        entry["u"] = Num(pin.u);
        entry["v"] = Num(pin.v);
        entry["box"] = picojson::value(pin.box);
        if (pin.box)
        {
            entry["u2"] = Num(pin.u2);
            entry["v2"] = Num(pin.v2);
        }
        entry["note"] = Str(pin.note);
        if (pin.frame >= 0)
        {
            entry["frame"] = Num(static_cast<double>(pin.frame));
        }
        entry["draw"] = Num(static_cast<double>(pin.draw));
        entry["draw_row"] = Str(pin.draw_row);
        entry["element"] = Str(pin.element);
        pins.emplace_back(std::move(entry));
    }
    root["pins"] = picojson::value(std::move(pins));
    root["facts"] = Pairs(report.facts);
    root["settings"] = Pairs(report.settings);

    picojson::array warnings;
    for (const std::string& warning : report.warnings)
    {
        warnings.push_back(Str(warning));
    }
    root["warnings"] = picojson::value(std::move(warnings));
    return picojson::value(std::move(root)).serialize(true);
}

std::optional<Report> FromJson(const std::string& json, std::string* error)
{
    picojson::value value;
    const std::string parse_error = picojson::parse(value, json);
    if (!parse_error.empty() || !value.is<picojson::object>())
    {
        if (error != nullptr)
        {
            *error = parse_error.empty() ? "report.json is not an object." : parse_error;
        }
        return std::nullopt;
    }
    const picojson::object& root = value.get<picojson::object>();
    if (GetNumber(root, "schema") > SCHEMA)
    {
        if (error != nullptr)
        {
            *error = "report.json was written by a newer build.";
        }
        return std::nullopt;
    }

    Report report;
    report.created = GetString(root, "created");
    report.title = GetString(root, "title");
    report.where = GetString(root, "where");
    report.what_wrong = GetString(root, "what_wrong");
    report.expected = GetString(root, "expected");
    if (const picojson::object* game = GetObject(root, "game"))
    {
        report.game_id = GetString(*game, "id");
        report.game_name = GetString(*game, "name");
        report.good_name = GetString(*game, "good_name");
        report.md5 = GetString(*game, "md5");
    }
    report.build = GetString(root, "build");
    report.status = ParseStatus(GetString(root, "status")).value_or(Status::Open);
    if (const picojson::array* history = GetArray(root, "history"))
    {
        for (const picojson::value& entry : *history)
        {
            if (!entry.is<picojson::object>())
            {
                continue;
            }
            const picojson::object& object = entry.get<picojson::object>();
            StatusChange change;
            change.date = GetString(object, "date");
            change.status = ParseStatus(GetString(object, "status")).value_or(Status::Open);
            change.note = GetString(object, "note");
            change.build = GetString(object, "build");
            report.history.push_back(std::move(change));
        }
    }
    report.needs_notes = GetBool(root, "needs_notes");
    report.has_recording = GetBool(root, "has_recording");
    report.vr = GetBool(root, "vr");
    report.frames_to_picture = static_cast<int>(GetNumber(root, "frames_to_picture", -1.0));
    if (const picojson::array* pins = GetArray(root, "pins"))
    {
        for (const picojson::value& entry : *pins)
        {
            if (!entry.is<picojson::object>())
            {
                continue;
            }
            const picojson::object& object = entry.get<picojson::object>();
            Pin pin;
            pin.number = static_cast<u32>(GetNumber(object, "number"));
            pin.eye = std::min<u32>(static_cast<u32>(GetNumber(object, "eye")), 1);
            pin.u = static_cast<float>(GetNumber(object, "u"));
            pin.v = static_cast<float>(GetNumber(object, "v"));
            pin.box = GetBool(object, "box");
            pin.u2 = static_cast<float>(GetNumber(object, "u2", pin.u));
            pin.v2 = static_cast<float>(GetNumber(object, "v2", pin.v));
            pin.note = GetString(object, "note");
            pin.frame = std::max<std::int64_t>(static_cast<std::int64_t>(GetNumber(object, "frame", -1.0)), -1);
            pin.draw = static_cast<std::int64_t>(GetNumber(object, "draw", -1.0));
            pin.draw_row = GetString(object, "draw_row");
            pin.element = GetString(object, "element");
            report.pins.push_back(std::move(pin));
        }
    }
    report.facts = ReadPairs(root, "facts");
    report.settings = ReadPairs(root, "settings");
    if (const picojson::array* warnings = GetArray(root, "warnings"))
    {
        for (const picojson::value& entry : *warnings)
        {
            if (entry.is<std::string>())
            {
                report.warnings.push_back(entry.get<std::string>());
            }
        }
    }
    return report;
}

std::string ToMarkdown(const Report& report, const std::vector<std::string>& files)
{
    std::string md = std::format("# {}\n\n", report.title.empty() ? "(untitled)" : report.title);
    md += std::format("- Game: {} {}{}\n", report.game_id, GetGameTitle(report),
                      report.md5.empty() ? "" : std::format(" (MD5 {})", report.md5));
    md += std::format("- Where: {}\n", report.where.empty() ? "(not given)" : report.where);
    md += std::format("- Status: {}\n", GetStatusName(report.status));
    md += std::format("- Made: {}\n", report.created);
    md += std::format("- Build: RMG {}\n", report.build);
    md += std::format("- Pictures: {}\n", report.vr ? "the headset's eyes" : "RMG's window (no VR session)");
    if (report.frames_to_picture >= 0)
    {
        md += std::format("- The picture: {} frame step(s) after loading state.sav (load_report goes there)\n",
                          report.frames_to_picture);
    }
    if (report.has_recording)
    {
        md += "- Recording: the controllers' input from recording/start.sav to the report (Record Issue); "
              "play_report replays it, recording/frames/ has its pictures once drawn (render_report_frames)\n";
    }
    if (report.needs_notes)
    {
        md += "- Made with the hotkey in the headset: the notes and pins may still be missing.\n";
    }

    md += "\n## What is wrong\n\n" + Block(report.what_wrong) + "\n";
    md += "\n## What I expected\n\n" + Block(report.expected) + "\n";

    md += "\n## Pins\n\n";
    if (report.pins.empty())
    {
        md += "None.\n";
    }
    for (const Pin& pin : report.pins)
    {
        if (pin.frame >= 0)
        {
            md += std::format("{}. Frame {} of the recording (recording/frames/{:06}.jpg, marked in "
                              "pins/frame-{:06}.png), ",
                              pin.number, pin.frame, pin.frame, pin.frame);
        }
        else
        {
            md += std::format("{}. {}, ", pin.number, EyeName(report, pin.eye));
        }
        md += pin.box ? std::format("box {:.1f}%,{:.1f}% to {:.1f}%,{:.1f}%", pin.u * 100.0f, pin.v * 100.0f,
                                    pin.u2 * 100.0f, pin.v2 * 100.0f)
                      : std::format("at {:.1f}%,{:.1f}%", pin.u * 100.0f, pin.v * 100.0f);
        md += std::format(" of the picture: {}\n", pin.note.empty() ? "(no note)" : pin.note);
        if (pin.frame >= 0)
        {
            md += std::format("   - No draw: the draw map is the report picture's. play_report frame={} stops on "
                              "that frame.\n",
                              pin.frame);
        }
        else if (pin.draw >= 0)
        {
            md += std::format("   - Draw #{} (pins/{}.txt): {}\n", pin.draw, pin.number,
                              pin.draw_row.empty() ? "-" : pin.draw_row);
            if (!pin.element.empty())
            {
                md += "   - Element: " + pin.element + "\n";
            }
        }
        else
        {
            md += "   - No draw found there (no draw map, or nothing drawn there).\n";
        }
    }

    md += "\n## System and settings\n\n";
    for (const auto& [name, value] : report.facts)
    {
        md += std::format("- {}: {}\n", name, value);
    }

    if (!report.warnings.empty())
    {
        md += "\n## What the capture could not get\n\n";
        for (const std::string& warning : report.warnings)
        {
            md += "- " + warning + "\n";
        }
    }

    if (!report.history.empty())
    {
        md += "\n## History\n\n";
        for (const StatusChange& change : report.history)
        {
            md += std::format("- {}: {}{} ({})\n", change.date, GetStatusName(change.status),
                              change.note.empty() ? "" : " - " + change.note, change.build);
        }
    }

    if (!files.empty())
    {
        md += "\n## Files\n";
        // one line for the files of one kind (the pins, both eyes)
        std::optional<std::string> last_description;
        const auto end_line = [&md, &last_description] {
            if (last_description && !last_description->empty())
            {
                md += ": " + *last_description;
            }
        };
        for (const std::string& file : files)
        {
            std::string description = DescribeFile(file);
            if (last_description && !description.empty() && description == *last_description)
            {
                md += std::format(", `{}`", file);
                continue;
            }
            end_line();
            md += std::format("\n- `{}`", file);
            last_description = std::move(description);
        }
        end_line();
        md += "\n";
    }
    return md;
}

std::string FormatIndex(const std::vector<Report>& reports, const std::string& reports_directory)
{
    std::string md = "# Issue reports\n\nNewest first. Each folder's report.md is the place to start.\n\n"
                     "| Made | Status | Game | Where | Title | Build | Report |\n"
                     "|---|---|---|---|---|---|---|\n";
    for (const Report& report : reports)
    {
        std::string relative = report.folder;
        std::ranges::replace(relative, '\\', '/');
        if (relative.starts_with(reports_directory))
        {
            relative = relative.substr(reports_directory.size());
        }
        const std::string status =
            report.needs_notes ? std::format("{}, needs notes", GetStatusName(report.status))
                               : std::string(GetStatusName(report.status));
        md += std::format("| {} | {} | {} {} | {} | {} | {} | [report.md](<{}/report.md>) |\n",
                          Cell(report.created.substr(0, 16)), status, Cell(report.game_id),
                          Cell(GetGameTitle(report)), Cell(report.where), Cell(report.title), Cell(report.build),
                          relative);
    }
    return md;
}

bool WriteReport(const Report& report, std::string* error)
{
    std::error_code fs_error;
    if (report.folder.empty() || (std::filesystem::create_directories(ToPath(report.folder), fs_error), fs_error))
    {
        if (error != nullptr)
        {
            *error = std::format("Cannot create the folder {}.", report.folder);
        }
        return false;
    }
    if (!WriteTextFile(report.folder + "/report.json", ToJson(report)))
    {
        if (error != nullptr)
        {
            *error = std::format("Cannot write {}/report.json.", report.folder);
        }
        return false;
    }
    std::vector<std::string> files = ListFolderFiles(report.folder);
    std::erase(files, "report.md");
    if (!WriteTextFile(report.folder + "/report.md", ToMarkdown(report, files)))
    {
        if (error != nullptr)
        {
            *error = std::format("Cannot write {}/report.md.", report.folder);
        }
        return false;
    }
    return WriteIndex(error);
}

std::optional<Report> LoadReport(const std::string& folder, std::string* error)
{
    std::string json;
    if (!ReadTextFile(folder + "/report.json", &json))
    {
        if (error != nullptr)
        {
            *error = std::format("No report.json in {}.", folder);
        }
        return std::nullopt;
    }
    std::optional<Report> report = FromJson(json, error);
    if (report)
    {
        report->folder = StripSeparators(folder);
        std::ranges::replace(report->folder, '\\', '/');
    }
    return report;
}

std::vector<Report> ListReports()
{
    std::vector<Report> reports;
    const std::string directory = GetReportsDirectory();
    std::error_code error;
    for (const auto& game : std::filesystem::directory_iterator(ToPath(directory), error))
    {
        const std::string game_name = ToUtf8(game.path().filename());
        if (!game.is_directory(error) || game_name.starts_with("."))
        {
            continue;
        }
        std::error_code inner;
        for (const auto& entry : std::filesystem::directory_iterator(game.path(), inner))
        {
            if (!entry.is_directory(inner))
            {
                continue;
            }
            if (std::optional<Report> report = LoadReport(ToUtf8(entry.path()), nullptr))
            {
                reports.push_back(std::move(*report));
            }
        }
    }
    std::ranges::sort(reports, [](const Report& a, const Report& b) {
        return a.created != b.created ? a.created > b.created : a.folder > b.folder;
    });
    return reports;
}

bool WriteIndex(std::string* error)
{
    std::lock_guard lock(s_index_mutex);
    const std::string directory = GetReportsDirectory();
    if (!WriteTextFile(directory + "index.md", FormatIndex(ListReports(), directory)))
    {
        if (error != nullptr)
        {
            *error = std::format("Cannot write {}index.md.", directory);
        }
        return false;
    }
    return true;
}

void RefreshIndex(const std::vector<Report>& reports)
{
    std::lock_guard lock(s_index_mutex);
    const std::string directory = GetReportsDirectory();
    const std::string path = directory + "index.md";
    std::string current;
    const bool exists = ReadTextFile(path, &current);
    if (!exists && reports.empty())
    {
        return;
    }
    const std::string index = FormatIndex(reports, directory);
    if (!exists || current != index)
    {
        WriteTextFile(path, index);
    }
}

bool SetStatus(Report& report, Status status, std::string note, std::string* error)
{
    report.status = status;
    StatusChange change;
    change.date = GetLocalTimeString().substr(0, 16);
    change.status = status;
    change.note = std::move(note);
    change.build = CoreGetVersion();
    report.history.push_back(std::move(change));
    return WriteReport(report, error);
}
} // namespace IssueReport
