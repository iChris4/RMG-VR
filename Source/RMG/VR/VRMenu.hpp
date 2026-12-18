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
// plugin's notices while it is closed. Its tabs: Main (pause, fast forward, screenshot, reset,
// exit: MainWindow's actions), VR (the game's VR settings), Graphics (GLideN64's settings that apply
// while a game runs, saved for all games or this game), Elements (the element picker of the VR
// Elements window, ElementSelector), Controllers (the VR controllers' mapping, [VR] Map*) and
// Savestates (slots 0-9, and undoing the last load or save). The tabs' code is in VRMenuTab*.cpp.
//
// The core calls the menu once per headset frame on the emulation thread, with the video plugin's
// GL context current: it draws into the core's panel image through its own ImGui context and
// framebuffer, and puts back the GL state it changed (the video plugin keeps a cache of it).

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <vector>

#include <RMG-Core/Callback.hpp>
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

    // MainWindow's actions for the Main tab, set before Register; the menu queues them to the UI thread
    struct HostActions
    {
        std::function<void()> togglePause;
        std::function<void()> toggleSpeedLimiter;
        std::function<void()> screenshot;
        std::function<void()> softReset;
        std::function<void()> stop;
    };
    void SetHostActions(HostActions actions);

    // The tab to show when the menu next draws (Main, VR, Graphics, Elements, Controllers, Savestates;
    // any case);
    // false when there is none of that name. Any thread.
    bool RequestTab(const std::string& name);

    // What the Controllers tab is binding, for the agent: empty when it binds nothing. Any thread.
    std::string CaptureText() const;

    // The core's state callbacks, from its thread (the emulation thread for savestates): the
    // Savestates tab waits for its saves and loads
    static void OnCoreStateChanged(CoreStateCallbackType type, int value);

  private:
    Menu() = default;

    enum class Tab
    {
        None,
        Main,
        Settings,
        Graphics,
        Elements,
        Controllers,
        Savestates,
    };

    // the Controllers tab's settings ([VR]), read on the UI thread
    struct Controls
    {
        int port = 1;
        float rumble = 0.8f;
        bool leftHanded = false;
        std::array<std::string, 15> map; // the Map* keys, in the order of the tab's rows
    };

    // binding an N64 input to the VR input pressed next (DolphinXR's phases)
    enum class CapturePhase
    {
        Off,
        Release, // waiting until nothing is held
        Detect,  // waiting for the input
        Hold,    // the input is held: a second one makes it the modifier; it is set once all is let go
    };

    // the Savestates tab's files, looked at on the UI thread
    struct StateFiles
    {
        bool valid = false;
        std::array<std::filesystem::path, 10> slotPaths;
        std::array<bool, 10> used{};
        std::array<std::string, 10> dates;
        std::filesystem::path undoLoad;
        bool haveUndoLoad = false;
        std::string undoLoadDate;
        int undoSaveSlot = -1; // the slot whose previous file is kept, -1 none
        std::string undoSaveDate;
        std::filesystem::path base; // the slots' path without ".stN"
    };

    enum class StateJobKind
    {
        None,
        Save,
        Load,
        UndoLoad,
        UndoSave,
    };
    enum class StateStep
    {
        Idle,
        Files,      // a file is copied on the UI thread
        Saving,     // waiting for the core's save
        SavingBackup, // ... of the state before a load
        Loading,    // waiting for the core's load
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

    // Main tab (VRMenuTabMain.cpp)
    void DrawMainTab();
    void RunHostAction(const std::function<void()>& action, const char* status);

    // Controllers tab (VRMenuTabControllers.cpp)
    void DrawControllersTab();
    void RequestControls();
    void TakeControls();
    void SetControl(int row, const std::string& value);
    void SetControllerPort(int port);
    void SetControllerRumble(float rumble);
    void SetLeftHanded(bool leftHanded);
    void StartCapture(int row);
    void UpdateCapture(const CoreVRMenuFrame& frame);
    void EndCapture(const std::string& status);
    std::string BindingText(const std::string& binding) const;
    const char* MenuToggleName() const;

    // Graphics tab (VRMenuTabGraphics.cpp)
    void DrawGraphicsTab();
    void RefreshGraphics();
    const vragent_graphics_setting* GraphicsSetting(const char* key) const;
    // sets keys for the chosen target ("Save settings for"); `text` describes the change for its result,
    // `gameValue` this game's own value, which stays in use when the change is for all games
    void SetGraphics(const std::vector<std::pair<const char*, float>>& changes, const std::string& text,
                     const std::string& gameValue = {});
    void FlushGamma();
    void UpdateGraphics();

    // Savestates tab (VRMenuTabSavestates.cpp)
    void DrawSavestatesTab();
    void RequestStateFiles();
    void TakeStateFiles();
    void StartStateJob(StateJobKind kind, int slot);
    void UpdateStateJob();
    bool IssueSave(const std::filesystem::path& path, StateStep step);
    bool IssueLoad(const std::filesystem::path& path);
    void FinishStateJob(const std::string& status);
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
    void ShowResult(const std::string& text);

    bool m_registered = false;
    HostActions m_host;
    std::atomic<int> m_tabRequest{0}; // a Tab, from RequestTab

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
    std::string m_gameTitle;
    std::string m_gameId;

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
    std::chrono::steady_clock::time_point m_configEdited{};

    // Main tab
    bool m_paused = false;
    bool m_speedLimited = true;

    // Controllers tab: the settings as last read, and edits not read back yet
    Controls m_controls;
    bool m_haveControls = false;
    std::chrono::steady_clock::time_point m_controlsEdited{};
    std::mutex m_loadedMutex;
    Controls m_loadedControls;  // under m_loadedMutex
    uint32_t m_loadedSerial = 0; // ...
    uint32_t m_takenSerial = 0;
    CapturePhase m_capturePhase = CapturePhase::Off;
    int m_captureRow = -1;
    std::chrono::steady_clock::time_point m_captureStart{};
    std::chrono::steady_clock::time_point m_captureNeutralSince{};
    int m_captureFirst = -1;  // physical inputs (VRMenuTabControllers.cpp)
    int m_captureSecond = -1;
    uint32_t m_captureHeld = 0; // the physical inputs read as pressed, with hysteresis
    bool m_captureToggleDown = false;
    std::atomic<int> m_captureShown{-1}; // row * 4 + phase while binding, for CaptureText
    CoreVRMenuInputs m_inputs;
    bool m_haveInputs = false;

    // Graphics tab: GLideN64's settings as last read
    bool m_haveGraphics = false;
    vragent_graphics_info m_graphicsInfo{};
    std::vector<vragent_graphics_setting> m_graphics;
    std::chrono::steady_clock::time_point m_graphicsRead{};
    int m_graphicsTarget = -1;      // VRAGENT_GRAPHICS_ALL_GAMES or _THIS_GAME; -1 until the first read
    uint32_t m_graphicsRestarts = 0; // GLideN64's restarts seen
    bool m_graphicsWaiting = false;  // a change not applied yet
    std::string m_graphicsChange;    // the last change, for its result once applied
    bool m_gammaDue = false;         // the gamma slider's value, set once it stops moving
    float m_gammaLevel = 2.0f;
    std::chrono::steady_clock::time_point m_gammaEdited{};

    // Savestates tab
    StateFiles m_files;
    StateFiles m_loadedFiles;   // under m_loadedMutex
    uint32_t m_loadedFilesSerial = 0;
    uint32_t m_takenFilesSerial = 0;
    bool m_filesRequested = false;
    std::chrono::steady_clock::time_point m_filesRequestedAt{};
    StateJobKind m_jobKind = StateJobKind::None;
    StateStep m_jobStep = StateStep::Idle;
    int m_jobSlot = -1;
    uint32_t m_jobBaseline = 0;
    std::chrono::steady_clock::time_point m_jobDeadline{};
    std::atomic<int> m_filesResult{0}; // the UI thread's file copy: 0 running, 1 done, -1 failed
    std::string m_filesError;          // under m_loadedMutex
    static std::atomic<uint32_t> s_saves;
    static std::atomic<uint32_t> s_loads;
    static std::atomic<int> s_saveResult;
    static std::atomic<int> s_loadResult;
    static std::atomic<uint32_t> s_screenshots;
    uint32_t m_seenScreenshots = 0;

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
