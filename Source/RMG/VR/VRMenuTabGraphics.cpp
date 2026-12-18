/*
 * Rosalie's Mupen GUI - https://github.com/Rosalie241/RMG
 *  Copyright (C) 2026 iChris4
 *
 *  This program is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License version 3.
 *  You should have received a copy of the GNU General Public License
 *  along with this program. If not, see <https://www.gnu.org/licenses/>.
 */

// The VR menu's Graphics tab (DolphinXR's VRMenuTabGraphics): GLideN64's settings that apply while a
// game runs and show in the headset, with the choices of GLideN64's settings window. "Save settings
// for" picks where a change is saved, as in that window: All games (GLideN64.ini) or This game (its
// section of GLideN64.custom.ini), and the rows show that file's values. A row this game sets has a blue
// label: for all games it changes the other games' value, as this game's stays in use. GLideN64 writes
// only the changed key, so what VR forces (vsync, threaded video, "Same as output" made 4x) stays out
// of the files, and applies the change at the first VI 0.3 s after the last one, rebuilding as after its
// settings window. The tab reads the settings from it (VRAgent_GetGraphics) and sets them
// (VRAgent_SetGraphics) on the emulation thread.

#include "VRMenu.hpp"
#include "VRMenuWidgets.hpp"

#include <array>
#include <cmath>
#include <cstring>
#include <format>
#include <initializer_list>
#include <string>
#include <vector>

#include <imgui.h>

#include <RMG-Core/Agent.hpp>

using namespace std::chrono_literals;

namespace VR
{
namespace
{
// the label of a row this game's own GLideN64 settings set
constexpr ImVec4 GAME_COLOR{0.45f, 0.72f, 1.0f, 1.0f};
constexpr ImVec4 WAIT_COLOR{1.0f, 0.78f, 0.35f, 1.0f};
constexpr auto GRAPHICS_REFRESH = 500ms;   // while the tab shows
constexpr auto GRAPHICS_WAIT_POLL = 250ms; // while a change waits to be applied, for its result
constexpr auto GAMMA_DELAY = 400ms;        // after the gamma slider's last move

// GLideN64's keys, as in GLideN64.ini
constexpr const char* RESOLUTION = "frameBufferEmulation/nativeResFactor";
constexpr const char* MSAA = "video/multisampling";
constexpr const char* FXAA = "video/fxaa";
constexpr const char* ANISOTROPY = "texture/anisotropy";
constexpr const char* BILINEAR = "texture/bilinearMode";
constexpr const char* HALOS = "texture/enableHalosRemoval";
constexpr const char* TX_FILTER = "textureFilter/txFilterMode";
constexpr const char* TX_ENHANCEMENT = "textureFilter/txEnhancementMode";
constexpr const char* TX_DEPOSTERIZE = "textureFilter/txDeposterize";
constexpr const char* TX_IGNORE_BG = "textureFilter/txFilterIgnoreBG";
constexpr const char* TX_HIRES = "textureFilter/txHiresEnable";
constexpr const char* TX_FULL_ALPHA = "textureFilter/txHiresFullAlphaChannel";
constexpr const char* LOD = "generalEmulation/enableLOD";
constexpr const char* HW_LIGHTING = "generalEmulation/enableHWLighting";
constexpr const char* COVERAGE = "generalEmulation/enableCoverage";
constexpr const char* INACCURATE_COORDS = "generalEmulation/enableInaccurateTextureCoordinates";
constexpr const char* ASYNC_SHADERS = "video/asyncShaderCompilation";
constexpr const char* DITHER_QUANTIZATION = "generalEmulation/enableDitheringQuantization";
constexpr const char* DITHER_NOISE = "generalEmulation/enableHiresNoiseDithering";
constexpr const char* DITHER_PATTERN = "generalEmulation/enableDitheringPattern";
constexpr const char* DITHER_RDRAM = "generalEmulation/rdramImageDitheringMode";
constexpr const char* GAMMA_FORCE = "gammaCorrection/force";
constexpr const char* GAMMA_LEVEL = "gammaCorrection/level";
constexpr const char* NATIVE_RES_2D = "graphics2D/enableNativeResTexrects";
constexpr const char* BLACK_LINES = "graphics2D/correctTexrectCoords";
constexpr const char* TEX_COORD_BOUNDS = "graphics2D/enableTexCoordBounds";
constexpr const char* BG_MODE = "graphics2D/bgMode";
constexpr const char* COPY_COLOR = "frameBufferEmulation/copyToRDRAM";
constexpr const char* COPY_DEPTH = "frameBufferEmulation/copyDepthToRDRAM";
constexpr const char* COPY_AUX = "frameBufferEmulation/copyAuxToRDRAM";
constexpr const char* SWAP_MODE = "frameBufferEmulation/bufferSwapMode";
constexpr const char* FB_INFO_DISABLED = "frameBufferEmulation/fbInfoDisabled";
constexpr const char* COPY_FROM_RDRAM = "frameBufferEmulation/copyFromRDRAM";
constexpr const char* DEPTH_TO_MAIN = "frameBufferEmulation/copyDepthToMainDepthBuffer";
constexpr const char* DEPTH_COMPARE = "frameBufferEmulation/N64DepthCompare";
constexpr const char* FORCE_DEPTH_CLEAR = "frameBufferEmulation/forceDepthBufferClear";

using Items = std::vector<std::pair<int, const char*>>;

int Whole(float value)
{
    return static_cast<int>(std::lround(value));
}

const char* ItemName(const Items& items, int value)
{
    for (const auto& [itemValue, name] : items)
    {
        if (itemValue == value)
        {
            return name;
        }
    }
    return nullptr;
}

// "2x" for 2: a multiple of the N64's resolution, an anisotropy
const char* TimesName(int times)
{
    static const std::array<std::string, 17> names = [] {
        std::array<std::string, 17> result;
        for (int i = 0; i < 17; ++i)
        {
            result[i] = std::to_string(i) + "x";
        }
        return result;
    }();
    return times >= 0 && times < 17 ? names[times].c_str() : "?";
}

const char* MsaaName(int samples)
{
    static const std::array<std::string, 17> names = [] {
        std::array<std::string, 17> result;
        for (int i = 0; i < 17; ++i)
        {
            result[i] = "MSAA " + std::to_string(i) + "x";
        }
        return result;
    }();
    return samples >= 0 && samples < 17 ? names[samples].c_str() : "?";
}

// the anti-aliasing row's value: 0 none, 1 FXAA, else MSAA's samples (as GLideN64's settings window)
int AntiAliasing(float fxaa, float multisampling)
{
    return Whole(fxaa) != 0 ? 1 : Whole(multisampling);
}

const char* ResolutionName(int factor)
{
    switch (factor)
    {
    case 0:
        return "Same as output (4x in VR)";
    case 1:
        return "Original N64 resolution (1x)";
    default:
        return TimesName(factor);
    }
}

const Items& FilterItems()
{
    static const Items items = {{0, "None"},
                                {1, "Smooth filtering 1"},
                                {2, "Smooth filtering 2"},
                                {3, "Smooth filtering 3"},
                                {4, "Smooth filtering 4"},
                                {5, "Sharp filtering 1"},
                                {6, "Sharp filtering 2"}};
    return items;
}

const Items& EnhancementItems()
{
    static const Items items = {{0, "None"},   {1, "Store"},  {2, "X2"},     {3, "X2SAI"},  {4, "HQ2X"},
                                {5, "HQ2XS"},  {6, "LQ2X"},   {7, "LQ2XS"},  {8, "HQ4X"},   {9, "2xBRZ"},
                                {10, "3xBRZ"}, {11, "4xBRZ"}, {12, "5xBRZ"}, {13, "6xBRZ"}};
    return items;
}
} // namespace

// ---------------------------------------------------------------- GLideN64's settings

void Menu::RefreshGraphics()
{
    m_graphicsRead = std::chrono::steady_clock::now();
    vragent_graphics_info info{};
    std::vector<vragent_graphics_setting> settings;
    if (!CoreAgentGfxGetGraphics(info, settings))
    {
        m_haveGraphics = false;
        m_graphicsWaiting = false;
        return;
    }
    m_graphicsInfo = info;
    m_graphics = std::move(settings);
    m_haveGraphics = true;
    if (m_graphicsTarget < 0)
    {
        // as GLideN64's settings window: this game's own settings when it has some in use
        m_graphicsTarget = info.per_game != 0 && info.game_section != VRAGENT_GRAPHICS_SECTION_NONE
                               ? VRAGENT_GRAPHICS_THIS_GAME
                               : VRAGENT_GRAPHICS_ALL_GAMES;
        m_graphicsRestarts = info.restarts;
    }
    if (info.restarts != m_graphicsRestarts)
    {
        m_graphicsRestarts = info.restarts;
        // the result once every change is in (more may have come since the restart)
        if (!m_graphicsChange.empty() && info.pending == 0)
        {
            ShowResult(std::format("{}; applied in {} ms", m_graphicsChange, info.last_restart_ms));
            m_graphicsChange.clear();
        }
    }
    m_graphicsWaiting = info.pending != 0;
}

const vragent_graphics_setting* Menu::GraphicsSetting(const char* key) const
{
    for (const vragent_graphics_setting& setting : m_graphics)
    {
        if (std::strcmp(setting.key, key) == 0)
        {
            return &setting;
        }
    }
    return nullptr;
}

void Menu::SetGraphics(const std::vector<std::pair<const char*, float>>& changes, const std::string& text,
                       const std::string& gameValue)
{
    const int target =
        m_graphicsTarget == VRAGENT_GRAPHICS_THIS_GAME ? VRAGENT_GRAPHICS_THIS_GAME : VRAGENT_GRAPHICS_ALL_GAMES;
    const bool perGameBefore = m_graphicsInfo.per_game != 0;
    int result = 0;
    bool kept = false; // saved for all games, with this game's own value still in use
    for (const auto& [key, value] : changes)
    {
        const int ret = CoreAgentGfxSetGraphics(key, value, target);
        if (ret == VRAGENT_GRAPHICS_SAVED_ONLY)
        {
            kept = true;
        }
        else if (ret != 0)
        {
            result = ret;
            // a file not written: the change is applied all the same
            if (ret != VRAGENT_ERROR_IO)
            {
                break;
            }
        }
    }
    RefreshGraphics();

    switch (result)
    {
    case 0:
    case VRAGENT_ERROR_IO:
        break;
    case CORE_AGENT_GFX_MISSING:
        ShowResult("The video plugin can't change its settings from the menu: it takes GLideN64-VR.");
        return;
    case VRAGENT_ERROR_STATE:
        ShowResult(text + ": not changed, no game is running");
        return;
    default:
        ShowResult(text + ": GLideN64 refused it");
        return;
    }
    std::string change;
    if (result == VRAGENT_ERROR_IO)
    {
        change = text + ", not saved: GLideN64's settings file could not be written (see the log)";
    }
    else
    {
        change = text + (target == VRAGENT_GRAPHICS_THIS_GAME ? ", saved for this game" : ", saved for all games");
        if (target == VRAGENT_GRAPHICS_THIS_GAME && !perGameBefore)
        {
            change += "; \"Use per-game settings\" turned on";
        }
        if (kept)
        {
            change += std::format("; this game keeps its own {}", gameValue.empty() ? "value" : gameValue);
        }
    }
    if (m_graphicsInfo.pending == 0)
    {
        // nothing to apply: this game's own value stays in use
        ShowResult(change);
        return;
    }
    m_graphicsChange = change;
    m_graphicsWaiting = true;
    SetStatus(m_paused ? change + ". Applies when the game resumes" : change);
}

void Menu::FlushGamma()
{
    if (!m_gammaDue)
    {
        return;
    }
    m_gammaDue = false;
    const vragent_graphics_setting* setting = GraphicsSetting(GAMMA_LEVEL);
    SetGraphics({{GAMMA_LEVEL, m_gammaLevel}}, std::format("Gamma level: {:.1f}", m_gammaLevel),
                setting != nullptr && setting->has_game != 0 ? std::format("{:.1f}", setting->game) : std::string());
}

// Each frame: the gamma slider's value once it stops, and the result of a change once applied
void Menu::UpdateGraphics()
{
    const auto now = std::chrono::steady_clock::now();
    if (m_gammaDue && now - m_gammaEdited >= GAMMA_DELAY)
    {
        FlushGamma();
    }
    if (m_graphicsWaiting && now - m_graphicsRead >= GRAPHICS_WAIT_POLL)
    {
        RefreshGraphics();
    }
}

// ---------------------------------------------------------------- the tab

void Menu::DrawGraphicsTab()
{
    using namespace MenuWidgets;
    const auto now = std::chrono::steady_clock::now();
    if (!m_haveGraphics || now - m_graphicsRead >= GRAPHICS_REFRESH)
    {
        RefreshGraphics();
    }
    if (!m_haveGraphics)
    {
        ImGui::PushTextWrapPos(0.0f);
        ImGui::TextDisabled("GLideN64's settings show here while a game runs, with GLideN64-VR as the video plugin.");
        ImGui::PopTextWrapPos();
        return;
    }
    const vragent_graphics_info& info = m_graphicsInfo;
    const bool forGame = m_graphicsTarget == VRAGENT_GRAPHICS_THIS_GAME;
    const ImGuiStyle& style = ImGui::GetStyle();

    // where changes are saved, as in GLideN64's settings window
    {
        ImGui::PushID("target");
        BeginRow("Save settings for",
                 "Where a change is saved, as in GLideN64's settings window: for all games (GLideN64.ini), or for "
                 "this game only (its section of GLideN64.custom.ini, GLideN64's per-game settings)");
        const float width = (ControlWidth() - style.ItemSpacing.x) * 0.5f;
        if (ChoiceButton("All games", !forGame, {width, 0.0f}) && forGame)
        {
            m_graphicsTarget = VRAGENT_GRAPHICS_ALL_GAMES;
            SetStatus("Changes are saved for all games");
        }
        ItemTooltip("The rows show all games' values (GLideN64.ini), and changes are saved there, for every game "
                    "without its own value");
        ImGui::SameLine();
        if (ChoiceButton("This game", forGame, {width, 0.0f}) && !forGame)
        {
            m_graphicsTarget = VRAGENT_GRAPHICS_THIS_GAME;
            SetStatus("Changes are saved for this game");
        }
        ItemTooltip("The rows show this game's values, and changes are saved in its section of GLideN64.custom.ini, "
                    "winning over all games' values");
        ImGui::PopID();
    }
    int gameRows = 0;
    for (const vragent_graphics_setting& setting : m_graphics)
    {
        gameRows += setting.has_game != 0 ? 1 : 0;
    }
    std::string note;
    if (forGame)
    {
        note = std::format("Saved for {} in GLideN64.custom.ini. Choosing a row's all-games value takes it out.",
                           info.game[0] != '\0' ? info.game : "this game");
        if (info.game_section == VRAGENT_GRAPHICS_SECTION_SHARED)
        {
            note += " GLideN64's own fixes for this game are copied there first.";
        }
        if (info.per_game == 0)
        {
            note += " \"Use per-game settings\" is off: a change turns it on, with this game's own values.";
        }
    }
    else
    {
        note = gameRows > 0 ? "Saved for all games in GLideN64.ini. Blue rows: this game has its own value, which "
                              "stays in use here (choose This game to change it)."
                            : "Saved for all games in GLideN64.ini.";
    }
    ImGui::PushTextWrapPos(0.0f);
    ImGui::TextDisabled("%s", note.c_str());
    if (m_paused)
    {
        if (info.pending != 0)
        {
            ImGui::TextColored(WAIT_COLOR, "The game is paused: the changes apply when it resumes.");
        }
        else
        {
            ImGui::TextDisabled("The game is paused: changes apply when it resumes.");
        }
    }
    ImGui::PopTextWrapPos();

    // The rows show the chosen target's values, as GLideN64's settings window shows the file it saves to:
    // this game's (its own, else all games') or all games'. `other` is the other target's.
    const auto gameValue = [](const vragent_graphics_setting& setting) {
        return setting.has_game != 0 ? setting.game : setting.global;
    };
    const auto shown = [forGame, gameValue](const vragent_graphics_setting& setting) {
        return forGame ? gameValue(setting) : setting.global;
    };
    const auto other = [forGame, gameValue](const vragent_graphics_setting& setting) {
        return forGame ? setting.global : gameValue(setting);
    };

    // a row: its label blue when this game sets one of its keys, its control greyed when `enabled` is
    // false. `otherText` is the other target's value, for the tooltip and the result.
    struct RowState
    {
        bool game = false;
        std::string other;
    };
    const auto beginRow = [this, forGame](const char* label, const char* tooltip, std::initializer_list<const char*> keys,
                                          const std::string& otherText, bool enabled) {
        RowState row;
        for (const char* key : keys)
        {
            const vragent_graphics_setting* setting = GraphicsSetting(key);
            row.game = row.game || (setting != nullptr && setting->has_game != 0);
        }
        row.other = otherText;
        std::string text = tooltip;
        if (row.game)
        {
            text += forGame ? std::format("\n\nThis game's own value (all games: {}). Choosing the all-games value "
                                          "takes it out of this game's settings.",
                                          otherText)
                            : std::format("\n\nThis game has its own value, {}, which stays in use in this game "
                                          "(GLideN64's per-game settings). This row is all games' value, for the "
                                          "other games: choose This game at the top to change this game's.",
                                          otherText);
        }
        ImGui::PushID(label);
        BeginRow(label, text.c_str(), row.game ? &GAME_COLOR : nullptr);
        ImGui::BeginDisabled(!enabled);
        return row;
    };
    const auto endRow = [] {
        ImGui::EndDisabled();
        ImGui::PopID();
    };
    const auto combo = [&](const char* label, const char* tooltip, const char* key, const Items& items, bool enabled) {
        const vragent_graphics_setting* setting = GraphicsSetting(key);
        if (setting == nullptr)
        {
            return;
        }
        const char* otherName = ItemName(items, Whole(other(*setting)));
        const RowState row = beginRow(label, tooltip, {key},
                                      otherName != nullptr ? otherName : std::to_string(Whole(other(*setting))), enabled);
        int value = Whole(shown(*setting));
        if (ComboControl(&value, items))
        {
            const char* name = ItemName(items, value);
            SetGraphics({{key, static_cast<float>(value)}}, std::format("{}: {}", label, name != nullptr ? name : "?"),
                        row.other);
        }
        endRow();
    };
    const auto checkbox = [&](const char* label, const char* tooltip, const char* key, bool inverted, bool enabled) {
        const vragent_graphics_setting* setting = GraphicsSetting(key);
        if (setting == nullptr)
        {
            return;
        }
        const bool otherOn = (Whole(other(*setting)) != 0) != inverted;
        const RowState row = beginRow(label, tooltip, {key}, otherOn ? "on" : "off", enabled);
        bool on = (Whole(shown(*setting)) != 0) != inverted;
        if (ImGui::Checkbox("##checkbox", &on))
        {
            SetGraphics({{key, on != inverted ? 1.0f : 0.0f}}, std::format("{}: {}", label, on ? "on" : "off"),
                        row.other);
        }
        endRow();
    };
    const auto wholeValue = [this, shown](const char* key) {
        const vragent_graphics_setting* setting = GraphicsSetting(key);
        return setting != nullptr ? Whole(shown(*setting)) : 0;
    };
    const auto isOn = [wholeValue](const char* key) {
        return wholeValue(key) != 0;
    };

    SectionHeader("Enhancements");
    if (const vragent_graphics_setting* setting = GraphicsSetting(RESOLUTION))
    {
        // VR renders "Same as output" at 4x: the row shows that while it is the saved value
        int value = Whole(shown(*setting));
        Items items;
        if (value == 0)
        {
            items.emplace_back(0, ResolutionName(0));
        }
        for (int factor = 1; factor <= 16; ++factor)
        {
            items.emplace_back(factor, ResolutionName(factor));
        }
        const RowState row = beginRow("Internal resolution",
                                      "The resolution GLideN64 renders the game at: the N64's own (most accurate), or "
                                      "a multiple of it (sharper, more work for the GPU). \"Same as output\" is 4x in "
                                      "VR.",
                                      {RESOLUTION}, ResolutionName(Whole(other(*setting))), true);
        if (ComboControl(&value, items))
        {
            SetGraphics({{RESOLUTION, static_cast<float>(value)}},
                        std::format("Internal resolution: {}", ResolutionName(value)), row.other);
        }
        endRow();
    }
    const bool depthCompare = wholeValue(DEPTH_COMPARE) != 0;
    if (const vragent_graphics_setting* fxaa = GraphicsSetting(FXAA))
    {
        if (const vragent_graphics_setting* msaa = GraphicsSetting(MSAA))
        {
            Items items = {{0, "No anti-aliasing"}, {1, "FXAA"}};
            if (!depthCompare)
            {
                for (int samples = 2; samples <= 16 && samples <= static_cast<int>(info.max_msaa); samples *= 2)
                {
                    items.emplace_back(samples, MsaaName(samples));
                }
            }
            int value = AntiAliasing(shown(*fxaa), shown(*msaa));
            if (ItemName(items, value) == nullptr)
            {
                items.emplace_back(value, MsaaName(value));
            }
            const int otherValue = AntiAliasing(other(*fxaa), other(*msaa));
            const RowState row = beginRow(
                "Anti-aliasing",
                depthCompare ? "Smooths the edges in the picture: FXAA (a fast filter of the picture) or multisample "
                               "anti-aliasing (MSAA). N64-style depth compare is on: it turns MSAA off."
                             : "Smooths the edges in the picture: FXAA (a fast filter of the picture) or multisample "
                               "anti-aliasing (MSAA: sharper, more work for the GPU)",
                {FXAA, MSAA},
                otherValue <= 1 ? (otherValue == 0 ? "No anti-aliasing" : "FXAA") : MsaaName(otherValue), true);
            if (ComboControl(&value, items))
            {
                const char* name = ItemName(items, value);
                SetGraphics({{FXAA, value == 1 ? 1.0f : 0.0f}, {MSAA, value >= 2 ? static_cast<float>(value) : 0.0f}},
                            std::format("Anti-aliasing: {}", name != nullptr ? name : "?"), row.other);
            }
            endRow();
        }
    }
    if (const vragent_graphics_setting* setting = GraphicsSetting(ANISOTROPY))
    {
        Items items = {{0, "Off"}};
        for (int times = 2; times <= 16 && times <= static_cast<int>(info.max_anisotropy); times *= 2)
        {
            items.emplace_back(times, TimesName(times));
        }
        int value = Whole(shown(*setting));
        if (ItemName(items, value) == nullptr)
        {
            items.emplace_back(value, TimesName(value));
        }
        const int otherValue = Whole(other(*setting));
        const RowState row = beginRow("Anisotropic filter", "Sharper textures seen at a slant (anisotropic filtering)",
                                      {ANISOTROPY}, otherValue == 0 ? "Off" : TimesName(otherValue), true);
        if (ComboControl(&value, items))
        {
            SetGraphics({{ANISOTROPY, static_cast<float>(value)}},
                        std::format("Anisotropic filter: {}", value == 0 ? "off" : TimesName(value)), row.other);
        }
        endRow();
    }
    combo("Bilinear filtering",
          "How textures are smoothed: Standard (the GPU's filtering) or N64-style 3 point (the N64's own, closer to the "
          "console's look)",
          BILINEAR, {{1, "Standard"}, {0, "N64-style 3 point"}}, true);
    checkbox("Remove halos", "Remove colored halos around transparent objects (the dark or coloured edges of cut-out "
                             "textures)",
             HALOS, false, true);

    SectionHeader("Texture enhancement");
    combo("Filter", "Filters the game's textures as they load: smoothing or sharpening", TX_FILTER, FilterItems(), true);
    combo("Enhancement",
          "Scales the game's textures up as they load (xBRZ, HQ2X...). Store keeps them as they are, in GLideN64's "
          "texture cache.",
          TX_ENHANCEMENT, EnhancementItems(), true);
    checkbox("Less color banding", "Decrease color banding (recommended for xBRZ enhancement)", TX_DEPOSTERIZE, false,
             true);
    checkbox("Not on backgrounds", "Disable for backgrounds: the filter and enhancement leave the game's 2D backgrounds "
                                   "as they are",
             TX_IGNORE_BG, false, true);
    checkbox("Texture pack", "Use texture pack: the high-resolution textures of GLideN64's texture pack folder for this "
                             "game",
             TX_HIRES, false, true);
    checkbox("Full transparencies", "Use full transparencies (recommended for newer texture packs)", TX_FULL_ALPHA,
             false, isOn(TX_HIRES));

    SectionHeader("Emulation");
    checkbox("N64 mip-mapping", "Enable N64-style mip-mapping: textures' detail levels as on the console", LOD, false,
             true);
    checkbox("Per-pixel lighting", "Enable per-pixel lighting (better quality, HLE only)", HW_LIGHTING, false, true);
    checkbox("Pixel coverage", "Enable pixel coverage calculation (some games' effects use it)", COVERAGE, false, true);
    checkbox("Inaccurate coords", "Enable inaccurate texture coordinates: can hide seams between textures in some "
                                  "games; less accurate",
             INACCURATE_COORDS, false, true);
    checkbox("Async shaders", "Enable async shaders compile: no stutter while GLideN64 compiles a shader (what needs "
                              "it may show a moment late)",
             ASYNC_SHADERS, false, true);

    SectionHeader("Dithering");
    checkbox("5-bit quantization", "Enable 5bit quantization: dithered colours in the N64's colour depth",
             DITHER_QUANTIZATION, false, true);
    checkbox("Hi-res noise", "High resolution noise dithering: the noise at the rendering resolution, not the N64's",
             DITHER_NOISE, false, true);
    checkbox("Output pattern", "Dithering pattern on output image", DITHER_PATTERN, false, true);
    combo("RDRAM image", "Dithering of the images copied to N64 memory", DITHER_RDRAM,
          {{0, "Disable"}, {1, "Bayer"}, {2, "Magic square"}, {3, "Blue noise"}}, true);

    SectionHeader("Gamma");
    checkbox("Custom gamma", "Custom gamma correction level: the level below instead of the game's", GAMMA_FORCE, false,
             true);
    if (const vragent_graphics_setting* setting = GraphicsSetting(GAMMA_LEVEL))
    {
        // the level is sent by FlushGamma, which names this game's own level in the result
        beginRow("Gamma level", "The custom gamma correction level (2.0 is GLideN64's default)", {GAMMA_LEVEL},
                 std::format("{:.1f}", other(*setting)), isOn(GAMMA_FORCE));
        float level = m_gammaDue ? m_gammaLevel : shown(*setting);
        FloatRange range;
        range.min = 1.0f;
        range.max = 4.0f;
        range.step = 0.1f;
        range.format = "%.1f";
        if (SliderControl(&level, range))
        {
            // sent once the slider stops: each change rebuilds GLideN64's frame buffers and shaders
            m_gammaLevel = std::round(level * 10.0f) / 10.0f;
            m_gammaDue = true;
            m_gammaEdited = now;
        }
        endRow();
    }

    SectionHeader("2D elements");
    const bool nativeResolution = wholeValue(RESOLUTION) == 1;
    combo("Native-res 2D",
          "Render 2D elements in N64 resolution (best quality, can be slow). Off at the N64's own resolution.",
          NATIVE_RES_2D, {{0, "Disable"}, {1, "Enable optimized"}, {2, "Enable unoptimized"}}, !nativeResolution);
    combo("Fix black lines",
          "Fix black lines between 2D elements. Off with native-res 2D, and at the N64's own resolution.", BLACK_LINES,
          {{0, "Never"}, {1, "For adjacent 2D elements"}, {2, "Always"}},
          !nativeResolution && wholeValue(NATIVE_RES_2D) == 0);
    checkbox("Native-res bounds", "Enable native-res bounds for texture coordinates (fixes lines at the edges of some "
                                  "2D elements)",
             TEX_COORD_BOUNDS, false, true);
    combo("Background mode",
          "Background rendering mode (HLE only): One piece (better quality) or Stripped (as the N64, for games that "
          "need it)",
          BG_MODE, {{0, "One piece"}, {1, "Stripped"}}, true);

    SectionHeader("Frame buffer");
    combo("Copy color buffer",
          "Copy the color buffer to N64 memory, for games that read their picture (pause screens, effects)", COPY_COLOR,
          {{0, "Never (fastest, many game issues)"},
           {1, "Synchronous (slowest, fewest game issues)"},
           {2, "Asynchronous (fast, few game issues)"}},
          true);
    combo("Copy depth buffer",
          "Copy the depth buffer to N64 memory, for games that read depth (coronas, sun flares). In VR, \"In "
          "software\" also keeps those reads right in the immersive view.",
          COPY_DEPTH,
          {{0, "Never (fastest, most game issues)"},
           {1, "From VRAM (slow, some game issues)"},
           {2, "In software (fast, fewest game issues)"}},
          true);
    checkbox("Copy aux. buffers", "Copy auxiliary color buffers to N64 memory (sometimes slow, fewer game issues)",
             COPY_AUX, false, true);
    combo("Swap buffers on", "When GLideN64 shows a new frame", SWAP_MODE,
          {{0, "Vertical interrupt (recommended, fewest game issues)"},
           {1, "VI origin change (faster, few game issues)"},
           {2, "Color buffer change (fastest, some game issues)"}},
          true);
    checkbox("Emulator help", "Use emulator help to read/write frame buffers", FB_INFO_DISABLED, true, true);
    checkbox("Render N64 buffer", "Render N64 frame buffer to output: what the game writes to its frame buffer in memory "
                                  "(some games' effects and videos)",
             COPY_FROM_RDRAM, false, true);
    checkbox("Depth to main buffer", "Copy depth to main depth buffer", DEPTH_TO_MAIN, false, true);
    if (const vragent_graphics_setting* setting = GraphicsSetting(DEPTH_COMPARE))
    {
        static const Items items = {{0, "Disable"}, {1, "Fast"}, {2, "Compatible"}};
        const char* otherName = ItemName(items, Whole(other(*setting)));
        const RowState row = beginRow("N64 depth compare",
                                      "N64-style depth compare (experimental, disables MSAA): the N64's own depth "
                                      "test, for games whose 3D shows through. MSAA becomes FXAA, as in GLideN64's "
                                      "settings window.",
                                      {DEPTH_COMPARE}, otherName != nullptr ? otherName : "?", true);
        int value = Whole(shown(*setting));
        if (ComboControl(&value, items))
        {
            std::vector<std::pair<const char*, float>> changes = {{DEPTH_COMPARE, static_cast<float>(value)}};
            std::string text = std::format("N64 depth compare: {}", ItemName(items, value));
            const vragent_graphics_setting* fxaa = GraphicsSetting(FXAA);
            const vragent_graphics_setting* msaa = GraphicsSetting(MSAA);
            if (value != 0 && fxaa != nullptr && msaa != nullptr && AntiAliasing(shown(*fxaa), shown(*msaa)) >= 2)
            {
                changes.emplace_back(FXAA, 1.0f);
                changes.emplace_back(MSAA, 0.0f);
                text += ", anti-aliasing: FXAA";
            }
            SetGraphics(changes, text, row.other);
        }
        endRow();
    }
    checkbox("Force depth clear", "Force depth buffer clear (for games that leave it as it was)", FORCE_DEPTH_CLEAR,
             false, true);
}
} // namespace VR
