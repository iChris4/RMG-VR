/*
 * Rosalie's Mupen GUI - https://github.com/Rosalie241/RMG
 *  Copyright (C) 2020-2026 Rosalie Wanders <rosalie@mailbox.org>
 *
 *  This program is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License version 3.
 *  You should have received a copy of the GNU General Public License
 *  along with this program. If not, see <https://www.gnu.org/licenses/>.
 */
#define CORE_INTERNAL
#include "Agent.hpp"
#include "Library.hpp"
#include "Plugins.hpp"
#include "Error.hpp"

#include "m64p/Api.hpp"

#include <algorithm>
#include <cstring>
#include <string>

//
// Local Functions
//

static bool set_agent_error(const char* function, m64p_error ret)
{
    std::string error = function;
    error += " Failed: ";
    error += m64p::Core.ErrorMessage(ret);
    CoreSetError(error);
    return false;
}

// the video plugin's export, looked up at each call: the plugin
// can change between games
template <typename T>
static T get_gfx_function(const char* name)
{
    return reinterpret_cast<T>(CorePluginsGetSymbol(CorePluginType::Gfx, name));
}

static bool gfx_result(const char* function, int ret)
{
    if (ret >= 0)
    {
        return true;
    }

    std::string error = function;
    error += " Failed: ";
    switch (ret)
    {
    case VRAGENT_ERROR_INPUT:
        error += "invalid argument";
        break;
    case VRAGENT_ERROR_STATE:
        error += "no game, or no rules file";
        break;
    case VRAGENT_ERROR_IO:
        error += "the rules file could not be written";
        break;
    default:
        error += "error " + std::to_string(ret);
        break;
    }
    CoreSetError(error);
    return false;
}

#define GET_GFX_FUNCTION(name, var) \
    ptr_##name var = get_gfx_function<ptr_##name>(#name); \
    if (var == nullptr) \
    { \
        CoreSetError(#name " Failed: the video plugin has no VR agent functions"); \
        return false; \
    }

//
// Exported Functions
//

CORE_EXPORT bool CoreHasAgent(void)
{
    return m64p::Core.IsHooked() &&
            m64p::Core.AgentSetTick != nullptr &&
            m64p::Core.AgentGetCounters != nullptr &&
            m64p::Core.AgentReadScreen != nullptr;
}

CORE_EXPORT bool CoreAgentSetTick(void (*tick)(void* context, int point), void* context)
{
    if (!CoreHasAgent())
    {
        CoreSetError("CoreAgentSetTick Failed: the core has no agent functions");
        return false;
    }

    m64p_error ret = m64p::Core.AgentSetTick(tick, context);
    return ret == M64ERR_SUCCESS || set_agent_error("CoreAgentSetTick m64p::Core.AgentSetTick()", ret);
}

CORE_EXPORT bool CoreAgentGetCounters(uint64_t& vis, uint64_t& frames)
{
    if (!CoreHasAgent())
    {
        return false;
    }

    m64p_agent_counters_v1 counters = {};
    counters.size = sizeof(counters);
    if (m64p::Core.AgentGetCounters(&counters) != M64ERR_SUCCESS)
    {
        return false;
    }
    vis = counters.vis;
    frames = counters.frames;
    return true;
}

CORE_EXPORT bool CoreAgentReadScreen(std::vector<uint8_t>& rgb, int& width, int& height)
{
    if (!CoreHasAgent())
    {
        return false;
    }

    width = 0;
    height = 0;
    m64p_error ret = m64p::Core.AgentReadScreen(nullptr, &width, &height);
    if (ret != M64ERR_SUCCESS)
    {
        return set_agent_error("CoreAgentReadScreen m64p::Core.AgentReadScreen()", ret);
    }
    if (width <= 0 || height <= 0 || width > 16384 || height > 16384)
    {
        CoreSetError("CoreAgentReadScreen Failed: the video plugin gave no picture size");
        return false;
    }

    const size_t pitch = static_cast<size_t>(width) * 3;
    std::vector<uint8_t> bottomUp(pitch * static_cast<size_t>(height));
    int readWidth = width;
    int readHeight = height;
    ret = m64p::Core.AgentReadScreen(bottomUp.data(), &readWidth, &readHeight);
    if (ret != M64ERR_SUCCESS)
    {
        return set_agent_error("CoreAgentReadScreen m64p::Core.AgentReadScreen()", ret);
    }

    // the plugin gives OpenGL's bottom-up rows
    rgb.resize(bottomUp.size());
    for (int y = 0; y < height; y++)
    {
        std::memcpy(rgb.data() + static_cast<size_t>(y) * pitch,
                    bottomUp.data() + static_cast<size_t>(height - 1 - y) * pitch, pitch);
    }
    return true;
}

CORE_EXPORT int CoreGetVRState(void)
{
    if (!m64p::Core.IsHooked() || m64p::Core.VRGetState == nullptr)
    {
        return -1;
    }
    return m64p::Core.VRGetState();
}

CORE_EXPORT bool CoreAdvanceFrame(void)
{
    if (!m64p::Core.IsHooked())
    {
        return false;
    }

    m64p_error ret = m64p::Core.DoCommand(M64CMD_ADVANCE_FRAME, 0, nullptr);
    return ret == M64ERR_SUCCESS || set_agent_error("CoreAdvanceFrame m64p::Core.DoCommand(M64CMD_ADVANCE_FRAME)", ret);
}

CORE_EXPORT bool CoreAgentSetPad(int port, bool active, uint32_t keys)
{
    if (!m64p::Core.IsHooked() || m64p::Core.AgentSetPad == nullptr)
    {
        CoreSetError("CoreAgentSetPad Failed: the core has no Agent_SetPad");
        return false;
    }

    m64p_error ret = m64p::Core.AgentSetPad(port - 1, active ? 1 : 0, keys);
    return ret == M64ERR_SUCCESS || set_agent_error("CoreAgentSetPad m64p::Core.AgentSetPad()", ret);
}

CORE_EXPORT bool CoreHasAgentMemory(void)
{
    return m64p::Core.IsHooked() &&
            m64p::Core.AgentGetMemoryInfo != nullptr &&
            m64p::Core.AgentReadMemory != nullptr &&
            m64p::Core.AgentWriteMemory != nullptr;
}

CORE_EXPORT bool CoreAgentGetMemoryInfo(CoreAgentMemoryInfo& info)
{
    if (!CoreHasAgentMemory())
    {
        CoreSetError("CoreAgentGetMemoryInfo Failed: the core has no agent memory functions");
        return false;
    }

    m64p_agent_memory_info_v1 memory = {};
    memory.size = sizeof(memory);
    m64p_error ret = m64p::Core.AgentGetMemoryInfo(&memory);
    if (ret != M64ERR_SUCCESS)
    {
        return set_agent_error("CoreAgentGetMemoryInfo m64p::Core.AgentGetMemoryInfo()", ret);
    }
    info.rdramSize = memory.rdram_size;
    info.entryPoint = memory.entry_point;
    return true;
}

CORE_EXPORT bool CoreAgentReadMemory(uint32_t address, uint8_t* bytes, size_t size)
{
    if (!CoreHasAgentMemory())
    {
        CoreSetError("CoreAgentReadMemory Failed: the core has no agent memory functions");
        return false;
    }

    m64p_error ret = m64p::Core.AgentReadMemory(address, bytes, size);
    return ret == M64ERR_SUCCESS || set_agent_error("CoreAgentReadMemory m64p::Core.AgentReadMemory()", ret);
}

CORE_EXPORT bool CoreAgentWriteMemory(uint32_t address, const uint8_t* bytes, size_t size)
{
    if (!CoreHasAgentMemory())
    {
        CoreSetError("CoreAgentWriteMemory Failed: the core has no agent memory functions");
        return false;
    }

    m64p_error ret = m64p::Core.AgentWriteMemory(address, bytes, size);
    return ret == M64ERR_SUCCESS || set_agent_error("CoreAgentWriteMemory m64p::Core.AgentWriteMemory()", ret);
}

CORE_EXPORT bool CoreAgentSetCheat(const std::string& name, const std::vector<CoreAgentCheatCode>& codes)
{
    if (!m64p::Core.IsHooked() || codes.empty())
    {
        CoreSetError("CoreAgentSetCheat Failed: no core, or no code");
        return false;
    }

    std::vector<m64p_cheat_code> list;
    list.reserve(codes.size());
    for (const CoreAgentCheatCode& code : codes)
    {
        list.push_back({code.address, code.value});
    }
    m64p_error ret = m64p::Core.AddCheat(name.c_str(), list.data(), static_cast<int>(list.size()));
    return ret == M64ERR_SUCCESS || set_agent_error("CoreAgentSetCheat m64p::Core.AddCheat()", ret);
}

CORE_EXPORT bool CoreAgentEnableCheat(const std::string& name, bool enabled)
{
    if (!m64p::Core.IsHooked())
    {
        CoreSetError("CoreAgentEnableCheat Failed: no core");
        return false;
    }

    m64p_error ret = m64p::Core.CheatEnabled(name.c_str(), enabled ? 1 : 0);
    return ret == M64ERR_SUCCESS || set_agent_error("CoreAgentEnableCheat m64p::Core.CheatEnabled()", ret);
}

CORE_EXPORT bool CoreHasAgentVR(void)
{
    return m64p::Core.IsHooked() &&
            m64p::Core.AgentSetVRHead != nullptr &&
            m64p::Core.AgentSetVRHands != nullptr &&
            m64p::Core.AgentGetVRInfo != nullptr &&
            m64p::Core.AgentSetEyeCapture != nullptr &&
            m64p::Core.AgentReadEye != nullptr;
}

CORE_EXPORT bool CoreAgentSetVRHead(const CoreAgentHead* head)
{
    if (!CoreHasAgentVR())
    {
        CoreSetError("CoreAgentSetVRHead Failed: the core has no agent VR functions");
        return false;
    }

    m64p_agent_head_v1 pose = {};
    if (head != nullptr)
    {
        pose = {head->yaw, head->pitch, head->roll, head->x, head->y, head->z};
    }
    m64p_error ret = m64p::Core.AgentSetVRHead(head != nullptr ? &pose : nullptr);
    return ret == M64ERR_SUCCESS || set_agent_error("CoreAgentSetVRHead m64p::Core.AgentSetVRHead()", ret);
}

CORE_EXPORT bool CoreAgentSetVRHands(const CoreAgentHands* hands)
{
    if (!CoreHasAgentVR())
    {
        CoreSetError("CoreAgentSetVRHands Failed: the core has no agent VR functions");
        return false;
    }

    m64p_agent_hands_v1 inputs = {};
    if (hands != nullptr)
    {
        std::memcpy(inputs.stick, hands->stick, sizeof(inputs.stick));
        std::memcpy(inputs.trigger, hands->trigger, sizeof(inputs.trigger));
        std::memcpy(inputs.grip, hands->grip, sizeof(inputs.grip));
        inputs.buttons = hands->buttons;
    }
    m64p_error ret = m64p::Core.AgentSetVRHands(hands != nullptr ? &inputs : nullptr);
    return ret == M64ERR_SUCCESS || set_agent_error("CoreAgentSetVRHands m64p::Core.AgentSetVRHands()", ret);
}

CORE_EXPORT bool CoreAgentGetVRInfo(CoreAgentVRInfo& info)
{
    if (!CoreHasAgentVR())
    {
        CoreSetError("CoreAgentGetVRInfo Failed: the core has no agent VR functions");
        return false;
    }

    m64p_agent_vr_info_v1 core = {};
    core.size = sizeof(core);
    m64p_error ret = m64p::Core.AgentGetVRInfo(&core);
    if (ret != M64ERR_SUCCESS)
    {
        return set_agent_error("CoreAgentGetVRInfo m64p::Core.AgentGetVRInfo()", ret);
    }

    info.state = core.state;
    info.simulated = core.simulated != 0;
    info.imageWidth = core.image_width;
    info.imageHeight = core.image_height;
    info.trackingMode = core.tracking_mode;
    info.headValid = core.head_valid != 0;
    info.head = {core.head.yaw_deg, core.head.pitch_deg, core.head.roll_deg, core.head.x, core.head.y, core.head.z};
    std::memcpy(info.fov, core.fov_deg, sizeof(info.fov));
    info.agentHead = core.agent_head != 0;
    info.agentHands = core.agent_hands != 0;
    info.controllerPort = core.controller_port;
    info.layer = core.layer;
    info.pictures = core.pictures;
    info.frames = core.frames;
    info.captured = core.captured;
    info.frameId = core.frame_id;
    info.capturedFrameId = core.captured_frame_id;
    return true;
}

CORE_EXPORT bool CoreAgentSetEyeCapture(int seconds)
{
    if (!CoreHasAgentVR())
    {
        return false;
    }

    m64p_error ret = m64p::Core.AgentSetEyeCapture(seconds);
    return ret == M64ERR_SUCCESS || set_agent_error("CoreAgentSetEyeCapture m64p::Core.AgentSetEyeCapture()", ret);
}

CORE_EXPORT bool CoreAgentReadEye(int eye, CoreAgentEyePicture& picture)
{
    if (!CoreHasAgentVR())
    {
        CoreSetError("CoreAgentReadEye Failed: the core has no agent VR functions");
        return false;
    }

    m64p_agent_eye_info_v1 info = {};
    info.size = sizeof(info);
    m64p_error ret = m64p::Core.AgentReadEye(eye, nullptr, 0, &info);
    if (ret == M64ERR_NOT_INIT)
    {
        CoreSetError("CoreAgentReadEye Failed: no eye picture was copied yet");
        return false;
    }
    if (ret != M64ERR_SUCCESS)
    {
        return set_agent_error("CoreAgentReadEye m64p::Core.AgentReadEye()", ret);
    }
    if (info.width <= 0 || info.height <= 0 || info.width > 16384 || info.height > 16384)
    {
        CoreSetError("CoreAgentReadEye Failed: the eye picture is empty");
        return false;
    }

    const size_t rgbaPitch = static_cast<size_t>(info.width) * 4;
    std::vector<uint8_t> rgba(rgbaPitch * static_cast<size_t>(info.height));
    ret = m64p::Core.AgentReadEye(eye, rgba.data(), rgba.size(), &info);
    if (ret != M64ERR_SUCCESS)
    {
        return set_agent_error("CoreAgentReadEye m64p::Core.AgentReadEye()", ret);
    }

    // bottom-up RGBA to top-down RGB
    const size_t rgbPitch = static_cast<size_t>(info.width) * 3;
    picture.rgb.resize(rgbPitch * static_cast<size_t>(info.height));
    for (int y = 0; y < info.height; y++)
    {
        const uint8_t* source = rgba.data() + static_cast<size_t>(info.height - 1 - y) * rgbaPitch;
        uint8_t* target = picture.rgb.data() + static_cast<size_t>(y) * rgbPitch;
        for (int x = 0; x < info.width; x++)
        {
            target[x * 3 + 0] = source[x * 4 + 0];
            target[x * 3 + 1] = source[x * 4 + 1];
            target[x * 3 + 2] = source[x * 4 + 2];
        }
    }
    picture.width = info.width;
    picture.height = info.height;
    picture.layer = info.layer;
    picture.picture = info.picture;
    return true;
}

CORE_EXPORT bool CoreHasAgentGfx(void)
{
    ptr_VRAgent_GetVersion getVersion = get_gfx_function<ptr_VRAgent_GetVersion>("VRAgent_GetVersion");
    return getVersion != nullptr && getVersion() == VRAGENT_VERSION;
}

CORE_EXPORT bool CoreAgentGfxGetInfo(vragent_info& info)
{
    GET_GFX_FUNCTION(VRAgent_GetInfo, getInfo);
    info = {};
    info.size = sizeof(info);
    return gfx_result("CoreAgentGfxGetInfo", getInfo(&info));
}

CORE_EXPORT int CoreAgentGfxCapture(uint32_t frames)
{
    ptr_VRAgent_Capture capture = get_gfx_function<ptr_VRAgent_Capture>("VRAgent_Capture");
    if (capture == nullptr)
    {
        CoreSetError("CoreAgentGfxCapture Failed: the video plugin has no VR agent functions");
        return -1;
    }
    const int ret = capture(frames);
    return gfx_result("CoreAgentGfxCapture", ret) ? ret : -1;
}

CORE_EXPORT bool CoreAgentGfxGetDraws(uint32_t first, uint32_t count, std::vector<vragent_draw>& draws)
{
    GET_GFX_FUNCTION(VRAgent_GetDraws, getDraws);
    draws.resize(count);
    const int copied = count > 0 ? getDraws(first, draws.data(), count) : 0;
    if (!gfx_result("CoreAgentGfxGetDraws", copied))
    {
        draws.clear();
        return false;
    }
    draws.resize(static_cast<size_t>(copied));
    return true;
}

CORE_EXPORT bool CoreAgentGfxSetPreview(int mode, const std::vector<vragent_matcher>& matchers)
{
    GET_GFX_FUNCTION(VRAgent_SetPreview, setPreview);
    return gfx_result("CoreAgentGfxSetPreview",
                      setPreview(mode, matchers.data(), static_cast<uint32_t>(matchers.size())));
}

CORE_EXPORT bool CoreAgentGfxGetRules(std::vector<vragent_rule>& rules)
{
    GET_GFX_FUNCTION(VRAgent_GetRules, getRules);
    const int total = getRules(nullptr, 0);
    if (!gfx_result("CoreAgentGfxGetRules", total))
    {
        rules.clear();
        return false;
    }
    // the same thread: nothing changes the rules between the calls
    rules.resize(static_cast<size_t>(total));
    const int copied = total > 0 ? getRules(rules.data(), static_cast<uint32_t>(total)) : 0;
    rules.resize(static_cast<size_t>(std::clamp(copied, 0, total)));
    return true;
}

CORE_EXPORT bool CoreAgentGfxSetRule(const vragent_signature& signature, int match, int placement)
{
    GET_GFX_FUNCTION(VRAgent_SetRule, setRule);
    return gfx_result("CoreAgentGfxSetRule", setRule(&signature, match, placement));
}

CORE_EXPORT bool CoreAgentGfxSaveRules(void)
{
    GET_GFX_FUNCTION(VRAgent_SaveRules, saveRules);
    return gfx_result("CoreAgentGfxSaveRules", saveRules());
}

CORE_EXPORT bool CoreAgentGfxDiscardRules(void)
{
    GET_GFX_FUNCTION(VRAgent_DiscardRules, discardRules);
    return gfx_result("CoreAgentGfxDiscardRules", discardRules());
}
