/*
 * Rosalie's Mupen GUI - https://github.com/Rosalie241/RMG
 *  Copyright (C) 2026 iChris4
 *
 *  This program is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License version 3.
 *  You should have received a copy of the GNU General Public License
 *  along with this program. If not, see <https://www.gnu.org/licenses/>.
 */
#ifndef VR_ELEMENTSELECTOR_HPP
#define VR_ELEMENTSELECTOR_HPP

// The element picker of GLideN64-VR (VRAgentApi.h version 4) for RMG's VR Elements window and VR
// menu: the last frame's elements, the picked one and how the headset highlights it, the user's
// rules (saved at once, as with the numpad keys), the game's background settings, texture
// thumbnails and point picks ("what is under this point").
//
// The video plugin's functions run on the emulation thread: while a user holds the selector, a job
// at each emulation thread tick (Agent::EmuThread) runs the commands and refreshes the state, which
// any thread reads as a copy. The VR menu, drawn on that thread, runs them itself instead.

#include <chrono>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <vector>

#include <RMG-Core/Agent.hpp>

namespace VR
{
struct Thumbnail
{
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t textureWidth = 0;
    uint32_t textureHeight = 0;
    std::vector<uint8_t> rgba; // rows top to bottom
};

// The left eye's picture, for a pick on it
struct EyePicture
{
    std::vector<uint8_t> rgb; // rows top to bottom
    int width = 0;
    int height = 0;
};

struct SelectorState
{
    bool game = false;   // a game runs (or is paused)
    bool picker = false; // the video plugin has the picker (GLideN64-VR, VRAgent version 4)
    bool vr = false;     // the headset shows the game's pictures
    std::string rom;
    std::string rulesPath;
    std::vector<vragent_element> elements;
    vragent_picker pickerState{};
    bool haveSettings = false;
    vragent_game_settings settings{};
    // the last pick: its draws top first, one per element (the top draw of each signature)
    bool havePick = false;
    vragent_pick pick{};
    std::vector<vragent_pick_draw> pickDraws;
    // the eye picture asked for (RequestPicture)
    std::shared_ptr<const EyePicture> picture;
    bool pictureBusy = false;
    std::string error;     // the last command's error, cleared by the next command
    uint64_t revision = 0; // changes with every refresh
};

class ElementSelector
{
  public:
    static ElementSelector& Get();

    // A user (a window, the VR menu) keeps it refreshing; false when the core has no tick. While it
    // has users, GLideN64 leaves the picker and its notices to them (VRAGENT_PICKER_FRONTEND: no text
    // in the eyes). When the last one releases it, the highlight it turned on is turned off.
    bool Acquire();
    void Release();
    // The VR menu's hold, from the emulation thread, which calls Update itself (no tick job). With
    // `callPlugin` false (the video plugin is ending the VR session), the last release leaves the
    // video plugin's picker as it is.
    void AcquireOnEmuThread();
    void ReleaseOnEmuThread(bool callPlugin = true);
    // While the VR menu runs in a VR session it shows the picker's notices
    // (VRAGENT_PICKER_FRONTEND): the last release leaves that on
    void SetMenuActive(bool active);

    SelectorState GetState() const;
    // nullptr while it is fetched, or when there is none (a frame buffer texture)
    std::shared_ptr<const Thumbnail> GetThumbnail(uint64_t texture);

    // Commands, run at the emulation thread's next tick
    void Select(const vragent_signature& signature);
    void ClearSelection();
    void SetHighlightOn(bool on);
    void SetHighlight(int highlight); // VRAGENT_HIGHLIGHT_*
    void SetShowAll(bool all);
    void SetMatch(int match);
    // placement VRAGENT_PLACE_AUTO removes the element's rule
    void SetRule(const vragent_signature& signature, int match, int placement, int depth);
    void SetGameSettings(int backgroundMode, float backgroundScale, float unitsPerMeter);
    // all of the game's settings (background, world scale, flat mode, camera)
    void SetGameSettings(const vragent_game_settings& settings);
    // a point of an eye's image (u, v from the top left, 0 to 1); paused, a frame is stepped
    void Pick(int eye, float u, float v);
    // the left eye's next picture; paused, a frame is stepped
    void RequestPicture();

    // The emulation thread's work: the commands, then a refresh at most every 100 ms (each tick
    // after a command). From the selector's tick job, or the VR menu's drawing.
    void Update();

  private:
    ElementSelector() = default;
    // a command returns false on failure, with CoreGetError's message
    void Post(std::function<bool()> command);
    // a user more or less, under the lock; RemoveUser gives the picker fields to turn off when it
    // was the last one (0: none)
    void AddUser();
    uint32_t RemoveUser();
    void ScheduleTick(uint64_t generation);
    void Refresh();

    mutable std::mutex m_mutex;
    SelectorState m_state;
    std::vector<std::function<bool()>> m_commands;
    int m_users = 0;     // all of them
    int m_tickUsers = 0; // those that need the tick job
    bool m_menuActive = false;
    bool m_ticking = false;
    // a tick job of an older generation stops (its queue may have been dropped meanwhile)
    uint64_t m_generation = 0;
    bool m_turnedOn = false; // the highlight was turned on through the selector

    // emulation thread
    std::chrono::steady_clock::time_point m_lastRefresh{};
    bool m_commandRan = false;
    std::string m_rom;
    uint32_t m_gameFrames = 0;
    // the highlight was on: a new game (which turns it off) gets it again
    bool m_highlightWasOn = false;
    int m_pickSteps = 0;          // frames stepped for the pick while paused
    std::chrono::steady_clock::time_point m_pickStepped{};
    bool m_pictureWaiting = false;
    uint64_t m_pictureBaseline = 0; // the eye copies' count when asked
    std::chrono::steady_clock::time_point m_pictureSince{};
    std::chrono::steady_clock::time_point m_pictureStepped{};
    int m_pictureSteps = 0;

    // thumbnails by texture key; asked ones are fetched on the emulation thread
    std::map<uint64_t, std::shared_ptr<const Thumbnail>> m_thumbnails;
    std::set<uint64_t> m_noThumbnail;
    std::set<uint64_t> m_thumbnailsAsked;
};
} // namespace VR

#endif // VR_ELEMENTSELECTOR_HPP
