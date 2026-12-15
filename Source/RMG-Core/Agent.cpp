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
#include "Error.hpp"

#include "m64p/Api.hpp"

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
