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

// the core's agent functions (api/m64p_agent.h), for the Agent Server
typedef void (*ptr_Agent_Tick)(void* context, int point);
struct m64p_agent_counters_v1
{
    unsigned int size;
    uint64_t vis;
    uint64_t frames;
};
typedef m64p_error (*ptr_Agent_SetTick)(ptr_Agent_Tick tick, void* context);
typedef m64p_error (*ptr_Agent_GetCounters)(m64p_agent_counters_v1* counters);
typedef m64p_error (*ptr_Agent_ReadScreen)(void* pixels, int* width, int* height);
typedef m64p_error (*ptr_Agent_SetPad)(int control_id, int active, uint32_t keys);
struct m64p_agent_memory_info_v1
{
    unsigned int size;
    uint32_t rdram_size;
    uint32_t entry_point;
};
typedef m64p_error (*ptr_Agent_GetMemoryInfo)(m64p_agent_memory_info_v1* info);
typedef m64p_error (*ptr_Agent_ReadMemory)(uint32_t address, void* bytes, size_t size);
typedef m64p_error (*ptr_Agent_WriteMemory)(uint32_t address, const void* bytes, size_t size);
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

    // optional: a core without them has no agent support
    ptr_Agent_SetTick AgentSetTick;
    ptr_Agent_GetCounters AgentGetCounters;
    ptr_Agent_ReadScreen AgentReadScreen;
    ptr_Agent_SetPad AgentSetPad;
    // RDRAM: optional too (an older core)
    ptr_Agent_GetMemoryInfo AgentGetMemoryInfo;
    ptr_Agent_ReadMemory AgentReadMemory;
    ptr_Agent_WriteMemory AgentWriteMemory;
    // VR: optional too (an older core)
    ptr_Agent_SetVRHead AgentSetVRHead;
    ptr_Agent_SetVRHands AgentSetVRHands;
    ptr_Agent_GetVRInfo AgentGetVRInfo;
    ptr_Agent_SetEyeCapture AgentSetEyeCapture;
    ptr_Agent_ReadEye AgentReadEye;

  private:
    bool hooked = false;

    std::string errorMessage;
    m64p_dynlib_handle handle;
};
} // namespace m64p

#endif // M64P_COREAPI_HPP
