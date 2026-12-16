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
#include "ReportCapture.hpp"
#include "Paths.hpp"
#include "RecordingFrames.hpp"

#include "../CallGate.hpp"
#include "../EmuThread.hpp"
#include "../LogBuffer.hpp"
#include "../Server.hpp"
#include "../ToolHelpers.hpp"
#include "../Tools/Elements.hpp"

#include <RMG-Core/Agent.hpp>
#include <RMG-Core/Cheats.hpp>
#include <RMG-Core/Directories.hpp>
#include <RMG-Core/Error.hpp>
#include <RMG-Core/Netplay.hpp>
#include <RMG-Core/SpeedFactor.hpp>
#include <RMG-Core/Version.hpp>

#include <QImage>
#include <QString>

#include <picojson.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstring>
#include <format>
#include <map>
#include <mutex>
#include <set>
#include <thread>

namespace IssueReport
{
namespace
{
using namespace std::chrono_literals;
using Agent::s64;
using Agent::ToolError;
using Agent::u16;
using Agent::u32;
using Agent::u64;
using Agent::u8;

constexpr const char* PENDING_DIR = ".pending";
// frame steps after the savestate's for the draw map's picture to be presented
constexpr u32 MAX_MAP_STEPS = 8;
// GLideN64 reads its frame buffer's rows from the bottom: true when the map's first row is the picture's
// bottom one (checked with a pin on a known element)
constexpr bool MAP_ROWS_BOTTOM_UP = false;
// draws.bin
constexpr char DRAWS_MAGIC[8] = {'R', 'M', 'G', 'D', 'R', 'A', 'W', 'S'};
constexpr u32 DRAWS_VERSION = 1;

// the GLideN64 settings a retest compares (the [Video-GLideN64] section), and the core's
constexpr std::array<const char*, 14> GLIDEN64_KEYS = {
    "UseNativeResolutionFactor", "MultiSampling",          "AspectRatio",          "BufferSwapMode",
    "EnableNativeResTexrects",   "CorrectTexrectCoords",   "BackgroundsMode",      "EnableFBEmulation",
    "EnableCopyColorToRDRAM",    "EnableCopyDepthToRDRAM", "EnableN64DepthCompare", "EnableLegacyBlending",
    "txHiresEnable",             "EnableCustomSettings"};
constexpr std::array<const char*, 2> CORE_KEYS = {"R4300Emulator", "CountPerOp"};

// pending folders of the captures alive in this process (CleanPendingFolders keeps them)
std::mutex s_pending_mutex;
std::set<std::string> s_pending_folders;
std::atomic<u32> s_pending_counter{0};

// Holds the emulation thread's tick while a report captures or loads (the server may be off).
class TickHold final
{
  public:
    TickHold() : m_held(Agent::EmuThread::Get().Acquire())
    {
    }
    ~TickHold()
    {
        if (m_held)
        {
            Agent::EmuThread::Get().Release();
        }
    }
    TickHold(const TickHold&) = delete;
    TickHold& operator=(const TickHold&) = delete;

    void Require() const
    {
        if (!m_held)
        {
            throw ToolError("The core has no agent functions (Agent_SetTick): issue reports need RMG-VR's core.");
        }
    }

  private:
    bool m_held;
};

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

QString ToQString(const std::string& utf8)
{
    return QString::fromUtf8(utf8.data(), static_cast<qsizetype>(utf8.size()));
}

bool SavePng(const std::string& path, const std::vector<u8>& rgb, u32 width, u32 height)
{
    if (width == 0 || height == 0 || rgb.size() < static_cast<size_t>(width) * height * 3)
    {
        return false;
    }
    std::error_code error;
    std::filesystem::create_directories(ToPath(path).parent_path(), error);
    const QImage image(rgb.data(), static_cast<int>(width), static_cast<int>(height), static_cast<int>(width) * 3,
                       QImage::Format_RGB888);
    return image.save(ToQString(path), "PNG");
}

std::optional<Image> LoadPng(const std::string& path)
{
    QImage image(ToQString(path));
    if (image.isNull())
    {
        return std::nullopt;
    }
    image = image.convertToFormat(QImage::Format_RGB888);
    Image result;
    result.width = static_cast<u32>(image.width());
    result.height = static_cast<u32>(image.height());
    result.rgb.resize(static_cast<size_t>(result.width) * result.height * 3);
    for (u32 y = 0; y < result.height; y++)
    {
        std::memcpy(result.rgb.data() + static_cast<size_t>(y) * result.width * 3,
                    image.constScanLine(static_cast<int>(y)), static_cast<size_t>(result.width) * 3);
    }
    return result;
}

void WriteText(Capture& capture, const std::string& relative, const std::string& text)
{
    if (!WriteTextFile(capture.folder + "/" + relative, text))
    {
        capture.warnings.push_back(std::format("{} could not be written.", relative));
    }
}

std::string ImageLabel(bool vr, u32 eye)
{
    if (!vr)
    {
        return "RMG's window";
    }
    return eye == 0 ? "Left eye" : "Right eye";
}

const char* LayerText(int layer)
{
    switch (layer)
    {
    case 1:
        return "the projection layer (immersive 3D)";
    case 2:
        return "the screen layer (the game on the virtual screen, mono)";
    case 3:
        return "the screen layer (the game on the virtual screen, stereo)";
    default:
        return "no layer";
    }
}

const char* CpuEmulatorName(int emulator)
{
    switch (emulator)
    {
    case 0:
        return "pure interpreter";
    case 1:
        return "cached interpreter";
    case 2:
        return "dynamic recompiler";
    default:
        return "unknown";
    }
}

const char* OSName()
{
#if defined(_WIN32)
    return "Windows";
#elif defined(__APPLE__)
    return "macOS";
#elif defined(__linux__)
    return "Linux";
#else
    return "other";
#endif
}

// ---------------------------------------------------------------------------------------- settings

// Settings that may hold paths, accounts, addresses or secrets are left out of a report: by their name,
// and any value that looks like a path or an address.
bool IsPrivateSetting(std::string_view section, std::string_view key, std::string_view value)
{
    if (value.find('\\') != std::string_view::npos || value.find(":/") != std::string_view::npos ||
        value.starts_with('/') || value.starts_with('~') || value.find('@') != std::string_view::npos)
    {
        return true;
    }
    const std::string lower = Agent::ToLower(std::string(section) + "." + std::string(key));
    static constexpr std::array<std::string_view, 10> PRIVATE = {"path",  "dir",      "folder", "token", "password",
                                                                 "secret", "user",    "account", "address", "file"};
    return std::ranges::any_of(PRIVATE, [&lower](std::string_view word) { return lower.find(word) != std::string::npos; });
}

using ConfigSections = std::map<std::string, std::vector<std::pair<std::string, std::string>>>;

// mupen64plus.cfg as saved: the sections' keys and values (strings unquoted)
ConfigSections ReadConfigFile()
{
    ConfigSections sections;
    std::string text;
    if (!ReadTextFile(ToUtf8(CoreGetUserConfigDirectory() / "mupen64plus.cfg"), &text))
    {
        return sections;
    }
    std::string section;
    size_t start = 0;
    while (start < text.size())
    {
        size_t end = text.find('\n', start);
        if (end == std::string::npos)
        {
            end = text.size();
        }
        const std::string_view line = Agent::StripWhitespace(std::string_view(text).substr(start, end - start));
        start = end + 1;
        if (line.empty() || line.front() == '#' || line.front() == ';')
        {
            continue;
        }
        if (line.front() == '[' && line.back() == ']')
        {
            section = std::string(line.substr(1, line.size() - 2));
            continue;
        }
        const size_t equals = line.find('=');
        if (equals == std::string_view::npos || section.empty())
        {
            continue;
        }
        const std::string key(Agent::StripWhitespace(line.substr(0, equals)));
        std::string value(Agent::StripWhitespace(line.substr(equals + 1)));
        if (value.size() >= 2 && value.front() == '"' && value.back() == '"')
        {
            value = value.substr(1, value.size() - 2);
        }
        sections[section].emplace_back(key, value);
    }
    return sections;
}

std::string FindConfigValue(const ConfigSections& sections, const std::string& section, const std::string& key)
{
    const auto it = sections.find(section);
    if (it == sections.end())
    {
        return {};
    }
    for (const auto& [name, value] : it->second)
    {
        if (name == key)
        {
            return value;
        }
    }
    return {};
}

std::vector<std::pair<std::string, std::string>> ConfigSettings(const ConfigSections& sections)
{
    std::vector<std::pair<std::string, std::string>> settings;
    for (const char* key : GLIDEN64_KEYS)
    {
        if (const std::string value = FindConfigValue(sections, "Video-GLideN64", key); !value.empty())
        {
            settings.emplace_back(std::string("GLideN64.") + key, value);
        }
    }
    for (const char* key : CORE_KEYS)
    {
        if (const std::string value = FindConfigValue(sections, "Core", key); !value.empty())
        {
            settings.emplace_back(std::string("Core.") + key, value);
        }
    }
    return settings;
}

struct SettingsDump
{
    std::vector<std::pair<std::string, std::string>> vr;
    std::string unsaved;
    std::string cheats;
};

std::string DumpSettings(const SettingsDump& dump, const ConfigSections& sections, int cpu)
{
    std::string text = "The settings when the report was made: the VR settings as RMG had them (with the agent's "
                       "unsaved changes), GLideN64's and the core's as saved in mupen64plus.cfg. Paths and accounts "
                       "are left out.\n";
    text += "\n[VR settings]\n";
    for (const auto& [key, value] : dump.vr)
    {
        text += std::format("{} = {}\n", key, value);
    }
    if (!dump.unsaved.empty())
    {
        text += std::format("Changed by the agent and not saved: {}\n", dump.unsaved);
    }
    for (const char* section : {"Core", "Video-GLideN64"})
    {
        text += std::format("\n[{}]\n", section);
        const auto it = sections.find(section);
        if (it == sections.end())
        {
            text += "(not in mupen64plus.cfg)\n";
            continue;
        }
        for (const auto& [key, value] : it->second)
        {
            if (!IsPrivateSetting(section, key, value))
            {
                text += std::format("{} = {}\n", key, value);
            }
        }
    }
    text += std::format("\nThe CPU emulator running: {}.\n", CpuEmulatorName(cpu));
    return text;
}

// The enabled cheats and the settings, on RMG's UI thread
SettingsDump ReadSettingsOnUi(const std::string& md5)
{
    return Agent::RunOnUiThread<SettingsDump>([md5] {
        SettingsDump dump;
        dump.vr = Agent::GetVRSettingValues(md5);
        dump.unsaved = Agent::DescribeUnsavedVRSettings();
        std::vector<CoreCheat> cheats;
        if (!CoreGetCurrentCheats("", cheats))
        {
            dump.cheats = "RMG could not read the game's cheat files.\n";
            return dump;
        }
        u32 enabled = 0;
        for (const CoreCheat& cheat : cheats)
        {
            if (!CoreIsCheatEnabled("", cheat))
            {
                continue;
            }
            enabled++;
            dump.cheats += cheat.Name + "\n";
            for (const CoreCheatCode& code : cheat.CheatCodes)
            {
                dump.cheats += std::format("  {:08X} {:04X}{}\n", code.Address, static_cast<u32>(code.Value) & 0xFFFF,
                                           code.UseOptions ? " (an option sets part of it)" : "");
            }
        }
        dump.cheats = std::format("The game's cheats enabled in RMG ({} of {}); the agent's temporary codes are not "
                                  "listed.\n\n",
                                  enabled, cheats.size()) +
                      dump.cheats;
        return dump;
    });
}

std::string DumpLog()
{
    std::string text = "The last log lines (the core's, the plugins' and the agent server's), oldest first.\n\n";
    for (const Agent::LogBuffer::Line& line : Agent::LogBuffer::Get().GetLines(0))
    {
        text += line.text;
        text += '\n';
    }
    return text;
}

// ---------------------------------------------------------------------------------------- capture

struct MapRead
{
    bool ok = false;
    std::string error;
    vragent_draw_map map[2]{};
    std::vector<u16> cells[2];
    std::vector<vragent_draw> draws;
    vragent_info info{};
};

MapRead ReadMapState()
{
    return Agent::RunOnEmuThread<MapRead>([] {
        MapRead read;
        read.ok = CoreAgentGfxGetDrawMap(0, read.map[0], nullptr);
        if (!read.ok)
        {
            read.error = CoreGetError();
        }
        return read;
    });
}

MapRead ReadMaps()
{
    return Agent::RunOnEmuThread<MapRead>([] {
        MapRead read;
        read.ok = CoreAgentGfxGetDrawMap(0, read.map[0], &read.cells[0]) &&
                  CoreAgentGfxGetDrawMap(1, read.map[1], &read.cells[1]) && CoreAgentGfxGetInfo(read.info) &&
                  CoreAgentGfxGetDraws(0, read.info.draws, read.draws);
        if (!read.ok)
        {
            read.error = CoreGetError();
        }
        return read;
    });
}

DrawMap ToDrawMap(const vragent_draw_map& info, std::vector<u16> cells)
{
    DrawMap map;
    if (info.width == 0 || info.height == 0 || cells.size() != static_cast<size_t>(info.width) * info.height)
    {
        return map;
    }
    map.width = info.width;
    map.height = info.height;
    map.cells = std::move(cells);
    if (MAP_ROWS_BOTTOM_UP)
    {
        for (u32 y = 0; y < map.height / 2; y++)
        {
            std::swap_ranges(map.cells.begin() + static_cast<size_t>(y) * map.width,
                             map.cells.begin() + static_cast<size_t>(y + 1) * map.width,
                             map.cells.begin() + static_cast<size_t>(map.height - 1 - y) * map.width);
        }
    }
    return map;
}

std::string HeadJson(const CoreAgentVRInfo& vr)
{
    picojson::object root;
    picojson::object head;
    head["yaw"] = picojson::value(static_cast<double>(vr.head.yaw));
    head["pitch"] = picojson::value(static_cast<double>(vr.head.pitch));
    head["roll"] = picojson::value(static_cast<double>(vr.head.roll));
    head["x"] = picojson::value(static_cast<double>(vr.head.x));
    head["y"] = picojson::value(static_cast<double>(vr.head.y));
    head["z"] = picojson::value(static_cast<double>(vr.head.z));
    root["head"] = picojson::value(std::move(head));
    root["head_note"] = picojson::value(std::string(
        "from home: degrees (positive yaw turns right, pitch looks up, roll tilts left), metres (right, up, back)"));
    picojson::array fov;
    for (int eye = 0; eye < 2; eye++)
    {
        picojson::array angles;
        for (int i = 0; i < 4; i++)
        {
            angles.emplace_back(static_cast<double>(vr.fov[eye][i]));
        }
        fov.emplace_back(std::move(angles));
    }
    root["fov"] = picojson::value(std::move(fov));
    root["fov_note"] = picojson::value(std::string("per eye (left, right): left, right, up, down, degrees"));
    root["agent_head"] = picojson::value(vr.agentHead);
    root["simulated"] = picojson::value(vr.simulated);
    root["layer"] = picojson::value(static_cast<double>(vr.layer));
    root["eye_width"] = picojson::value(static_cast<double>(vr.imageWidth));
    root["eye_height"] = picojson::value(static_cast<double>(vr.imageHeight));
    return picojson::value(std::move(root)).serialize(true);
}

std::string FormatHead(const HeadPose& head)
{
    return std::format("yaw {:.1f}, pitch {:.1f}, roll {:.1f} deg; x {:.2f}, y {:.2f}, z {:.2f} m", head.yaw,
                       head.pitch, head.roll, head.x, head.y, head.z);
}

std::vector<u8> EncodeDraws(const std::vector<vragent_draw>& draws, u32 dropped)
{
    std::vector<u8> data(sizeof(DRAWS_MAGIC) + 4 * sizeof(u32));
    std::memcpy(data.data(), DRAWS_MAGIC, sizeof(DRAWS_MAGIC));
    const u32 header[4] = {DRAWS_VERSION, static_cast<u32>(sizeof(vragent_draw)), static_cast<u32>(draws.size()),
                           dropped};
    std::memcpy(data.data() + sizeof(DRAWS_MAGIC), header, sizeof(header));
    const size_t offset = data.size();
    data.resize(offset + draws.size() * sizeof(vragent_draw));
    if (!draws.empty())
    {
        std::memcpy(data.data() + offset, draws.data(), draws.size() * sizeof(vragent_draw));
    }
    return data;
}

bool DecodeDraws(const std::string& data, std::vector<vragent_draw>* draws, u32* dropped)
{
    const size_t header_size = sizeof(DRAWS_MAGIC) + 4 * sizeof(u32);
    if (data.size() < header_size || std::memcmp(data.data(), DRAWS_MAGIC, sizeof(DRAWS_MAGIC)) != 0)
    {
        return false;
    }
    u32 header[4];
    std::memcpy(header, data.data() + sizeof(DRAWS_MAGIC), sizeof(header));
    if (header[0] != DRAWS_VERSION || header[1] != sizeof(vragent_draw) ||
        data.size() != header_size + static_cast<size_t>(header[2]) * sizeof(vragent_draw))
    {
        return false;
    }
    draws->resize(header[2]);
    if (header[2] > 0)
    {
        std::memcpy(draws->data(), data.data() + header_size, static_cast<size_t>(header[2]) * sizeof(vragent_draw));
    }
    *dropped = header[3];
    return true;
}

void WriteDrawMaps(Capture& capture, const MapRead& read, const Agent::ElementCapture& elements)
{
    for (u32 eye = 0; eye < 2; eye++)
    {
        const DrawMap& map = capture.maps[eye];
        if (!map.Has())
        {
            continue;
        }
        std::vector<u8> rgb(static_cast<size_t>(map.width) * map.height * 3);
        for (size_t i = 0; i < map.cells.size(); i++)
        {
            const u32 value = map.cells[i];
            rgb[i * 3 + 0] = static_cast<u8>(value >> 16);
            rgb[i * 3 + 1] = static_cast<u8>(value >> 8);
            rgb[i * 3 + 2] = static_cast<u8>(value);
        }
        const std::string relative = eye == 0 ? "capture/drawmap-left.png" : "capture/drawmap-right.png";
        if (!SavePng(capture.folder + "/" + relative, rgb, map.width, map.height))
        {
            capture.warnings.push_back(std::format("{} could not be written.", relative));
        }
    }
    std::string text = std::format(
        "drawmap-left.png, drawmap-right.png: the draw on top in each cell of the eye's picture, as its index + 1 in "
        "24-bit RGB (R high, B low; 0: nothing drawn there). The cells cover the whole eye picture: GLideN64 renders "
        "each eye's walk of the display lists into the game's frame buffer, which the presenter stretches over the "
        "eye's view. The N64 picture is {}x{} (colour image at 0x{:08X}).\n"
        "How: after each draw of the picture GLideN64 scales its frame buffer down to the cells (nearest) and reads "
        "it back; the cells that changed get the draw. A draw that leaves a cell's colour unchanged is not seen "
        "there, and details thinner than a cell can be missed.\n",
        read.map[0].picture_width, read.map[0].picture_height, read.map[0].color_image);
    for (u32 eye = 0; eye < 2; eye++)
    {
        text += std::format("{} eye: {}x{} cells, {} draws on top somewhere, {} samples in {} ms.\n",
                            eye == 0 ? "Left" : "Right", read.map[eye].width, read.map[eye].height,
                            read.map[eye].mapped, read.map[eye].samples, read.map[eye].milliseconds);
    }
    text += std::format("Draws recorded: {}{}.\n", elements.draws.size(),
                        elements.dropped > 0 ? std::format(" (and {} past the limit, not recorded)", elements.dropped)
                                             : "");
    WriteText(capture, "capture/drawmap.txt", text);
}

void WriteCaptureFiles(Capture& capture, const std::optional<MapRead>& read)
{
    for (const Image& image : capture.images)
    {
        const std::string relative = GetScreenshotFile(capture.vr, image.eye);
        if (!SavePng(capture.folder + "/" + relative, image.rgb, image.width, image.height))
        {
            capture.warnings.push_back(std::format("{} could not be written.", relative));
        }
    }
    if (capture.draws && read)
    {
        const Agent::ElementCapture& elements = *capture.draws;
        WriteText(capture, "capture/summary.txt", Agent::SummarizeElementCapture(elements));
        std::string draws = "Every draw of the captured picture in drawing order: f<frame>#<index>, its element, kind, "
                            "bounds (N64 pixels), vertices, automatic placement, rule, result. The pins and the draw "
                            "maps use the index.\n\n";
        for (u32 i = 0; i < elements.draws.size(); i++)
        {
            draws += Agent::FormatDrawLine(elements, i) + "\n";
        }
        WriteText(capture, "capture/draws.txt", draws);
        std::string list = "The captured picture's elements: its draws grouped by signature, numbered e<n> in order of "
                           "first draw (as list_elements; load_report makes this the agent's last capture).\n\n";
        for (u32 i = 0; i < elements.elements.size(); i++)
        {
            list += Agent::FormatElementLine(elements, i) + "\n";
        }
        WriteText(capture, "capture/elements.txt", list);
        const std::vector<u8> binary = EncodeDraws(elements.draws, elements.dropped);
        if (!WriteTextFile(capture.folder + "/capture/draws.bin", std::string(binary.begin(), binary.end())))
        {
            capture.warnings.push_back("capture/draws.bin could not be written.");
        }
        WriteDrawMaps(capture, *read, elements);
    }
}

// The settings, rules, cheats and log files, and the facts that come from them.
void WriteConfigFiles(Capture& capture, const std::optional<vragent_info>& gfx, int cpu)
{
    const ConfigSections sections = ReadConfigFile();
    SettingsDump dump;
    try
    {
        dump = ReadSettingsOnUi(capture.md5);
    }
    catch (const std::exception& e)
    {
        capture.warnings.push_back(std::format("The VR settings and cheats could not be read: {}", e.what()));
    }
    capture.settings = dump.vr;
    for (auto& setting : ConfigSettings(sections))
    {
        capture.settings.push_back(std::move(setting));
    }
    WriteText(capture, "config/settings.txt", DumpSettings(dump, sections, cpu));
    WriteText(capture, "config/cheats.txt", dump.cheats.empty() ? std::string("(not read)\n") : dump.cheats);

    if (gfx)
    {
        std::string fact = std::format("{} rule(s) in effect, {} in the rules file", gfx->rules, gfx->file_rules);
        if (gfx->session_edits > 0)
        {
            fact += std::format(", {} agent edit(s) not saved (the pictures show them; the copy is the file)",
                                gfx->session_edits);
        }
        capture.facts.emplace_back("Element rules", fact);
        const std::string rules_path(gfx->rules_path);
        std::error_code error;
        if (!rules_path.empty() && std::filesystem::exists(ToPath(rules_path), error))
        {
            std::string rules;
            if (!ReadTextFile(rules_path, &rules) || !WriteTextFile(capture.folder + "/config/element-rules.ini", rules))
            {
                capture.warnings.push_back("The element rules file could not be copied.");
            }
        }
    }
    WriteText(capture, "log.txt", DumpLog());
}

std::string ReadSpeed()
{
    if (Agent::IsPaused())
    {
        return std::format("paused (speed factor {} %)", CoreGetSpeedFactor());
    }
    const Agent::Counters before = Agent::GetCounters();
    const auto start = std::chrono::steady_clock::now();
    std::this_thread::sleep_for(300ms);
    const Agent::Counters after = Agent::GetCounters();
    const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    return std::format("{:.0f} VI/s, {:.0f} frames/s (speed factor {} %)",
                       static_cast<double>(after.vis - before.vis) / seconds,
                       static_cast<double>(after.frames - before.frames) / seconds, CoreGetSpeedFactor());
}

// ----------------------------------------------------------------------------------------- pins

// a 3x5 digit font for the pin numbers
constexpr std::array<std::array<u8, 5>, 10> DIGITS = {{
    {0b111, 0b101, 0b101, 0b101, 0b111},
    {0b010, 0b110, 0b010, 0b010, 0b111},
    {0b111, 0b001, 0b111, 0b100, 0b111},
    {0b111, 0b001, 0b111, 0b001, 0b111},
    {0b101, 0b101, 0b111, 0b001, 0b001},
    {0b111, 0b100, 0b111, 0b001, 0b111},
    {0b111, 0b100, 0b111, 0b101, 0b111},
    {0b111, 0b001, 0b001, 0b001, 0b001},
    {0b111, 0b101, 0b111, 0b101, 0b111},
    {0b111, 0b101, 0b111, 0b001, 0b111},
}};

struct Canvas
{
    std::vector<u8>& rgb;
    int width;
    int height;

    void Set(int x, int y, std::array<u8, 3> color)
    {
        if (x < 0 || y < 0 || x >= width || y >= height)
        {
            return;
        }
        u8* pixel = &rgb[(static_cast<size_t>(y) * width + x) * 3];
        pixel[0] = color[0];
        pixel[1] = color[1];
        pixel[2] = color[2];
    }
    void Fill(int x0, int y0, int x1, int y1, std::array<u8, 3> color)
    {
        for (int y = std::max(0, y0); y < std::min(height, y1); ++y)
        {
            for (int x = std::max(0, x0); x < std::min(width, x1); ++x)
            {
                Set(x, y, color);
            }
        }
    }
    void Ring(int cx, int cy, int radius, int thickness, std::array<u8, 3> color)
    {
        const int outer = radius * radius;
        const int inner = (radius - thickness) * (radius - thickness);
        for (int y = -radius; y <= radius; ++y)
        {
            for (int x = -radius; x <= radius; ++x)
            {
                const int d = x * x + y * y;
                if (d <= outer && d >= inner)
                {
                    Set(cx + x, cy + y, color);
                }
            }
        }
    }
    void Frame(int x0, int y0, int x1, int y1, int thickness, std::array<u8, 3> color)
    {
        Fill(x0, y0, x1, y0 + thickness, color);
        Fill(x0, y1 - thickness, x1, y1, color);
        Fill(x0, y0, x0 + thickness, y1, color);
        Fill(x1 - thickness, y0, x1, y1, color);
    }
    // the number on a dark label whose top left is (x, y)
    void Number(int x, int y, u32 number, int scale)
    {
        const std::string digits = std::to_string(number);
        const int label_w = (static_cast<int>(digits.size()) * 4 + 1) * scale;
        const int label_h = 7 * scale;
        Fill(x, y, x + label_w, y + label_h, {0, 0, 0});
        for (size_t i = 0; i < digits.size(); ++i)
        {
            const auto& glyph = DIGITS[static_cast<size_t>(digits[i] - '0')];
            for (int row = 0; row < 5; ++row)
            {
                for (int col = 0; col < 3; ++col)
                {
                    if ((glyph[static_cast<size_t>(row)] & (0b100 >> col)) == 0)
                    {
                        continue;
                    }
                    const int px = x + (1 + static_cast<int>(i) * 4 + col) * scale;
                    const int py = y + (1 + row) * scale;
                    Fill(px, py, px + scale, py + scale, {255, 230, 0});
                }
            }
        }
    }
};

std::string PinText(const Capture& capture, const Pin& pin)
{
    if (pin.frame >= 0)
    {
        std::string text = std::format("Pin {}, frame {} of the recording ({}): {}\n", pin.number, pin.frame,
                                       GetFrameFile(static_cast<u32>(pin.frame)),
                                       pin.note.empty() ? "(no note)" : pin.note);
        text += pin.box ? std::format("A box from {:.1f}%,{:.1f}% to {:.1f}%,{:.1f}% of the frame.\n\n", pin.u * 100.0f,
                                      pin.v * 100.0f, pin.u2 * 100.0f, pin.v2 * 100.0f)
                        : std::format("At {:.1f}%,{:.1f}% of the frame.\n\n", pin.u * 100.0f, pin.v * 100.0f);
        text += std::format("pins/frame-{:06}.png shows it. No draw: the draw map is the report picture's. "
                            "play_report frame={} stops the recording's playback on that frame, then capture_frame "
                            "and screenshot look at it.\n",
                            pin.frame, pin.frame);
        return text;
    }
    std::string text = std::format("Pin {}, {}: {}\n", pin.number,
                                   !capture.vr ? "RMG's window" : (pin.eye == 0 ? "left eye" : "right eye"),
                                   pin.note.empty() ? "(no note)" : pin.note);
    text += pin.box ? std::format("A box from {:.1f}%,{:.1f}% to {:.1f}%,{:.1f}% of the picture (its centre picks the "
                                  "draw).\n\n",
                                  pin.u * 100.0f, pin.v * 100.0f, pin.u2 * 100.0f, pin.v2 * 100.0f)
                    : std::format("At {:.1f}%,{:.1f}% of the picture.\n\n", pin.u * 100.0f, pin.v * 100.0f);
    std::optional<u32> index;
    if (capture.draws && pin.draw >= 0)
    {
        index = Agent::FindElementDraw(*capture.draws, 0, static_cast<u32>(pin.draw));
    }
    if (index)
    {
        const Agent::ElementCapture& elements = *capture.draws;
        text += std::format("The draw on top there in the {} eye's draw map:\n\n", pin.eye == 0 ? "left" : "right");
        text += Agent::DescribeElementDraw(elements, *index) + "\n\n";
        text += "Its element: " + Agent::FormatElementLine(elements, elements.element_of[*index]) + "\n\n";
        text += "f0#<index> and e<n> name this report's capture (capture/draws.txt, capture/elements.txt): "
                "load_report makes it the agent's last capture, so get_draw, set_preview and set_element_rule take "
                "them.\n";
    }
    else if (!capture.vr)
    {
        text += "No draw: outside a VR session there is no draw map.\n";
    }
    else if (capture.maps[pin.eye].Has())
    {
        text += "Nothing is drawn there in the draw map.\n";
    }
    else
    {
        text += "No draw map: the draw is unknown (see report.md's \"could not get\" list).\n";
    }
    return text;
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

const Image* Capture::FindImage(std::uint32_t eye) const
{
    const auto it = std::ranges::find_if(images, [&](const Image& image) { return image.eye == eye; });
    return it != images.end() ? &*it : nullptr;
}

bool IsVRSessionShowingPictures()
{
    return Agent::HasVRPictures();
}

std::shared_ptr<Capture> CaptureReport(const CaptureOptions& options, std::string* error)
{
    auto capture = std::make_shared<Capture>();
    try
    {
        TickHold tick;
        tick.Require();
        const std::optional<Agent::CallGate::Ticket> ticket = EnterGate(options.enter_gate);
        Agent::RequireGame();
        Agent::RequireAgentCore();
        if (CoreHasInitNetplay())
        {
            throw ToolError("Issue reports are not available during netplay.");
        }
        if (Agent::IsStoppedByDebugger())
        {
            throw ToolError("The game is stopped by the agent's debugger: let it go on first.");
        }
        if (const std::string stuck = Agent::DescribeStuckEmulation(); !stuck.empty())
        {
            throw ToolError(stuck);
        }

        capture->created = GetLocalTimeString();
        if (const std::optional<Agent::RomInfo> rom = Agent::GetRomInfo())
        {
            capture->game_id = rom->game_id;
            capture->game_name = rom->name;
            capture->good_name = rom->good_name;
            capture->md5 = rom->md5;
        }
        // a recording's report goes into its folder (recording/ is there)
        capture->folder = options.recording ? options.recording->folder : CreatePendingFolder(capture->created);
        capture->recording = options.recording;

        const std::string speed = ReadSpeed();
        capture->was_paused = Agent::IsPaused();
        Agent::PauseEmulation();

        CoreAgentVRInfo vr;
        capture->vr = Agent::HasVRPictures() && CoreAgentGetVRInfo(vr);
        if (capture->vr)
        {
            // the eye pictures drawn from now on are copied
            CoreAgentSetEyeCapture(60);
        }

        // The savestate first: one frame step, then the picture.
        bool saved = false;
        try
        {
            Agent::SaveStateFile(ToPath(capture->folder + "/state.sav"));
            saved = FileExists(capture->folder + "/state.sav");
            if (!saved)
            {
                capture->warnings.push_back("The savestate was not written (see log.txt).");
            }
        }
        catch (const std::exception& e)
        {
            capture->warnings.push_back(std::format("No savestate: {}", e.what()));
        }

        int steps = 0;
        std::optional<MapRead> maps;
        if (capture->vr)
        {
            CoreAgentGetVRInfo(vr);
            if (!CoreHasAgentGfxDrawMap())
            {
                capture->warnings.push_back("The video plugin has no draw map (RMG-VR's GLideN64, VRAgent version 2): "
                                            "the pins keep their place only.");
            }
            else if (vr.layer != 1)
            {
                capture->warnings.push_back(std::format("The game was on {}: no draw map (GLideN64 places no element "
                                                        "there), the pins keep their place only.",
                                                        LayerText(vr.layer)));
            }
            else
            {
                const int id = Agent::RunOnEmuThread<int>([] { return CoreAgentGfxCaptureEx(1, VRAGENT_CAPTURE_DRAW_MAP); });
                if (id < 0)
                {
                    capture->warnings.push_back("No draw map: " + CoreGetError());
                }
                else
                {
                    MapRead state;
                    for (u32 i = 0; i < MAX_MAP_STEPS; i++)
                    {
                        if (Agent::AdvanceFrames(1) == 0)
                        {
                            break;
                        }
                        steps++;
                        state = ReadMapState();
                        if (!state.ok || state.map[0].state != VRAGENT_MAP_RECORDING)
                        {
                            break;
                        }
                    }
                    if (state.ok && state.map[0].state == VRAGENT_MAP_DONE)
                    {
                        maps = ReadMaps();
                        if (!maps->ok)
                        {
                            capture->warnings.push_back("The draw map could not be read: " + maps->error);
                            maps.reset();
                        }
                    }
                    else
                    {
                        capture->warnings.push_back(
                            !state.ok ? "No draw map: " + state.error
                            : state.map[0].state == VRAGENT_MAP_NO_PICTURE
                                ? std::string("No draw map: no immersive picture came (the game went to the virtual "
                                              "screen, or drew nothing).")
                                : std::format("No draw map: its picture was not shown within {} frame steps.", steps));
                        Agent::RunOnEmuThread<int>([] { return CoreAgentGfxCapture(0); });
                    }
                }
            }

            if (maps)
            {
                // the eye copies must be the map's picture: copied at the same present
                const u64 frame_id = maps->map[0].frame_id;
                Agent::WaitUntil([&] { return CoreAgentGetVRInfo(vr) && vr.capturedFrameId >= frame_id; }, 1s);
                if (vr.capturedFrameId != 0 && vr.capturedFrameId != frame_id)
                {
                    capture->warnings.push_back(std::format("The eye pictures were drawn with the views of frame {}, the "
                                                            "draw map with frame {}'s: the pins may be a frame off.",
                                                            vr.capturedFrameId, frame_id));
                }
            }

            struct Eyes
            {
                CoreAgentEyePicture picture[2];
                std::string error;
            };
            const Eyes eyes = Agent::RunOnEmuThread<Eyes>([] {
                Eyes read;
                for (int eye = 0; eye < 2; eye++)
                {
                    if (!CoreAgentReadEye(eye, read.picture[eye]))
                    {
                        read.error = CoreGetError();
                        break;
                    }
                }
                return read;
            });
            if (!eyes.error.empty())
            {
                capture->warnings.push_back("The eye pictures could not be read: " + eyes.error);
            }
            else
            {
                for (u32 eye = 0; eye < 2; eye++)
                {
                    const CoreAgentEyePicture& picture = eyes.picture[eye];
                    Image image;
                    image.label = ImageLabel(true, eye);
                    image.eye = eye;
                    image.width = static_cast<u32>(picture.width);
                    image.height = static_cast<u32>(picture.height);
                    image.rgb = picture.rgb;
                    capture->images.push_back(std::move(image));
                }
            }

            CoreAgentGetVRInfo(vr);
            HeadPose head;
            head.yaw = vr.head.yaw;
            head.pitch = vr.head.pitch;
            head.roll = vr.head.roll;
            head.x = vr.head.x;
            head.y = vr.head.y;
            head.z = vr.head.z;
            capture->head = head;
            WriteText(*capture, "vr/head.json", HeadJson(vr));
        }
        else
        {
            struct Picture
            {
                std::vector<u8> rgb;
                int width = 0;
                int height = 0;
                std::string error;
            };
            const Picture picture = Agent::RunOnEmuThread<Picture>([] {
                Picture read;
                if (!CoreAgentReadScreen(read.rgb, read.width, read.height))
                {
                    read.error = CoreGetError();
                }
                return read;
            });
            if (!picture.error.empty())
            {
                capture->warnings.push_back("No screenshot: " + picture.error);
            }
            else
            {
                Image image;
                image.label = ImageLabel(false, 0);
                image.width = static_cast<u32>(picture.width);
                image.height = static_cast<u32>(picture.height);
                image.rgb = picture.rgb;
                capture->images.push_back(std::move(image));
            }
            capture->warnings.push_back("No VR session: no draw map, the pins keep their place only.");
        }
        capture->frames_to_picture = saved ? steps : -1;

        // the facts
        auto& facts = capture->facts;
        std::optional<vragent_info> gfx;
        if (CoreHasAgentGfx())
        {
            struct Info
            {
                bool ok = false;
                vragent_info info{};
            };
            const Info info = Agent::RunOnEmuThread<Info>([] {
                Info read;
                read.ok = CoreAgentGfxGetInfo(read.info);
                return read;
            });
            if (info.ok)
            {
                gfx = info.info;
            }
        }
        if (capture->vr)
        {
            facts.emplace_back("Mode", std::format("VR, the picture in {}", LayerText(vr.layer)));
            facts.emplace_back("Headset", vr.simulated ? "simulated (no headset)" : "an OpenXR runtime");
            facts.emplace_back("Eye images", std::format("{}x{}", vr.imageWidth, vr.imageHeight));
            static const char* const tracking[] = {"6DoF", "3DoF (rotation only)", "none (the picture follows the head)"};
            facts.emplace_back("Tracking",
                               vr.trackingMode >= 0 && vr.trackingMode <= 2 ? tracking[vr.trackingMode] : "?");
            if (capture->head)
            {
                facts.emplace_back("Head pose", FormatHead(*capture->head) + (vr.agentHead ? " (the agent's pose)" : ""));
            }
        }
        else
        {
            facts.emplace_back("Mode", "no VR session (RMG's window)");
        }
        if (maps)
        {
            facts.emplace_back("N64 picture", std::format("{}x{} at 0x{:08X}", maps->map[0].picture_width,
                                                          maps->map[0].picture_height, maps->map[0].color_image));
            facts.emplace_back("Draw map",
                               std::format("left {}x{} cells ({} draws on top), right {}x{} ({}); {} draws; {} ms",
                                           maps->map[0].width, maps->map[0].height, maps->map[0].mapped,
                                           maps->map[1].width, maps->map[1].height, maps->map[1].mapped,
                                           maps->draws.size(), maps->map[0].milliseconds + maps->map[1].milliseconds));
            capture->maps[0] = ToDrawMap(maps->map[0], std::move(maps->cells[0]));
            capture->maps[1] = ToDrawMap(maps->map[1], std::move(maps->cells[1]));
            const u32 dropped = maps->info.dropped;
            capture->draws = std::make_shared<const Agent::ElementCapture>(Agent::MakeElementCapture(
                maps->info.capture_id, maps->info.rom_name, std::move(maps->draws), dropped));
            if (dropped > 0)
            {
                capture->warnings.push_back(std::format("{} draws past GLideN64's limit were not recorded.", dropped));
            }
        }
        const int cpu = CoreAgentGetCpuEmulator();
        if (capture->recording)
        {
            facts.emplace_back("Recording", DescribeRecording(*capture->recording));
        }
        facts.emplace_back("CPU emulator", CpuEmulatorName(cpu));
        facts.emplace_back("Speed before the report", speed);
        facts.emplace_back("RMG", CoreGetVersion());
        facts.emplace_back("System", OSName());

        WriteCaptureFiles(*capture, maps);
        WriteConfigFiles(*capture, gfx, cpu);
        // the GLideN64 settings that change what is seen
        for (const auto& [key, value] : capture->settings)
        {
            if (key == "GLideN64.UseNativeResolutionFactor")
            {
                facts.emplace_back("Internal resolution", value == "0" ? "the window's" : value + "x native");
            }
            else if (key == "GLideN64.MultiSampling")
            {
                facts.emplace_back("Multisampling", value == "0" ? "off" : value + "x");
            }
        }
        if (capture->images.empty())
        {
            throw ToolError("No picture could be captured: " +
                            (capture->warnings.empty() ? std::string("unknown") : capture->warnings.back()));
        }
        return capture;
    }
    catch (const std::exception& e)
    {
        if (error != nullptr)
        {
            *error = e.what();
        }
        if (options.recording)
        {
            // the recording's folder stays for the caller
            capture->folder.clear();
        }
        DiscardCapture(*capture);
        return nullptr;
    }
}

bool QuickReport(std::string* message, std::string* error, std::optional<RecordingSummary> recording)
{
    TickHold tick;
    // the headset shows how it went; the game goes on as it was
    const auto notice = [](const std::string& text) {
        if (!CoreHasAgentGfxDrawMap())
        {
            return;
        }
        try
        {
            Agent::RunOnEmuThread<bool>([text] { return CoreAgentGfxNotice(text, 4000); });
        }
        catch (const std::exception&)
        {
            // the notice is a courtesy
        }
    };
    const auto resume = [] {
        try
        {
            Agent::ResumeEmulation();
        }
        catch (const std::exception& e)
        {
            Agent::LogBuffer::Get().AddServerLine(std::string("issue report: ") + e.what());
        }
    };
    const bool was_running = Agent::IsGameRunning() && !Agent::IsPaused();
    const auto fail = [&] {
        if (was_running && Agent::IsGameRunning() && Agent::IsPaused())
        {
            resume();
        }
        notice("Issue report failed: " + (error != nullptr ? *error : std::string("see RMG")));
        return false;
    };

    CaptureOptions options;
    options.recording = std::move(recording);
    const std::shared_ptr<Capture> capture = CaptureReport(options, error);
    if (!capture)
    {
        if (options.recording)
        {
            // nothing captures it again in the headset
            DeletePendingFolder(options.recording->folder);
        }
        return fail();
    }
    Report report;
    report.title = "Issue at " + capture->created.substr(11, 5);
    report.needs_notes = true;
    if (!SaveReport(*capture, report, error))
    {
        DiscardCapture(*capture);
        return fail();
    }
    if (!capture->was_paused)
    {
        resume();
    }
    size_t count = 0;
    for (const Report& other : ListReports())
    {
        count += other.needs_notes ? 1 : 0;
    }
    const std::string text = std::format("Issue report saved ({} {} notes)", count, count == 1 ? "needs" : "need");
    notice(text);
    if (message != nullptr)
    {
        *message = text + ": " + report.folder;
    }
    Agent::LogBuffer::Get().AddServerLine("issue report saved in " + report.folder);
    return true;
}

std::shared_ptr<Capture> LoadCapture(const Report& report, std::string* error)
{
    auto capture = std::make_shared<Capture>();
    capture->folder = report.folder;
    capture->saved = true;
    capture->created = report.created;
    capture->game_id = report.game_id;
    capture->game_name = report.game_name;
    capture->good_name = report.good_name;
    capture->md5 = report.md5;
    capture->vr = report.vr;
    capture->frames_to_picture = report.frames_to_picture;
    capture->facts = report.facts;
    capture->settings = report.settings;
    capture->warnings = report.warnings;
    for (u32 eye = 0; eye < (report.vr ? 2u : 1u); eye++)
    {
        std::optional<Image> image = LoadPng(report.folder + "/" + GetScreenshotFile(report.vr, eye));
        if (!image)
        {
            continue;
        }
        image->label = ImageLabel(report.vr, eye);
        image->eye = eye;
        capture->images.push_back(std::move(*image));
    }
    if (capture->images.empty())
    {
        if (error != nullptr)
        {
            *error = std::format("The report's picture ({}) could not be read.", GetScreenshotFile(report.vr, 0));
        }
        return nullptr;
    }

    std::string data;
    std::vector<vragent_draw> draws;
    u32 dropped = 0;
    if (ReadTextFile(report.folder + "/capture/draws.bin", &data) && DecodeDraws(data, &draws, &dropped))
    {
        capture->draws = std::make_shared<const Agent::ElementCapture>(
            Agent::MakeElementCapture(0, report.good_name, std::move(draws), dropped));
        for (u32 eye = 0; eye < 2; eye++)
        {
            const std::optional<Image> image =
                LoadPng(report.folder + (eye == 0 ? "/capture/drawmap-left.png" : "/capture/drawmap-right.png"));
            if (!image)
            {
                continue;
            }
            DrawMap& map = capture->maps[eye];
            map.width = image->width;
            map.height = image->height;
            map.cells.resize(static_cast<size_t>(map.width) * map.height);
            for (size_t i = 0; i < map.cells.size(); i++)
            {
                const u32 value = (static_cast<u32>(image->rgb[i * 3]) << 16) |
                                  (static_cast<u32>(image->rgb[i * 3 + 1]) << 8) | image->rgb[i * 3 + 2];
                map.cells[i] = static_cast<u16>(std::min<u32>(value, 0xFFFF));
            }
        }
    }
    capture->head = ReadReportHead(report);
    return capture;
}

std::optional<HeadPose> ReadReportHead(const Report& report)
{
    std::string json;
    if (!ReadTextFile(report.folder + "/vr/head.json", &json))
    {
        return std::nullopt;
    }
    picojson::value value;
    if (!picojson::parse(value, json).empty() || !value.is<picojson::object>())
    {
        return std::nullopt;
    }
    const picojson::object& root = value.get<picojson::object>();
    const auto it = root.find("head");
    if (it == root.end() || !it->second.is<picojson::object>())
    {
        return std::nullopt;
    }
    const picojson::object& head = it->second.get<picojson::object>();
    const auto get = [&head](const char* key) {
        const auto found = head.find(key);
        return found != head.end() && found->second.is<double>() ? static_cast<float>(found->second.get<double>())
                                                                 : 0.0f;
    };
    HeadPose pose;
    pose.yaw = get("yaw");
    pose.pitch = get("pitch");
    pose.roll = get("roll");
    pose.x = get("x");
    pose.y = get("y");
    pose.z = get("z");
    return pose;
}

bool LoadReportState(const Report& report, bool enter_gate, bool head, std::string* summary, std::string* error)
{
    try
    {
        TickHold tick;
        tick.Require();
        const std::optional<Agent::CallGate::Ticket> ticket = EnterGate(enter_gate);
        Agent::RequireGame();
        const std::optional<Agent::RomInfo> rom = Agent::GetRomInfo();
        if (rom && !report.md5.empty() && !rom->md5.empty() && rom->md5 != report.md5)
        {
            throw ToolError(std::format("The report is for {} (MD5 {}), and {} runs: start that game first.",
                                        GetGameTitle(report), report.md5,
                                        !rom->good_name.empty() ? rom->good_name : rom->name));
        }
        const std::string state = report.folder + "/state.sav";
        if (!FileExists(state))
        {
            throw ToolError("The report has no savestate (see its \"could not get\" list).");
        }
        std::string text;
        if (head)
        {
            const std::optional<HeadPose> pose = ReadReportHead(report);
            if (!pose)
            {
                text += "The report has no head pose (vr/head.json): the head stays as it is.\n";
            }
            else if (!CoreHasAgentVR())
            {
                text += "The core has no agent VR functions: the head stays as it is.\n";
            }
            else
            {
                CoreAgentHead agent_head;
                agent_head.yaw = pose->yaw;
                agent_head.pitch = pose->pitch;
                agent_head.roll = pose->roll;
                agent_head.x = pose->x;
                agent_head.y = pose->y;
                agent_head.z = pose->z;
                if (!CoreAgentSetVRHead(&agent_head))
                {
                    throw ToolError("The head pose could not be set: " + CoreGetError());
                }
                text += std::format("The agent's head is the report's ({}); set_vr_pose tracked=true gives the head "
                                    "back.\n",
                                    FormatHead(*pose));
            }
        }
        Agent::PauseEmulation();
        Agent::LoadStateFile(ToPath(state));
        const u32 steps = report.frames_to_picture > 0 ? static_cast<u32>(report.frames_to_picture) : 0;
        const u32 stepped = steps > 0 ? Agent::AdvanceFrames(steps) : 0;
        text += std::format("Loaded the savestate of \"{}\" ({}) and stepped {} frame(s) to its picture{}. Emulation "
                            "is paused.\n",
                            report.title, report.created, stepped,
                            report.frames_to_picture < 0 ? " (the report does not say how many)" : "");
        if (summary != nullptr)
        {
            *summary = text;
        }
        return true;
    }
    catch (const std::exception& e)
    {
        if (error != nullptr)
        {
            *error = e.what();
        }
        return false;
    }
}

std::string CreatePendingFolder(const std::string& created)
{
    std::string stamp = created;
    std::erase_if(stamp, [](char c) { return c == '-' || c == ':'; });
    std::ranges::replace(stamp, ' ', '-');
    const std::string folder = std::format("{}{}/{}-{}", GetReportsDirectory(), PENDING_DIR, stamp, s_pending_counter++);
    std::error_code error;
    std::filesystem::create_directories(ToPath(folder), error);
    if (error)
    {
        throw ToolError(std::format("Cannot create {}: {}", folder, error.message()));
    }
    std::lock_guard lock(s_pending_mutex);
    s_pending_folders.insert(folder);
    return folder;
}

void DeletePendingFolder(const std::string& folder)
{
    if (folder.empty())
    {
        return;
    }
    std::error_code error;
    std::filesystem::remove_all(ToPath(folder), error);
    std::lock_guard lock(s_pending_mutex);
    s_pending_folders.erase(folder);
}

std::int64_t FindDrawAt(const Capture& capture, std::uint32_t eye, float u, float v)
{
    if (eye > 1 || !capture.maps[eye].Has())
    {
        return -1;
    }
    const DrawMap& map = capture.maps[eye];
    const u32 x = static_cast<u32>(std::clamp(static_cast<int>(u * static_cast<float>(map.width)), 0,
                                              static_cast<int>(map.width) - 1));
    const u32 y = static_cast<u32>(std::clamp(static_cast<int>(v * static_cast<float>(map.height)), 0,
                                              static_cast<int>(map.height) - 1));
    const u16 cell = map.cells[static_cast<size_t>(y) * map.width + x];
    return cell == 0 ? -1 : static_cast<std::int64_t>(cell) - 1;
}

void ResolvePin(const Capture& capture, Pin& pin)
{
    if (pin.frame >= 0)
    {
        // a recording frame: the draw map is the report picture's
        pin.eye = 0;
        pin.draw = -1;
        pin.draw_row.clear();
        pin.element.clear();
        return;
    }
    const float u = pin.box ? (pin.u + pin.u2) * 0.5f : pin.u;
    const float v = pin.box ? (pin.v + pin.v2) * 0.5f : pin.v;
    pin.draw = FindDrawAt(capture, pin.eye, u, v);
    pin.draw_row = DescribeDraw(capture, pin.draw);
    pin.element = DescribeElementOf(capture, pin.draw);
    if (pin.draw_row.empty())
    {
        pin.draw = -1;
    }
}

std::string DescribeDraw(const Capture& capture, std::int64_t draw)
{
    if (!capture.draws || draw < 0)
    {
        return {};
    }
    const std::optional<u32> index = Agent::FindElementDraw(*capture.draws, 0, static_cast<u32>(draw));
    return index ? Agent::FormatDrawLine(*capture.draws, *index) : std::string();
}

std::string DescribeElementOf(const Capture& capture, std::int64_t draw)
{
    if (!capture.draws || draw < 0)
    {
        return {};
    }
    const std::optional<u32> index = Agent::FindElementDraw(*capture.draws, 0, static_cast<u32>(draw));
    return index ? Agent::FormatElementLine(*capture.draws, capture.draws->element_of[*index]) : std::string();
}

DrawMask GetDrawMask(const Capture& capture, std::uint32_t eye, std::int64_t draw)
{
    DrawMask mask;
    if (eye > 1 || draw < 0 || !capture.maps[eye].Has())
    {
        return mask;
    }
    const DrawMap& map = capture.maps[eye];
    mask.width = map.width;
    mask.height = map.height;
    mask.cells.resize(map.cells.size());
    const u16 value = static_cast<u16>(draw + 1);
    for (size_t i = 0; i < map.cells.size(); i++)
    {
        mask.cells[i] = map.cells[i] == value ? 1 : 0;
    }
    return mask;
}

std::vector<std::uint8_t> DrawPins(const Image& image, const std::vector<Pin>& pins)
{
    std::vector<u8> rgb = image.rgb;
    Canvas canvas{rgb, static_cast<int>(image.width), static_cast<int>(image.height)};
    const int scale = std::max(2, static_cast<int>(image.width) / 320);
    const int radius = std::max(8, static_cast<int>(image.width) / 60);
    for (const Pin& pin : pins)
    {
        if (pin.eye != image.eye || pin.frame >= 0)
        {
            continue;
        }
        const int x = static_cast<int>(pin.u * static_cast<float>(image.width));
        const int y = static_cast<int>(pin.v * static_cast<float>(image.height));
        if (pin.box)
        {
            const int x2 = static_cast<int>(pin.u2 * static_cast<float>(image.width));
            const int y2 = static_cast<int>(pin.v2 * static_cast<float>(image.height));
            const int left = std::min(x, x2);
            const int top = std::min(y, y2);
            const int right = std::max(x, x2);
            const int bottom = std::max(y, y2);
            canvas.Frame(left - 1, top - 1, right + 1, bottom + 1, scale + 2, {0, 0, 0});
            canvas.Frame(left, top, right, bottom, scale, {255, 230, 0});
            canvas.Number(left, std::max(0, top - 7 * scale), pin.number, scale);
        }
        else
        {
            canvas.Ring(x, y, radius + 1, scale + 2, {0, 0, 0});
            canvas.Ring(x, y, radius, scale, {255, 230, 0});
            canvas.Fill(x - 1, y - 1, x + 2, y + 2, {255, 230, 0});
            canvas.Number(x + radius, y - radius - 7 * scale / 2, pin.number, scale);
        }
    }
    return rgb;
}

// A report saved without a title takes the first line of what is wrong (at most 60 bytes, cut
// between words), else "Untitled".
std::string DefaultTitle(const std::string& what_wrong)
{
    std::string line(Agent::StripWhitespace(std::string_view(what_wrong).substr(0, what_wrong.find('\n'))));
    while (!line.empty() && (line.back() == '.' || line.back() == ' ' || line.back() == '\r'))
    {
        line.pop_back();
    }
    if (line.empty())
    {
        return "Untitled";
    }
    constexpr size_t MAX_TITLE = 60;
    if (line.size() > MAX_TITLE)
    {
        size_t cut = line.rfind(' ', MAX_TITLE);
        if (cut == std::string::npos || cut < MAX_TITLE / 2)
        {
            cut = MAX_TITLE;
            // not inside a UTF-8 character
            while (cut > 0 && (static_cast<unsigned char>(line[cut]) & 0xC0) == 0x80)
            {
                --cut;
            }
        }
        line.resize(cut);
        while (!line.empty() && (line.back() == ' ' || line.back() == ','))
        {
            line.pop_back();
        }
    }
    return line;
}

bool SaveReport(Capture& capture, Report& report, std::string* error)
{
    report.created = capture.created;
    report.game_id = capture.game_id;
    report.game_name = capture.game_name;
    report.good_name = capture.good_name;
    report.md5 = capture.md5;
    if (report.build.empty() || !capture.saved)
    {
        report.build = CoreGetVersion();
    }
    report.vr = capture.vr;
    report.frames_to_picture = capture.frames_to_picture;
    report.facts = capture.facts;
    report.settings = capture.settings;
    report.warnings = capture.warnings;
    report.has_recording = capture.recording.has_value() || HasRecording(capture.folder);
    if (Agent::StripWhitespace(report.title).empty())
    {
        report.title = DefaultTitle(report.what_wrong);
    }

    if (!capture.saved)
    {
        const std::string base = GetReportsDirectory() +
                                 GetGameFolderName(capture.game_id,
                                                   !capture.good_name.empty() ? capture.good_name : capture.game_name) +
                                 "/" + GetReportFolderName(capture.created, report.title);
        std::string folder = base;
        for (int n = 2; FileExists(folder); ++n)
        {
            folder = std::format("{} ({})", base, n);
        }
        std::error_code fs_error;
        std::filesystem::create_directories(ToPath(folder).parent_path(), fs_error);
        std::filesystem::rename(ToPath(capture.folder), ToPath(folder), fs_error);
        if (fs_error)
        {
            if (error != nullptr)
            {
                *error = std::format("Cannot move the report to {}: {}", folder, fs_error.message());
            }
            return false;
        }
        {
            std::lock_guard lock(s_pending_mutex);
            s_pending_folders.erase(capture.folder);
        }
        capture.folder = folder;
        capture.saved = true;
    }
    report.folder = StripSeparators(capture.folder);

    std::error_code fs_error;
    std::filesystem::remove_all(ToPath(capture.folder + "/pins"), fs_error);
    for (Pin& pin : report.pins)
    {
        ResolvePin(capture, pin);
        WriteText(capture, std::format("pins/{}.txt", pin.number), PinText(capture, pin));
    }

    for (u32 eye = 0; eye < 2; ++eye)
    {
        const Image* screenshot = capture.FindImage(eye);
        if (screenshot == nullptr)
        {
            continue;
        }
        const std::string path = capture.folder + "/" + GetMarkedScreenshotFile(capture.vr, eye);
        const bool has_pins =
            std::ranges::any_of(report.pins, [eye](const Pin& pin) { return pin.eye == eye && pin.frame < 0; });
        if (!has_pins)
        {
            std::filesystem::remove(ToPath(path), fs_error);
            continue;
        }
        SavePng(path, DrawPins(*screenshot, report.pins), screenshot->width, screenshot->height);
    }
    WriteFramePins(capture.folder, report.pins);
    return WriteReport(report, error);
}

void WriteFramePins(const std::string& folder, const std::vector<Pin>& pins)
{
    std::error_code fs_error;
    for (const auto& entry : std::filesystem::directory_iterator(ToPath(folder + "/pins"), fs_error))
    {
        if (ToUtf8(entry.path().filename()).starts_with("frame-"))
        {
            std::error_code remove_error;
            std::filesystem::remove(entry.path(), remove_error);
        }
    }
    std::set<std::int64_t> frames;
    for (const Pin& pin : pins)
    {
        if (pin.frame >= 0)
        {
            frames.insert(pin.frame);
        }
    }
    for (const std::int64_t frame : frames)
    {
        std::optional<Image> image = LoadPng(folder + "/" + GetFrameFile(static_cast<u32>(frame)));
        if (!image)
        {
            continue; // the frames are not drawn (yet)
        }
        std::vector<Pin> on_frame;
        for (const Pin& pin : pins)
        {
            if (pin.frame == frame)
            {
                on_frame.push_back(pin);
                on_frame.back().frame = -1;
                on_frame.back().eye = 0;
            }
        }
        image->eye = 0;
        SavePng(std::format("{}/pins/frame-{:06}.png", folder, frame), DrawPins(*image, on_frame), image->width,
                image->height);
    }
}

void DiscardCapture(Capture& capture)
{
    if (capture.saved || capture.folder.empty())
    {
        return;
    }
    DeletePendingFolder(capture.folder);
    capture.folder.clear();
}

void CleanPendingFolders()
{
    const std::string pending = GetReportsDirectory() + PENDING_DIR;
    std::error_code error;
    if (!std::filesystem::is_directory(ToPath(pending), error))
    {
        return;
    }
    std::lock_guard lock(s_pending_mutex);
    for (const auto& entry : std::filesystem::directory_iterator(ToPath(pending), error))
    {
        const std::string folder = pending + "/" + ToUtf8(entry.path().filename());
        std::error_code inner;
        if (entry.is_directory(inner) && !s_pending_folders.contains(folder))
        {
            std::filesystem::remove_all(entry.path(), inner);
        }
    }
}

std::vector<std::pair<std::string, std::string>> CollectSettings(const std::string& md5)
{
    std::vector<std::pair<std::string, std::string>> settings = Agent::GetVRSettingValues(md5);
    for (auto& setting : ConfigSettings(ReadConfigFile()))
    {
        settings.push_back(std::move(setting));
    }
    return settings;
}

std::string DescribeSettingDifferences(const Report& report,
                                       const std::vector<std::pair<std::string, std::string>>& now)
{
    std::string differences;
    for (const auto& [key, then] : report.settings)
    {
        const auto it = std::ranges::find_if(now, [&key](const auto& setting) { return setting.first == key; });
        if (it != now.end() && it->second != then)
        {
            differences += std::format("- {}: the report had {}, now {}\n", key, then, it->second);
        }
    }
    return differences;
}
} // namespace IssueReport
