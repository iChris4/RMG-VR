/*
 * Rosalie's Mupen GUI - https://github.com/Rosalie241/RMG
 *  Copyright (C) 2020-2026 Rosalie Wanders <rosalie@mailbox.org>
 *
 *  This program is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License version 3.
 *  You should have received a copy of the GNU General Public License
 *  along with this program. If not, see <https://www.gnu.org/licenses/>.
 */
#ifndef M64P_COREAPI_HPP
#define M64P_COREAPI_HPP

#include "api/m64p_common.h"
#include "api/m64p_frontend.h"

#include <cstddef>
#include <cstdint>
#include <string>

// VR, in mupen64plus-core built with OpenXR (see its m64p_vr.h);
// optional: other cores don't have them
typedef int        (*ptr_VR_IsEnabled)(void);
typedef m64p_error (*ptr_VR_Recenter)(void);
typedef int        (*ptr_VR_GetState)(void);
// the frontend's menu in the headset (m64p_vr.h 1.1, 1.2)
struct m64p_vr_menu_hand_v1
{
    uint32_t tracked;
    uint32_t on_panel;
    float x, y;
    uint32_t presses;
    uint32_t releases;
    float wheel;
};
struct m64p_vr_menu_frame_v1
{
    uint32_t size;
    int event; // 1 frame, 2 session end
    uint32_t texture;
    uint32_t is_srgb;
    uint32_t open;
    uint32_t open_serial;
    uint32_t toast;
    uint32_t pick_armed;
    int32_t pick_hand;
    uint32_t picks;
    float pick_u, pick_v;
    uint32_t pick_in_picture;
    int64_t time_ns;
    m64p_vr_menu_hand_v1 hand[2];
    // 1.2, when size covers them
    struct
    {
        float stick[2][2];
        float trigger[2];
        float grip[2];
        uint32_t buttons;
        uint32_t readable;
    } inputs;
    uint32_t capture;
};
typedef void (*ptr_VR_MenuCallback)(void* context, const m64p_vr_menu_frame_v1* frame);
typedef m64p_error (*ptr_VR_MenuSetCallback)(ptr_VR_MenuCallback callback, void* context);
typedef m64p_error (*ptr_VR_MenuSetOpen)(int open);
typedef m64p_error (*ptr_VR_MenuSetPick)(int armed);
typedef m64p_error (*ptr_VR_MenuShowToast)(unsigned int ms);
typedef m64p_error (*ptr_VR_MenuPulse)(int hand, float amplitude, unsigned int ms);
typedef m64p_error (*ptr_VR_MenuSetCapture)(int on);

// the core's agent functions (api/m64p_agent.h), for the Agent Server
typedef void (*ptr_Agent_Tick)(void* context, int point);
// an older core fills the fields before loads
struct m64p_agent_counters_v2
{
    unsigned int size;
    uint64_t vis;
    uint64_t frames;
    uint64_t loads;
    uint64_t saves;
};
typedef m64p_error (*ptr_Agent_SetTick)(ptr_Agent_Tick tick, void* context);
typedef m64p_error (*ptr_Agent_GetCounters)(m64p_agent_counters_v2* counters);
typedef m64p_error (*ptr_Agent_ReadScreen)(void* pixels, int* width, int* height);
typedef m64p_error (*ptr_Agent_SetPad)(int control_id, int active, uint32_t keys);
struct m64p_agent_input_v1
{
    unsigned int size;
    int control_id;
    uint32_t keys;
    int plugged;
    uint64_t vi;
    uint64_t loads;
    uint64_t saves;
};
typedef void (*ptr_Agent_InputHook)(void* context, m64p_agent_input_v1* input);
typedef m64p_error (*ptr_Agent_SetInputHook)(ptr_Agent_InputHook hook, void* context);
struct m64p_agent_memory_info_v1
{
    unsigned int size;
    uint32_t rdram_size;
    uint32_t entry_point;
};
typedef m64p_error (*ptr_Agent_GetMemoryInfo)(m64p_agent_memory_info_v1* info);
typedef m64p_error (*ptr_Agent_ReadMemory)(uint32_t address, void* bytes, size_t size);
typedef m64p_error (*ptr_Agent_WriteMemory)(uint32_t address, const void* bytes, size_t size);
typedef int (*ptr_Agent_GetCpuEmulator)(void);
typedef m64p_error (*ptr_Agent_SetCpuEmulator)(int emulator);
typedef m64p_error (*ptr_Agent_VirtualToPhysical)(uint32_t vaddr, uint32_t* paddr);
typedef m64p_error (*ptr_Agent_ReadVirtual)(uint32_t vaddr, void* bytes, size_t size);
struct m64p_agent_breakpoint_v1
{
    unsigned int size;
    int id;
    uint32_t flags;
    uint32_t address;
    uint32_t end_address;
    int cond;
    int cond_reg;
    uint32_t cond_value;
    int enabled;
    int agent;
    uint64_t hits;
};
struct m64p_agent_hit_v1
{
    uint64_t number;
    int id;
    uint32_t kind;
    uint32_t pc;
    uint32_t ra, sp;
    uint32_t a[4];
    uint32_t v0;
    uint32_t f0;
    uint32_t address;
    uint32_t value;
    uint32_t access_size;
    uint64_t vi;
};
struct m64p_agent_debug_state_v1
{
    unsigned int size;
    int enabled;
    int active;
    int stopped;
    uint64_t stops;
    int id;
    uint32_t kind;
    uint32_t pc;
    int delay_slot;
    uint32_t address;
    uint32_t value;
    uint32_t access_size;
    uint64_t hits;
    int profiling;
};
struct m64p_agent_registers_v1
{
    unsigned int size;
    uint32_t pc;
    int delay_slot;
    uint64_t gpr[32];
    uint64_t hi, lo;
    uint32_t cp0[32];
    uint32_t fpr_single[32];
    uint64_t fpr_double[32];
    uint32_t fcr31;
};
struct m64p_agent_call_v1
{
    uint32_t target;
    uint32_t site;
    uint64_t count;
};
typedef m64p_error (*ptr_Agent_DebugEnable)(int enable);
typedef m64p_error (*ptr_Agent_DebugAddBreakpoint)(m64p_agent_breakpoint_v1* bp);
typedef m64p_error (*ptr_Agent_DebugRemoveBreakpoint)(int id);
typedef m64p_error (*ptr_Agent_DebugListBreakpoints)(m64p_agent_breakpoint_v1* list, unsigned int max, unsigned int* count);
typedef m64p_error (*ptr_Agent_DebugReadHits)(uint64_t first, m64p_agent_hit_v1* hits, unsigned int max, unsigned int* count);
typedef m64p_error (*ptr_Agent_DebugGetState)(m64p_agent_debug_state_v1* state);
typedef m64p_error (*ptr_Agent_DebugContinue)(int steps);
typedef m64p_error (*ptr_Agent_DebugBreak)(void);
typedef m64p_error (*ptr_Agent_DebugGetRegisters)(m64p_agent_registers_v1* regs);
typedef m64p_error (*ptr_Agent_DebugSetRegister)(int reg, uint64_t value);
typedef m64p_error (*ptr_Agent_DebugProfile)(int on);
typedef m64p_error (*ptr_Agent_DebugReadProfile)(m64p_agent_call_v1* calls, unsigned int max, unsigned int* count, uint64_t* lost);
typedef m64p_error (*ptr_Agent_DebugDisassemble)(uint32_t instruction, uint32_t pc, char* text, size_t size);
struct m64p_agent_head_v1
{
    float yaw_deg, pitch_deg, roll_deg;
    float x, y, z;
};
struct m64p_agent_hands_v1
{
    float stick[2][2];
    float trigger[2];
    float grip[2];
    uint32_t buttons;
};
struct m64p_agent_vr_info_v1
{
    unsigned int size;
    int state;
    int simulated;
    unsigned int image_width;
    unsigned int image_height;
    int tracking_mode;
    int head_valid;
    m64p_agent_head_v1 head;
    float fov_deg[2][4];
    int agent_head;
    int agent_hands;
    int controller_port;
    int layer;
    uint64_t pictures;
    uint64_t frames;
    uint64_t captured;
    uint64_t frame_id;
    uint64_t captured_frame_id;
};
struct m64p_agent_eye_info_v1
{
    unsigned int size;
    int width, height;
    int layer;
    uint64_t picture;
};
typedef m64p_error (*ptr_Agent_SetVRHead)(const m64p_agent_head_v1* head);
typedef m64p_error (*ptr_Agent_SetVRHands)(const m64p_agent_hands_v1* hands);
typedef m64p_error (*ptr_Agent_GetVRInfo)(m64p_agent_vr_info_v1* info);
typedef m64p_error (*ptr_Agent_SetEyeCapture)(int seconds);
typedef m64p_error (*ptr_Agent_ReadEye)(int eye, void* pixels, size_t size, m64p_agent_eye_info_v1* info);
typedef m64p_error (*ptr_Agent_ReadEyeScaled)(int eye, int max_width, void* pixels, size_t size,
                                              m64p_agent_eye_info_v1* info);
struct m64p_agent_aim_v1
{
    unsigned int size;
    int valid[2];
    m64p_agent_head_v1 pose[2];
    int at_canvas[2];
    float canvas_x[2], canvas_y[2];
};
struct m64p_agent_vr_menu_v1
{
    unsigned int size;
    int callback;
    int open;
    unsigned int open_serial;
    int toast;
    int withheld;
    int pick_armed;
    int pick_hand;
    unsigned int picks;
    float pick_u, pick_v;
    int pick_in_picture;
    int tracked[2];
    int on_panel[2];
    float x[2], y[2];
    unsigned int presses[2];
    unsigned int releases[2];
    float wheel[2];
    float panel_width, panel_height;
    float panel_distance;
    uint64_t drawn;
};
typedef m64p_error (*ptr_Agent_SetVRAim)(const m64p_agent_aim_v1* aim);
typedef m64p_error (*ptr_Agent_GetVRMenu)(m64p_agent_vr_menu_v1* menu);
typedef m64p_error (*ptr_Agent_ReadVRMenu)(void* pixels, size_t size, int* width, int* height);

namespace m64p
{
class CoreApi
{
  public:
    CoreApi();
    ~CoreApi();

    CoreApi(const CoreApi&) = delete;

    bool Hook(m64p_dynlib_handle handle);
    bool Unhook(void);
    bool IsHooked(void);

    m64p_dynlib_handle GetHandle(void);
    std::string GetLastError(void);

    ptr_CoreStartup Startup;
    ptr_CoreShutdown Shutdown;
    ptr_CoreAttachPlugin AttachPlugin;
    ptr_CoreDetachPlugin DetachPlugin;
    ptr_CoreDoCommand DoCommand;
    ptr_CoreOverrideVidExt OverrideVidExt;
    ptr_CoreAddCheat AddCheat;
    ptr_CoreCheatEnabled CheatEnabled;
    ptr_CoreGetRomSettings GetRomSettings;
    ptr_CoreGetAPIVersions GetAPIVersions;
    ptr_CoreErrorMessage ErrorMessage;

    // optional, nullptr when the core doesn't have them
    ptr_VR_IsEnabled VRIsEnabled;
    ptr_VR_Recenter VRRecenter;
    ptr_VR_GetState VRGetState;
    // the VR menu: optional too (an older core)
    ptr_VR_MenuSetCallback VRMenuSetCallback;
    ptr_VR_MenuSetOpen VRMenuSetOpen;
    ptr_VR_MenuSetPick VRMenuSetPick;
    ptr_VR_MenuShowToast VRMenuShowToast;
    ptr_VR_MenuPulse VRMenuPulse;
    ptr_VR_MenuSetCapture VRMenuSetCapture; // 1.2

  // optional: a core without them has no agent support
    ptr_Agent_SetTick AgentSetTick;
    ptr_Agent_GetCounters AgentGetCounters;
    ptr_Agent_ReadScreen AgentReadScreen;
    ptr_Agent_SetPad AgentSetPad;
    // RDRAM: optional too (an older core)
    ptr_Agent_GetMemoryInfo AgentGetMemoryInfo;
    ptr_Agent_ReadMemory AgentReadMemory;
    ptr_Agent_WriteMemory AgentWriteMemory;
    // CPU emulator: optional too
    ptr_Agent_GetCpuEmulator AgentGetCpuEmulator;
    ptr_Agent_SetCpuEmulator AgentSetCpuEmulator;
    // debugger: optional too (an older core); without DEBUGGER=1 they return M64ERR_UNSUPPORTED
    ptr_Agent_VirtualToPhysical AgentVirtualToPhysical;
    ptr_Agent_ReadVirtual AgentReadVirtual;
    ptr_Agent_DebugEnable AgentDebugEnable;
    ptr_Agent_DebugAddBreakpoint AgentDebugAddBreakpoint;
    ptr_Agent_DebugRemoveBreakpoint AgentDebugRemoveBreakpoint;
    ptr_Agent_DebugListBreakpoints AgentDebugListBreakpoints;
    ptr_Agent_DebugReadHits AgentDebugReadHits;
    ptr_Agent_DebugGetState AgentDebugGetState;
    ptr_Agent_DebugContinue AgentDebugContinue;
    ptr_Agent_DebugBreak AgentDebugBreak;
    ptr_Agent_DebugGetRegisters AgentDebugGetRegisters;
    ptr_Agent_DebugSetRegister AgentDebugSetRegister;
    ptr_Agent_DebugProfile AgentDebugProfile;
    ptr_Agent_DebugReadProfile AgentDebugReadProfile;
    ptr_Agent_DebugDisassemble AgentDebugDisassemble;
    // VR: optional too (an older core)
    ptr_Agent_SetVRHead AgentSetVRHead;
    ptr_Agent_SetVRHands AgentSetVRHands;
    ptr_Agent_GetVRInfo AgentGetVRInfo;
    ptr_Agent_SetEyeCapture AgentSetEyeCapture;
    ptr_Agent_ReadEye AgentReadEye;
    // issue report recordings: optional too (an older core)
    ptr_Agent_SetInputHook AgentSetInputHook;
    ptr_Agent_ReadEyeScaled AgentReadEyeScaled;
    // the VR menu: optional too (an older core)
    ptr_Agent_SetVRAim AgentSetVRAim;
    ptr_Agent_GetVRMenu AgentGetVRMenu;
    ptr_Agent_ReadVRMenu AgentReadVRMenu;

  private:
    bool hooked = false;

    std::string errorMessage;
    m64p_dynlib_handle handle;
};
} // namespace m64p

#endif // M64P_COREAPI_HPP
