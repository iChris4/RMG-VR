/*
 * Rosalie's Mupen GUI - https://github.com/Rosalie241/RMG
 *  Copyright (C) 2026 iChris4
 *
 *  This program is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License version 3.
 *  You should have received a copy of the GNU General Public License
 *  along with this program. If not, see <https://www.gnu.org/licenses/>.
 */

// The VR menu's Controllers tab (DolphinXR's VRMenuTabControls): which N64 controller the VR
// controllers play, their rumble, the left-handed swap, and the VR input of each N64 input
// ([VR] Map*, one mapping for every game; the core reads them within a second).
//
// Binding (DolphinXR's capture): the row's button hands the controllers to the menu
// (CoreVRMenuSetCapture: no clicks meanwhile), waits until nothing has been held for 150 ms, takes
// the first VR input pressed, and a second one pressed while it is held (the first is then its
// modifier, as the D-pad's right grip), and sets the binding once everything is let go. The menu
// toggle cancels; so do 10 s without an input. The inputs are read as they are (physical); the keys
// name them for a right-handed player, so with Left-handed on, each is mirrored both ways.

#include "VRMenu.hpp"
#include "VRMenuWidgets.hpp"

#include <QCoreApplication>
#include <QMetaObject>

#include <imgui.h>

#include <RMG-Core/Settings.hpp>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <format>

using namespace std::chrono_literals;

namespace VR
{
namespace
{
constexpr auto NEUTRAL_TIME = 150ms;    // nothing held this long before an input is taken
constexpr auto CAPTURE_TIMEOUT = 10s;   // waiting for the input
constexpr auto CONTROLS_GRACE = 1500ms; // an edit wins over a reading of the settings meanwhile
constexpr float PRESS = 0.5f;           // the core's: an analog input is pressed above this ...
constexpr float RELEASE = 0.35f;        // ... until below this
constexpr float HELD = 0.25f;           // anything above this is still held

// the VR inputs as they are on the controllers
enum Input
{
    IN_A,
    IN_B,
    IN_X,
    IN_Y,
    IN_MENU,
    IN_LEFT_STICK_CLICK,
    IN_RIGHT_STICK_CLICK,
    IN_LEFT_TRIGGER,
    IN_RIGHT_TRIGGER,
    IN_LEFT_GRIP,
    IN_RIGHT_GRIP,
    IN_LEFT_STICK_UP,
    IN_LEFT_STICK_DOWN,
    IN_LEFT_STICK_LEFT,
    IN_LEFT_STICK_RIGHT,
    IN_RIGHT_STICK_UP,
    IN_RIGHT_STICK_DOWN,
    IN_RIGHT_STICK_LEFT,
    IN_RIGHT_STICK_RIGHT,
    IN_LEFT_STICK,
    IN_RIGHT_STICK,
    IN_COUNT
};

struct InputInfo
{
    const char* key;   // its name in the Map* keys
    const char* label; // shown
    int mirror;        // the other hand's
};

constexpr InputInfo INPUTS[IN_COUNT] = {
    {"A", "Right A", IN_X},
    {"B", "Right B", IN_Y},
    {"X", "Left X", IN_A},
    {"Y", "Left Y", IN_B},
    {"Menu", "Menu", IN_MENU},
    {"LeftStickClick", "Left stick click", IN_RIGHT_STICK_CLICK},
    {"RightStickClick", "Right stick click", IN_LEFT_STICK_CLICK},
    {"LeftTrigger", "Left trigger", IN_RIGHT_TRIGGER},
    {"RightTrigger", "Right trigger", IN_LEFT_TRIGGER},
    {"LeftGrip", "Left grip", IN_RIGHT_GRIP},
    {"RightGrip", "Right grip", IN_LEFT_GRIP},
    {"LeftStickUp", "Left stick up", IN_RIGHT_STICK_UP},
    {"LeftStickDown", "Left stick down", IN_RIGHT_STICK_DOWN},
    {"LeftStickLeft", "Left stick left", IN_RIGHT_STICK_LEFT},
    {"LeftStickRight", "Left stick right", IN_RIGHT_STICK_RIGHT},
    {"RightStickUp", "Right stick up", IN_LEFT_STICK_UP},
    {"RightStickDown", "Right stick down", IN_LEFT_STICK_DOWN},
    {"RightStickLeft", "Right stick left", IN_LEFT_STICK_LEFT},
    {"RightStickRight", "Right stick right", IN_LEFT_STICK_RIGHT},
    {"LeftStick", "Left stick", IN_RIGHT_STICK},
    {"RightStick", "Right stick", IN_LEFT_STICK},
};

constexpr uint32_t Bit(int input)
{
    return 1u << input;
}

constexpr uint32_t STICKS = Bit(IN_LEFT_STICK) | Bit(IN_RIGHT_STICK);

// the N64 inputs, in the [VR] Map* keys' order (the Controls struct's)
struct MapRow
{
    const char* label;
    SettingsID id;
    const char* fallback; // the default, as the core's
    const char* tooltip;
};

const MapRow ROWS[15] = {
    {"A", SettingsID::VR_MapA, "A", nullptr},
    {"B", SettingsID::VR_MapB, "B", nullptr},
    {"Z", SettingsID::VR_MapZ, "LeftTrigger", nullptr},
    {"L", SettingsID::VR_MapL, "LeftGrip", nullptr},
    {"R", SettingsID::VR_MapR, "RightTrigger", nullptr},
    {"Start", SettingsID::VR_MapStart, "Menu", "A tap is Start; held 0.6 s, it recentres the view"},
    {"C up", SettingsID::VR_MapCUp, "RightStickUp", nullptr},
    {"C down", SettingsID::VR_MapCDown, "RightStickDown", nullptr},
    {"C left", SettingsID::VR_MapCLeft, "RightStickLeft", nullptr},
    {"C right", SettingsID::VR_MapCRight, "RightStickRight", nullptr},
    {"D-pad up", SettingsID::VR_MapDUp, "RightGrip+RightStickUp", nullptr},
    {"D-pad down", SettingsID::VR_MapDDown, "RightGrip+RightStickDown", nullptr},
    {"D-pad left", SettingsID::VR_MapDLeft, "RightGrip+RightStickLeft", nullptr},
    {"D-pad right", SettingsID::VR_MapDRight, "RightGrip+RightStickRight", nullptr},
    {"Analog stick", SettingsID::VR_MapStick, "LeftStick", "The thumbstick the N64 analog stick follows"},
};
constexpr int STICK_ROW = 14;

int FindInput(std::string name)
{
    const auto trim = [](unsigned char c) { return std::isspace(c) != 0; };
    name.erase(name.begin(), std::find_if_not(name.begin(), name.end(), trim));
    name.erase(std::find_if_not(name.rbegin(), name.rend(), trim).base(), name.end());
    for (int input = 0; input < IN_COUNT; input++)
    {
        const std::string key = INPUTS[input].key;
        if (key.size() == name.size() &&
            std::equal(key.begin(), key.end(), name.begin(), [](char a, char b) {
                return std::tolower(static_cast<unsigned char>(a)) == std::tolower(static_cast<unsigned char>(b));
            }))
        {
            return input;
        }
    }
    return -1;
}

// one stick direction with hysteresis, the stronger axis only
bool StickDirection(float along, float across, bool held)
{
    return along > (held ? RELEASE : PRESS) && std::fabs(along) >= std::fabs(across);
}

// the inputs read as pressed now (Bit(IN_*)), `held` the last reading
uint32_t Pressed(const CoreVRMenuInputs& in, uint32_t held)
{
    static const std::pair<int, uint32_t> buttons[] = {
        {IN_A, CORE_VR_INPUT_A},
        {IN_B, CORE_VR_INPUT_B},
        {IN_X, CORE_VR_INPUT_X},
        {IN_Y, CORE_VR_INPUT_Y},
        {IN_MENU, CORE_VR_INPUT_MENU},
        {IN_LEFT_STICK_CLICK, CORE_VR_INPUT_LEFT_STICK},
        {IN_RIGHT_STICK_CLICK, CORE_VR_INPUT_RIGHT_STICK},
    };
    uint32_t pressed = 0;
    for (const auto& [input, bit] : buttons)
    {
        if (in.buttons & bit)
        {
            pressed |= Bit(input);
        }
    }
    const auto analog = [&](int input, float value) {
        if (value > ((held & Bit(input)) ? RELEASE : PRESS))
        {
            pressed |= Bit(input);
        }
    };
    for (int hand = 0; hand < 2; hand++)
    {
        analog(IN_LEFT_TRIGGER + hand, in.trigger[hand]);
        analog(IN_LEFT_GRIP + hand, in.grip[hand]);
        const float x = in.stick[hand][0];
        const float y = in.stick[hand][1];
        const int up = hand == 0 ? IN_LEFT_STICK_UP : IN_RIGHT_STICK_UP;
        const int directions[4] = {up, up + 1, up + 2, up + 3}; // up, down, left, right
        const float along[4] = {y, -y, -x, x};
        const float across[4] = {x, x, y, y};
        for (int i = 0; i < 4; i++)
        {
            if (StickDirection(along[i], across[i], (held & Bit(directions[i])) != 0))
            {
                pressed |= Bit(directions[i]);
            }
        }
        analog(hand == 0 ? IN_LEFT_STICK : IN_RIGHT_STICK, std::hypot(x, y));
    }
    return pressed;
}

bool AnyHeld(const CoreVRMenuInputs& in)
{
    if (in.buttons != 0)
    {
        return true;
    }
    for (int hand = 0; hand < 2; hand++)
    {
        if (in.trigger[hand] > HELD || in.grip[hand] > HELD || std::hypot(in.stick[hand][0], in.stick[hand][1]) > HELD)
        {
            return true;
        }
    }
    return false;
}

int Lowest(uint32_t bits)
{
    for (int input = 0; input < IN_COUNT; input++)
    {
        if (bits & Bit(input))
        {
            return input;
        }
    }
    return -1;
}

void QueueSetting(std::function<void()> write)
{
    QMetaObject::invokeMethod(QCoreApplication::instance(), std::move(write), Qt::QueuedConnection);
}
} // namespace

// ---------------------------------------------------------------- settings

// The settings, read on the UI thread (as RMG's dialogs write them)
void Menu::RequestControls()
{
    QMetaObject::invokeMethod(
        QCoreApplication::instance(),
        [this] {
            Controls controls;
            controls.port = CoreSettingsGetIntValue(SettingsID::VR_ControllerPort);
            controls.rumble = CoreSettingsGetFloatValue(SettingsID::VR_ControllerRumble);
            controls.leftHanded = CoreSettingsGetBoolValue(SettingsID::VR_LeftHanded);
            for (size_t row = 0; row < controls.map.size(); row++)
            {
                controls.map[row] = CoreSettingsGetStringValue(ROWS[row].id);
            }
            std::lock_guard lock(m_loadedMutex);
            m_loadedControls = controls;
            ++m_loadedSerial;
        },
        Qt::QueuedConnection);
}

void Menu::TakeControls()
{
    std::lock_guard lock(m_loadedMutex);
    if (m_loadedSerial == m_takenSerial)
    {
        return;
    }
    m_takenSerial = m_loadedSerial;
    if (!m_haveControls || std::chrono::steady_clock::now() - m_controlsEdited >= CONTROLS_GRACE)
    {
        m_controls = m_loadedControls;
        m_haveControls = true;
    }
}

void Menu::SetControl(int row, const std::string& value)
{
    m_controls.map[static_cast<size_t>(row)] = value;
    m_controlsEdited = m_configEdited = std::chrono::steady_clock::now();
    m_configSaveDue = true;
    const SettingsID id = ROWS[row].id;
    QueueSetting([id, value] { CoreSettingsSetValue(id, value); });
}

void Menu::SetControllerPort(int port)
{
    m_controls.port = port;
    m_controlsEdited = m_configEdited = std::chrono::steady_clock::now();
    m_configSaveDue = true;
    QueueSetting([port] { CoreSettingsSetValue(SettingsID::VR_ControllerPort, port); });
}

void Menu::SetControllerRumble(float rumble)
{
    m_controls.rumble = rumble;
    m_controlsEdited = m_configEdited = std::chrono::steady_clock::now();
    m_configSaveDue = true;
    QueueSetting([rumble] { CoreSettingsSetValue(SettingsID::VR_ControllerRumble, rumble); });
}

void Menu::SetLeftHanded(bool leftHanded)
{
    m_controls.leftHanded = leftHanded;
    m_controlsEdited = m_configEdited = std::chrono::steady_clock::now();
    m_configSaveDue = true;
    QueueSetting([leftHanded] { CoreSettingsSetValue(SettingsID::VR_LeftHanded, leftHanded); });
}

// A binding in words, as the hands play it (mirrored for a left-handed player)
std::string Menu::BindingText(const std::string& binding) const
{
    if (binding.find_first_not_of(" \t") == std::string::npos)
    {
        return "None";
    }
    std::string text;
    size_t start = 0;
    while (start <= binding.size())
    {
        const size_t plus = binding.find('+', start);
        const std::string part = binding.substr(start, plus == std::string::npos ? std::string::npos : plus - start);
        int input = FindInput(part);
        if (input >= 0 && m_controls.leftHanded)
        {
            input = INPUTS[input].mirror;
        }
        text += (text.empty() ? "" : " + ") + (input >= 0 ? std::string(INPUTS[input].label) : part);
        if (plus == std::string::npos)
        {
            break;
        }
        start = plus + 1;
    }
    return text;
}

const char* Menu::MenuToggleName() const
{
    return m_controls.leftHanded ? "Right stick click" : "Left stick click";
}

// ---------------------------------------------------------------- capture

void Menu::StartCapture(int row)
{
    if (!m_haveInputs || !CoreHasVRMenuCapture())
    {
        SetStatus("This core can't hand the VR controllers to the menu: update mupen64plus-core.");
        return;
    }
    if (!CoreVRMenuSetCapture(true))
    {
        SetStatus("The core refused to hand the VR controllers to the menu.");
        return;
    }
    const auto now = std::chrono::steady_clock::now();
    m_capturePhase = CapturePhase::Release;
    m_captureRow = row;
    m_captureShown = row * 4 + static_cast<int>(CapturePhase::Release);
    m_captureStart = now;
    m_captureNeutralSince = now;
    m_captureFirst = -1;
    m_captureSecond = -1;
    m_captureHeld = Pressed(m_inputs, 0);
    // a toggle held now (it can't be: it would have closed the menu) cancels only once pressed again
    const int toggle = m_controls.leftHanded ? IN_RIGHT_STICK_CLICK : IN_LEFT_STICK_CLICK;
    m_captureToggleDown = (m_captureHeld & Bit(toggle)) != 0;
}

void Menu::EndCapture(const std::string& status)
{
    CoreVRMenuSetCapture(false);
    m_capturePhase = CapturePhase::Off;
    m_captureRow = -1;
    m_captureShown = -1;
    m_captureFirst = -1;
    m_captureSecond = -1;
    if (!status.empty())
    {
        SetStatus(status);
    }
}

std::string Menu::CaptureText() const
{
    const int shown = m_captureShown.load();
    if (shown < 0)
    {
        return {};
    }
    const char* phase = "a VR input is held; it is set once all are let go";
    switch (static_cast<CapturePhase>(shown % 4))
    {
    case CapturePhase::Release:
        phase = "waiting until no VR input is held";
        break;
    case CapturePhase::Detect:
        phase = "waiting for a VR input (10 s)";
        break;
    default:
        break;
    }
    return std::format("The Controllers tab binds N64 {}: {}. Until then the menu ignores selects and scrolling, "
                       "and its toggle cancels.",
                       ROWS[shown / 4].label, phase);
}

// Each frame while binding, on the emulation thread
void Menu::UpdateCapture(const CoreVRMenuFrame& frame)
{
    if (!frame.open || !frame.haveInputs || m_captureRow < 0)
    {
        EndCapture("");
        return;
    }
    const auto now = std::chrono::steady_clock::now();
    const MapRow& row = ROWS[m_captureRow];
    const CoreVRMenuInputs& in = frame.inputs;
    const int toggle = m_controls.leftHanded ? IN_RIGHT_STICK_CLICK : IN_LEFT_STICK_CLICK;

    const uint32_t all = Pressed(in, m_captureHeld);
    m_captureHeld = all;
    const bool toggleDown = (all & Bit(toggle)) != 0;
    if (toggleDown && !m_captureToggleDown)
    {
        EndCapture(std::format("{}: unchanged", row.label));
        return;
    }
    m_captureToggleDown = toggleDown;

    // what this row can take: a whole stick for the analog stick, any other input for a button (the
    // menu toggle never)
    const bool stickRow = m_captureRow == STICK_ROW;
    const uint32_t usable = (stickRow ? (all & STICKS) : (all & ~STICKS)) & ~Bit(toggle);
    const bool held = AnyHeld(in);

    switch (m_capturePhase)
    {
    case CapturePhase::Release:
        if (held)
        {
            m_captureNeutralSince = now;
        }
        else if (now - m_captureNeutralSince >= NEUTRAL_TIME)
        {
            m_capturePhase = CapturePhase::Detect;
            m_captureShown = m_captureRow * 4 + static_cast<int>(CapturePhase::Detect);
            m_captureStart = now;
        }
        return;
    case CapturePhase::Detect:
        if (now - m_captureStart >= CAPTURE_TIMEOUT)
        {
            EndCapture(std::format("No input pressed: {} unchanged", row.label));
            return;
        }
        if (usable != 0)
        {
            m_captureFirst = Lowest(usable);
            m_capturePhase = CapturePhase::Hold;
            m_captureShown = m_captureRow * 4 + static_cast<int>(CapturePhase::Hold);
        }
        return;
    case CapturePhase::Hold:
    {
        // a second input while the first is held: the first is its modifier
        if (!stickRow && m_captureSecond < 0 && (usable & Bit(m_captureFirst)) != 0)
        {
            const uint32_t others = usable & ~Bit(m_captureFirst);
            if (others != 0)
            {
                m_captureSecond = Lowest(others);
            }
        }
        if (held)
        {
            return;
        }
        // set once all is let go, named for a right-handed player
        const auto key = [this](int input) {
            return std::string(INPUTS[m_controls.leftHanded ? INPUTS[input].mirror : input].key);
        };
        std::string value = key(m_captureFirst);
        if (m_captureSecond >= 0)
        {
            value += "+" + key(m_captureSecond);
        }
        SetControl(m_captureRow, value);
        CoreVRMenuPulse(0, 0.5f, 40);
        CoreVRMenuPulse(1, 0.5f, 40);
        EndCapture(std::format("{}: {}", row.label, BindingText(value)));
        return;
    }
    default:
        return;
    }
}

// ---------------------------------------------------------------- the tab

void Menu::DrawControllersTab()
{
    using namespace MenuWidgets;

    if (!m_haveControls)
    {
        ImGui::TextDisabled("Reading the settings...");
        return;
    }
    const bool capturing = m_capturePhase != CapturePhase::Off;
    const ImGuiStyle& style = ImGui::GetStyle();

    SectionHeader("VR controllers");
    ImGui::BeginDisabled(capturing);
    static const std::vector<std::pair<int, const char*>> ports = {
        {1, "Controller 1"}, {2, "Controller 2"}, {3, "Controller 3"}, {4, "Controller 4"}, {0, "None"},
    };
    int port = m_controls.port;
    if (Combo("Plays as", "The N64 controller the VR controllers play, on top of the input plugin's settings for it; "
              "applies when the next game starts",
              &port, ports))
    {
        SetControllerPort(port);
    }
    FloatRange rumbleRange;
    rumbleRange.min = 0.0f;
    rumbleRange.max = 100.0f;
    rumbleRange.step = 10.0f;
    rumbleRange.format = "%.0f%%";
    float rumble = m_controls.rumble * 100.0f;
    if (SliderFloat("Rumble", "How strongly the VR controllers vibrate when the game runs the rumble pak (chosen in the "
                    "input plugin); 0: off",
                    &rumble, rumbleRange))
    {
        SetControllerRumble(std::clamp(rumble, 0.0f, 100.0f) / 100.0f);
    }
    bool leftHanded = m_controls.leftHanded;
    if (Checkbox("Left-handed", "Swaps the hands: each plays the other's role, and the right stick's click opens this "
                 "menu",
                 &leftHanded))
    {
        SetLeftHanded(leftHanded);
    }
    ImGui::EndDisabled();

    SectionHeader("Mapping");
    const float clearWidth = ImGui::CalcTextSize("Clear").x + style.FramePadding.x * 2.0f;
    for (int index = 0; index < static_cast<int>(m_controls.map.size()); index++)
    {
        const MapRow& row = ROWS[index];
        const std::string& binding = m_controls.map[static_cast<size_t>(index)];
        const bool thisRow = capturing && m_captureRow == index;
        ImGui::PushID(index);
        BeginRow(row.label, row.tooltip);

        std::string text;
        if (thisRow)
        {
            const auto now = std::chrono::steady_clock::now();
            switch (m_capturePhase)
            {
            case CapturePhase::Release:
                text = "Let go of everything...";
                break;
            case CapturePhase::Detect:
            {
                const auto left = std::chrono::duration_cast<std::chrono::seconds>(CAPTURE_TIMEOUT - (now - m_captureStart));
                text = std::format("Press the input for {}...  {} s", row.label, std::max<long long>(1, left.count() + 1));
                break;
            }
            default:
                text = std::string(INPUTS[m_captureFirst].label) +
                       (m_captureSecond >= 0 ? std::string(" + ") + INPUTS[m_captureSecond].label : "") +
                       "  (let go to set it)";
                break;
            }
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.55f, 0.20f, 0.45f, 1.0f));
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.55f, 0.20f, 0.45f, 1.0f));
            ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.55f, 0.20f, 0.45f, 1.0f));
        }
        else
        {
            text = BindingText(binding);
        }
        ImGui::BeginDisabled(capturing && !thisRow);
        const std::string label = text + "###bind";
        if (ImGui::Button(label.c_str(), {ControlWidth() - clearWidth - style.ItemSpacing.x, 0.0f}) && !capturing)
        {
            StartCapture(index);
        }
        ImGui::EndDisabled();
        if (thisRow)
        {
            ImGui::PopStyleColor(3);
        }
        else
        {
            ItemTooltip(index == STICK_ROW ? "Select, let go of everything, then move the thumbstick to use" :
                                             "Select, let go of everything, then press the VR input to use (hold "
                                             "another first to make a pair, as the D-pad's right grip)");
        }
        ImGui::SameLine();
        ImGui::BeginDisabled(capturing || BindingText(binding) == "None");
        if (ImGui::Button("Clear"))
        {
            SetControl(index, "");
            SetStatus(std::format("{}: none", row.label));
        }
        ImGui::EndDisabled();
        ImGui::PopID();
    }

    ImGui::Spacing();
    ImGui::BeginDisabled(capturing);
    if (ConfirmButton("reset_mapping", "Reset to defaults", "Reset the mapping?"))
    {
        for (int index = 0; index < static_cast<int>(m_controls.map.size()); index++)
        {
            SetControl(index, ROWS[index].fallback);
        }
        SetStatus("The mapping is back to its defaults");
    }
    ImGui::EndDisabled();
    ItemTooltip("Puts every N64 input back on its first VR input (Left-handed stays as it is)");

    ImGui::Spacing();
    ImGui::PushTextWrapPos(0.0f);
    ImGui::TextDisabled("One mapping for every game, saved in the VR settings. Start's input recentres the view when "
                        "held. The %s opens and closes this menu and can't be bound.",
                        m_controls.leftHanded ? "right stick's click" : "left stick's click");
    ImGui::PopTextWrapPos();
}
} // namespace VR
