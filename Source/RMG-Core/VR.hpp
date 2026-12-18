/*
 * Rosalie's Mupen GUI - https://github.com/Rosalie241/RMG
 *  Copyright (C) 2020-2026 Rosalie Wanders <rosalie@mailbox.org>
 *
 *  This program is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License version 3.
 *  You should have received a copy of the GNU General Public License
 *  along with this program. If not, see <https://www.gnu.org/licenses/>.
 */
#ifndef CORE_VR_HPP
#define CORE_VR_HPP

// returns whether the core can show games in a VR headset
// (mupen64plus-core built with OpenXR), for the user interface
bool CoreHasVR(void);

// returns whether VR is on in the core's VR settings
bool CoreIsVREnabled(void);

// makes the head's current pose the home position and forward
// direction of the VR view; may be called from any thread
bool CoreVRRecenter(void);

//
// The VR menu: a panel RMG draws (with Dear ImGui), which the core shows in
// the headset and operates with the VR controllers' laser pointers, and a
// toast for short notices (see the core's api/m64p_vr.h)
//

#include <cstdint>

// the panel's image: the canvas, then the two laser strips and the ring
#define CORE_VR_MENU_CANVAS_WIDTH  1440
#define CORE_VR_MENU_CANVAS_HEIGHT 1080
#define CORE_VR_MENU_STRIP_WIDTH   16
#define CORE_VR_MENU_RING_SIZE     64
#define CORE_VR_MENU_IMAGE_WIDTH   (CORE_VR_MENU_CANVAS_WIDTH + 2 * CORE_VR_MENU_STRIP_WIDTH + CORE_VR_MENU_RING_SIZE)
#define CORE_VR_MENU_IMAGE_HEIGHT  CORE_VR_MENU_CANVAS_HEIGHT
// the toast: the top left of the canvas
#define CORE_VR_MENU_TOAST_WIDTH   960
#define CORE_VR_MENU_TOAST_HEIGHT  144

struct CoreVRMenuHand
{
    bool tracked = false;
    bool onPanel = false;  // its laser meets the canvas
    float x = 0.0f, y = 0.0f; // there, canvas pixels from the top left
    uint32_t presses = 0;  // select presses while the menu was open, since the session began
    uint32_t releases = 0; // ... and their releases
    float wheel = 0.0f;    // thumbstick scrolling, in wheel steps (up positive), since the session began
};

// the VR controllers' buttons (CoreVRMenuInputs::buttons)
#define CORE_VR_INPUT_A           0x01u // right hand, lower
#define CORE_VR_INPUT_B           0x02u // right hand, upper
#define CORE_VR_INPUT_MENU        0x04u // left hand
#define CORE_VR_INPUT_LEFT_STICK  0x08u // the left thumbstick's click
#define CORE_VR_INPUT_X           0x10u // left hand, lower
#define CORE_VR_INPUT_Y           0x20u // left hand, upper
#define CORE_VR_INPUT_RIGHT_STICK 0x40u // the right thumbstick's click

// the VR controllers' inputs as they are (not swapped for a left-handed player)
struct CoreVRMenuInputs
{
    float stick[2][2] = {}; // [left, right][x, y], -1 to 1, right and up positive
    float trigger[2] = {};  // 0 to 1
    float grip[2] = {};
    uint32_t buttons = 0;   // CORE_VR_INPUT_*
    bool readable = false;  // the controllers could be read
};

struct CoreVRMenuFrame
{
    bool sessionEnd = false; // the session ends: release the GL objects made for the menu
    uint32_t texture = 0;    // not 0: the GL texture to draw the panel's image into now
    bool srgb = false;       // the texture stores gamma-encoded values
    bool open = false;       // draw the canvas, strips and ring
    uint32_t openSerial = 0;
    bool toast = false;      // draw the toast
    bool pickArmed = false;
    int pickHand = -1;       // the hand whose beam would pick now
    uint32_t picks = 0;      // picks made since the session began
    float pickU = 0.0f, pickV = 0.0f; // the last one, in the left eye's picture (0 to 1 from the top left)
    bool pickInPicture = false;
    int64_t timeNs = 0;
    CoreVRMenuHand hand[2]; // left, right
    bool haveInputs = false; // the core gives the inputs below (and capture)
    CoreVRMenuInputs inputs;
    bool capture = false;    // CoreVRMenuSetCapture holds the controllers for RMG
};

// returns whether the core has the VR menu
bool CoreHasVRMenu(void);

// the callback the core calls once per headset frame, on the emulation
// thread with the video plugin's GL context current (nullptr: none);
// set it while no game runs
bool CoreVRMenuSetCallback(void (*callback)(void* context, const CoreVRMenuFrame& frame), void* context);

// opens or closes the menu at the next headset frame; any thread
bool CoreVRMenuSetOpen(bool open);

// arms or disarms a pick with the laser; any thread
bool CoreVRMenuSetPick(bool armed);

// shows the toast for `ms` milliseconds (0 hides it); any thread
bool CoreVRMenuShowToast(unsigned int ms);

// a short vibration of a VR controller (0 left, 1 right); any thread
bool CoreVRMenuPulse(int hand, float amplitude, unsigned int ms);

// returns whether the core can hand the VR controllers to RMG, to bind one of their inputs
bool CoreHasVRMenuCapture(void);

// while on and the menu is open, the menu takes no clicks, scrolling or closing from
// the VR controllers: RMG reads them from the frames' inputs; off when the menu
// closes; any thread
bool CoreVRMenuSetCapture(bool on);

#endif // CORE_VR_HPP
