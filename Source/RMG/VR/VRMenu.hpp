/*
 * Rosalie's Mupen GUI - https://github.com/Rosalie241/RMG
 *  Copyright (C) 2026 iChris4
 *
 *  This program is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License version 3.
 *  You should have received a copy of the GNU General Public License
 *  along with this program. If not, see <https://www.gnu.org/licenses/>.
 */
#ifndef VR_VRMENU_HPP
#define VR_VRMENU_HPP

// The VR menu: a Dear ImGui panel in the headset (ported from DolphinXR's VRMenu), which the core
// places in front of the user and operates with the VR controllers' laser pointers (the left
// stick's click opens and closes it, as does the numpad's picker key), and a toast for the video
// plugin's notices while it is closed. Its Elements tab is the element picker of the VR Elements
// window (ElementSelector); its VR tab, the game's VR settings.
//
// The core calls the menu once per headset frame on the emulation thread, with the video plugin's
// GL context current: it draws into the core's panel image through its own ImGui context and
// framebuffer, and puts back the GL state it changed (the video plugin keeps a cache of it).

#include <array>
#include <chrono>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

#include <RMG-Core/VR.hpp>

#include "ElementSelector.hpp"

struct ImGuiContext;
struct ImFont;
class QOpenGLExtraFunctions;

namespace VR
{
class Menu
{
  public:
    static Menu& Get();

    // At RMG's start and end, while no game runs: the core calls the menu while it has one
    void Register();
    void Unregister();

  private:
    Menu() = default;

    enum class Tab
    {
        None,
        Elements,
        Settings,
    };

    // a row of the elements list, kept in place while the game runs
    struct Row
    {
        vragent_element element{};
        bool present = true;
        std::chrono::steady_clock::time_point lastSeen{};
    };

    static void Callback(void* context, const CoreVRMenuFrame& frame);
    void OnFrame(const CoreVRMenuFrame& frame);
    void BeginSession();
    void EndSession();
    void PollPlugin();
    void ShowNotice(const std::string& text, uint32_t milliseconds);
    void SetStatus(const std::string& text);
    void OnOpen(const CoreVRMenuFrame& frame);
    void OnClose();
    void TakePicks(const CoreVRMenuFrame& frame);
    void UpdateRows();
    void TrackSelection();

    // drawing, with the GL context current
    void Draw(const CoreVRMenuFrame& frame);
    bool CreateContext();
    void DestroyGL();
    void FeedInput(const CoreVRMenuFrame& frame);
    void DrawPanel(const CoreVRMenuFrame& frame);
    void DrawToast();
    void DrawPointers(const CoreVRMenuFrame& frame);
    void DrawElementsTab(const CoreVRMenuFrame& frame);
    void DrawElementList();
    void DrawPickList();
    void DrawSelected();
    void DrawSettingsTab();
    // an element's row in a list: true when it was clicked
    bool DrawElementRow(const vragent_signature& signature, const vragent_element* element, bool selected,
                        bool present, const std::string& note);
    void DrawThumbnail(uint64_t texture, float size);
    uint32_t ThumbnailTexture(uint64_t texture, uint32_t& width, uint32_t& height);

    // changes
    void SelectSignature(const vragent_signature& signature);
    void StepSelection(int direction);
    void SetPlacement(int placement);
    void SetMatch(int match);
    void SetDepth(int depth);
    void ApplyPluginSettings();
    void ApplyGameSetting(int which);
    void SaveConfig();

    bool m_registered = false;

    // session (emulation thread)
    bool m_session = false;
    bool m_failed = false; // ImGui or the framebuffer failed: drawn no more in this session
    bool m_pluginSeen = false;
    uint32_t m_openRequests = 0;
    uint32_t m_noticeSerial = 0;
    std::chrono::steady_clock::time_point m_lastPoll{};
    std::string m_notice;
    std::chrono::steady_clock::time_point m_noticeUntil{};
    std::string m_status;
    std::chrono::steady_clock::time_point m_statusUntil{};
    std::string m_gameSection; // the game's settings section (its MD5)

    // the menu
    bool m_open = false;
    uint32_t m_openSerial = 0;
    Tab m_requestTab = Tab::None;
    bool m_pickArmed = false;
    uint32_t m_seenPicks = 0;
    bool m_showPick = false;
    bool m_pickRequested = false;
    uint32_t m_pickBaseline = 0;

    // input
    int m_activeHand = 1;
    bool m_mouseDown = false;
    bool m_resetMouse = false;
    std::array<uint32_t, 2> m_seenPresses{};
    std::array<uint32_t, 2> m_seenReleases{};
    std::array<float, 2> m_seenWheel{};
    int64_t m_lastFrameNs = 0;

    // the element picker's state, and edits not yet in it
    SelectorState m_state;
    uint64_t m_rowsRevision = 0;
    std::vector<Row> m_rows;
    bool m_haveSelection = false;
    vragent_signature m_selected{};
    std::chrono::steady_clock::time_point m_selectionEdited{};
    std::chrono::steady_clock::time_point m_ruleEdited{};
    int m_editedPlacement = 0;
    int m_editedMatch = 0;
    int m_editedDepth = 0;
    int m_newRuleDepth = 0;
    std::chrono::steady_clock::time_point m_optionsEdited{};
    bool m_editedAll = false;
    bool m_editedOn = false;
    int m_editedHighlight = 0;
    std::chrono::steady_clock::time_point m_settingsEdited{};
    vragent_game_settings m_settings{};
    bool m_haveSettings = false;
    bool m_configSaveDue = false; // the game's mode or camera changed: the config file is written once edits stop

    // ImGui and GL (emulation thread, the video plugin's context)
    ImGuiContext* m_context = nullptr;
    ImFont* m_font = nullptr;
    ImFont* m_titleFont = nullptr;
    ImFont* m_toastFont = nullptr;
    QOpenGLExtraFunctions* m_gl = nullptr;
    uint32_t m_framebuffer = 0;
    uint32_t m_attached = 0;
    struct GLThumbnail
    {
        uint32_t name = 0;
        uint32_t width = 0;
        uint32_t height = 0;
    };
    std::map<uint64_t, GLThumbnail> m_thumbnails;
    std::string m_thumbnailsRom;
};
} // namespace VR

#endif // VR_VRMENU_HPP
