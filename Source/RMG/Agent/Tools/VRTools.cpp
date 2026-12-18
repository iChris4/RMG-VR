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

// VR: the settings (the core's [VR] section and the game's VR_* keys), recentering, and the
// agent's own head and VR controller inputs.

#include "../LogBuffer.hpp"
#include "../Server.hpp"
#include "../ToolHelpers.hpp"
#include "../../VR/VRMenu.hpp"

#include <RMG-Core/Agent.hpp>
#include <RMG-Core/Error.hpp>
#include <RMG-Core/Settings.hpp>
#include <RMG-Core/VR.hpp>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cmath>
#include <format>
#include <map>
#include <mutex>
#include <set>
#include <string_view>
#include <vector>

namespace Agent
{
namespace
{
// ------------------------------------------------------------------------------------- settings

enum class Kind
{
    Bool,
    Int,
    Float,
    String
};

enum class Applies
{
    Live,       // read again every second while the game runs
    NextGame,   // when the next game starts its VR session
};

struct VRSetting
{
    std::string_view key; // the key the agent names; game keys are stored as VR_<key>
    bool game;
    SettingsID id;
    Kind kind;
    double min = 0.0;
    double max = 0.0;
    std::vector<std::string_view> choices;
    Applies applies = Applies::Live;
    std::string_view description;
};

// the VR inputs a Map* key names (the core's src/vr/vr_config.c)
#define MAP_INPUTS                                                                                                 \
    "A, B, X, Y, Menu, RightStickClick, LeftTrigger, RightTrigger, LeftGrip, RightGrip, LeftStickUp/Down/Left/"   \
    "Right, RightStickUp/Down/Left/Right, Modifier+Input held together (RightGrip+RightStickUp), or empty for "    \
    "none."

const std::vector<VRSetting>& Settings()
{
    static const std::vector<VRSetting> settings = {
        {"Enabled", false, SettingsID::VR_Enabled, Kind::Bool, 0, 0, {}, Applies::NextGame,
         "Render to the headset (OpenXR) when the video plugin supports it."},
        {"TrackingMode", false, SettingsID::VR_TrackingMode, Kind::Int, 0, 2, {}, Applies::Live,
         "Head tracking: 0 = rotation and position (6DoF), 1 = rotation only (3DoF), 2 = none, the picture "
         "follows the head."},
        {"UnitsPerMeter", false, SettingsID::VR_UnitsPerMeter, Kind::Float, 0.001, 100000, {}, Applies::Live,
         "Game units per metre in immersive 3D (world scale): larger makes the world smaller around the user."},
        {"CameraHeight", false, SettingsID::VR_CameraHeight, Kind::Float, -10, 10, {}, Applies::Live,
         "Raises the game camera in immersive 3D, in metres."},
        {"CameraForward", false, SettingsID::VR_CameraForward, Kind::Float, -10, 10, {}, Applies::Live,
         "Moves the game camera forward in immersive 3D, in metres."},
        {"ScreenDistance", false, SettingsID::VR_ScreenDistance, Kind::Float, 0.3, 50, {}, Applies::Live,
         "Distance of the virtual screen (2D, menus, the screen mode), in metres."},
        {"ScreenHeight", false, SettingsID::VR_ScreenHeight, Kind::Float, 0.1, 50, {}, Applies::Live,
         "Height of the virtual screen, in metres."},
        {"RenderScale", false, SettingsID::VR_RenderScale, Kind::Float, 0.25, 4, {}, Applies::NextGame,
         "Multiplier on the headset's recommended per-eye resolution."},
        {"RecenterOnStart", false, SettingsID::VR_RecenterOnStart, Kind::Bool, 0, 0, {}, Applies::NextGame,
         "The head pose at session start becomes home (position and forward direction)."},
        {"ScreenStereo", false, SettingsID::VR_ScreenStereo, Kind::Bool, 0, 0, {}, Applies::Live,
         "The game in 3D on the virtual screen (each eye rendered separately)."},
        {"ScreenDepth", false, SettingsID::VR_ScreenDepth, Kind::Float, 0, 0.99, {}, Applies::Live,
         "Depth on the virtual screen: parallax at infinity as a fraction of the eye distance (0 = flat)."},
        {"ScreenConvergence", false, SettingsID::VR_ScreenConvergence, Kind::Float, 0, 1000000, {}, Applies::Live,
         "Depth that appears on the virtual screen plane, in game units; 0 = automatic."},
        {"FlatMode", false, SettingsID::VR_FlatMode, Kind::Int, 0, 2, {}, Applies::Live,
         "0 = immersive 3D when the frame allows it, 1 = always on the virtual screen, 2 = never fall back to the "
         "screen."},
        {"ControllerPort", false, SettingsID::VR_ControllerPort, Kind::Int, 0, 4, {}, Applies::NextGame,
         "N64 controller the VR controllers play as, 1 to 4; 0 = not used."},
        {"ControllerRumble", false, SettingsID::VR_ControllerRumble, Kind::Float, 0, 1, {}, Applies::Live,
         "Vibration of the VR controllers when the game runs the rumble pak, 0 to 1; 0 = off."},
        {"MapA", false, SettingsID::VR_MapA, Kind::String, 0, 0, {}, Applies::Live,
         "VR input playing N64 A: " MAP_INPUTS},
        {"MapB", false, SettingsID::VR_MapB, Kind::String, 0, 0, {}, Applies::Live,
         "VR input playing N64 B: " MAP_INPUTS},
        {"MapZ", false, SettingsID::VR_MapZ, Kind::String, 0, 0, {}, Applies::Live,
         "VR input playing N64 Z: " MAP_INPUTS},
        {"MapL", false, SettingsID::VR_MapL, Kind::String, 0, 0, {}, Applies::Live,
         "VR input playing N64 L: " MAP_INPUTS},
        {"MapR", false, SettingsID::VR_MapR, Kind::String, 0, 0, {}, Applies::Live,
         "VR input playing N64 R: " MAP_INPUTS},
        {"MapStart", false, SettingsID::VR_MapStart, Kind::String, 0, 0, {}, Applies::Live,
         "VR input playing N64 Start (its input also recentres the view when held): " MAP_INPUTS},
        {"MapCUp", false, SettingsID::VR_MapCUp, Kind::String, 0, 0, {}, Applies::Live,
         "VR input playing N64 C up: " MAP_INPUTS},
        {"MapCDown", false, SettingsID::VR_MapCDown, Kind::String, 0, 0, {}, Applies::Live,
         "VR input playing N64 C down: " MAP_INPUTS},
        {"MapCLeft", false, SettingsID::VR_MapCLeft, Kind::String, 0, 0, {}, Applies::Live,
         "VR input playing N64 C left: " MAP_INPUTS},
        {"MapCRight", false, SettingsID::VR_MapCRight, Kind::String, 0, 0, {}, Applies::Live,
         "VR input playing N64 C right: " MAP_INPUTS},
        {"MapDUp", false, SettingsID::VR_MapDUp, Kind::String, 0, 0, {}, Applies::Live,
         "VR input playing N64 D-pad up: " MAP_INPUTS},
        {"MapDDown", false, SettingsID::VR_MapDDown, Kind::String, 0, 0, {}, Applies::Live,
         "VR input playing N64 D-pad down: " MAP_INPUTS},
        {"MapDLeft", false, SettingsID::VR_MapDLeft, Kind::String, 0, 0, {}, Applies::Live,
         "VR input playing N64 D-pad left: " MAP_INPUTS},
        {"MapDRight", false, SettingsID::VR_MapDRight, Kind::String, 0, 0, {}, Applies::Live,
         "VR input playing N64 D-pad right: " MAP_INPUTS},
        {"MapStick", false, SettingsID::VR_MapStick, Kind::String, 0, 0, {}, Applies::Live,
         "VR thumbstick playing the N64 analog stick: LeftStick, RightStick, or empty for none."},
        {"LeftHanded", false, SettingsID::VR_LeftHanded, Kind::Bool, 0, 0, {}, Applies::Live,
         "Swaps the VR controllers' hands for the game (Map* stays named for a right-handed player); the right "
         "thumbstick's click then opens the VR menu."},

        {"UnitsPerMeter", true, SettingsID::Game_VR_UnitsPerMeter, Kind::Float, 0, 100000, {}, Applies::Live,
         "This game's world scale; 0 or not set: the global UnitsPerMeter."},
        {"BackgroundMode", true, SettingsID::Game_VR_BackgroundMode, Kind::String, 0, 0,
         {"Black", "Fill", "Scale", "Stretch", "Sphere", "Tile"}, Applies::Live,
         "What fills the view around a 2D background: Black, Fill, Scale, Stretch, Sphere, or Tile (a background "
         "drawn with a repeating texture, a tiled sky, continued all around; others: Sphere) (not set: Black)."},
        {"BackgroundScale", true, SettingsID::Game_VR_BackgroundScale, Kind::Float, 1, 8, {}, Applies::Live,
         "Size of the background in the Fill, Stretch, Sphere and Tile modes, 1 to 8 (not set: 1)."},
        {"Mode", true, SettingsID::Game_VR_Mode, Kind::String, 0, 0, {"Auto", "Screen", "Immersive"}, Applies::Live,
         "This game's mode: Auto, Screen or Immersive (not set: the global FlatMode)."},
        {"CameraHeight", true, SettingsID::Game_VR_CameraHeight, Kind::Float, -10, 10, {}, Applies::Live,
         "This game's camera height, in metres (not set: the global CameraHeight)."},
        {"CameraForward", true, SettingsID::Game_VR_CameraForward, Kind::Float, -10, 10, {}, Applies::Live,
         "This game's camera forward offset, in metres (not set: the global CameraForward)."},
    };
    return settings;
}

std::string Lower(std::string_view text)
{
    std::string lower(text);
    std::ranges::transform(lower, lower.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return lower;
}

const VRSetting* FindSetting(std::string_view key, bool game)
{
    std::string wanted = Lower(key);
    if (wanted.starts_with("vr_"))
    {
        wanted = wanted.substr(3);
    }
    for (const VRSetting& setting : Settings())
    {
        if (setting.game == game && Lower(setting.key) == wanted)
        {
            return &setting;
        }
    }
    return nullptr;
}

std::string StoredKey(const VRSetting& setting)
{
    return setting.game ? "VR_" + std::string(setting.key) : std::string(setting.key);
}

std::string ScopeName(const VRSetting& setting)
{
    return setting.game ? "game" : "global";
}

std::string FormatFloat(double value)
{
    return std::format("{:g}", std::round(value * 10000.0) / 10000.0);
}

// A setting's value as stored. UI thread.
struct Value
{
    bool set = true; // game keys: present in the game's section
    bool b = false;
    int i = 0;
    float f = 0.0f;
    std::string s;
};

Value ReadValue(const VRSetting& setting, const std::string& section)
{
    Value value;
    if (setting.game)
    {
        value.set = CoreSettingsKeyExists(section, StoredKey(setting));
        if (!value.set)
        {
            return value;
        }
    }
    switch (setting.kind)
    {
    case Kind::Bool:
        value.b = setting.game ? CoreSettingsGetBoolValue(setting.id, section) : CoreSettingsGetBoolValue(setting.id);
        break;
    case Kind::Int:
        value.i = setting.game ? CoreSettingsGetIntValue(setting.id, section) : CoreSettingsGetIntValue(setting.id);
        break;
    case Kind::Float:
        value.f = setting.game ? CoreSettingsGetFloatValue(setting.id, section) : CoreSettingsGetFloatValue(setting.id);
        break;
    case Kind::String:
        value.s = setting.game ? CoreSettingsGetStringValue(setting.id, section) : CoreSettingsGetStringValue(setting.id);
        break;
    }
    return value;
}

Value DefaultValue(const VRSetting& setting)
{
    Value value;
    switch (setting.kind)
    {
    case Kind::Bool:
        value.b = CoreSettingsGetDefaultBoolValue(setting.id);
        break;
    case Kind::Int:
        value.i = CoreSettingsGetDefaultIntValue(setting.id);
        break;
    case Kind::Float:
        value.f = CoreSettingsGetDefaultFloatValue(setting.id);
        break;
    case Kind::String:
        value.s = CoreSettingsGetDefaultStringValue(setting.id);
        break;
    }
    return value;
}

std::string FormatValue(const VRSetting& setting, const Value& value)
{
    if (!value.set)
    {
        return "not set";
    }
    switch (setting.kind)
    {
    case Kind::Bool:
        return value.b ? "true" : "false";
    case Kind::Int:
        return std::to_string(value.i);
    case Kind::Float:
        return FormatFloat(value.f);
    case Kind::String:
        return value.s.empty() ? "\"\"" : value.s;
    }
    return "";
}

picojson::value JsonValue(const VRSetting& setting, const Value& value)
{
    if (!value.set)
    {
        return picojson::value();
    }
    switch (setting.kind)
    {
    case Kind::Bool:
        return JsonBool(value.b);
    case Kind::Int:
        return JsonNumber(value.i);
    case Kind::Float:
        return JsonNumber(std::round(static_cast<double>(value.f) * 10000.0) / 10000.0);
    case Kind::String:
        return JsonString(value.s);
    }
    return picojson::value();
}

bool WriteValue(const VRSetting& setting, const std::string& section, const Value& value)
{
    if (setting.game && !value.set)
    {
        return CoreSettingsDeleteKey(section, StoredKey(setting));
    }
    switch (setting.kind)
    {
    case Kind::Bool:
        return setting.game ? CoreSettingsSetValue(setting.id, section, value.b) : CoreSettingsSetValue(setting.id, value.b);
    case Kind::Int:
        return setting.game ? CoreSettingsSetValue(setting.id, section, value.i) : CoreSettingsSetValue(setting.id, value.i);
    case Kind::Float:
        return setting.game ? CoreSettingsSetValue(setting.id, section, value.f) : CoreSettingsSetValue(setting.id, value.f);
    case Kind::String:
        return setting.game ? CoreSettingsSetValue(setting.id, section, value.s) : CoreSettingsSetValue(setting.id, value.s);
    }
    return false;
}

std::string JoinChoices(const VRSetting& setting);

// The agent's argument as a value of the setting. Throws ToolError.
Value ParseValue(const VRSetting& setting, const picojson::value& json)
{
    Value value;
    if (json.is<picojson::null>())
    {
        if (setting.game)
        {
            value.set = false;
            return value;
        }
        return DefaultValue(setting);
    }

    const std::string name = std::format("{} {}", ScopeName(setting), setting.key);
    switch (setting.kind)
    {
    case Kind::Bool:
        if (json.is<bool>())
        {
            value.b = json.get<bool>();
        }
        else if (json.is<double>() && (json.get<double>() == 0.0 || json.get<double>() == 1.0))
        {
            value.b = json.get<double>() != 0.0;
        }
        else if (json.is<std::string>() && (Lower(json.get<std::string>()) == "true" ||
                                             Lower(json.get<std::string>()) == "false"))
        {
            value.b = Lower(json.get<std::string>()) == "true";
        }
        else
        {
            throw ToolError(std::format("{} takes true or false.", name));
        }
        return value;
    case Kind::Int:
    case Kind::Float:
    {
        double number = 0.0;
        if (json.is<double>())
        {
            number = json.get<double>();
        }
        else if (json.is<std::string>())
        {
            try
            {
                size_t used = 0;
                number = std::stod(json.get<std::string>(), &used);
                if (used != json.get<std::string>().size())
                {
                    throw std::invalid_argument("trailing text");
                }
            }
            catch (const std::exception&)
            {
                throw ToolError(std::format("{} takes a number.", name));
            }
        }
        else
        {
            throw ToolError(std::format("{} takes a number.", name));
        }
        if (!std::isfinite(number) || number < setting.min || number > setting.max)
        {
            throw ToolError(std::format("{} goes from {} to {}.", name, FormatFloat(setting.min), FormatFloat(setting.max)));
        }
        if (setting.kind == Kind::Int)
        {
            if (number != std::floor(number))
            {
                throw ToolError(std::format("{} takes a whole number.", name));
            }
            value.i = static_cast<int>(number);
        }
        else
        {
            value.f = static_cast<float>(number);
        }
        return value;
    }
    case Kind::String:
    {
        if (!json.is<std::string>())
        {
            throw ToolError(std::format("{} takes one of: {}.", name, JoinChoices(setting)));
        }
        // free text (the controller mapping: the core checks it, and logs what it can't use)
        if (setting.choices.empty())
        {
            value.s = json.get<std::string>();
            return value;
        }
        const std::string wanted = Lower(json.get<std::string>());
        for (std::string_view choice : setting.choices)
        {
            if (Lower(choice) == wanted)
            {
                value.s = std::string(choice);
                return value;
            }
        }
        throw ToolError(std::format("{} takes one of: {}.", name, JoinChoices(setting)));
    }
    }
    return value;
}

std::string JoinChoices(const VRSetting& setting)
{
    std::string text;
    for (std::string_view choice : setting.choices)
    {
        text += (text.empty() ? "" : ", ") + std::string(choice);
    }
    return text;
}

const char* AppliesText(Applies applies)
{
    return applies == Applies::Live ? "live" : "next game";
}

bool SameValue(const VRSetting& setting, const Value& a, const Value& b)
{
    if (a.set != b.set)
    {
        return false;
    }
    if (!a.set)
    {
        return true;
    }
    switch (setting.kind)
    {
    case Kind::Bool:
        return a.b == b.b;
    case Kind::Int:
        return a.i == b.i;
    case Kind::Float:
        return a.f == b.f;
    case Kind::String:
        return a.s == b.s;
    }
    return false;
}

// The agent's changes until saved or reset: the value each replaced (the first seen) and the
// agent's last. Only save_vr_settings writes them: RMG saves its settings at other times too (a game
// start, its dialogs, its plugins, closing), and the save hook keeps them out of those saves.
struct Original
{
    const VRSetting* setting;
    std::string section; // game keys
    Value value;
    Value agent;
};
std::mutex s_changes_mutex;
std::map<std::string, Original> s_changes; // by "<scope>.<key>[@section]"
std::atomic<bool> s_saving_changes{false};  // save_vr_settings writes them
std::vector<Original> s_reapply;            // during a save

// CoreSettingsSave's hook, on the saving thread: the values the agent's changes replaced are
// written for the save, then the agent's again. A setting changed since by someone else (the user
// in a dialog) keeps that value, and the agent's change is forgotten.
void SettingsSaveHook(void*, bool before)
{
    if (s_saving_changes.load())
    {
        return;
    }
    std::lock_guard lock(s_changes_mutex);
    if (!before)
    {
        for (const Original& change : s_reapply)
        {
            WriteValue(*change.setting, change.section, change.agent);
        }
        s_reapply.clear();
        return;
    }
    s_reapply.clear();
    for (auto it = s_changes.begin(); it != s_changes.end();)
    {
        const Original& change = it->second;
        if (!SameValue(*change.setting, ReadValue(*change.setting, change.section), change.agent))
        {
            it = s_changes.erase(it);
            continue;
        }
        WriteValue(*change.setting, change.section, change.value);
        s_reapply.push_back(change);
        ++it;
    }
}

std::string ChangeId(const VRSetting& setting, const std::string& section)
{
    return std::format("{}.{}{}", ScopeName(setting), setting.key, setting.game ? "@" + section : "");
}

std::string ChangedList()
{
    std::lock_guard lock(s_changes_mutex);
    std::string text;
    for (const auto& [id, original] : s_changes)
    {
        text += (text.empty() ? "" : ", ") + std::format("{} {}", ScopeName(*original.setting), original.setting->key);
    }
    return text;
}

// The running game's section (its MD5), for game keys. Throws ToolError.
struct GameSection
{
    std::string section;
    std::string name;
};

GameSection RequireGameSection()
{
    RequireGame();
    const std::optional<RomInfo> info = GetRomInfo();
    if (!info || info->md5.empty())
    {
        throw ToolError("The running ROM has no MD5 to keep game settings under.");
    }
    return {info->md5, !info->good_name.empty() ? info->good_name : info->name};
}

std::optional<GameSection> CurrentGameSection()
{
    if (!IsGameRunning())
    {
        return std::nullopt;
    }
    const std::optional<RomInfo> info = GetRomInfo();
    if (!info || info->md5.empty())
    {
        return std::nullopt;
    }
    return GameSection{info->md5, !info->good_name.empty() ? info->good_name : info->name};
}

bool ScopeIsGame(const ToolArgs& args)
{
    const std::string scope = Lower(args.GetString("scope", "global"));
    if (scope != "global" && scope != "game")
    {
        throw ToolError("scope is global (the [VR] section, all games) or game (the running game's own keys).");
    }
    return scope == "game";
}

const VRSetting& RequireSetting(const ToolArgs& args)
{
    const bool game = ScopeIsGame(args);
    const std::string key = args.RequireString("key");
    if (const VRSetting* setting = FindSetting(key, game))
    {
        return *setting;
    }
    if (FindSetting(key, !game) != nullptr)
    {
        throw ToolError(std::format("{} is a {} setting: call with scope \"{}\".", key, game ? "global" : "game",
                                    game ? "global" : "game"));
    }
    throw ToolError(std::format("No VR setting {} in the {} scope: list_vr_settings lists them.", key,
                                game ? "game" : "global"));
}

std::string SettingLine(const VRSetting& setting, const Value& value, bool changed)
{
    std::string text = std::format("  {} = {}", setting.key, FormatValue(setting, value));
    if (!setting.game)
    {
        text += std::format(" (default {}", FormatValue(setting, DefaultValue(setting)));
    }
    else
    {
        text += " (";
    }
    if (setting.kind == Kind::Int || setting.kind == Kind::Float)
    {
        text += std::format("{}{} to {}", setting.game ? "" : "; ", FormatFloat(setting.min), FormatFloat(setting.max));
    }
    else if (setting.kind == Kind::String && !setting.choices.empty())
    {
        text += std::format("{}{}", setting.game ? "" : "; ", JoinChoices(setting));
    }
    text += std::format("; {}){}: {}", AppliesText(setting.applies), changed ? " *" : "", setting.description);
    return text;
}

ToolResult ListVRSettings(const ToolArgs& args)
{
    const std::string scope = Lower(args.GetString("scope", "all"));
    if (scope != "all" && scope != "global" && scope != "game")
    {
        throw ToolError("scope is all, global or game.");
    }
    const std::optional<GameSection> game = CurrentGameSection();
    std::set<std::string> changed;
    {
        std::lock_guard lock(s_changes_mutex);
        for (const auto& [id, original] : s_changes)
        {
            changed.insert(id);
        }
    }

    return RunOnUiThread<ToolResult>([&] {
        std::string text = "live: applies within a second (set_vr_setting waits until the headset shows it); "
                           "next game: when the next game starts. * changed by the agent and not saved.";
        picojson::object structured;
        picojson::object globals;
        picojson::object games;
        if (scope != "game")
        {
            text += "\nGlobal ([VR] section, all games):";
            for (const VRSetting& setting : Settings())
            {
                if (setting.game)
                {
                    continue;
                }
                const Value value = ReadValue(setting, {});
                text += "\n" + SettingLine(setting, value, changed.contains(ChangeId(setting, {})));
                globals[std::string(setting.key)] = JsonValue(setting, value);
            }
            structured["global"] = picojson::value(globals);
        }
        if (scope != "global")
        {
            if (!game)
            {
                text += "\nGame settings: no game is running (they are kept per ROM, under its MD5).";
            }
            else
            {
                text += std::format("\nGame \"{}\" (section {}; set keys override the global ones for this ROM):",
                                    game->name, game->section);
                for (const VRSetting& setting : Settings())
                {
                    if (!setting.game)
                    {
                        continue;
                    }
                    const Value value = ReadValue(setting, game->section);
                    text += "\n" + SettingLine(setting, value, changed.contains(ChangeId(setting, game->section)));
                    games[std::string(setting.key)] = JsonValue(setting, value);
                }
                structured["game"] = picojson::value(games);
                structured["game_section"] = JsonString(game->section);
            }
        }
        ToolResult result = ToolResult::Text(text);
        result.SetStructured(std::move(structured));
        return result;
    });
}

ToolResult GetVRSetting(const ToolArgs& args)
{
    const VRSetting& setting = RequireSetting(args);
    const std::string section = setting.game ? RequireGameSection().section : std::string();
    const bool changed = [&] {
        std::lock_guard lock(s_changes_mutex);
        return s_changes.contains(ChangeId(setting, section));
    }();
    return RunOnUiThread<ToolResult>([&] {
        const Value value = ReadValue(setting, section);
        ToolResult result = ToolResult::Text(std::format("{}{}", ScopeName(setting) + ":",
                                                         SettingLine(setting, value, changed).substr(1)));
        picojson::object structured;
        structured["key"] = JsonString(std::string(setting.key));
        structured["scope"] = JsonString(ScopeName(setting));
        structured["value"] = JsonValue(setting, value);
        result.SetStructured(std::move(structured));
        return result;
    });
}

ToolResult SetVRSetting(const ToolArgs& args)
{
    const VRSetting& setting = RequireSetting(args);
    if (!args.Raw().contains("value"))
    {
        throw ToolError("value is required (null: the default, or for a game key, not set).");
    }
    const Value wanted = ParseValue(setting, args.Raw().at("value"));
    const std::string section = setting.game ? RequireGameSection().section : std::string();
    const std::string id = ChangeId(setting, section);

    const std::string text = RunOnUiThread<std::string>([&] {
        const Value before = ReadValue(setting, section);
        if (!WriteValue(setting, section, wanted))
        {
            throw ToolError(std::format("The setting was not written: {}", CoreGetError()));
        }
        const Value written = ReadValue(setting, section);
        {
            std::lock_guard lock(s_changes_mutex);
            auto [it, added] = s_changes.try_emplace(id, Original{&setting, section, before, written});
            it->second.agent = written;
        }
        return std::format("{} {}: {} -> {} (in memory, {}). save_vr_settings writes it to the config file; "
                           "reset_vr_settings puts the agent's changes back.",
                           ScopeName(setting), setting.key, FormatValue(setting, before), FormatValue(setting, wanted),
                           setting.applies == Applies::Live ? "applies within a second while the game runs" :
                                                              "applies when the next game starts");
    });
    const std::string shown =
        setting.applies == Applies::Live ? ShowVRChange(args.GetBool("advance", true), true) : std::string();
    return ToolResult::Text(text + shown + "\n" + DescribeEmulationState());
}

ToolResult SaveVRSettings(const ToolArgs&)
{
    const std::string changed = ChangedList();
    RunOnUiThread<bool>([] {
        s_saving_changes.store(true);
        const bool saved = CoreSettingsSave();
        s_saving_changes.store(false);
        if (!saved)
        {
            throw ToolError("The config file was not written: " + CoreGetError());
        }
        return true;
    });
    {
        std::lock_guard lock(s_changes_mutex);
        s_changes.clear();
    }
    return ToolResult::Text(changed.empty() ? "Saved RMG's settings (the agent had changed none)." :
                                              "Saved RMG's settings to the config file, with the agent's changes: " +
                                                  changed + ".");
}

ToolResult ResetVRSettings(const ToolArgs& args)
{
    std::map<std::string, Original> changes;
    {
        std::lock_guard lock(s_changes_mutex);
        changes = s_changes;
    }
    if (changes.empty())
    {
        return ToolResult::Text("The agent has no unsaved VR setting changes.");
    }
    const std::string text = RunOnUiThread<std::string>([&] {
        std::string restored;
        for (const auto& [id, original] : changes)
        {
            if (!SameValue(*original.setting, ReadValue(*original.setting, original.section), original.agent))
            {
                restored += (restored.empty() ? "" : ", ") +
                            std::format("{} {} kept (changed since by the user)", ScopeName(*original.setting),
                                        original.setting->key);
                continue;
            }
            if (!WriteValue(*original.setting, original.section, original.value))
            {
                throw ToolError(std::format("{} {} was not put back: {}", ScopeName(*original.setting),
                                            original.setting->key, CoreGetError()));
            }
            restored += (restored.empty() ? "" : ", ") +
                        std::format("{} {} = {}", ScopeName(*original.setting), original.setting->key,
                                    FormatValue(*original.setting, original.value));
        }
        return restored;
    });
    bool live = false;
    {
        std::lock_guard lock(s_changes_mutex);
        for (const auto& [id, original] : changes)
        {
            s_changes.erase(id);
            live = live || original.setting->applies == Applies::Live;
        }
    }
    const std::string shown = live ? ShowVRChange(args.GetBool("advance", true), true) : std::string();
    return ToolResult::Text("Put back (in memory): " + text + "." + shown);
}

// ------------------------------------------------------------------------------- session, pose

const char* StateName(int state)
{
    switch (state)
    {
    case 0:
        return "off (Play in a VR headset is off in Settings > VR)";
    case 1:
        return "on, but no session (no headset or OpenXR runtime, or no game started it)";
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

const char* LayerName(int layer)
{
    switch (layer)
    {
    case 1:
        return "projection (immersive or screen picture per eye)";
    case 2:
        return "screen quad, mono";
    case 3:
        return "screen quad, stereo";
    default:
        return "none";
    }
}

std::string FormatHead(const CoreAgentHead& head)
{
    return std::format("yaw {:.1f}, pitch {:.1f}, roll {:.1f} deg; x {:.3f}, y {:.3f}, z {:.3f} m", head.yaw,
                       head.pitch, head.roll, head.x, head.y, head.z);
}

void RequireAgentVR()
{
    RequireAgentCore();
    if (!CoreHasAgentVR())
    {
        throw ToolError("This core has no agent VR functions (Agent_SetVRHead): the tool needs the core built "
                        "with RMG-VR and VR.");
    }
}

} // namespace

CoreAgentVRInfo RequireVRSession()
{
    RequireGame();
    RequireAgentVR();
    CoreAgentVRInfo info;
    if (!CoreAgentGetVRInfo(info))
    {
        throw ToolError(CoreGetError());
    }
    if (info.state < 2 || info.state > 5)
    {
        throw ToolError(std::format("No VR session: {}. Turn on Settings > VR > Play in a VR headset, and start "
                                    "the game with a headset (or the simulated one, M64P_VR_SIMULATE=1).",
                                    StateName(info.state)));
    }
    return info;
}

// After a change of what the eyes see, until the headset shows it. Games draw one to three frames
// ahead of the picture on screen, so a picture shows the change once it was drawn with views
// located after it: frame_id 2 past the last located (one may have been in progress). Settings:
// the core and the video plugin read them again once a second while the game runs, so first a
// wait and, paused, one frame for them to read. Running: waits for such a picture. Paused, with
// `advance`: steps frames until one is shown.
std::string ShowVRChange(bool advance, bool settings)
{
    if (!IsGameRunning() || !HasVRPictures())
    {
        return "";
    }
    const bool paused = IsPaused();
    if (paused && !advance)
    {
        return std::format(" Paused: the headset shows it after {}a few frames (often 4 to 6: the game draws "
                           "ahead of the picture on screen).",
                           settings ? "a second and " : "");
    }
    u32 stepped = 0;
    if (settings)
    {
        WaitUntil([] { return false; }, 1200ms);
        if (paused)
        {
            stepped += AdvanceFrames(1);
        }
    }
    CoreAgentVRInfo info;
    if (!CoreAgentGetVRInfo(info))
    {
        return "";
    }
    const u64 target = info.frameId + 2;
    const auto shown = [&] { return CoreAgentGetVRInfo(info) && info.capturedFrameId >= target; };
    if (!paused)
    {
        return WaitUntil(shown, 1500ms) ? " The headset shows it now." :
                                          " No picture drawn with it reached the headset within 1.5 s.";
    }
    // the headset keeps locating views while paused: the first step's display list then takes them
    WaitUntil([&] { return CoreAgentGetVRInfo(info) && info.frameId >= target; }, 200ms);
    // Mario Kart 64 takes 6 steps on a real runtime, Super Mario 64 4 in the simulator
    constexpr u32 MAX_STEPS = 12;
    u32 steps = 0;
    while (!shown() && steps < MAX_STEPS)
    {
        if (AdvanceFrames(1) == 0)
        {
            break;
        }
        steps++;
    }
    stepped += steps;
    if (info.capturedFrameId >= target)
    {
        return std::format(" Stepped {} frame(s): the headset shows it now (paused).", stepped);
    }
    return std::format(" Stepped {} frame(s), and the headset does not show a picture drawn after the change "
                       "yet (paused; the game may not be drawing new pictures): resume, or advance_frames.",
                       stepped);
}

namespace
{

ToolResult RecenterVR(const ToolArgs& args)
{
    RequireVRSession();
    if (!CoreVRRecenter())
    {
        throw ToolError(CoreGetError());
    }
    // the core takes the new home with the next views
    const std::string shown = ShowVRChange(args.GetBool("advance", true), false);
    return ToolResult::Text("Recentred: the current head pose is home (the head's position and forward "
                            "direction), as the menu button held or the hotkey do." +
                            shown + "\n" + DescribeEmulationState());
}

ToolResult SetVRPose(const ToolArgs& args)
{
    RequireVRSession();
    CoreAgentHead head;
    head.yaw = static_cast<float>(std::clamp(args.GetNumber("yaw_deg", 0.0), -180.0, 180.0));
    head.pitch = static_cast<float>(std::clamp(args.GetNumber("pitch_deg", 0.0), -89.0, 89.0));
    head.roll = static_cast<float>(std::clamp(args.GetNumber("roll_deg", 0.0), -180.0, 180.0));
    head.x = static_cast<float>(std::clamp(args.GetNumber("x", 0.0), -10.0, 10.0));
    head.y = static_cast<float>(std::clamp(args.GetNumber("y", 0.0), -10.0, 10.0));
    head.z = static_cast<float>(std::clamp(args.GetNumber("z", 0.0), -10.0, 10.0));
    if (!CoreAgentSetVRHead(&head))
    {
        throw ToolError(CoreGetError());
    }
    const std::string shown = ShowVRChange(args.GetBool("advance", true), false);
    return ToolResult::Text(std::format("The head is the agent's: {} from home. Tell the user while it is set: "
                                        "the headset shows this pose, not theirs, until clear_vr_pose.{}\n{}",
                                        FormatHead(head), shown, DescribeEmulationState()));
}

ToolResult ClearVRPose(const ToolArgs& args)
{
    RequireAgentVR();
    if (!CoreAgentSetVRHead(nullptr))
    {
        throw ToolError(CoreGetError());
    }
    return ToolResult::Text("The tracked head is used again." + ShowVRChange(args.GetBool("advance", true), false));
}

float Axis(const ToolArgs& args, const std::string& key, float lo)
{
    return static_cast<float>(std::clamp(args.GetNumber(key, 0.0), static_cast<double>(lo), 1.0));
}

ToolResult SetVRControls(const ToolArgs& args)
{
    const CoreAgentVRInfo info = RequireVRSession();
    CoreAgentHands hands;
    hands.stick[0][0] = Axis(args, "left_x", -1.0f);
    hands.stick[0][1] = Axis(args, "left_y", -1.0f);
    hands.stick[1][0] = Axis(args, "right_x", -1.0f);
    hands.stick[1][1] = Axis(args, "right_y", -1.0f);
    hands.trigger[0] = Axis(args, "left_trigger", 0.0f);
    hands.trigger[1] = Axis(args, "right_trigger", 0.0f);
    hands.grip[0] = Axis(args, "left_grip", 0.0f);
    hands.grip[1] = Axis(args, "right_grip", 0.0f);
    std::string pressed;
    for (const std::string& button : args.GetStringArray("buttons"))
    {
        const std::string name = Lower(button);
        if (name == "a")
        {
            hands.buttons |= 1;
        }
        else if (name == "b")
        {
            hands.buttons |= 2;
        }
        else if (name == "menu")
        {
            hands.buttons |= 4;
        }
        else if (name == "left_stick")
        {
            hands.buttons |= 8;
        }
        else if (name == "x")
        {
            hands.buttons |= 0x10;
        }
        else if (name == "y")
        {
            hands.buttons |= 0x20;
        }
        else if (name == "right_stick")
        {
            hands.buttons |= 0x40;
        }
        else
        {
            throw ToolError(std::format("Unknown VR controller button {}: a, b, x, y, menu, left_stick or right_stick.",
                                        button));
        }
        pressed += (pressed.empty() ? "" : ", ") + name;
    }
    if (!CoreAgentSetVRHands(&hands))
    {
        throw ToolError(CoreGetError());
    }
    std::string text = std::format(
        "The VR controllers are the agent's until clear_vr_controls: sticks left ({}, {}) right ({}, {}), "
        "triggers {} / {}, grips {} / {}, buttons {}.",
        FormatFloat(hands.stick[0][0]), FormatFloat(hands.stick[0][1]), FormatFloat(hands.stick[1][0]),
        FormatFloat(hands.stick[1][1]), FormatFloat(hands.trigger[0]), FormatFloat(hands.trigger[1]),
        FormatFloat(hands.grip[0]), FormatFloat(hands.grip[1]), pressed.empty() ? "none" : pressed);
    if (info.controllerPort == 0)
    {
        text += " The VR controllers drive no N64 controller in this session ([VR] ControllerPort was 0 when it "
                "started): only the menu button's recenter works.";
    }
    else
    {
        text += std::format(" They play N64 controller {}.", info.controllerPort);
    }
    if (IsPaused())
    {
        text += " The game is paused: it reads them when it runs (resume or advance_frames).";
    }
    return ToolResult::Text(text);
}

ToolResult ClearVRControls(const ToolArgs&)
{
    RequireAgentVR();
    if (!CoreAgentSetVRHands(nullptr))
    {
        throw ToolError(CoreGetError());
    }
    return ToolResult::Text("The real VR controllers are read again.");
}

// ---------------------------------------------------------------- GLideN64's graphics settings

struct GraphicsRead
{
    bool ok = false;
    std::string error;
    vragent_graphics_info info{};
    std::vector<vragent_graphics_setting> settings;
};

GraphicsRead ReadGraphics()
{
    return RunOnEmuThread<GraphicsRead>([] {
        GraphicsRead r;
        r.ok = CoreAgentGfxGetGraphics(r.info, r.settings);
        if (!r.ok)
        {
            r.error = CoreGetError();
        }
        return r;
    });
}

const char* GraphicsSectionName(int section)
{
    switch (section)
    {
    case VRAGENT_GRAPHICS_SECTION_USER:
        return "in the user's GLideN64.custom.ini";
    case VRAGENT_GRAPHICS_SECTION_SHARED:
        return "GLideN64's shared one (its per-game fixes)";
    default:
        return "none";
    }
}

ToolResult ListGraphicsSettings(const ToolArgs&)
{
    const GraphicsRead r = ReadGraphics();
    if (!r.ok)
    {
        throw ToolError(r.error);
    }
    const vragent_graphics_info& info = r.info;
    std::string text = std::format(
        "GLideN64's graphics settings (the VR menu's Graphics tab). Game section {}: {}; \"Use per-game "
        "settings\" {}. GPU: MSAA up to {}x, anisotropy up to {}x. Changes waiting: {}; restarts for changes "
        "in this game: {}{}.\nkey = value in use (all games' value; this game's when its section sets it) "
        "[range]:",
        info.game[0] != '\0' ? info.game : "?", GraphicsSectionName(info.game_section), info.per_game ? "on" : "off",
        info.max_msaa, info.max_anisotropy, info.pending, info.restarts,
        info.restarts != 0 ? std::format(" (the last took {} ms)", info.last_restart_ms) : "");
    for (const vragent_graphics_setting& setting : r.settings)
    {
        text += std::format("\n{} = {:g} (all games {:g}{}) [{:g}-{:g}{}]", setting.key, setting.value, setting.global,
                            setting.has_game ? std::format("; this game {:g}", setting.game) : "", setting.min,
                            setting.max, setting.is_float ? "" : ", whole");
    }
    return ToolResult::Text(text);
}

ToolResult SetGraphicsSetting(const ToolArgs& args)
{
    const std::string key = args.RequireString("key");
    const std::optional<double> number = args.GetOptionalNumber("value");
    if (!number)
    {
        throw ToolError("value: a number (list_graphics_settings gives the ranges).");
    }
    const float value = static_cast<float>(*number);
    const bool wait = args.GetBool("wait", true);
    const GraphicsRead before = ReadGraphics();
    if (!before.ok)
    {
        throw ToolError(before.error);
    }
    struct Result
    {
        int ret = 0;
        std::string error;
    };
    const Result result = RunOnEmuThread<Result>([key, value] {
        Result r;
        r.ret = CoreAgentGfxSetGraphics(key, value, VRAGENT_GRAPHICS_NOT_SAVED);
        if (r.ret != 0)
        {
            r.error = CoreGetError();
        }
        return r;
    });
    if (result.ret != 0)
    {
        throw ToolError(result.error);
    }
    std::string text = std::format("{} = {:g}: applied, not saved (the VR menu's Graphics tab saves).", key, value);
    if (IsPaused())
    {
        return ToolResult::Text(text + " Paused: GLideN64 applies it at the first VI once the game resumes.");
    }
    if (!wait)
    {
        return ToolResult::Text(text + " GLideN64 applies it at the first VI 0.3 s from now.");
    }
    GraphicsRead after;
    const bool applied = WaitForEmulation(
        [&after, &before] {
            after = ReadGraphics();
            return after.ok && after.info.pending == 0 && after.info.restarts != before.info.restarts;
        },
        5000ms, 50ms);
    if (!applied)
    {
        return ToolResult::Text(text + " GLideN64 has not applied it within 5 s.");
    }
    return ToolResult::Text(text + std::format(" GLideN64 restarted with it in {} ms.", after.info.last_restart_ms));
}

// ---------------------------------------------------------------- the VR menu

// the agent's aim of each hand, kept between calls
CoreAgentAim s_aim;
bool s_aim_set = false;

bool WaitHeadsetFrames(u64 count)
{
    CoreAgentVRInfo info;
    if (!CoreAgentGetVRInfo(info))
    {
        return false;
    }
    const u64 target = info.frames + count;
    return WaitUntil([&] { return CoreAgentGetVRInfo(info) && info.frames >= target; }, 1500ms);
}

void SetMenuAim()
{
    if (!CoreAgentSetVRAim(s_aim_set ? &s_aim : nullptr))
    {
        throw ToolError(CoreGetError());
    }
}

// holds the VR controllers' inputs for a few headset frames, then gives them back
void HoldHands(const CoreAgentHands& hands, u64 frames)
{
    if (!CoreAgentSetVRHands(&hands))
    {
        throw ToolError(CoreGetError());
    }
    WaitHeadsetFrames(frames);
    CoreAgentHands released;
    CoreAgentSetVRHands(&released);
    WaitHeadsetFrames(3);
    CoreAgentSetVRHands(nullptr);
}

std::string DescribeVRMenu(const CoreAgentVRMenu& menu)
{
    static const char* const hands[] = {"left", "right"};
    std::string text = std::format("VR menu {}{}.", menu.open ? "open" : "closed",
                                   menu.callback ? "" : " (RMG did not register its menu with the core)");
    if (menu.open)
    {
        text += std::format(" Panel {:.2f} x {:.2f} m, placed {:.2f} m from the head; opened {} time(s).",
                            menu.panelWidth, menu.panelHeight, menu.panelDistance, menu.openSerial);
    }
    if (menu.withheld)
    {
        text += " The VR controllers are kept from the game.";
    }
    if (menu.toast)
    {
        text += " The toast shows.";
    }
    if (const std::string capture = VR::Menu::Get().CaptureText(); menu.open && !capture.empty())
    {
        text += " " + capture;
    }
    if (menu.pickArmed)
    {
        text += menu.pickHand >= 0 ? std::format(" A pick is armed: the {} hand's beam picks.", hands[menu.pickHand])
                                   : std::string(" A pick is armed: no hand points off the panel.");
    }
    if (menu.picks > 0)
    {
        text += std::format(" {} pick(s), the last at ({:.3f}, {:.3f}) of the left eye's picture{}.", menu.picks,
                            menu.pickU, menu.pickV, menu.pickInPicture ? "" : " (outside the game's picture)");
    }
    for (int hand = 0; hand < 2; hand++)
    {
        text += std::format("\n{} hand: {}", hands[hand], menu.tracked[hand] ? "tracked" : "not tracked");
        if (menu.onPanel[hand])
        {
            text += std::format(", on the panel at ({:.0f}, {:.0f})", menu.x[hand], menu.y[hand]);
        }
        text += std::format(", {} press(es), {} release(s), wheel {:.1f}.", menu.presses[hand], menu.releases[hand],
                            menu.wheel[hand]);
    }
    text += std::format("\nPanel images drawn: {}.", menu.drawn);
    if (s_aim_set)
    {
        text += " The aim is the agent's (vr_menu action=release gives it back).";
    }
    return text;
}

struct MenuImage
{
    std::vector<u8> rgba;
    int width = 0;
    int height = 0;
    std::string error;
};

ToolResult VRMenuTool(const ToolArgs& args)
{
    (void)RequireVRSession();
    if (!CoreHasVRMenu() || !CoreHasAgentVRMenu())
    {
        throw ToolError("The core has no VR menu.");
    }
    const std::string action = Lower(args.GetString("action", "state"));
    const int hand = Lower(args.GetString("hand", "right")) == "left" ? 0 : 1;
    std::string done;

    if (action == "open" || action == "close")
    {
        std::string tab;
        if (action == "open" && args.Has("tab"))
        {
            tab = args.RequireString("tab");
            if (!VR::Menu::Get().RequestTab(tab))
            {
                throw ToolError("tab: Main, VR, Graphics, Elements, Controllers or Savestates.");
            }
        }
        CoreVRMenuSetOpen(action == "open");
        WaitHeadsetFrames(4);
        done = action == "open" ? (tab.empty() ? "Opened." : "Opened on the " + tab + " tab.") : "Closed.";
    }
    else if (action == "toggle")
    {
        // the stick's click the user opens and closes it with: the left one, the right one when left-handed
        const bool leftHanded = CoreSettingsGetBoolValue(SettingsID::VR_LeftHanded);
        CoreAgentHands hands;
        hands.buttons = leftHanded ? 0x40 : 8;
        HoldHands(hands, 4);
        done = leftHanded ? "Clicked the right stick (left-handed)." : "Clicked the left stick.";
    }
    else if (action == "point" || action == "click")
    {
        if (!args.Has("x") || !args.Has("y"))
        {
            throw ToolError("x and y: the canvas point, pixels from its top left (1440 x 1080).");
        }
        s_aim.valid[hand] = true;
        s_aim.pose[hand] = CoreAgentHead{};
        s_aim.pose[hand].x = hand == 0 ? -0.15f : 0.15f;
        s_aim.pose[hand].y = -0.3f;
        s_aim.pose[hand].z = -0.3f;
        s_aim.atCanvas[hand] = true;
        s_aim.canvasX[hand] = static_cast<float>(std::clamp(args.GetNumber("x", 0.0), 0.0, 1439.0));
        s_aim.canvasY[hand] = static_cast<float>(std::clamp(args.GetNumber("y", 0.0), 0.0, 1079.0));
        s_aim_set = true;
        SetMenuAim();
        WaitHeadsetFrames(3);
        done = std::format("The {} hand points at ({:.0f}, {:.0f}).", hand == 0 ? "left" : "right",
                           s_aim.canvasX[hand], s_aim.canvasY[hand]);
        if (action == "click")
        {
            CoreAgentHands hands;
            hands.trigger[hand] = 1.0f;
            HoldHands(hands, 4);
            done += " Clicked (trigger pulled and released).";
        }
    }
    else if (action == "aim")
    {
        // a pose's angles from the hand's position, to point off the panel (at the game, for a pick)
        s_aim.valid[hand] = true;
        s_aim.atCanvas[hand] = false;
        CoreAgentHead& pose = s_aim.pose[hand];
        pose = CoreAgentHead{};
        pose.yaw = static_cast<float>(std::clamp(args.GetNumber("yaw_deg", 0.0), -180.0, 180.0));
        pose.pitch = static_cast<float>(std::clamp(args.GetNumber("pitch_deg", 0.0), -89.0, 89.0));
        pose.x = hand == 0 ? -0.15f : 0.15f;
        pose.y = -0.3f;
        pose.z = -0.3f;
        s_aim_set = true;
        SetMenuAim();
        WaitHeadsetFrames(3);
        done = std::format("The {} hand aims at yaw {:.1f}, pitch {:.1f} degrees.", hand == 0 ? "left" : "right",
                           pose.yaw, pose.pitch);
    }
    else if (action == "trigger")
    {
        CoreAgentHands hands;
        hands.trigger[hand] = 1.0f;
        HoldHands(hands, 4);
        done = "Pulled and released the trigger.";
    }
    else if (action == "scroll")
    {
        // the thumbstick scrolls up to 8 steps a second
        const double steps = std::clamp(args.GetNumber("steps", -3.0), -40.0, 40.0);
        CoreAgentHands hands;
        hands.stick[hand][1] = steps >= 0.0 ? 1.0f : -1.0f;
        if (!CoreAgentSetVRHands(&hands))
        {
            throw ToolError(CoreGetError());
        }
        WaitUntil([] { return false; }, std::chrono::milliseconds(static_cast<int>(std::abs(steps) * 125.0)));
        CoreAgentSetVRHands(nullptr);
        WaitHeadsetFrames(3);
        done = std::format("Scrolled about {:.0f} step(s) ({}).", std::abs(steps), steps >= 0.0 ? "up" : "down");
    }
    else if (action == "pick")
    {
        CoreVRMenuSetPick(args.GetBool("armed", true));
        WaitHeadsetFrames(3);
        done = "Pick armed: aim off the panel at the game and pull the trigger (action=trigger).";
    }
    else if (action == "release")
    {
        s_aim = CoreAgentAim{};
        s_aim_set = false;
        SetMenuAim();
        CoreAgentSetVRHands(nullptr);
        done = "The tracked aim and controllers are used again.";
    }
    else if (action != "state" && action != "image")
    {
        throw ToolError("action: state, open, close, toggle, point, click, aim, trigger, scroll, pick, release or "
                        "image.");
    }

    CoreAgentVRMenu menu;
    if (!CoreAgentGetVRMenu(menu))
    {
        throw ToolError(CoreGetError());
    }
    std::string text = (done.empty() ? "" : done + "\n") + DescribeVRMenu(menu);
    if (action != "image")
    {
        return ToolResult::Text(text + "\n" + DescribeEmulationState());
    }

    // the panel's last image (the core's texture the menu draws into)
    const MenuImage image = RunOnEmuThread<MenuImage>([] {
        MenuImage read;
        if (!CoreAgentReadVRMenu(read.rgba, read.width, read.height))
        {
            read.error = CoreGetError();
        }
        return read;
    });
    if (!image.error.empty())
    {
        throw ToolError("No panel image: " + image.error + " (it is drawn while the menu or the toast shows).");
    }
    // premultiplied over transparent: shown over grey
    std::vector<u8> rgb(static_cast<size_t>(image.width) * image.height * 3);
    for (size_t i = 0, pixels = static_cast<size_t>(image.width) * image.height; i < pixels; i++)
    {
        const u8* source = &image.rgba[i * 4];
        const int behind = 64 * (255 - source[3]) / 255;
        for (int c = 0; c < 3; c++)
        {
            rgb[i * 3 + c] = static_cast<u8>(std::min(255, source[c] + behind));
        }
    }
    const int max_width = static_cast<int>(std::clamp(args.GetNumber("max_width", 960.0), 160.0, 1536.0));
    int width = 0;
    int height = 0;
    const std::vector<u8> png = EncodePng(rgb, image.width, image.height, max_width, &width, &height);
    ToolResult result = ToolResult::Text(std::format(
        "{}\nThe panel's image {}x{} (of {}x{}: the canvas 1440 wide, then the beams' strips and the pick's ring), "
        "over grey.{}",
        text, width, height, image.width, image.height,
        menu.open || menu.toast ? "" : " Neither the menu nor the toast shows now: it is the last image drawn."));
    result.AddImagePng(png);
    return result;
}
} // namespace

bool HasVRPictures()
{
    CoreAgentVRInfo info;
    return CoreHasAgentVR() && CoreAgentGetVRInfo(info) && info.state >= 3 && info.state <= 5 &&
           info.imageWidth > 0;
}

std::vector<std::pair<std::string, std::string>> GetVRSettingValues(const std::string& game_section)
{
    std::vector<std::pair<std::string, std::string>> values;
    for (const VRSetting& setting : Settings())
    {
        if (setting.game)
        {
            if (!game_section.empty())
            {
                values.emplace_back("Game." + StoredKey(setting),
                                    FormatValue(setting, ReadValue(setting, game_section)));
            }
            continue;
        }
        values.emplace_back("VR." + std::string(setting.key), FormatValue(setting, ReadValue(setting, {})));
    }
    return values;
}

std::string DescribeUnsavedVRSettings()
{
    return ChangedList();
}

std::string DescribeVRSession()
{
    CoreAgentVRInfo info;
    if (!CoreHasAgentVR() || !CoreAgentGetVRInfo(info))
    {
        return {};
    }
    std::string text = std::format("VR: {}.", StateName(info.state));
    if (info.imageWidth == 0)
    {
        return text;
    }
    static const char* const tracking[] = {"6DoF", "3DoF (rotation only)", "none (the picture follows the head)"};
    text += std::format(" {}, eye images {}x{}, tracking {}; {} pictures, the last in a {} layer; {} headset frames.",
                        info.simulated ? "Simulated headset" : "OpenXR runtime", info.imageWidth, info.imageHeight,
                        info.trackingMode >= 0 && info.trackingMode <= 2 ? tracking[info.trackingMode] : "?",
                        info.pictures, LayerName(info.layer), info.frames);
    if (info.headValid)
    {
        text += std::format("\nHead from home: {} ({}).", FormatHead(info.head),
                            info.agentHead ? "the agent's pose, set_vr_pose" : "tracked");
        text += std::format("\nFields of view (left, right, up, down, deg): left eye {:.0f}/{:.0f}/{:.0f}/{:.0f}, "
                            "right eye {:.0f}/{:.0f}/{:.0f}/{:.0f}.",
                            info.fov[0][0], info.fov[0][1], info.fov[0][2], info.fov[0][3], info.fov[1][0],
                            info.fov[1][1], info.fov[1][2], info.fov[1][3]);
    }
    if (info.controllerPort > 0)
    {
        text += std::format("\nThe VR controllers play N64 controller {}{}.", info.controllerPort,
                            info.agentHands ? " (the agent's inputs, set_vr_controls)" : "");
    }
    else
    {
        text += "\nThe VR controllers play no N64 controller ([VR] ControllerPort 0).";
    }
    if (const std::string changed = ChangedList(); !changed.empty())
    {
        text += "\nVR settings the agent changed and did not save: " + changed + ".";
    }
    return text;
}

void InstallSettingsSaveHook()
{
    CoreSettingsSetSaveHook(SettingsSaveHook, nullptr);
}

void PutBackAgentSettings()
{
    {
        std::lock_guard lock(s_changes_mutex);
        for (const auto& [id, change] : s_changes)
        {
            if (SameValue(*change.setting, ReadValue(*change.setting, change.section), change.agent))
            {
                WriteValue(*change.setting, change.section, change.value);
            }
        }
        if (!s_changes.empty())
        {
            LogBuffer::Get().AddServerLine(
                std::format("put back {} VR setting(s) the agent changed and did not save", s_changes.size()));
        }
        s_changes.clear();
    }
    CoreSettingsSetSaveHook(nullptr, nullptr);
}

void ClearAgentVR()
{
    if (CoreHasAgentVR())
    {
        CoreAgentSetVRHead(nullptr);
        CoreAgentSetVRHands(nullptr);
        CoreAgentSetEyeCapture(0);
    }
    if (CoreHasAgentVRMenu())
    {
        CoreAgentSetVRAim(nullptr);
    }
    s_aim = CoreAgentAim{};
    s_aim_set = false;
}

namespace
{
picojson::object AnyValueSchema()
{
    picojson::array types;
    for (const char* type : {"number", "boolean", "string", "null"})
    {
        types.push_back(JsonString(type));
    }
    picojson::object schema;
    schema["type"] = picojson::value(types);
    return schema;
}
} // namespace

void RegisterVRTools(ToolRegistry& registry)
{
    registry.Add({.name = "list_vr_settings",
                  .title = "List the VR settings",
                  .description = "The VR settings with their values, defaults, ranges and when they apply: the "
                                 "global ones ([VR] section, all games) and the running game's own (kept per ROM, "
                                 "overriding the global ones). Settings changed by the agent and not saved are "
                                 "marked with *.",
                  .input_schema = Schema().String("scope", "all (default), global or game.", {"all", "global", "game"}).Build(),
                  .read_only = true,
                  .handler = ListVRSettings});

    registry.Add({.name = "get_vr_setting",
                  .title = "Read a VR setting",
                  .description = "One VR setting's value (see list_vr_settings).",
                  .input_schema = Schema()
                                      .String("key", "The setting, e.g. UnitsPerMeter.")
                                      .String("scope", "global (default) or game (the running game's key).",
                                              {"global", "game"})
                                      .Required({"key"})
                                      .Build(),
                  .read_only = true,
                  .handler = GetVRSetting});

    registry.Add({.name = "set_vr_setting",
                  .title = "Change a VR setting",
                  .description = "Changes a VR setting in memory: live settings apply within a second, and the "
                                 "call returns once the headset shows the change (paused: it steps the few frames "
                                 "needed, unless advance=false); the others apply when the next game starts. "
                                 "Only save_vr_settings, which the user should agree to, writes the agent's changes "
                                 "to the config file: RMG's own saves (a game start, its dialogs, closing) keep the "
                                 "values they replaced, unless the user changes the setting. reset_vr_settings puts "
                                 "them back, and so does stopping the server. value null: the default (global) or "
                                 "not set (game: the global value applies again).",
                  .input_schema = Schema()
                                      .String("key", "The setting, e.g. UnitsPerMeter (list_vr_settings).")
                                      .Object("value", "A number, true/false, a string (BackgroundMode, Mode) or null.",
                                              AnyValueSchema())
                                      .String("scope", "global (default) or game (the running game's key).",
                                              {"global", "game"})
                                      .Boolean("advance", "When paused, step frames until the headset shows the "
                                                          "change (default true).")
                                      .Required({"key", "value"})
                                      .Build(),
                  .handler = SetVRSetting});

    registry.Add({.name = "save_vr_settings",
                  .title = "Save the VR settings",
                  .description = "Writes RMG's settings to the config file, with the agent's VR changes (the "
                                 "only way they are saved). Ask the user first.",
                  .input_schema = Schema().Build(),
                  .handler = SaveVRSettings});

    registry.Add({.name = "reset_vr_settings",
                  .title = "Undo the agent's VR setting changes",
                  .description = "Puts back the values the agent's unsaved set_vr_setting changes replaced, and "
                                 "waits until the headset shows them as set_vr_setting does.",
                  .input_schema = Schema()
                                      .Boolean("advance", "When paused, step frames until the headset shows them "
                                                          "(default true).")
                                      .Build(),
                  .idempotent = true,
                  .handler = ResetVRSettings});

    registry.Add({.name = "recenter_vr",
                  .title = "Recenter the view",
                  .description = "Makes the current head pose home (position and forward direction), as the "
                                 "user does by holding the menu button. With set_vr_pose set, home becomes the "
                                 "real head's pose.",
                  .input_schema = Schema()
                                      .Boolean("advance", "When paused, step frames until the headset shows the "
                                                          "new home (default true).")
                                      .Build(),
                  .handler = RecenterVR});

    registry.Add({.name = "set_vr_pose",
                  .title = "Place the head",
                  .description = "Replaces the tracked head with a pose of yours, as if the user held their head "
                                 "there, to test without wearing the headset: the game is rendered from it and "
                                 "the pictures are submitted with it (in the headset the user sees this pose, not "
                                 "theirs). Angles in degrees from home: positive yaw turns right, positive pitch "
                                 "looks up, positive roll tilts the head to the left. Position in metres from home "
                                 "(x right, y up, z back). The tracking mode still applies (3DoF ignores the "
                                 "position). Stays until clear_vr_pose or the server stops; tell the user while it "
                                 "is set.",
                  .input_schema = Schema()
                                      .Number("yaw_deg", "Degrees, -180 to 180 (default 0).")
                                      .Number("pitch_deg", "Degrees, -89 to 89 (default 0).")
                                      .Number("roll_deg", "Degrees, -180 to 180 (default 0).")
                                      .Number("x", "Metres to the right (default 0).")
                                      .Number("y", "Metres up (default 0).")
                                      .Number("z", "Metres back; negative is forward (default 0).")
                                      .Boolean("advance", "When paused, step frames until the headset shows it "
                                                          "(default true).")
                                      .Build(),
                  .handler = SetVRPose});

    registry.Add({.name = "clear_vr_pose",
                  .title = "Give the head back",
                  .description = "Removes the pose set by set_vr_pose: the tracked head is used again.",
                  .input_schema =
                      Schema()
                          .Boolean("advance", "When paused, step frames until the headset shows it (default true).")
                          .Build(),
                  .idempotent = true,
                  .handler = ClearVRPose});

    registry.Add({.name = "set_vr_controls",
                  .title = "Hold the VR controllers' inputs",
                  .description = "Replaces the VR controllers' inputs with these, held until clear_vr_controls: "
                                 "they go through the VR controller mapping ([VR] Map* and LeftHanded; by default "
                                 "left stick = N64 stick, right stick = C buttons or the D-pad with the right grip, "
                                 "A, B, left trigger = Z, left grip = L, right trigger = R, menu tapped = Start, "
                                 "held 0.6 s = recenter; X, Y and the right stick's click unbound). left_stick (its "
                                 "click; right_stick when LeftHanded) opens the VR menu. For plain N64 input, "
                                 "press_input is simpler.",
                  .input_schema = Schema()
                                      .Number("left_x", "-1 to 1.")
                                      .Number("left_y", "-1 to 1 (up positive).")
                                      .Number("right_x", "-1 to 1.")
                                      .Number("right_y", "-1 to 1 (up positive).")
                                      .Number("left_trigger", "0 to 1.")
                                      .Number("right_trigger", "0 to 1.")
                                      .Number("left_grip", "0 to 1.")
                                      .Number("right_grip", "0 to 1.")
                                      .StringArray("buttons", "Held buttons.",
                                                   {"a", "b", "x", "y", "menu", "left_stick", "right_stick"})
                                      .Build(),
                  .handler = SetVRControls});

    registry.Add({.name = "clear_vr_controls",
                  .title = "Give the VR controllers back",
                  .description = "Removes the inputs set by set_vr_controls.",
                  .input_schema = Schema().Build(),
                  .idempotent = true,
                  .handler = ClearVRControls});

    registry.Add({.name = "vr_menu",
                  .title = "Drive the VR menu",
                  .description = "RMG's menu in the headset (the left stick's click opens and closes it, the right "
                                 "one when LeftHanded): its state, and the VR controllers' laser pointers as the user "
                                 "uses them. open (tab: Main, VR, Graphics, Elements, Controllers, Savestates) / close / "
                                 "toggle "
                                 "(that stick's click); point (a hand's laser at a canvas pixel x, y from the "
                                 "top left, 1440 x 1080) and click (point, then the trigger pulled and released); aim "
                                 "(the laser at yaw_deg / pitch_deg, off the panel: at the game for a pick); trigger; "
                                 "scroll (steps, up positive); pick (arms a pick: aim at the game, then trigger); "
                                 "release (the tracked aim again); image (the panel's last image, over grey). While "
                                 "open the VR controllers give the game nothing; the aim stays the agent's until "
                                 "release.",
                  .input_schema = Schema()
                                      .String("action", "state (default), open, close, toggle, point, click, aim, "
                                                        "trigger, scroll, pick, release or image.",
                                              {"state", "open", "close", "toggle", "point", "click", "aim",
                                               "trigger", "scroll", "pick", "release", "image"})
                                      .String("hand", "right (default) or left.", {"right", "left"})
                                      .String("tab", "open: the tab to show (Main, VR, Graphics, Elements, "
                                                     "Controllers, Savestates; default the last one).")
                                      .Number("x", "point, click: canvas pixels from the left, 0 to 1439.")
                                      .Number("y", "point, click: canvas pixels from the top, 0 to 1079.")
                                      .Number("yaw_deg", "aim: degrees from home, positive to the right.")
                                      .Number("pitch_deg", "aim: degrees, positive up.")
                                      .Number("steps", "scroll: wheel steps, up positive (default -3).")
                                      .Boolean("armed", "pick: false disarms (default true).")
                                      .Number("max_width", "image: at most this wide (default 960).")
                                      .Build(),
                  .handler = VRMenuTool});

    registry.Add({.name = "list_graphics_settings",
                  .title = "List GLideN64's graphics settings",
                  .description = "GLideN64's settings that the VR menu's Graphics tab changes while a game runs: "
                                 "each key's value in use (with what VR forces: resolution \"Same as output\" 0 "
                                 "is 4), its all-games value (GLideN64.ini) and this game's (GLideN64.custom.ini, "
                                 "when \"Use per-game settings\" is on and its section sets it), and where this "
                                 "game's section comes from.",
                  .input_schema = Schema().Build(),
                  .read_only = true,
                  .handler = ListGraphicsSettings});

    registry.Add({.name = "set_graphics_setting",
                  .title = "Change a GLideN64 graphics setting",
                  .description = "Changes one of GLideN64's graphics settings (list_graphics_settings) for the "
                                 "running game, NOT saved: GLideN64 applies it at the first VI 0.3 s after the "
                                 "last change, rebuilding its frame buffers, textures and shaders (a short hitch); "
                                 "paused, once the game resumes. The game's next start reads the saved values "
                                 "again. Only the VR menu's Graphics tab saves (for all games or this game).",
                  .input_schema = Schema()
                                      .String("key", "As in GLideN64.ini, e.g. frameBufferEmulation/nativeResFactor.")
                                      .Number("value", "Within the key's range (whole numbers are rounded).")
                                      .Boolean("wait", "Wait until GLideN64 has applied it, up to 5 s (default "
                                                       "true; not while paused).")
                                      .Required({"key", "value"})
                                      .Build(),
                  .handler = SetGraphicsSetting});
}
} // namespace Agent
