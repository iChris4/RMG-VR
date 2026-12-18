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

CORE_EXPORT bool CoreAgentGetCounters(uint64_t& vis, uint64_t& frames, uint64_t* loads, uint64_t* saves)
{
    if (!CoreHasAgent())
    {
        return false;
    }

    m64p_agent_counters_v2 counters = {};
    counters.size = sizeof(counters);
    if (m64p::Core.AgentGetCounters(&counters) != M64ERR_SUCCESS)
    {
        return false;
    }
    vis = counters.vis;
    frames = counters.frames;
    if (loads != nullptr)
    {
        *loads = counters.loads;
    }
    if (saves != nullptr)
    {
        *saves = counters.saves;
    }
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

// the frontend's input hook, called through input_hook_trampoline: changed
// only while the core's hook is removed
static void (*l_InputHook)(void* context, CoreAgentInput& input) = nullptr;
static void* l_InputHookContext = nullptr;

static void input_hook_trampoline(void* context, m64p_agent_input_v1* input)
{
    (void)context;
    if (l_InputHook == nullptr || input == nullptr)
    {
        return;
    }
    CoreAgentInput value;
    value.port = input->control_id + 1;
    value.keys = input->keys;
    value.plugged = input->plugged != 0;
    value.vi = input->vi;
    value.loads = input->loads;
    value.saves = input->saves;
    l_InputHook(l_InputHookContext, value);
    input->keys = value.keys;
    input->plugged = value.plugged ? 1 : 0;
}

CORE_EXPORT bool CoreHasAgentInputHook(void)
{
    return m64p::Core.IsHooked() && m64p::Core.AgentSetInputHook != nullptr;
}

CORE_EXPORT bool CoreAgentSetInputHook(void (*hook)(void* context, CoreAgentInput& input), void* context)
{
    if (!CoreHasAgentInputHook())
    {
        CoreSetError("CoreAgentSetInputHook Failed: the core has no Agent_SetInputHook");
        return false;
    }

    // the core's hook is off (and not running) while the frontend's changes
    m64p_error ret = m64p::Core.AgentSetInputHook(nullptr, nullptr);
    if (ret != M64ERR_SUCCESS)
    {
        return set_agent_error("CoreAgentSetInputHook m64p::Core.AgentSetInputHook()", ret);
    }
    l_InputHook = hook;
    l_InputHookContext = hook != nullptr ? context : nullptr;
    if (hook == nullptr)
    {
        return true;
    }
    ret = m64p::Core.AgentSetInputHook(input_hook_trampoline, nullptr);
    return ret == M64ERR_SUCCESS || set_agent_error("CoreAgentSetInputHook m64p::Core.AgentSetInputHook()", ret);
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

CORE_EXPORT int CoreAgentGetCpuEmulator(void)
{
    if (!m64p::Core.IsHooked() || m64p::Core.AgentGetCpuEmulator == nullptr)
    {
        return -1;
    }
    return m64p::Core.AgentGetCpuEmulator();
}

CORE_EXPORT bool CoreAgentSetCpuEmulator(int emulator)
{
    if (!m64p::Core.IsHooked() || m64p::Core.AgentSetCpuEmulator == nullptr)
    {
        CoreSetError("CoreAgentSetCpuEmulator Failed: the core can't change its CPU emulator during a game");
        return false;
    }

    m64p_error ret = m64p::Core.AgentSetCpuEmulator(emulator);
    return ret == M64ERR_SUCCESS || set_agent_error("CoreAgentSetCpuEmulator m64p::Core.AgentSetCpuEmulator()", ret);
}

CORE_EXPORT bool CoreAgentVirtualToPhysical(uint32_t vaddr, uint32_t& paddr, bool* elsewhere)
{
    if (elsewhere != nullptr)
    {
        *elsewhere = false;
    }
    if (!m64p::Core.IsHooked() || m64p::Core.AgentVirtualToPhysical == nullptr)
    {
        CoreSetError("CoreAgentVirtualToPhysical Failed: the core has no Agent_VirtualToPhysical");
        return false;
    }

    m64p_error ret = m64p::Core.AgentVirtualToPhysical(vaddr, &paddr);
    if (ret == M64ERR_UNSUPPORTED && elsewhere != nullptr)
    {
        *elsewhere = true;
    }
    return ret == M64ERR_SUCCESS || set_agent_error("CoreAgentVirtualToPhysical m64p::Core.AgentVirtualToPhysical()", ret);
}

CORE_EXPORT bool CoreAgentReadVirtual(uint32_t vaddr, uint8_t* bytes, size_t size)
{
    if (!m64p::Core.IsHooked() || m64p::Core.AgentReadVirtual == nullptr)
    {
        CoreSetError("CoreAgentReadVirtual Failed: the core has no Agent_ReadVirtual");
        return false;
    }

    m64p_error ret = m64p::Core.AgentReadVirtual(vaddr, bytes, size);
    return ret == M64ERR_SUCCESS || set_agent_error("CoreAgentReadVirtual m64p::Core.AgentReadVirtual()", ret);
}

//
// Debugger
//

CORE_EXPORT bool CoreHasAgentDebug(void)
{
    if (!m64p::Core.IsHooked() ||
        m64p::Core.AgentDebugEnable == nullptr ||
        m64p::Core.AgentDebugAddBreakpoint == nullptr ||
        m64p::Core.AgentDebugRemoveBreakpoint == nullptr ||
        m64p::Core.AgentDebugListBreakpoints == nullptr ||
        m64p::Core.AgentDebugReadHits == nullptr ||
        m64p::Core.AgentDebugGetState == nullptr ||
        m64p::Core.AgentDebugContinue == nullptr ||
        m64p::Core.AgentDebugBreak == nullptr ||
        m64p::Core.AgentDebugGetRegisters == nullptr ||
        m64p::Core.AgentDebugSetRegister == nullptr ||
        m64p::Core.AgentDebugProfile == nullptr ||
        m64p::Core.AgentDebugReadProfile == nullptr ||
        m64p::Core.AgentDebugDisassemble == nullptr)
    {
        return false;
    }

    // a core built without DEBUGGER=1 has them, but they do nothing
    m64p_agent_debug_state_v1 state = {};
    state.size = sizeof(state);
    return m64p::Core.AgentDebugGetState(&state) != M64ERR_UNSUPPORTED;
}

#define REQUIRE_AGENT_DEBUG(function)                                                      \
    if (!m64p::Core.IsHooked() || m64p::Core.Agent##function == nullptr)                   \
    {                                                                                      \
        CoreSetError("CoreAgent" #function " Failed: the core has no Agent_" #function);   \
        return false;                                                                      \
    }

CORE_EXPORT bool CoreAgentDebugEnable(bool enable)
{
    REQUIRE_AGENT_DEBUG(DebugEnable);
    m64p_error ret = m64p::Core.AgentDebugEnable(enable ? 1 : 0);
    return ret == M64ERR_SUCCESS || set_agent_error("CoreAgentDebugEnable m64p::Core.AgentDebugEnable()", ret);
}

CORE_EXPORT bool CoreAgentDebugAddBreakpoint(CoreAgentBreakpoint& bp)
{
    REQUIRE_AGENT_DEBUG(DebugAddBreakpoint);
    m64p_agent_breakpoint_v1 core = {};
    core.size = sizeof(core);
    core.flags = bp.flags;
    core.address = bp.address;
    core.end_address = bp.endAddress;
    core.cond = bp.cond;
    core.cond_reg = bp.condReg;
    core.cond_value = bp.condValue;
    m64p_error ret = m64p::Core.AgentDebugAddBreakpoint(&core);
    if (ret != M64ERR_SUCCESS)
    {
        return set_agent_error("CoreAgentDebugAddBreakpoint m64p::Core.AgentDebugAddBreakpoint()", ret);
    }
    bp.id = core.id;
    bp.enabled = true;
    bp.agent = true;
    bp.hits = 0;
    return true;
}

CORE_EXPORT bool CoreAgentDebugRemoveBreakpoint(int id)
{
    REQUIRE_AGENT_DEBUG(DebugRemoveBreakpoint);
    m64p_error ret = m64p::Core.AgentDebugRemoveBreakpoint(id);
    return ret == M64ERR_SUCCESS || set_agent_error("CoreAgentDebugRemoveBreakpoint m64p::Core.AgentDebugRemoveBreakpoint()", ret);
}

CORE_EXPORT bool CoreAgentDebugListBreakpoints(std::vector<CoreAgentBreakpoint>& list)
{
    REQUIRE_AGENT_DEBUG(DebugListBreakpoints);
    // the core's list holds at most 128
    std::vector<m64p_agent_breakpoint_v1> core(128);
    core[0].size = sizeof(m64p_agent_breakpoint_v1);
    unsigned int count = 0;
    m64p_error ret = m64p::Core.AgentDebugListBreakpoints(core.data(), static_cast<unsigned int>(core.size()), &count);
    if (ret != M64ERR_SUCCESS)
    {
        return set_agent_error("CoreAgentDebugListBreakpoints m64p::Core.AgentDebugListBreakpoints()", ret);
    }
    list.clear();
    for (unsigned int i = 0; i < count && i < core.size(); i++)
    {
        CoreAgentBreakpoint bp;
        bp.id = core[i].id;
        bp.flags = core[i].flags;
        bp.address = core[i].address;
        bp.endAddress = core[i].end_address;
        bp.cond = core[i].cond;
        bp.condReg = core[i].cond_reg;
        bp.condValue = core[i].cond_value;
        bp.enabled = core[i].enabled != 0;
        bp.agent = core[i].agent != 0;
        bp.hits = core[i].hits;
        list.push_back(bp);
    }
    return true;
}

CORE_EXPORT bool CoreAgentDebugReadHits(uint64_t first, uint32_t max, std::vector<CoreAgentHit>& hits)
{
    REQUIRE_AGENT_DEBUG(DebugReadHits);
    std::vector<m64p_agent_hit_v1> core(max);
    unsigned int count = 0;
    m64p_error ret = m64p::Core.AgentDebugReadHits(first, core.data(), max, &count);
    if (ret != M64ERR_SUCCESS)
    {
        return set_agent_error("CoreAgentDebugReadHits m64p::Core.AgentDebugReadHits()", ret);
    }
    hits.clear();
    hits.reserve(count);
    for (unsigned int i = 0; i < count; i++)
    {
        const m64p_agent_hit_v1& in = core[i];
        CoreAgentHit hit;
        hit.number = in.number;
        hit.id = in.id;
        hit.kind = in.kind;
        hit.pc = in.pc;
        hit.ra = in.ra;
        hit.sp = in.sp;
        std::copy(std::begin(in.a), std::end(in.a), hit.a);
        hit.v0 = in.v0;
        hit.f0 = in.f0;
        hit.address = in.address;
        hit.value = in.value;
        hit.accessSize = in.access_size;
        hit.vi = in.vi;
        hits.push_back(hit);
    }
    return true;
}

CORE_EXPORT bool CoreAgentDebugGetState(CoreAgentDebugState& state)
{
    REQUIRE_AGENT_DEBUG(DebugGetState);
    m64p_agent_debug_state_v1 core = {};
    core.size = sizeof(core);
    m64p_error ret = m64p::Core.AgentDebugGetState(&core);
    if (ret != M64ERR_SUCCESS)
    {
        return set_agent_error("CoreAgentDebugGetState m64p::Core.AgentDebugGetState()", ret);
    }
    state.enabled = core.enabled != 0;
    state.active = core.active != 0;
    state.stopped = core.stopped != 0;
    state.stops = core.stops;
    state.id = core.id;
    state.kind = core.kind;
    state.pc = core.pc;
    state.delaySlot = core.delay_slot != 0;
    state.address = core.address;
    state.value = core.value;
    state.accessSize = core.access_size;
    state.hits = core.hits;
    state.profiling = core.profiling != 0;
    return true;
}

CORE_EXPORT bool CoreAgentDebugContinue(int steps)
{
    REQUIRE_AGENT_DEBUG(DebugContinue);
    m64p_error ret = m64p::Core.AgentDebugContinue(steps);
    return ret == M64ERR_SUCCESS || set_agent_error("CoreAgentDebugContinue m64p::Core.AgentDebugContinue()", ret);
}

CORE_EXPORT bool CoreAgentDebugBreak(void)
{
    REQUIRE_AGENT_DEBUG(DebugBreak);
    m64p_error ret = m64p::Core.AgentDebugBreak();
    return ret == M64ERR_SUCCESS || set_agent_error("CoreAgentDebugBreak m64p::Core.AgentDebugBreak()", ret);
}

CORE_EXPORT bool CoreAgentDebugGetRegisters(CoreAgentRegisters& regs)
{
    REQUIRE_AGENT_DEBUG(DebugGetRegisters);
    m64p_agent_registers_v1 core = {};
    core.size = sizeof(core);
    m64p_error ret = m64p::Core.AgentDebugGetRegisters(&core);
    if (ret != M64ERR_SUCCESS)
    {
        return set_agent_error("CoreAgentDebugGetRegisters m64p::Core.AgentDebugGetRegisters()", ret);
    }
    regs.pc = core.pc;
    regs.delaySlot = core.delay_slot != 0;
    std::copy(std::begin(core.gpr), std::end(core.gpr), regs.gpr);
    regs.hi = core.hi;
    regs.lo = core.lo;
    std::copy(std::begin(core.cp0), std::end(core.cp0), regs.cp0);
    std::copy(std::begin(core.fpr_single), std::end(core.fpr_single), regs.fprSingle);
    std::copy(std::begin(core.fpr_double), std::end(core.fpr_double), regs.fprDouble);
    regs.fcr31 = core.fcr31;
    return true;
}

CORE_EXPORT bool CoreAgentDebugSetRegister(int reg, uint64_t value)
{
    REQUIRE_AGENT_DEBUG(DebugSetRegister);
    m64p_error ret = m64p::Core.AgentDebugSetRegister(reg, value);
    return ret == M64ERR_SUCCESS || set_agent_error("CoreAgentDebugSetRegister m64p::Core.AgentDebugSetRegister()", ret);
}

CORE_EXPORT bool CoreAgentDebugProfile(bool on)
{
    REQUIRE_AGENT_DEBUG(DebugProfile);
    m64p_error ret = m64p::Core.AgentDebugProfile(on ? 1 : 0);
    return ret == M64ERR_SUCCESS || set_agent_error("CoreAgentDebugProfile m64p::Core.AgentDebugProfile()", ret);
}

CORE_EXPORT bool CoreAgentDebugReadProfile(std::vector<CoreAgentCall>& calls, uint64_t& lost)
{
    REQUIRE_AGENT_DEBUG(DebugReadProfile);
    // the core's profile holds at most 16384
    std::vector<m64p_agent_call_v1> core(16384);
    unsigned int count = 0;
    m64p_error ret = m64p::Core.AgentDebugReadProfile(core.data(), static_cast<unsigned int>(core.size()), &count, &lost);
    if (ret != M64ERR_SUCCESS)
    {
        return set_agent_error("CoreAgentDebugReadProfile m64p::Core.AgentDebugReadProfile()", ret);
    }
    calls.clear();
    calls.reserve(count);
    for (unsigned int i = 0; i < count && i < core.size(); i++)
    {
        calls.push_back({core[i].target, core[i].site, core[i].count});
    }
    return true;
}

CORE_EXPORT bool CoreAgentDebugDisassemble(uint32_t instruction, uint32_t pc, std::string& text)
{
    REQUIRE_AGENT_DEBUG(DebugDisassemble);
    char buffer[256] = {};
    m64p_error ret = m64p::Core.AgentDebugDisassemble(instruction, pc, buffer, sizeof(buffer));
    if (ret != M64ERR_SUCCESS)
    {
        return set_agent_error("CoreAgentDebugDisassemble m64p::Core.AgentDebugDisassemble()", ret);
    }
    text = buffer;
    return true;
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

CORE_EXPORT bool CoreHasAgentScaledEye(void)
{
    return CoreHasAgentVR() && m64p::Core.AgentReadEyeScaled != nullptr;
}

CORE_EXPORT bool CoreAgentReadEye(int eye, CoreAgentEyePicture& picture, int maxWidth)
{
    if (!CoreHasAgentVR())
    {
        CoreSetError("CoreAgentReadEye Failed: the core has no agent VR functions");
        return false;
    }

    // the scaled read when asked for and there; the whole picture otherwise
    const bool scaled = maxWidth > 0 && m64p::Core.AgentReadEyeScaled != nullptr;
    const auto read = [&](void* pixels, size_t size, m64p_agent_eye_info_v1* info) {
        return scaled ? m64p::Core.AgentReadEyeScaled(eye, maxWidth, pixels, size, info)
                      : m64p::Core.AgentReadEye(eye, pixels, size, info);
    };

    m64p_agent_eye_info_v1 info = {};
    info.size = sizeof(info);
    m64p_error ret = read(nullptr, 0, &info);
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
    ret = read(rgba.data(), rgba.size(), &info);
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

CORE_EXPORT bool CoreHasAgentVRMenu(void)
{
    return CoreHasAgentVR() &&
            m64p::Core.AgentSetVRAim != nullptr &&
            m64p::Core.AgentGetVRMenu != nullptr &&
            m64p::Core.AgentReadVRMenu != nullptr;
}

CORE_EXPORT bool CoreAgentSetVRAim(const CoreAgentAim* aim)
{
    if (!CoreHasAgentVRMenu())
    {
        CoreSetError("CoreAgentSetVRAim Failed: the core has no VR menu");
        return false;
    }

    m64p_agent_aim_v1 core = {};
    core.size = sizeof(core);
    if (aim != nullptr)
    {
        for (int hand = 0; hand < 2; hand++)
        {
            const CoreAgentHead& pose = aim->pose[hand];
            core.valid[hand] = aim->valid[hand] ? 1 : 0;
            core.pose[hand] = {pose.yaw, pose.pitch, pose.roll, pose.x, pose.y, pose.z};
            core.at_canvas[hand] = aim->atCanvas[hand] ? 1 : 0;
            core.canvas_x[hand] = aim->canvasX[hand];
            core.canvas_y[hand] = aim->canvasY[hand];
        }
    }
    m64p_error ret = m64p::Core.AgentSetVRAim(aim != nullptr ? &core : nullptr);
    return ret == M64ERR_SUCCESS || set_agent_error("CoreAgentSetVRAim m64p::Core.AgentSetVRAim()", ret);
}

CORE_EXPORT bool CoreAgentGetVRMenu(CoreAgentVRMenu& menu)
{
    if (!CoreHasAgentVRMenu())
    {
        CoreSetError("CoreAgentGetVRMenu Failed: the core has no VR menu");
        return false;
    }

    m64p_agent_vr_menu_v1 core = {};
    core.size = sizeof(core);
    m64p_error ret = m64p::Core.AgentGetVRMenu(&core);
    if (ret != M64ERR_SUCCESS)
    {
        return set_agent_error("CoreAgentGetVRMenu m64p::Core.AgentGetVRMenu()", ret);
    }

    menu.callback = core.callback != 0;
    menu.open = core.open != 0;
    menu.openSerial = core.open_serial;
    menu.toast = core.toast != 0;
    menu.withheld = core.withheld != 0;
    menu.pickArmed = core.pick_armed != 0;
    menu.pickHand = core.pick_hand;
    menu.picks = core.picks;
    menu.pickU = core.pick_u;
    menu.pickV = core.pick_v;
    menu.pickInPicture = core.pick_in_picture != 0;
    for (int hand = 0; hand < 2; hand++)
    {
        menu.tracked[hand] = core.tracked[hand] != 0;
        menu.onPanel[hand] = core.on_panel[hand] != 0;
        menu.x[hand] = core.x[hand];
        menu.y[hand] = core.y[hand];
        menu.presses[hand] = core.presses[hand];
        menu.releases[hand] = core.releases[hand];
        menu.wheel[hand] = core.wheel[hand];
    }
    menu.panelWidth = core.panel_width;
    menu.panelHeight = core.panel_height;
    menu.panelDistance = core.panel_distance;
    menu.drawn = core.drawn;
    return true;
}

CORE_EXPORT bool CoreAgentReadVRMenu(std::vector<uint8_t>& rgba, int& width, int& height)
{
    if (!CoreHasAgentVRMenu())
    {
        CoreSetError("CoreAgentReadVRMenu Failed: the core has no VR menu");
        return false;
    }

    int w = 0, h = 0;
    m64p_error ret = m64p::Core.AgentReadVRMenu(nullptr, 0, &w, &h);
    if (ret == M64ERR_NOT_INIT)
    {
        CoreSetError("CoreAgentReadVRMenu Failed: no panel image was drawn yet");
        return false;
    }
    if (ret != M64ERR_SUCCESS)
    {
        return set_agent_error("CoreAgentReadVRMenu m64p::Core.AgentReadVRMenu()", ret);
    }
    if (w <= 0 || h <= 0 || w > 8192 || h > 8192)
    {
        CoreSetError("CoreAgentReadVRMenu Failed: the panel image is empty");
        return false;
    }

    const size_t pitch = static_cast<size_t>(w) * 4;
    std::vector<uint8_t> bottomUp(pitch * static_cast<size_t>(h));
    ret = m64p::Core.AgentReadVRMenu(bottomUp.data(), bottomUp.size(), &w, &h);
    if (ret != M64ERR_SUCCESS)
    {
        return set_agent_error("CoreAgentReadVRMenu m64p::Core.AgentReadVRMenu()", ret);
    }

    rgba.resize(bottomUp.size());
    for (int y = 0; y < h; y++)
    {
        std::memcpy(rgba.data() + static_cast<size_t>(y) * pitch,
                    bottomUp.data() + static_cast<size_t>(h - 1 - y) * pitch, pitch);
    }
    width = w;
    height = h;
    return true;
}

CORE_EXPORT bool CoreHasAgentGfx(void)
{
    ptr_VRAgent_GetVersion getVersion = get_gfx_function<ptr_VRAgent_GetVersion>("VRAgent_GetVersion");
    return getVersion != nullptr && getVersion() >= 1;
}

CORE_EXPORT bool CoreHasAgentGfxDrawMap(void)
{
    ptr_VRAgent_GetVersion getVersion = get_gfx_function<ptr_VRAgent_GetVersion>("VRAgent_GetVersion");
    return getVersion != nullptr && getVersion() >= 2 &&
           get_gfx_function<ptr_VRAgent_CaptureEx>("VRAgent_CaptureEx") != nullptr &&
           get_gfx_function<ptr_VRAgent_GetDrawMap>("VRAgent_GetDrawMap") != nullptr;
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

CORE_EXPORT int CoreAgentGfxCaptureEx(uint32_t frames, uint32_t flags)
{
    ptr_VRAgent_CaptureEx capture = get_gfx_function<ptr_VRAgent_CaptureEx>("VRAgent_CaptureEx");
    if (capture == nullptr)
    {
        CoreSetError("CoreAgentGfxCaptureEx Failed: the video plugin has no draw map (GLideN64-VR's VRAgent version 2)");
        return -1;
    }
    const int ret = capture(frames, flags);
    return gfx_result("CoreAgentGfxCaptureEx", ret) ? ret : -1;
}

CORE_EXPORT bool CoreAgentGfxGetDrawMap(int eye, vragent_draw_map& map, std::vector<uint16_t>* cells)
{
    GET_GFX_FUNCTION(VRAgent_GetDrawMap, getDrawMap);
    map = {};
    map.size = sizeof(map);
    if (!gfx_result("CoreAgentGfxGetDrawMap", getDrawMap(eye, &map, nullptr, 0)))
    {
        return false;
    }
    if (cells == nullptr)
    {
        return true;
    }
    // the same thread: the map does not change between the calls
    cells->assign(static_cast<size_t>(map.width) * map.height, 0);
    const int copied = cells->empty() ? 0 : getDrawMap(eye, &map, cells->data(), static_cast<uint32_t>(cells->size()));
    if (!gfx_result("CoreAgentGfxGetDrawMap", copied))
    {
        cells->clear();
        return false;
    }
    cells->resize(static_cast<size_t>(copied));
    return true;
}

CORE_EXPORT bool CoreAgentGfxNotice(const std::string& text, uint32_t milliseconds)
{
    GET_GFX_FUNCTION(VRAgent_Notice, notice);
    return gfx_result("CoreAgentGfxNotice", notice(text.c_str(), milliseconds));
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
    int copied = 0;
    if (get_gfx_function<ptr_VRAgent_SetRuleEx>("VRAgent_SetRuleEx") != nullptr)
    {
        copied = total > 0 ? getRules(rules.data(), static_cast<uint32_t>(total)) : 0;
    }
    else
    {
        // version 2: its vragent_rule ends before depth
        struct RuleV2
        {
            vragent_signature signature;
            int32_t match, placement, origin;
        };
        std::vector<RuleV2> old(static_cast<size_t>(total));
        copied = total > 0 ? getRules(reinterpret_cast<vragent_rule*>(old.data()), static_cast<uint32_t>(total)) : 0;
        for (int i = 0; i < std::clamp(copied, 0, total); i++)
        {
            rules[i] = {old[i].signature, old[i].match, old[i].placement, old[i].origin, VRAGENT_DEPTH_ANY};
        }
    }
    rules.resize(static_cast<size_t>(std::clamp(copied, 0, total)));
    return true;
}

CORE_EXPORT bool CoreAgentGfxSetRule(const vragent_signature& signature, int match, int placement, int depth)
{
    ptr_VRAgent_SetRuleEx setRuleEx = get_gfx_function<ptr_VRAgent_SetRuleEx>("VRAgent_SetRuleEx");
    if (setRuleEx != nullptr)
    {
        return gfx_result("CoreAgentGfxSetRule", setRuleEx(&signature, match, placement, depth));
    }
    if (depth != VRAGENT_DEPTH_ANY)
    {
        CoreSetError("CoreAgentGfxSetRule Failed: the video plugin has no rules on the depth compare "
                     "(GLideN64-VR's VRAgent version 3)");
        return false;
    }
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

CORE_EXPORT bool CoreHasAgentGfxPicker(void)
{
    ptr_VRAgent_GetVersion getVersion = get_gfx_function<ptr_VRAgent_GetVersion>("VRAgent_GetVersion");
    return getVersion != nullptr && getVersion() >= 4 &&
           get_gfx_function<ptr_VRAgent_GetElements>("VRAgent_GetElements") != nullptr &&
           get_gfx_function<ptr_VRAgent_GetPick>("VRAgent_GetPick") != nullptr;
}

CORE_EXPORT bool CoreAgentGfxGetElements(std::vector<vragent_element>& elements)
{
    GET_GFX_FUNCTION(VRAgent_GetElements, getElements);
    const int total = getElements(nullptr, 0);
    if (!gfx_result("CoreAgentGfxGetElements", total))
    {
        elements.clear();
        return false;
    }
    // the same thread: the list does not change between the calls
    elements.resize(static_cast<size_t>(total));
    const int copied = total > 0 ? getElements(elements.data(), static_cast<uint32_t>(total)) : 0;
    elements.resize(static_cast<size_t>(std::clamp(copied, 0, total)));
    return true;
}

CORE_EXPORT bool CoreAgentGfxGetPicker(vragent_picker& picker)
{
    GET_GFX_FUNCTION(VRAgent_GetPicker, getPicker);
    picker = {};
    picker.size = sizeof(picker);
    return gfx_result("CoreAgentGfxGetPicker", getPicker(&picker));
}

CORE_EXPORT bool CoreAgentGfxSetPicker(const vragent_picker& picker, uint32_t fields)
{
    GET_GFX_FUNCTION(VRAgent_SetPicker, setPicker);
    vragent_picker copy = picker;
    copy.size = sizeof(copy);
    return gfx_result("CoreAgentGfxSetPicker", setPicker(&copy, fields));
}

CORE_EXPORT bool CoreAgentGfxSetUserRule(const vragent_signature& signature, int match, int placement, int depth)
{
    GET_GFX_FUNCTION(VRAgent_SetUserRule, setUserRule);
    return gfx_result("CoreAgentGfxSetUserRule", setUserRule(&signature, match, placement, depth));
}

CORE_EXPORT bool CoreAgentGfxGetGameSettings(vragent_game_settings& settings)
{
    GET_GFX_FUNCTION(VRAgent_GetGameSettings, getGameSettings);
    settings = {};
    settings.size = sizeof(settings);
    return gfx_result("CoreAgentGfxGetGameSettings", getGameSettings(&settings));
}

CORE_EXPORT bool CoreAgentGfxSetGameSettings(const vragent_game_settings& settings)
{
    GET_GFX_FUNCTION(VRAgent_SetGameSettings, setGameSettings);
    vragent_game_settings copy = settings;
    copy.size = sizeof(copy);
    return gfx_result("CoreAgentGfxSetGameSettings", setGameSettings(&copy));
}

CORE_EXPORT bool CoreAgentGfxGetTexture(uint64_t texture, uint32_t maxSize, vragent_texture& info, std::vector<uint8_t>& rgba)
{
    GET_GFX_FUNCTION(VRAgent_GetTexture, getTexture);
    info = {};
    info.size = sizeof(info);
    rgba.assign(static_cast<size_t>(maxSize) * maxSize * 4, 0);
    if (!gfx_result("CoreAgentGfxGetTexture",
                    getTexture(texture, maxSize, &info, rgba.data(), static_cast<uint32_t>(rgba.size()))))
    {
        rgba.clear();
        return false;
    }
    rgba.resize(static_cast<size_t>(info.width) * info.height * 4);
    return true;
}

CORE_EXPORT int CoreAgentGfxPick(int eye, float u, float v)
{
    ptr_VRAgent_Pick pick = get_gfx_function<ptr_VRAgent_Pick>("VRAgent_Pick");
    if (pick == nullptr)
    {
        CoreSetError("CoreAgentGfxPick Failed: the video plugin has no VR picker functions");
        return -1;
    }
    const int ret = pick(eye, u, v);
    return gfx_result("CoreAgentGfxPick", ret) ? ret : -1;
}

CORE_EXPORT bool CoreAgentGfxGetPick(vragent_pick& pick, std::vector<vragent_pick_draw>& draws)
{
    GET_GFX_FUNCTION(VRAgent_GetPick, getPick);
    pick = {};
    pick.size = sizeof(pick);
    if (!gfx_result("CoreAgentGfxGetPick", getPick(&pick, nullptr, 0)))
    {
        draws.clear();
        return false;
    }
    draws.resize(pick.found);
    const int copied = pick.found > 0 ? getPick(&pick, draws.data(), pick.found) : 0;
    draws.resize(static_cast<size_t>(std::clamp(copied, 0, static_cast<int>(pick.found))));
    return true;
}

CORE_EXPORT bool CoreAgentGfxGetGraphics(vragent_graphics_info& info, std::vector<vragent_graphics_setting>& settings)
{
    GET_GFX_FUNCTION(VRAgent_GetGraphics, getGraphics);
    info = {};
    info.size = sizeof(info);
    settings.resize(64);
    const int count = getGraphics(&info, settings.data(), static_cast<uint32_t>(settings.size()));
    if (!gfx_result("CoreAgentGfxGetGraphics", count))
    {
        settings.clear();
        return false;
    }
    settings.resize(static_cast<size_t>(std::min(count, static_cast<int>(settings.size()))));
    return true;
}

CORE_EXPORT int CoreAgentGfxSetGraphics(const std::string& key, float value, int target)
{
    ptr_VRAgent_SetGraphics setGraphics = get_gfx_function<ptr_VRAgent_SetGraphics>("VRAgent_SetGraphics");
    if (setGraphics == nullptr)
    {
        CoreSetError("CoreAgentGfxSetGraphics Failed: the video plugin has no VR graphics settings");
        return CORE_AGENT_GFX_MISSING;
    }
    const int ret = setGraphics(key.c_str(), value, target);
    switch (ret)
    {
    case 0:
    case VRAGENT_GRAPHICS_SAVED_ONLY:
        break;
    case VRAGENT_ERROR_INPUT:
        CoreSetError("CoreAgentGfxSetGraphics Failed: unknown key, value out of range, or bad target");
        break;
    case VRAGENT_ERROR_STATE:
        CoreSetError("CoreAgentGfxSetGraphics Failed: no game");
        break;
    case VRAGENT_ERROR_IO:
        CoreSetError("CoreAgentGfxSetGraphics Failed: GLideN64's settings file could not be written");
        break;
    default:
        CoreSetError("CoreAgentGfxSetGraphics Failed: error " + std::to_string(ret));
        break;
    }
    return ret;
}
