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

// VIs and presented frames since the core started; `loads`: the
// savestates loaded and resets asked for since then, `saves`: the
// savestates saved (0 with an older core)
bool CoreAgentGetCounters(uint64_t& vis, uint64_t& frames, uint64_t* loads = nullptr, uint64_t* saves = nullptr);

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

// what a controller answers at one controller command of the game (status,
// read, pak access), after the input plugin, the VR controllers and the
// agent's controller
struct CoreAgentInput
{
    int port = 1;      // 1 to 4
    uint32_t keys = 0; // BUTTONS layout, as CoreAgentSetPad
    bool plugged = false;
    uint64_t vi = 0;    // CoreAgentGetCounters' vis
    uint64_t loads = 0; // CoreAgentGetCounters' loads
    uint64_t saves = 0; // CoreAgentGetCounters' saves
};

// returns whether the core has the input hook (issue report recordings)
bool CoreHasAgentInputHook(void);

// sets (nullptr: removes) the hook the core calls on the emulation thread at
// each controller command; it may change keys and plugged. Once this
// returns, the previous hook is not running. Not from the hook.
bool CoreAgentSetInputHook(void (*hook)(void* context, CoreAgentInput& input), void* context);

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

// the CPU emulator running the game: 0 pure interpreter, 1 cached
// interpreter, 2 dynamic recompiler; -1 without a game, or when the core
// can't tell
int CoreAgentGetCpuEmulator(void);

// the game goes on in another CPU emulator from the end of the next
// interrupt, without a restart (breakpoints need an interpreter); the
// settings don't change. CoreAgentGetCpuEmulator shows the change.
bool CoreAgentSetCpuEmulator(int emulator);

// the physical address of a virtual one: KSEG0 and KSEG1 directly, the
// others where the CPU finds them now (the game's TLB, or the recompiler's
// map). On failure, `elsewhere` (may be null) tells whether the CPU runs the
// address from outside RDRAM: the recompiler's speed hack for GoldenEye runs
// its 7Fxxxxxx code from the cartridge. Emulation thread only (from the tick)
bool CoreAgentVirtualToPhysical(uint32_t vaddr, uint32_t& paddr, bool* elsewhere = nullptr);

// bytes at a virtual address as the CPU sees them now, in the N64's byte
// order, from RDRAM or from the cartridge for pages the recompiler runs from
// there; fails when a page is not mapped. Emulation thread only (from the tick)
bool CoreAgentReadVirtual(uint32_t vaddr, uint8_t* bytes, size_t size);

// The core's debugger (a core built with DEBUGGER=1, see the core's
// api/m64p_agent.h): breakpoints only the pure interpreter checks all of,
// recorded hits, stops, registers and the call profile. While the game
// is stopped, the tick keeps running (point 3). Emulation thread only
// (from the tick), except where noted.

// breakpoint flags: one kind, EXEC or READ and/or WRITE, and options
constexpr uint32_t CORE_AGENT_BP_EXEC = 0x01;   // virtual addresses
constexpr uint32_t CORE_AGENT_BP_READ = 0x02;   // physical addresses
constexpr uint32_t CORE_AGENT_BP_WRITE = 0x04;  // physical addresses
constexpr uint32_t CORE_AGENT_BP_TRACE = 0x08;  // record and go on
constexpr uint32_t CORE_AGENT_BP_RETURN = 0x10; // EXEC on a jr ra: after its delay slot
// conditions: register condReg against condValue, 32 bits
enum CoreAgentCond
{
    CORE_AGENT_COND_NONE = 0,
    CORE_AGENT_COND_EQ,
    CORE_AGENT_COND_NE,
    CORE_AGENT_COND_LT, // signed
    CORE_AGENT_COND_LE,
    CORE_AGENT_COND_GT,
    CORE_AGENT_COND_GE,
    CORE_AGENT_COND_LTU, // unsigned
    CORE_AGENT_COND_LEU,
    CORE_AGENT_COND_GTU,
    CORE_AGENT_COND_GEU,
    CORE_AGENT_COND_AND, // a bit of condValue is set
};
// condReg: 0 to 31 a general register, or the bytes read or written
constexpr int CORE_AGENT_REG_VALUE = 32;
// CoreAgentDebugSetRegister: 1 to 31 a general register, or
constexpr int CORE_AGENT_REG_PC = 32;
constexpr int CORE_AGENT_REG_HI = 33;
constexpr int CORE_AGENT_REG_LO = 34;
constexpr int CORE_AGENT_REG_FPR_SINGLE = 64; // + register
constexpr int CORE_AGENT_REG_FPR_DOUBLE = 96; // + register

struct CoreAgentBreakpoint
{
    int id = 0;
    uint32_t flags = 0;
    uint32_t address = 0;
    uint32_t endAddress = 0; // last byte (EXEC: last instruction)
    int cond = CORE_AGENT_COND_NONE;
    int condReg = 0;
    uint32_t condValue = 0;
    // listed
    bool enabled = false;
    bool agent = false; // the agent's; else a debugger frontend's
    uint64_t hits = 0;
};

struct CoreAgentHit
{
    uint64_t number = 0;
    int id = 0;
    uint32_t kind = 0; // EXEC, READ or WRITE, plus RETURN
    uint32_t pc = 0;   // a return: the jr
    uint32_t ra = 0, sp = 0;
    uint32_t a[4] = {};
    uint32_t v0 = 0; // a return: after the delay slot
    uint32_t f0 = 0; // f0's bits as a single
    uint32_t address = 0; // READ, WRITE: the first byte (physical)
    uint32_t value = 0;   // READ, WRITE: the bytes
    uint32_t accessSize = 0;
    uint64_t vi = 0;
};

struct CoreAgentDebugState
{
    bool enabled = false; // the agent's debugging is on
    bool active = false;  // the core checks breakpoints
    bool stopped = false;
    uint64_t stops = 0; // a new stop changes it
    // the last stop
    int id = -1;       // the breakpoint; -1 a step or a break request
    uint32_t kind = 0; // 0 a step or a break request
    uint32_t pc = 0;   // the instruction about to run; READ, WRITE: the one accessing memory
    bool delaySlot = false;
    uint32_t address = 0;
    uint32_t value = 0;
    uint32_t accessSize = 0;
    //
    uint64_t hits = 0; // the last recorded hit's number
    bool profiling = false;
};

struct CoreAgentRegisters
{
    uint32_t pc = 0; // after a READ or WRITE stop: the accessing instruction + 4
    bool delaySlot = false;
    uint64_t gpr[32] = {};
    uint64_t hi = 0, lo = 0;
    uint32_t cp0[32] = {};
    uint32_t fprSingle[32] = {};
    uint64_t fprDouble[32] = {};
    uint32_t fcr31 = 0;
};

struct CoreAgentCall
{
    uint32_t target = 0;
    uint32_t site = 0;
    uint64_t count = 0;
};

// returns whether the core has a debugger (any thread)
bool CoreHasAgentDebug(void);
bool CoreAgentDebugEnable(bool enable);
// sets bp.id
bool CoreAgentDebugAddBreakpoint(CoreAgentBreakpoint& bp);
// the agent's breakpoint id, or all of them with -1
bool CoreAgentDebugRemoveBreakpoint(int id);
bool CoreAgentDebugListBreakpoints(std::vector<CoreAgentBreakpoint>& list);
// up to `max` hits from number `first`, oldest first (the core keeps the last 32768)
bool CoreAgentDebugReadHits(uint64_t first, uint32_t max, std::vector<CoreAgentHit>& hits);
// any thread
bool CoreAgentDebugGetState(CoreAgentDebugState& state);
// a stopped game goes on: until a breakpoint (0) or for `steps` instructions; any thread
bool CoreAgentDebugContinue(int steps);
// stops the game at its next instruction; any thread
bool CoreAgentDebugBreak(void);
bool CoreAgentDebugGetRegisters(CoreAgentRegisters& regs);
// while stopped
bool CoreAgentDebugSetRegister(int reg, uint64_t value);
// on starts a new call profile
bool CoreAgentDebugProfile(bool on);
bool CoreAgentDebugReadProfile(std::vector<CoreAgentCall>& calls, uint64_t& lost);
// one instruction as text; any thread
bool CoreAgentDebugDisassemble(uint32_t instruction, uint32_t pc, std::string& text);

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
// triggers and grips (0 to 1), buttons (1 A, 2 B, 4 menu,
// 8 the left stick's click: opens and closes the VR menu)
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
// stored in the eye image; emulation thread only (from the tick).
// maxWidth > 0: scaled down to at most that width on the GPU when the core
// can (CoreHasAgentScaledEye), so that little is read back
bool CoreAgentReadEye(int eye, CoreAgentEyePicture& picture, int maxWidth = 0);
bool CoreHasAgentScaledEye(void);

// the VR menu (CoreHasVRMenu)

// the VR controllers' aim (the menu's laser pointers) instead of the
// tracked ones: per hand, a pose from home as the head's, or, with
// atCanvas, aiming from the pose's position at a point of the open menu's
// canvas (pixels from the top left)
struct CoreAgentAim
{
    bool valid[2] = {};
    CoreAgentHead pose[2];
    bool atCanvas[2] = {};
    float canvasX[2] = {}, canvasY[2] = {};
};

// the VR menu as of the last headset frame
struct CoreAgentVRMenu
{
    bool callback = false; // RMG registered its menu
    bool open = false;
    unsigned int openSerial = 0;
    bool toast = false;
    bool withheld = false; // the VR controllers are kept from the game
    bool pickArmed = false;
    int pickHand = -1;
    unsigned int picks = 0;
    float pickU = 0.0f, pickV = 0.0f;
    bool pickInPicture = false;
    bool tracked[2] = {};
    bool onPanel[2] = {};
    float x[2] = {}, y[2] = {};
    unsigned int presses[2] = {};
    unsigned int releases[2] = {};
    float wheel[2] = {};
    float panelWidth = 0.0f, panelHeight = 0.0f, panelDistance = 0.0f; // metres
    uint64_t drawn = 0; // panel images drawn in this session
};

bool CoreHasAgentVRMenu(void);
// nullptr: the tracked aim
bool CoreAgentSetVRAim(const CoreAgentAim* aim);
bool CoreAgentGetVRMenu(CoreAgentVRMenu& menu);
// the panel's last image (canvas, strips, ring) as RGBA, top-down rows;
// emulation thread only (from the tick)
bool CoreAgentReadVRMenu(std::vector<uint8_t>& rgba, int& width, int& height);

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

// version 2 (GLideN64-VR): the draw map, the notice
bool CoreHasAgentGfxDrawMap(void);

// CoreAgentGfxCapture with VRAGENT_CAPTURE_* flags; with
// VRAGENT_CAPTURE_DRAW_MAP, one picture and its draw map
int CoreAgentGfxCaptureEx(uint32_t frames, uint32_t flags);

// an eye's draw map (0 left, 1 right); `cells` (may be null): rows top
// to bottom, each a draw index + 1 (0: none)
bool CoreAgentGfxGetDrawMap(int eye, vragent_draw_map& map, std::vector<uint16_t>* cells);

// a line shown in the headset for `milliseconds`
bool CoreAgentGfxNotice(const std::string& text, uint32_t milliseconds);

// up to `count` draws of the last capture from `first`
bool CoreAgentGfxGetDraws(uint32_t first, uint32_t count, std::vector<vragent_draw>& draws);

// mode 0 off, 1 skip (hide the selected draws), 2 isolate (hide the
// others); a draw is selected when any matcher matches it. any thread
bool CoreAgentGfxSetPreview(int mode, const std::vector<vragent_matcher>& matchers);

// the rules in effect, then the file's rules the session removes
bool CoreAgentGfxGetRules(std::vector<vragent_rule>& rules);

// the rule for exactly this signature (placement VRAGENT_PLACE_AUTO
// removes it), in the session; depth: VRAGENT_DEPTH_* (ON or OFF needs
// GLideN64-VR's VRAgent version 3)
bool CoreAgentGfxSetRule(const vragent_signature& signature, int match, int placement,
                         int depth = VRAGENT_DEPTH_ANY);

// writes the rules in effect to the game's rules file
bool CoreAgentGfxSaveRules(void);

// drops the session's edits
bool CoreAgentGfxDiscardRules(void);

// version 4 (GLideN64-VR): the element picker, for RMG's VR Elements
// window and VR menu. Emulation thread only, as above.
bool CoreHasAgentGfxPicker(void);

// the last frame's elements, in drawing order
bool CoreAgentGfxGetElements(std::vector<vragent_element>& elements);

// the picker's state and the last notice
bool CoreAgentGfxGetPicker(vragent_picker& picker);

// changes the parts `fields` names (VRAGENT_SET_*)
bool CoreAgentGfxSetPicker(const vragent_picker& picker, uint32_t fields);

// the user's rule change, written to the rules file at once
// (VRAGENT_PLACE_AUTO removes the rule)
bool CoreAgentGfxSetUserRule(const vragent_signature& signature, int match, int placement, int depth);

bool CoreAgentGfxGetGameSettings(vragent_game_settings& settings);

// the background mode and scale, the units per metre
bool CoreAgentGfxSetGameSettings(const vragent_game_settings& settings);

// a cached texture scaled to fit maxSize: RGBA rows top to bottom
bool CoreAgentGfxGetTexture(uint64_t texture, uint32_t maxSize, vragent_texture& info, std::vector<uint8_t>& rgba);

// picks at (u, v) of an eye's image (0 left, 1 right) in the next immersive
// picture; returns its id, -1 on failure
int CoreAgentGfxPick(int eye, float u, float v);

// the last pick and its draws, top first
bool CoreAgentGfxGetPick(vragent_pick& pick, std::vector<vragent_pick_draw>& draws);

// GLideN64's graphics settings that apply while a game runs (VRAgent API 5): the info and every key
bool CoreAgentGfxGetGraphics(vragent_graphics_info& info, std::vector<vragent_graphics_setting>& settings);

// changes a key, saved for the VRAGENT_GRAPHICS_* target; applied at the first VI 0.3 s later.
// Returns 0, VRAGENT_GRAPHICS_SAVED_ONLY (saved for all games; this game's own value stays in use), a
// VRAGENT_ERROR_* (VRAGENT_ERROR_IO: not saved; the error says why), or CORE_AGENT_GFX_MISSING without
// the function
#define CORE_AGENT_GFX_MISSING -100
int CoreAgentGfxSetGraphics(const std::string& key, float value, int target);

#endif // CORE_AGENT_HPP
