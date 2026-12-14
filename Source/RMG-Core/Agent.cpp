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
