/*
 * Rosalie's Mupen GUI - https://github.com/Rosalie241/RMG
 *  Copyright (C) 2020-2026 Rosalie Wanders <rosalie@mailbox.org>
 *
 *  This program is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License version 3.
 *  You should have received a copy of the GNU General Public License
 *  along with this program. If not, see <https://www.gnu.org/licenses/>.
 */
#ifndef CORE_AGENT_HPP
#define CORE_AGENT_HPP

#include <cstdint>
#include <string>
#include <vector>

#include "../3rdParty/mupen64plus-video-GLideN64/src/VR/VRAgentApi.h"

// The core's functions for the Agent Server (mupen64plus-core's
// api/m64p_agent.h). They need no settings, so any thread may call
// them, except where noted.

// returns whether the core has the agent functions
bool CoreHasAgent(void);

// sets (or removes, with nullptr) the callback the core calls on the
// emulation thread after each VI (point 0), in the pause loop while
// paused (1) and before the video plugin presents a picture (2)
bool CoreAgentSetTick(void (*tick)(void* context, int point), void* context);

// VIs and presented frames since the core started
bool CoreAgentGetCounters(uint64_t& vis, uint64_t& frames);

// the picture in the emulator window as top-down RGB rows;
// emulation thread only (from the tick)
bool CoreAgentReadScreen(std::vector<uint8_t>& rgb, int& width, int& height);

// the VR session's state (m64p_vr_state), -1 when the core has no VR
int CoreGetVRState(void);

// runs emulation until the video plugin has drawn the next frame,
// then pauses it again
bool CoreAdvanceFrame(void);

// the agent's N64 controller on port 1 to 4: keys in the core's
// BUTTONS layout (buttons in bits 0 to 13, the stick's X and Y as
// signed bytes from bit 16), merged after the input plugin and the
// VR controllers; inactive removes it
bool CoreAgentSetPad(int port, bool active, uint32_t keys);

// RDRAM (the core's Agent_*Memory functions)

struct CoreAgentMemoryInfo
{
    uint32_t rdramSize = 0;  // 4 MB, or 8 MB with the Expansion Pak
    uint32_t entryPoint = 0; // the ROM header's boot address
};

// returns whether the core has the agent's memory functions
bool CoreHasAgentMemory(void);

// a game must run
bool CoreAgentGetMemoryInfo(CoreAgentMemoryInfo& info);

// RDRAM at a physical address in the N64's byte order (big-endian);
// emulation thread only (from the tick). Writes invalidate the
// recompiled code there.
bool CoreAgentReadMemory(uint32_t address, uint8_t* bytes, size_t size);
bool CoreAgentWriteMemory(uint32_t address, const uint8_t* bytes, size_t size);

// the agent's own GameShark codes, in the core only (no cheat file, no
// setting): the core applies an enabled one at each VI, and puts back
// what its 80/81 codes overwrote when it is disabled. A name stays in
// the core until the game stops; setting it again replaces its codes
// (and enables it).
struct CoreAgentCheatCode
{
    uint32_t address = 0;
    int32_t value = 0;
};
bool CoreAgentSetCheat(const std::string& name, const std::vector<CoreAgentCheatCode>& codes);
bool CoreAgentEnableCheat(const std::string& name, bool enabled);

// VR (a core built with VR)

// a head pose from home: positive yaw turns right, positive pitch
// looks up, positive roll tilts to the left; metres right, up, back
struct CoreAgentHead
{
    float yaw = 0.0f, pitch = 0.0f, roll = 0.0f;
    float x = 0.0f, y = 0.0f, z = 0.0f;
};

// the VR controllers' inputs: [left, right] sticks (-1 to 1),
// triggers and grips (0 to 1), buttons (1 A, 2 B, 4 menu)
struct CoreAgentHands
{
    float stick[2][2] = {};
    float trigger[2] = {};
    float grip[2] = {};
    uint32_t buttons = 0;
};

struct CoreAgentVRInfo
{
    int state = -1; // m64p_vr_state
    bool simulated = false;
    unsigned int imageWidth = 0;
    unsigned int imageHeight = 0;
    int trackingMode = 0;
    bool headValid = false;
    CoreAgentHead head; // the head the pictures are rendered from
    float fov[2][4] = {}; // per eye: left, right, up, down, degrees
    bool agentHead = false;
    bool agentHands = false;
    int controllerPort = 0;
    int layer = 0; // m64p_vr_layer of the last submission
    uint64_t pictures = 0;
    uint64_t frames = 0;
    uint64_t captured = 0; // the last picture copied for CoreAgentReadEye
    uint64_t frameId = 0;  // the views located last
    // the views the captured picture was drawn with (games draw ahead of the picture shown); 0 unknown
    uint64_t capturedFrameId = 0;
};

struct CoreAgentEyePicture
{
    std::vector<uint8_t> rgb; // top-down rows
    int width = 0;
    int height = 0;
    int layer = 0;
    uint64_t picture = 0;
};

// returns whether the core has the agent's VR functions
bool CoreHasAgentVR(void);

// the agent's head instead of the tracked one (nullptr: the tracked one)
bool CoreAgentSetVRHead(const CoreAgentHead* head);

// the agent's VR controller inputs instead of the real ones (nullptr: the real ones)
bool CoreAgentSetVRHands(const CoreAgentHands* hands);

bool CoreAgentGetVRInfo(CoreAgentVRInfo& info);

// copies each eye picture for CoreAgentReadEye for `seconds` seconds
bool CoreAgentSetEyeCapture(int seconds);

// the last copied picture of an eye (0 left, 1 right) as RGB, the bytes
// stored in the eye image; emulation thread only (from the tick)
bool CoreAgentReadEye(int eye, CoreAgentEyePicture& picture);

// The video plugin's VR element functions (GLideN64's VR/VRAgentApi.h):
// captures of the draws placed in the headset's pictures, previews that
// hide some of them, and the game's element rules edited in a session
// written to the rules file only when saved. Emulation thread only (from
// the tick, between display lists), except CoreAgentGfxSetPreview.

// returns whether the video plugin has them
bool CoreHasAgentGfx(void);

bool CoreAgentGfxGetInfo(vragent_info& info);

// records the draws of the next `frames` game frames (1 to 60) from
// the start of the next one; 0 cancels. returns the capture's id, -1
// on failure
int CoreAgentGfxCapture(uint32_t frames);

// up to `count` draws of the last capture from `first`
bool CoreAgentGfxGetDraws(uint32_t first, uint32_t count, std::vector<vragent_draw>& draws);

// mode 0 off, 1 skip (hide the selected draws), 2 isolate (hide the
// others); a draw is selected when any matcher matches it. any thread
bool CoreAgentGfxSetPreview(int mode, const std::vector<vragent_matcher>& matchers);

// the rules in effect, then the file's rules the session removes
bool CoreAgentGfxGetRules(std::vector<vragent_rule>& rules);

// the rule for exactly this signature (placement VRAGENT_PLACE_AUTO
// removes it), in the session
bool CoreAgentGfxSetRule(const vragent_signature& signature, int match, int placement);

// writes the rules in effect to the game's rules file
bool CoreAgentGfxSaveRules(void);

// drops the session's edits
bool CoreAgentGfxDiscardRules(void);

#endif // CORE_AGENT_HPP
