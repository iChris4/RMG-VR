/*
 * Rosalie's Mupen GUI - https://github.com/Rosalie241/RMG
 *  Copyright (C) 2026 iChris4
 *  Agent Server ported from DolphinXR (Copyright 2026 Dolphin Emulator Project, GPL-2.0-or-later)
 *
 *  This program is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License version 3.
 *  You should have received a copy of the GNU General Public License
 *  along with this program. If not, see <https://www.gnu.org/licenses/>.
 */

// The CPU emulator and the debugger: breakpoints, watchpoints, stops, stepping, registers, the call
// stack and the disassembly. Breakpoints only work in the pure interpreter (the dynarec has no
// per-instruction hook and reads RDRAM directly), so the tools switch the game to it while the
// agent debugs, without a restart, and back to the CPU emulator the game ran in afterwards.

#include "../CallGate.hpp"
#include "../LogBuffer.hpp"
#include "../Server.hpp"
#include "../ToolHelpers.hpp"

#include <RMG-Core/Agent.hpp>
#include <RMG-Core/Error.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstring>
#include <format>
#include <map>
#include <mutex>
#include <regex>
#include <set>
#include <string>
#include <vector>

namespace Agent
{
namespace
{
// m64p's EMUMODE_*
constexpr int CPU_PURE_INTERPRETER = 0;
constexpr int CPU_CACHED_INTERPRETER = 1;
constexpr int CPU_DYNAREC = 2;

constexpr auto CPU_SWITCH_TIMEOUT = 3s;
constexpr auto STOP_TIMEOUT = 5s;

constexpr u32 KSEG0 = 0x80000000;

std::mutex s_mutex;
// The CPU emulator the game ran in before the agent changed it; -1 while the agent did not.
int s_game_cpu = -1;
// EnsureDebugging switched the CPU emulator: ReleaseDebuggingIfUnused switches it back.
bool s_debug_switched = false;
// The emulator ReleaseDebuggingIfUnused asked for, which the game may not have reached yet (the core
// switches at its next interrupt); -1 none.
int s_switch_back = -1;

const std::array<const char*, 32> REGISTER_NAMES = {
    "zero", "at", "v0", "v1", "a0", "a1", "a2", "a3", "t0", "t1", "t2", "t3", "t4", "t5", "t6", "t7",
    "s0",   "s1", "s2", "s3", "s4", "s5", "s6", "s7", "t8", "t9", "k0", "k1", "gp", "sp", "fp", "ra"};

// ---- MIPS ----

constexpr u32 Op(u32 w)
{
    return w >> 26;
}
constexpr u32 Rs(u32 w)
{
    return (w >> 21) & 31;
}
constexpr u32 Rt(u32 w)
{
    return (w >> 16) & 31;
}
constexpr u32 Rd(u32 w)
{
    return (w >> 11) & 31;
}
constexpr u32 Funct(u32 w)
{
    return w & 63;
}

bool IsReturn(u32 w)
{
    return Op(w) == 0 && Funct(w) == 8 && Rs(w) == 31;
}
bool IsJal(u32 w)
{
    return Op(w) == 3;
}
bool IsJalr(u32 w)
{
    return Op(w) == 0 && Funct(w) == 9;
}
u32 JumpTarget(u32 w, u32 pc)
{
    return ((pc + 4) & 0xF0000000) | ((w & 0x03FFFFFF) << 2);
}
std::optional<u32> BranchTarget(u32 w, u32 pc)
{
    const u32 op = Op(w);
    // beq bne blez bgtz and their likely forms
    bool branch = (op >= 4 && op <= 7) || (op >= 20 && op <= 23);
    if (op == 1)
    {
        // bltz bgez bltzl bgezl, and the linking ones
        const u32 rt = Rt(w);
        branch = rt <= 3 || (rt >= 16 && rt <= 19);
    }
    if (op == 0x11 && Rs(w) == 8)
    {
        branch = true; // bc1f bc1t bc1fl bc1tl
    }
    if (!branch)
    {
        return std::nullopt;
    }
    return pc + 4 + (static_cast<u32>(static_cast<s32>(static_cast<s16>(w & 0xFFFF))) << 2);
}
bool IsFloatCompare(u32 w)
{
    return Op(w) == 0x11 && (Rs(w) == 16 || Rs(w) == 17) && Funct(w) >= 0x30;
}
// v0 set to 0 or 1, or to a comparison
bool IsBoolResult(u32 w)
{
    const u32 op = Op(w);
    if (op == 9 || op == 0xD)
    {
        return Rt(w) == 2 && Rs(w) == 0 && (w & 0xFFFF) <= 1; // addiu/ori v0, zero, 0|1
    }
    if (op == 0x0A || op == 0x0B)
    {
        return Rt(w) == 2; // slti/sltiu v0
    }
    if (op == 0 && Rd(w) == 2)
    {
        const u32 f = Funct(w);
        return f == 0x2A || f == 0x2B || ((f == 0x21 || f == 0x25 || f == 0x2D) && Rs(w) == 0 && Rt(w) == 0);
    }
    return false;
}

// ---- CPU emulator ----

const char* CpuName(int cpu)
{
    switch (cpu)
    {
    case CPU_PURE_INTERPRETER:
        return "pure interpreter";
    case CPU_CACHED_INTERPRETER:
        return "cached interpreter";
    case CPU_DYNAREC:
        return "dynamic recompiler";
    default:
        return "unknown";
    }
}

int RequireCpuEmulator()
{
    RequireGame();
    const int cpu = CoreAgentGetCpuEmulator();
    if (cpu < 0)
    {
        throw ToolError("This core can't tell or change its CPU emulator during a game (an older core): "
                        "the debugger tools need RMG-VR's core.");
    }
    return cpu;
}

// The game goes on in `target`; returns the milliseconds the change took. Paused, one frame is
// stepped (the change happens at the end of an interrupt).
long long SwitchCpu(int target)
{
    const int now = RequireCpuEmulator();
    if (now == target)
    {
        // replaces a request still pending (ReleaseDebuggingIfUnused's switch back): the core keeps the
        // last one, and if the other has just happened, the game comes back at its next interrupt
        CoreAgentSetCpuEmulator(target);
        return 0;
    }
    RequireNotStopped("Changing the CPU emulator");
    if (!CoreAgentSetCpuEmulator(target))
    {
        throw ToolError(std::format("The game can't go on in the {}: {}", CpuName(target), CoreGetError()));
    }
    const auto start = std::chrono::steady_clock::now();
    if (IsPaused())
    {
        AdvanceFrames(1);
    }
    if (!WaitForEmulation([target] { return CoreAgentGetCpuEmulator() == target; }, CPU_SWITCH_TIMEOUT))
    {
        // drop the request: it would happen later, unexpected
        CoreAgentSetCpuEmulator(now);
        throw ToolError(std::format("The game did not go on in the {} within {} s (does it run? get_status).",
                                    CpuName(target), CPU_SWITCH_TIMEOUT.count()));
    }
    {
        std::lock_guard lock(s_mutex);
        if (s_game_cpu < 0)
        {
            s_game_cpu = now;
        }
        else if (s_game_cpu == target)
        {
            s_game_cpu = -1;
            s_debug_switched = false;
        }
    }
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count();
}

int GetGameCpu()
{
    std::lock_guard lock(s_mutex);
    return s_game_cpu;
}

// ---- debugger state ----

void RequireDebuggerCore()
{
    RequireGame();
    if (!CoreHasAgentDebug())
    {
        throw ToolError("This core has no debugger: RMG-VR builds its core with DEBUGGER=1 (a stock or older core "
                        "can't set breakpoints).");
    }
}

CoreAgentDebugState GetDebugState()
{
    CoreAgentDebugState state;
    if (!CoreAgentDebugGetState(state))
    {
        state = {};
    }
    return state;
}

std::string KindName(u32 kind)
{
    if (kind & CORE_AGENT_BP_EXEC)
    {
        return (kind & CORE_AGENT_BP_RETURN) ? "return" : "execution";
    }
    if ((kind & CORE_AGENT_BP_READ) && (kind & CORE_AGENT_BP_WRITE))
    {
        return "read/write";
    }
    return (kind & CORE_AGENT_BP_WRITE) ? "write" : "read";
}

std::string DescribeStop(const CoreAgentDebugState& state)
{
    std::string why;
    if (state.id < 0)
    {
        why = "after a step or break_now";
    }
    else if (state.kind & CORE_AGENT_BP_RETURN)
    {
        why = std::format("breakpoint {}, after its function returned: this is the caller, v0 and f0 hold the result",
                          state.id);
    }
    else if (state.kind & CORE_AGENT_BP_WRITE)
    {
        why = std::format("watchpoint {}: the instruction there is about to write 0x{:X} to {} byte(s) at {:08X} "
                          "(memory still holds the old value)",
                          state.id, state.value, state.accessSize, state.address);
    }
    else if (state.kind & CORE_AGENT_BP_READ)
    {
        why = std::format("watchpoint {}: the instruction there read 0x{:X} from {} byte(s) at {:08X} (its register "
                          "is not written yet)",
                          state.id, state.value, state.accessSize, state.address);
    }
    else
    {
        why = std::format("breakpoint {}, before the instruction runs", state.id);
    }
    return std::format("Stopped by the debugger at {:08X}{} ({}).", state.pc,
                       state.delaySlot ? " in a delay slot" : "", why);
}

CoreAgentRegisters ReadRegisters()
{
    struct Result
    {
        bool ok = false;
        CoreAgentRegisters regs;
        std::string error;
    };
    const Result result = RunOnEmuThread<Result>([] {
        Result r;
        r.ok = CoreAgentDebugGetRegisters(r.regs);
        if (!r.ok)
        {
            r.error = CoreGetError();
        }
        return r;
    });
    if (!result.ok)
    {
        throw ToolError("The registers could not be read: " + result.error);
    }
    return result.regs;
}

std::string FormatGpr(u64 value)
{
    // the N64's games hold 32-bit values sign-extended
    if (static_cast<u64>(static_cast<s64>(static_cast<s32>(value))) == value)
    {
        return std::format("{:08X}", static_cast<u32>(value));
    }
    return std::format("{:016X}", value);
}

std::string ShortRegisters(const CoreAgentRegisters& regs)
{
    std::string text;
    for (int r : {4, 5, 6, 7, 2, 3, 29, 31})
    {
        text += std::format("{}{} {}", text.empty() ? "" : "  ", REGISTER_NAMES[r], FormatGpr(regs.gpr[r]));
    }
    return text;
}

std::vector<CoreAgentBreakpoint> ListBreakpoints()
{
    struct Result
    {
        bool ok = false;
        std::vector<CoreAgentBreakpoint> list;
        std::string error;
    };
    Result result = RunOnEmuThread<Result>([] {
        Result r;
        r.ok = CoreAgentDebugListBreakpoints(r.list);
        if (!r.ok)
        {
            r.error = CoreGetError();
        }
        return r;
    });
    if (!result.ok)
    {
        throw ToolError("The breakpoints could not be listed: " + result.error);
    }
    return std::move(result.list);
}

// ---- code ----

std::string DescribeLine(u32 word, u32 pc)
{
    if (IsReturn(word))
    {
        return "  ; return";
    }
    if (IsJal(word))
    {
        return std::format("  ; call {:08X}", JumpTarget(word, pc));
    }
    if (IsJalr(word))
    {
        return std::format("  ; call through {}", REGISTER_NAMES[Rs(word)]);
    }
    if (Op(word) == 2)
    {
        return std::format("  ; jump {:08X}", JumpTarget(word, pc));
    }
    if (const std::optional<u32> target = BranchTarget(word, pc))
    {
        return std::format("  ; -> {:08X}", *target);
    }
    return {};
}

// Lines of code; `current` is marked "=>", breakpoint addresses "*".
std::string FormatCode(u32 start, const std::vector<u32>& words, std::optional<u32> current,
                       const std::set<u32>& breakpoints)
{
    std::string text;
    for (size_t i = 0; i < words.size(); ++i)
    {
        const u32 pc = start + static_cast<u32>(i) * 4;
        const char* mark = (current && *current == pc) ? "=> " : breakpoints.contains(pc) ? " * " : "   ";
        text += std::format("{}{:08X}: {:08X}  {}{}\n", mark, pc, words[i], Disassemble(words[i], pc),
                            DescribeLine(words[i], pc));
    }
    return text;
}

std::set<u32> ExecBreakpointAddresses()
{
    std::set<u32> addresses;
    if (!GetDebugState().enabled)
    {
        return addresses;
    }
    for (const CoreAgentBreakpoint& bp : ListBreakpoints())
    {
        if ((bp.flags & CORE_AGENT_BP_EXEC) && bp.endAddress - bp.address < 0x1000)
        {
            for (u32 a = bp.address; a <= bp.endAddress && a >= bp.address; a += 4)
            {
                addresses.insert(a);
            }
        }
    }
    return addresses;
}

// The code around pc (a few instructions before and after), or a note when it can't be read.
std::string CodeAround(u32 pc)
{
    try
    {
        const u32 start = pc - 3 * 4;
        return FormatCode(start, ReadCode(start, 9), pc, ExecBreakpointAddresses());
    }
    catch (const ToolError& e)
    {
        return std::string("(no code: ") + e.what() + ")\n";
    }
}

ToolResult StopReport(const CoreAgentDebugState& state, const std::vector<std::string>& notes)
{
    std::string text = DescribeStop(state);
    for (const std::string& note : notes)
    {
        text += " " + note + ".";
    }
    const CoreAgentRegisters regs = ReadRegisters();
    text += "\n" + ShortRegisters(regs) + "\n" + CodeAround(state.pc);
    text += "The headset keeps showing the last picture while the game is stopped. continue, step_instruction, "
            "get_registers, get_callstack, read_memory work now; savestates and frame steps wait for continue.";
    picojson::object structured;
    structured["stopped"] = JsonBool(true);
    structured["pc"] = JsonString(std::format("{:08X}", state.pc));
    structured["breakpoint"] = JsonNumber(state.id);
    structured["kind"] = JsonString(state.id < 0 ? "step" : KindName(state.kind));
    if (state.kind & (CORE_AGENT_BP_READ | CORE_AGENT_BP_WRITE))
    {
        structured["address"] = JsonString(std::format("{:08X}", state.address));
        structured["value"] = JsonString(std::format("{:X}", state.value));
        structured["size"] = JsonNumber(state.accessSize);
    }
    return ToolResult::Text(std::move(text)).SetStructured(std::move(structured));
}

// Waits for a stop after `stops` stops. nullopt on timeout, cancel or the end of the game.
std::optional<CoreAgentDebugState> WaitForStop(u64 stops, std::chrono::milliseconds timeout)
{
    MarkCallRunsEmulation();
    std::optional<CoreAgentDebugState> result;
    WaitUntil(
        [&] {
            if (IsCallCancelled() || !IsGameRunning())
            {
                return true;
            }
            CoreAgentDebugState state;
            if (CoreAgentDebugGetState(state) && state.stopped && state.stops > stops)
            {
                result = state;
                return true;
            }
            return false;
        },
        timeout, 2ms);
    return result;
}

// A stopped game in the pause loop would never reach its next stop: resume it.
void ResumeForDebugger(std::vector<std::string>& notes)
{
    if (IsPaused())
    {
        ResumeEmulation();
        notes.push_back("Emulation was paused: it was resumed (the debugger stops the game itself)");
    }
}

// ---- arguments ----

std::optional<int> ParseRegisterName(std::string name)
{
    std::transform(name.begin(), name.end(), name.begin(), [](unsigned char c) { return std::tolower(c); });
    if (!name.empty() && name[0] == '$')
    {
        name.erase(0, 1);
    }
    if (name == "s8")
    {
        return 30;
    }
    if (name == "r0")
    {
        return 0;
    }
    for (int i = 0; i < 32; ++i)
    {
        if (name == REGISTER_NAMES[i])
        {
            return i;
        }
    }
    if (name.size() >= 2 && name[0] == 'r' && std::all_of(name.begin() + 1, name.end(), ::isdigit))
    {
        const int n = std::stoi(name.substr(1));
        if (n < 32)
        {
            return n;
        }
    }
    return std::nullopt;
}

std::optional<u64> ParseInteger(std::string text)
{
    text = std::string(StripWhitespace(text));
    if (text.empty())
    {
        return std::nullopt;
    }
    bool negative = false;
    if (text[0] == '-')
    {
        negative = true;
        text.erase(0, 1);
    }
    try
    {
        size_t used = 0;
        u64 value;
        if (text.size() > 2 && text[0] == '0' && (text[1] == 'x' || text[1] == 'X'))
        {
            value = std::stoull(text.substr(2), &used, 16);
            used += 2;
        }
        else
        {
            value = std::stoull(text, &used, 10);
        }
        if (used != text.size())
        {
            return std::nullopt;
        }
        return negative ? static_cast<u64>(-static_cast<s64>(value)) : value;
    }
    catch (...)
    {
        return std::nullopt;
    }
}

struct Condition
{
    int cond = CORE_AGENT_COND_NONE;
    int reg = 0;
    u32 value = 0;
    std::string text;
};

// "a0 == 0x80123456", "v0 != 0", "value >= 10", "s1 & 0x10", "a1 <u 5"
Condition ParseCondition(const std::string& text, bool memory)
{
    Condition c;
    if (StripWhitespace(text).empty())
    {
        return c;
    }
    static const std::regex pattern(R"(^\s*(\$?[A-Za-z0-9]+)\s*(==|!=|<=u|>=u|<u|>u|<=|>=|<|>|&)\s*(\S+)\s*$)");
    std::smatch m;
    if (!std::regex_match(text, m, pattern))
    {
        throw ToolError(std::format("Cannot read the condition \"{}\": write <register> <op> <number>, e.g. "
                                    "\"a0 == 0x80123456\"; ops == != < <= > >= (signed), <u <=u >u >=u, & (a bit "
                                    "set){}.",
                                    text, memory ? "; \"value\" is the bytes read or written" : ""));
    }
    const std::string name = m[1].str();
    std::string lower = name;
    std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char ch) { return std::tolower(ch); });
    if (lower == "value")
    {
        if (!memory)
        {
            throw ToolError("\"value\" is for watchpoints (the bytes read or written).");
        }
        c.reg = CORE_AGENT_REG_VALUE;
    }
    else if (const std::optional<int> reg = ParseRegisterName(name))
    {
        c.reg = *reg;
    }
    else
    {
        throw ToolError(std::format("Unknown register \"{}\" in the condition: zero at v0 v1 a0-a3 t0-t9 s0-s7 k0 k1 "
                                    "gp sp fp ra, or r0-r31.",
                                    name));
    }
    const std::string op = m[2].str();
    static const std::map<std::string, int> ops = {
        {"==", CORE_AGENT_COND_EQ},   {"!=", CORE_AGENT_COND_NE},   {"<", CORE_AGENT_COND_LT},
        {"<=", CORE_AGENT_COND_LE},   {">", CORE_AGENT_COND_GT},    {">=", CORE_AGENT_COND_GE},
        {"<u", CORE_AGENT_COND_LTU},  {"<=u", CORE_AGENT_COND_LEU}, {">u", CORE_AGENT_COND_GTU},
        {">=u", CORE_AGENT_COND_GEU}, {"&", CORE_AGENT_COND_AND}};
    c.cond = ops.at(op);
    const std::optional<u64> value = ParseInteger(m[3].str());
    if (!value)
    {
        throw ToolError(std::format("Cannot read the number \"{}\" in the condition (hex 0x..., or decimal).",
                                    m[3].str()));
    }
    c.value = static_cast<u32>(*value);
    c.text = std::format("{} {} 0x{:X}", lower == "value" ? "value" : REGISTER_NAMES[c.reg], op, c.value);
    return c;
}

std::string DescribeBreakpoint(const CoreAgentBreakpoint& bp, const Condition* condition = nullptr)
{
    std::string range = bp.endAddress != bp.address ? std::format("{:08X}-{:08X}", bp.address, bp.endAddress)
                                                    : std::format("{:08X}", bp.address);
    std::string text =
        std::format("{} {} at {} ({}", (bp.flags & CORE_AGENT_BP_EXEC) ? "breakpoint" : "watchpoint", bp.id, range,
                    KindName(bp.flags));
    if (condition != nullptr && condition->cond != CORE_AGENT_COND_NONE)
    {
        text += ", when " + condition->text;
    }
    text += (bp.flags & CORE_AGENT_BP_TRACE) ? ", records and goes on)" : ", stops the game)";
    return text;
}

// ---- tools ----

ToolResult SetCpuEmulator(const ToolArgs& args)
{
    const std::string mode = args.RequireString("mode");
    const int before = RequireCpuEmulator();
    int target;
    if (mode == "interpreter")
    {
        target = CPU_PURE_INTERPRETER;
    }
    else if (mode == "cached_interpreter")
    {
        target = CPU_CACHED_INTERPRETER;
    }
    else if (mode == "dynarec")
    {
        target = CPU_DYNAREC;
    }
    else // "game"
    {
        const int game = GetGameCpu();
        target = game < 0 ? before : game;
    }

    const long long ms = SwitchCpu(target);
    std::string text;
    if (target == before)
    {
        text = std::format("The game already runs in the {}.", CpuName(target));
    }
    else
    {
        text = std::format("The game now runs in the {} (was the {}; the change took {} ms, without a restart).",
                           CpuName(target), CpuName(before), ms);
    }
    const int game = GetGameCpu();
    if (game >= 0)
    {
        text += std::format(" The game started in the {}: set_cpu_emulator mode=game goes back to it.", CpuName(game));
    }
    if (target != CPU_DYNAREC)
    {
        text += " The interpreters run about 1.1x to 1.8x full speed on this PC (heavy games least), against "
                "6x to 14x for the dynarec.";
    }
    if (target != CPU_PURE_INTERPRETER && CoreHasAgentDebug() && GetDebugState().enabled)
    {
        text += std::format(" The debugger is on: its breakpoints and traces only work in the pure interpreter, so "
                            "they don't hit in the {}.",
                            CpuName(target));
    }
    text += "\n" + DescribeEmulationState();
    picojson::object structured;
    structured["cpu_emulator"] = JsonNumber(CoreAgentGetCpuEmulator());
    structured["game_cpu_emulator"] = JsonNumber(game);
    return ToolResult::Text(std::move(text)).SetStructured(std::move(structured));
}

ToolResult SetBreakpoint(const ToolArgs& args)
{
    RequireDebuggerCore();
    std::string how;
    const u32 address = ResolveCodeAddress(args, &how);
    const Condition condition = ParseCondition(args.GetString("condition"), false);
    const bool log_only = args.GetBool("log_only", false);
    const bool on_return = args.GetBool("on_return", false);

    std::vector<u32> sites = {address};
    std::string scan_note;
    if (on_return)
    {
        const FunctionInfo info = ScanFunction(address);
        if (info.returns.empty())
        {
            throw ToolError(std::format("No return (jr ra) within {} instructions of {:08X}: is it a function's "
                                        "entry? disassemble it.",
                                        info.words.size(), address));
        }
        if (info.returns.size() > 16)
        {
            throw ToolError(std::format("{} returns found from {:08X}: too many for one function; check the "
                                        "address with disassemble whole_function=true.",
                                        info.returns.size(), address));
        }
        sites = info.returns;
        scan_note = std::format(" The function's {} return(s) ({} instructions{}): the stop comes after the delay "
                                "slot, in the caller, with the result in v0 and f0.",
                                sites.size(), info.words.size(), info.complete ? "" : ", end not found");
    }

    const std::string switched = EnsureDebugging();
    std::vector<std::string> lines;
    std::vector<int> ids;
    for (const u32 site : sites)
    {
        CoreAgentBreakpoint bp;
        bp.flags = CORE_AGENT_BP_EXEC | (on_return ? CORE_AGENT_BP_RETURN : 0) | (log_only ? CORE_AGENT_BP_TRACE : 0);
        bp.address = site;
        bp.endAddress = site;
        bp.cond = condition.cond;
        bp.condReg = condition.reg;
        bp.condValue = condition.value;
        struct Result
        {
            bool ok = false;
            CoreAgentBreakpoint bp;
            std::string error;
        };
        const Result result = RunOnEmuThread<Result>([bp] {
            Result r;
            r.bp = bp;
            r.ok = CoreAgentDebugAddBreakpoint(r.bp);
            if (!r.ok)
            {
                r.error = CoreGetError();
            }
            return r;
        });
        if (!result.ok)
        {
            throw ToolError(std::format("The core did not add the breakpoint at {:08X}: {}{}", site, result.error,
                                        ids.empty() ? "" : " (the ones added before stay: list_breakpoints)"));
        }
        ids.push_back(result.bp.id);
        lines.push_back(DescribeBreakpoint(result.bp, &condition));
    }
    LogBuffer::Get().AddServerLine(std::format("breakpoint(s) at {:08X}", address));

    std::string text = "Set " + [&] {
        std::string joined;
        for (const std::string& line : lines)
        {
            joined += (joined.empty() ? "" : "; ") + line;
        }
        return joined;
    }() + ".";
    if (!how.empty())
    {
        text += " " + how + ".";
    }
    text += scan_note;
    if (!switched.empty())
    {
        text += " " + switched;
    }
    text += log_only ? " Hits are recorded, not shown: trace_function reads a function's calls." :
                       " continue runs the game until it stops there.";
    text += "\n" + DescribeEmulationState();
    picojson::object structured;
    picojson::array id_array;
    for (const int id : ids)
    {
        id_array.push_back(JsonNumber(id));
    }
    structured["ids"] = picojson::value(id_array);
    return ToolResult::Text(std::move(text)).SetStructured(std::move(structured));
}

ToolResult SetWatchpoint(const ToolArgs& args)
{
    RequireDebuggerCore();
    const RdramInfo rdram = RequireRdram();
    std::string how;
    const u32 address = ResolveAddressOrPath(args, rdram, &how);
    const u32 size = static_cast<u32>(std::clamp<s64>(args.GetInt("size", 4), 1, 0x10000));
    const std::string access = args.GetString("access", "write");
    const Condition condition = ParseCondition(args.GetString("condition"), true);
    const bool log_only = args.GetBool("log_only", false);

    const u32 physical = VirtualToPhysical(address);
    if (physical >= rdram.size || size > rdram.size - physical)
    {
        throw ToolError(std::format("{:08X} (+{} bytes) is not in RDRAM: watchpoints watch RDRAM.", address, size));
    }
    const std::string switched = EnsureDebugging();
    CoreAgentBreakpoint bp;
    bp.flags = (access == "read" ? CORE_AGENT_BP_READ :
                access == "read_write" ? CORE_AGENT_BP_READ | CORE_AGENT_BP_WRITE :
                                         CORE_AGENT_BP_WRITE) |
               (log_only ? CORE_AGENT_BP_TRACE : 0);
    bp.address = physical;
    bp.endAddress = physical + size - 1;
    bp.cond = condition.cond;
    bp.condReg = condition.reg;
    bp.condValue = condition.value;
    struct Result
    {
        bool ok = false;
        CoreAgentBreakpoint bp;
        std::string error;
    };
    const Result result = RunOnEmuThread<Result>([bp] {
        Result r;
        r.bp = bp;
        r.ok = CoreAgentDebugAddBreakpoint(r.bp);
        if (!r.ok)
        {
            r.error = CoreGetError();
        }
        return r;
    });
    if (!result.ok)
    {
        throw ToolError("The core did not add the watchpoint: " + result.error);
    }
    LogBuffer::Get().AddServerLine(std::format("watchpoint at {:08X}", physical));
    std::string text = std::format("Set {} (physical addresses{}).", DescribeBreakpoint(result.bp, &condition),
                                   physical != address ? std::format("; {:08X} is {:08X}", address, physical) : "");
    if (!how.empty())
    {
        text += " " + how + ".";
    }
    if (!switched.empty())
    {
        text += " " + switched;
    }
    text += " It sees the CPU's accesses only (not DMA: the RSP's and the cartridge's transfers).";
    text += log_only ? " trace_memory reads its hits." : " continue runs the game until it stops there.";
    text += "\n" + DescribeEmulationState();
    picojson::object structured;
    structured["id"] = JsonNumber(result.bp.id);
    structured["physical"] = JsonString(std::format("{:08X}", physical));
    return ToolResult::Text(std::move(text)).SetStructured(std::move(structured));
}

ToolResult RemoveBreakpoint(const ToolArgs& args)
{
    RequireDebuggerCore();
    const bool all = args.GetBool("all", false);
    if (!all && !args.Has("id"))
    {
        throw ToolError("Give an id (list_breakpoints) or all=true.");
    }
    const int id = all ? -1 : static_cast<int>(args.RequireInt("id"));
    if (!GetDebugState().enabled)
    {
        throw ToolError("The debugger is off: there is no agent breakpoint.");
    }
    struct Result
    {
        bool ok = false;
        std::string error;
    };
    const Result result = RunOnEmuThread<Result>([id] {
        Result r;
        r.ok = CoreAgentDebugRemoveBreakpoint(id);
        if (!r.ok)
        {
            r.error = CoreGetError();
        }
        return r;
    });
    if (!result.ok)
    {
        throw ToolError(std::format("The core did not remove {}: {}", all ? "the breakpoints" : std::format("breakpoint {}", id),
                                    result.error));
    }
    std::string text = all ? "Removed the agent's breakpoints and watchpoints." : std::format("Removed {}.", id);
    if (const std::string released = ReleaseDebuggingIfUnused(); !released.empty())
    {
        text += " " + released;
    }
    else if (GetDebugState().stopped)
    {
        text += " The game is still stopped: continue lets it go on.";
    }
    text += "\n" + DescribeEmulationState();
    return ToolResult::Text(std::move(text));
}

ToolResult ListBreakpointsTool(const ToolArgs&)
{
    RequireDebuggerCore();
    const CoreAgentDebugState state = GetDebugState();
    if (!state.enabled)
    {
        return ToolResult::Text("The debugger is off: no agent breakpoint. " + DescribeCpu());
    }
    const std::vector<CoreAgentBreakpoint> list = ListBreakpoints();
    std::string text;
    picojson::array array;
    for (const CoreAgentBreakpoint& bp : list)
    {
        std::string line = std::format("{}: {}", bp.id, DescribeBreakpoint(bp));
        if (bp.cond != CORE_AGENT_COND_NONE)
        {
            static const char* names[] = {"", "==", "!=", "<", "<=", ">", ">=", "<u", "<=u", ">u", ">=u", "&"};
            const char* reg = bp.condReg == CORE_AGENT_REG_VALUE ? "value" : REGISTER_NAMES[bp.condReg & 31];
            line += std::format(", when {} {} 0x{:X}", reg, names[std::clamp(bp.cond, 0, 11)], bp.condValue);
        }
        line += std::format(", {} hit(s){}{}", bp.hits, bp.enabled ? "" : ", disabled",
                            bp.agent ? "" : ", a debugger frontend's");
        text += line + "\n";
        picojson::object entry;
        entry["id"] = JsonNumber(bp.id);
        entry["kind"] = JsonString(KindName(bp.flags));
        entry["address"] = JsonString(std::format("{:08X}", bp.address));
        entry["end_address"] = JsonString(std::format("{:08X}", bp.endAddress));
        entry["trace"] = JsonBool((bp.flags & CORE_AGENT_BP_TRACE) != 0);
        entry["hits"] = JsonNumber(static_cast<double>(bp.hits));
        array.push_back(picojson::value(entry));
    }
    if (list.empty())
    {
        text = "No breakpoint.\n";
    }
    text += std::format("{} hit(s) recorded since the debugger started.{}", state.hits,
                        state.profiling ? " The call profile is on." : "");
    if (state.stopped)
    {
        text += "\n" + DescribeStop(state);
    }
    text += "\n" + DescribeCpu();
    picojson::object structured;
    structured["breakpoints"] = picojson::value(array);
    structured["stopped"] = JsonBool(state.stopped);
    return ToolResult::Text(std::move(text)).SetStructured(std::move(structured));
}

ToolResult Continue(const ToolArgs& args)
{
    RequireDebuggerCore();
    CoreAgentDebugState state = GetDebugState();
    if (!state.enabled)
    {
        throw ToolError("The debugger is off: set_breakpoint or set_watchpoint first (continue runs the game until "
                        "one stops it).");
    }
    const auto timeout = std::chrono::milliseconds(std::clamp<s64>(args.GetInt("timeout_ms", 10000), 100, 120000));
    std::vector<std::string> notes;
    ResumeForDebugger(notes);
    const Counters start = GetCounters();
    if (state.stopped && !CoreAgentDebugContinue(0))
    {
        throw ToolError("The game did not go on: " + CoreGetError());
    }
    const std::optional<CoreAgentDebugState> stop = WaitForStop(state.stops, timeout);
    if (!stop)
    {
        const Counters end = GetCounters();
        std::string text = IsCallCancelled() ? "Cancelled: " : "";
        text += std::format("no stop within {} ms; the game runs ({} VIs since). The breakpoints stay set: continue "
                            "again, or remove_breakpoint.",
                            timeout.count(), end.vis - start.vis);
        for (const std::string& note : notes)
        {
            text += " " + note + ".";
        }
        text += "\n" + DescribeEmulationState();
        picojson::object structured;
        structured["stopped"] = JsonBool(false);
        return ToolResult::Text(std::move(text)).SetStructured(std::move(structured));
    }
    return StopReport(*stop, notes);
}

ToolResult StepInstruction(const ToolArgs& args)
{
    RequireDebuggerCore();
    const int count = static_cast<int>(std::clamp<s64>(args.GetInt("count", 1), 1, 100000));
    const CoreAgentDebugState state = GetDebugState();
    if (!state.stopped)
    {
        throw ToolError("The game is not stopped by the debugger: continue to a breakpoint, or break_now.");
    }
    std::vector<std::string> notes;
    ResumeForDebugger(notes);
    const CoreAgentRegisters before = ReadRegisters();
    if (!CoreAgentDebugContinue(count))
    {
        throw ToolError("The step failed: " + CoreGetError());
    }
    const std::optional<CoreAgentDebugState> stop = WaitForStop(state.stops, STOP_TIMEOUT + std::chrono::milliseconds(count / 10));
    if (!stop)
    {
        throw ToolError(std::format("The game did not stop after {} instruction(s){}. {}", count,
                                    IsCallCancelled() ? " (cancelled)" : "", DescribeEmulationState()));
    }
    const CoreAgentRegisters after = ReadRegisters();
    std::string changed;
    for (int r = 1; r < 32; ++r)
    {
        if (before.gpr[r] != after.gpr[r])
        {
            changed += std::format("{}{} {} -> {}", changed.empty() ? "" : ", ", REGISTER_NAMES[r],
                                   FormatGpr(before.gpr[r]), FormatGpr(after.gpr[r]));
        }
    }
    if (before.hi != after.hi || before.lo != after.lo)
    {
        changed += std::format("{}hi/lo changed", changed.empty() ? "" : ", ");
    }
    for (int f = 0; f < 32; ++f)
    {
        if (before.fprSingle[f] != after.fprSingle[f])
        {
            float a, b;
            std::memcpy(&a, &before.fprSingle[f], 4);
            std::memcpy(&b, &after.fprSingle[f], 4);
            changed += std::format("{}f{} {} -> {}", changed.empty() ? "" : ", ", f, a, b);
        }
    }
    std::string text = std::format("Stepped {} instruction(s) (a delay slot counts as one): now at {:08X}{}.", count,
                                   stop->pc, stop->delaySlot ? " in a delay slot" : "");
    for (const std::string& note : notes)
    {
        text += " " + note + ".";
    }
    text += "\nChanged: " + (changed.empty() ? std::string("no register") : changed) + "\n" + CodeAround(stop->pc);
    picojson::object structured;
    structured["pc"] = JsonString(std::format("{:08X}", stop->pc));
    return ToolResult::Text(std::move(text)).SetStructured(std::move(structured));
}

ToolResult BreakNow(const ToolArgs&)
{
    RequireDebuggerCore();
    CoreAgentDebugState state = GetDebugState();
    if (state.stopped)
    {
        return StopReport(state, {"It was already stopped"});
    }
    const std::string switched = EnsureDebugging();
    state = GetDebugState();
    std::vector<std::string> notes;
    if (!switched.empty())
    {
        notes.push_back(switched.substr(0, switched.size() - 1));
    }
    ResumeForDebugger(notes);
    if (!CoreAgentDebugBreak())
    {
        throw ToolError("The core did not take the break: " + CoreGetError());
    }
    const std::optional<CoreAgentDebugState> stop = WaitForStop(state.stops, STOP_TIMEOUT);
    if (!stop)
    {
        throw ToolError("The game did not stop within 5 s (does it run? get_status).");
    }
    return StopReport(*stop, notes);
}

ToolResult GetRegisters(const ToolArgs& args)
{
    RequireDebuggerCore();
    const bool fpu = args.GetBool("fpu", false);
    const CoreAgentDebugState state = GetDebugState();
    const CoreAgentRegisters regs = ReadRegisters();
    std::string text = std::format("pc {:08X}{} ({}).\n", regs.pc, regs.delaySlot ? " in a delay slot" : "",
                                   state.stopped ? "the game is stopped: exact" :
                                                   "the game runs: a snapshot taken between two instructions at a VI");
    for (int r = 0; r < 32; ++r)
    {
        text += std::format("{:>4} {}{}", REGISTER_NAMES[r], FormatGpr(regs.gpr[r]), (r % 4 == 3) ? "\n" : "   ");
    }
    text += std::format("  hi {}   lo {}\n", FormatGpr(regs.hi), FormatGpr(regs.lo));
    // cp0: Status 12, Cause 13, EPC 14, BadVAddr 8, Count 9, Compare 11
    text += std::format("cp0: Status {:08X}  Cause {:08X}  EPC {:08X}  BadVAddr {:08X}  Count {:08X}  Compare {:08X}\n",
                        regs.cp0[12], regs.cp0[13], regs.cp0[14], regs.cp0[8], regs.cp0[9], regs.cp0[11]);
    picojson::object gpr;
    for (int r = 0; r < 32; ++r)
    {
        gpr[REGISTER_NAMES[r]] = JsonString(FormatGpr(regs.gpr[r]));
    }
    picojson::object structured;
    structured["pc"] = JsonString(std::format("{:08X}", regs.pc));
    structured["gpr"] = picojson::value(gpr);
    if (fpu)
    {
        const bool fr = (regs.cp0[12] & (1u << 26)) != 0;
        text += std::format("FPU (Status.FR {}: {}), fcr31 {:08X}:\n", fr ? 1 : 0,
                            fr ? "32 registers of 64 bits" : "doubles in the even registers", regs.fcr31);
        picojson::array singles;
        for (int f = 0; f < 32; ++f)
        {
            float single;
            std::memcpy(&single, &regs.fprSingle[f], 4);
            text += std::format("{:>4} {:<14.7g}{}", std::format("f{}", f), single, (f % 4 == 3) ? "\n" : " ");
            singles.push_back(JsonFloat(single));
        }
        text += "doubles:";
        for (int f = 0; f < 32; f += fr ? 1 : 2)
        {
            double value;
            std::memcpy(&value, &regs.fprDouble[f], 8);
            text += std::format(" f{} {:.10g}", f, value);
        }
        text += "\n";
        structured["fpr_single"] = picojson::value(singles);
    }
    if (state.stopped)
    {
        text += DescribeStop(state);
    }
    return ToolResult::Text(std::move(text)).SetStructured(std::move(structured));
}

ToolResult SetRegister(const ToolArgs& args)
{
    RequireDebuggerCore();
    if (!GetDebugState().stopped)
    {
        throw ToolError("Registers can be set while the game is stopped by the debugger (continue to a breakpoint, "
                        "or break_now).");
    }
    std::string name = args.RequireString("name");
    std::transform(name.begin(), name.end(), name.begin(), [](unsigned char c) { return std::tolower(c); });
    const std::string text_value = args.RequireString("value");
    int reg;
    u64 value;
    std::string shown;
    if (name.size() >= 2 && name[0] == 'f' && std::all_of(name.begin() + 1, name.end(), ::isdigit))
    {
        const int f = std::stoi(name.substr(1));
        if (f > 31)
        {
            throw ToolError("FPU registers are f0 to f31.");
        }
        const bool as_double = args.GetString("as", "single") == "double";
        double number;
        try
        {
            number = std::stod(text_value);
        }
        catch (...)
        {
            throw ToolError(std::format("Cannot read the number \"{}\".", text_value));
        }
        if (as_double)
        {
            reg = CORE_AGENT_REG_FPR_DOUBLE + f;
            std::memcpy(&value, &number, 8);
        }
        else
        {
            const float single = static_cast<float>(number);
            u32 bits;
            std::memcpy(&bits, &single, 4);
            reg = CORE_AGENT_REG_FPR_SINGLE + f;
            value = bits;
        }
        shown = std::format("{} = {} ({})", name, number, as_double ? "double" : "single");
    }
    else
    {
        const std::optional<u64> parsed = ParseInteger(text_value);
        if (!parsed)
        {
            throw ToolError(std::format("Cannot read the value \"{}\" (hex 0x..., or decimal).", text_value));
        }
        value = *parsed;
        if (name == "pc")
        {
            reg = CORE_AGENT_REG_PC;
        }
        else if (name == "hi")
        {
            reg = CORE_AGENT_REG_HI;
        }
        else if (name == "lo")
        {
            reg = CORE_AGENT_REG_LO;
        }
        else if (const std::optional<int> gpr = ParseRegisterName(name); gpr && *gpr != 0)
        {
            reg = *gpr;
        }
        else
        {
            throw ToolError(std::format("Unknown register \"{}\": at v0 v1 a0-a3 t0-t9 s0-s7 k0 k1 gp sp fp ra, "
                                        "r1-r31, pc, hi, lo, or f0-f31.",
                                        name));
        }
        // a 32-bit value is sign-extended, as the CPU does
        if (value <= 0xFFFFFFFFull)
        {
            value = static_cast<u64>(static_cast<s64>(static_cast<s32>(static_cast<u32>(value))));
        }
        shown = std::format("{} = {}", name, FormatGpr(value));
    }
    struct Result
    {
        bool ok = false;
        std::string error;
    };
    const Result result = RunOnEmuThread<Result>([reg, value] {
        Result r;
        r.ok = CoreAgentDebugSetRegister(reg, value);
        if (!r.ok)
        {
            r.error = CoreGetError();
        }
        return r;
    });
    if (!result.ok)
    {
        throw ToolError(std::format("The core did not set {}: {}{}", name, result.error,
                                    reg == CORE_AGENT_REG_PC ? " (pc can be set at an execution stop or after a step, "
                                                               "outside a delay slot)" :
                                                               ""));
    }
    return ToolResult::Text(std::format("Set {}. It takes effect when the game goes on.", shown));
}

ToolResult GetCallstack(const ToolArgs& args)
{
    RequireDebuggerCore();
    const RdramInfo rdram = RequireRdram();
    const u32 bytes = static_cast<u32>(std::clamp<s64>(args.GetInt("stack_bytes", 1024), 64, 16384)) & ~3u;
    const CoreAgentDebugState state = GetDebugState();
    const CoreAgentRegisters regs = ReadRegisters();
    const u32 sp = static_cast<u32>(regs.gpr[29]);
    const u32 ra = static_cast<u32>(regs.gpr[31]);
    const u32 pc = state.stopped ? state.pc : regs.pc;

    const auto is_code = [&](u32 w) {
        return (w & 3) == 0 && ((w >= KSEG0 && w - KSEG0 < rdram.size) || (w >= 0x7F000000 && w < 0x80000000));
    };
    const std::vector<u32> stack = ReadCode(sp, bytes / 4);
    // the call before each candidate return address
    std::vector<u32> call_addresses;
    for (const u32 w : stack)
    {
        if (is_code(w))
        {
            call_addresses.push_back(w - 8);
        }
    }
    if (is_code(ra))
    {
        call_addresses.push_back(ra - 8);
    }
    std::map<u32, u32> calls;
    for (const u32 address : call_addresses)
    {
        if (calls.contains(address))
        {
            continue;
        }
        try
        {
            calls[address] = ReadCode(address, 1)[0];
        }
        catch (const ToolError&)
        {
        }
    }
    const auto describe_call = [&](u32 return_address) -> std::optional<std::string> {
        const auto it = calls.find(return_address - 8);
        if (it == calls.end())
        {
            return std::nullopt;
        }
        if (IsJal(it->second))
        {
            return std::format("after jal {:08X} at {:08X}", JumpTarget(it->second, it->first), it->first);
        }
        if (IsJalr(it->second))
        {
            return std::format("after jalr {} at {:08X}", REGISTER_NAMES[Rs(it->second)], it->first);
        }
        return std::nullopt;
    };

    std::string text = "Call stack, a guess: MIPS keeps no frame chain, so these are return addresses found in ra "
                       "and on the stack right after a call instruction (old frames and saved values can look the "
                       "same).\n";
    text += std::format("#0 pc {:08X}{}\n", pc, state.stopped ? " (stopped)" : " (the game runs: a snapshot)");
    picojson::array frames;
    if (const std::optional<std::string> call = describe_call(ra))
    {
        text += std::format("#1 ra {:08X} ({}; a function that saved ra and called others may hold an old one)\n", ra,
                            *call);
        frames.push_back(JsonString(std::format("{:08X}", ra)));
    }
    int found = 0;
    for (size_t i = 0; i < stack.size() && found < 24; ++i)
    {
        const u32 w = stack[i];
        if (!is_code(w))
        {
            continue;
        }
        if (const std::optional<std::string> call = describe_call(w))
        {
            text += std::format("   sp+{:04X}: {:08X} ({})\n", i * 4, w, *call);
            frames.push_back(JsonString(std::format("{:08X}", w)));
            ++found;
        }
    }
    if (found == 0)
    {
        text += std::format("No return address in the {} bytes above sp {:08X}.\n", bytes, sp);
    }
    text += "disassemble whole_function=true on a call's target shows the function; set_breakpoint on_return=true "
            "stops when it returns.";
    picojson::object structured;
    structured["return_addresses"] = picojson::value(frames);
    return ToolResult::Text(std::move(text)).SetStructured(std::move(structured));
}

ToolResult DisassembleTool(const ToolArgs& args)
{
    RequireRdram();
    if (!CoreHasAgentDebug())
    {
        throw ToolError("This core has no disassembler (it comes with the debugger: RMG-VR builds its core with "
                        "DEBUGGER=1).");
    }
    std::string how;
    const u32 address = ResolveCodeAddress(args, &how);
    const bool whole = args.GetBool("whole_function", false);
    const CoreAgentDebugState state = GetDebugState();
    const std::optional<u32> current = state.stopped ? std::optional<u32>(state.pc) : std::nullopt;
    const std::set<u32> breakpoints = ExecBreakpointAddresses();

    std::string text;
    picojson::object structured;
    if (whole)
    {
        const u32 max = static_cast<u32>(std::clamp<s64>(args.GetInt("max_instructions", 2048), 16, 8192));
        const FunctionInfo info = ScanFunction(address, max);
        text = std::format("Function {:08X}: {} instructions{}; {} return(s), {} call(s), {} float compare(s), {} "
                           "place(s) setting v0 to 0/1 or a comparison.\n",
                           address, info.words.size(),
                           info.complete ? " to the end of its last return" :
                                           std::format(" (no last return within {}: is it a function's entry?)", max),
                           info.returns.size(), info.calls.size(), info.float_compares, info.bool_results);
        text += FormatCode(address, info.words, current, breakpoints);
        structured["instructions"] = JsonNumber(static_cast<double>(info.words.size()));
        structured["complete"] = JsonBool(info.complete);
        structured["returns"] = JsonNumber(static_cast<double>(info.returns.size()));
        structured["calls"] = JsonNumber(static_cast<double>(info.calls.size()));
        structured["float_compares"] = JsonNumber(info.float_compares);
        structured["bool_results"] = JsonNumber(info.bool_results);
    }
    else
    {
        const u32 count = static_cast<u32>(std::clamp<s64>(args.GetInt("count", 32), 1, 1024));
        const u32 before = static_cast<u32>(std::clamp<s64>(args.GetInt("before", 0), 0, 256));
        const u32 start = address - before * 4;
        text = FormatCode(start, ReadCode(start, before + count), current, breakpoints);
    }
    if (!how.empty())
    {
        text = how + ".\n" + text;
    }
    text += "\"=>\" the stopped instruction, \"*\" a breakpoint.";
    return ToolResult::Text(std::move(text)).SetStructured(std::move(structured));
}
} // namespace

std::string DescribeCpu()
{
    const int cpu = CoreAgentGetCpuEmulator();
    if (cpu < 0)
    {
        return {};
    }
    const int game = GetGameCpu();
    std::string text;
    if (game >= 0 && game != cpu)
    {
        text = std::format("CPU: {} (set by the agent; the game started in the {}).", CpuName(cpu), CpuName(game));
    }
    else
    {
        text = std::format("CPU: {}.", CpuName(cpu));
    }
    if (CoreHasAgentDebug())
    {
        const CoreAgentDebugState state = GetDebugState();
        if (state.enabled)
        {
            text += std::format(" Debugger on ({} hit(s) recorded{}).", state.hits,
                                state.profiling ? ", call profile on" : "");
        }
        if (state.stopped)
        {
            text += " " + DescribeStop(state);
        }
    }
    return text;
}

bool IsStoppedByDebugger()
{
    if (!CoreHasAgentDebug())
    {
        return false;
    }
    return GetDebugState().stopped;
}

std::string DescribeDebugStop()
{
    if (!CoreHasAgentDebug())
    {
        return {};
    }
    const CoreAgentDebugState state = GetDebugState();
    return state.stopped ? DescribeStop(state) : std::string();
}

void RequireNotStopped(std::string_view what)
{
    if (IsStoppedByDebugger())
    {
        throw ToolError(std::format("{} needs the game running, and it is stopped by the debugger: continue (or "
                                    "remove_breakpoint all=true) first. {}",
                                    what, DescribeDebugStop()));
    }
}

std::string EnsureDebugging()
{
    RequireDebuggerCore();
    std::string text;
    const int cpu = RequireCpuEmulator();
    int pending;
    {
        std::lock_guard lock(s_mutex);
        pending = s_switch_back;
        s_switch_back = -1;
    }
    if (cpu == CPU_PURE_INTERPRETER)
    {
        // cancels a switch back the game has not made yet; it is still owed when debugging ends
        SwitchCpu(CPU_PURE_INTERPRETER);
        if (pending >= 0)
        {
            std::lock_guard lock(s_mutex);
            s_game_cpu = pending;
            s_debug_switched = true;
        }
    }
    else
    {
        const bool paused = IsPaused();
        const long long ms = SwitchCpu(CPU_PURE_INTERPRETER);
        {
            std::lock_guard lock(s_mutex);
            s_debug_switched = true;
        }
        text = std::format("The game now runs in the pure interpreter (was the {}; {} ms, no restart{}): breakpoints "
                           "need it. It switches back when the agent's last breakpoint is removed.",
                           CpuName(cpu), ms, paused ? "; paused, one frame was stepped" : "");
        LogBuffer::Get().AddServerLine(std::format("debugger: the game runs in the pure interpreter (was the {})",
                                                   CpuName(cpu)));
    }
    if (!GetDebugState().enabled)
    {
        struct Result
        {
            bool ok = false;
            std::string error;
        };
        const Result result = RunOnEmuThread<Result>([] {
            Result r;
            r.ok = CoreAgentDebugEnable(true);
            if (!r.ok)
            {
                r.error = CoreGetError();
            }
            return r;
        });
        if (!result.ok)
        {
            throw ToolError("The core's debugger did not start: " + result.error);
        }
    }
    return text;
}

std::string ReleaseDebuggingIfUnused()
{
    if (!CoreHasAgentDebug())
    {
        return {};
    }
    const CoreAgentDebugState state = GetDebugState();
    if (!state.enabled || state.profiling)
    {
        return {};
    }
    for (const CoreAgentBreakpoint& bp : ListBreakpoints())
    {
        if (bp.agent)
        {
            return {};
        }
    }
    RunOnEmuThread<bool>([] { return CoreAgentDebugEnable(false); });
    std::string text = std::string("No agent breakpoint is left: the debugger is off") +
                       (state.stopped ? " and the game goes on" : "");
    int game;
    {
        std::lock_guard lock(s_mutex);
        game = s_debug_switched ? s_game_cpu : -1;
        if (s_debug_switched)
        {
            s_game_cpu = -1;
            s_debug_switched = false;
        }
    }
    if (game >= 0 && CoreAgentGetCpuEmulator() != game && CoreAgentSetCpuEmulator(game))
    {
        text += std::format(", and goes back to the {} at its next interrupt", CpuName(game));
        std::lock_guard lock(s_mutex);
        s_switch_back = game;
    }
    LogBuffer::Get().AddServerLine("debugger off");
    return text + ".";
}

bool IsTlbAddress(u32 vaddr)
{
    return (vaddr & 0xC0000000) != KSEG0 && vaddr >= 0x00800000;
}

std::string DescribeUnmapped(u32 vaddr, bool elsewhere)
{
    if (elsewhere)
    {
        return std::format("{:08X} is not in RDRAM now: the dynamic recompiler runs this game's code there straight "
                           "from the cartridge (its speed hack for GoldenEye), so memory reads and writes cannot "
                           "reach it (disassemble still reads it). In an interpreter (set_cpu_emulator "
                           "mode=interpreter) the game pages that code into RDRAM itself, 4 KB at a time and to "
                           "changing places, so a patch there holds only until its page is loaded again.",
                           vaddr);
    }
    return std::format("The game's TLB does not map {:08X} now. Some games map their code only while they run it and "
                       "load each page to changing places (GoldenEye in the interpreters): try again, or "
                       "set_breakpoint there and continue (at the stop its page is mapped).",
                       vaddr);
}

u32 VirtualToPhysical(u32 vaddr)
{
    if ((vaddr & 0xC0000000) == KSEG0)
    {
        return vaddr & 0x1FFFFFFF;
    }
    if (vaddr < 0x00800000)
    {
        return vaddr; // a physical RDRAM address
    }
    struct Result
    {
        bool ok = false;
        bool elsewhere = false;
        u32 physical = 0;
    };
    const Result result = RunOnEmuThread<Result>([vaddr] {
        Result r;
        r.ok = CoreAgentVirtualToPhysical(vaddr, r.physical, &r.elsewhere);
        return r;
    });
    if (!result.ok)
    {
        throw ToolError(DescribeUnmapped(vaddr, result.elsewhere));
    }
    return result.physical;
}

std::vector<u32> ReadCode(u32 vaddr, u32 count)
{
    RequireAgentCore();
    struct Result
    {
        bool ok = false;
        std::vector<u32> words;
        std::string error;
    };
    Result result = RunOnEmuThread<Result>([vaddr, count] {
        Result r;
        std::vector<u8> bytes(static_cast<size_t>(count) * 4);
        if (vaddr < 0x00800000)
        {
            // a physical RDRAM address
            if (!CoreAgentReadMemory(vaddr, bytes.data(), bytes.size()))
            {
                r.error = std::format("The code at {:08X} (+{} bytes) is not in RDRAM.", vaddr, bytes.size());
                return r;
            }
        }
        else if (!CoreAgentReadVirtual(vaddr, bytes.data(), bytes.size()))
        {
            // the first page not mapped
            u32 page = vaddr;
            u8 byte = 0;
            while (CoreAgentReadVirtual(page, &byte, 1) && page - vaddr < bytes.size())
            {
                page = (page & ~0xFFFu) + 0x1000;
            }
            r.error = DescribeUnmapped(page, false);
            return r;
        }
        r.words.reserve(count);
        for (u32 i = 0; i < count; ++i)
        {
            r.words.push_back((u32{bytes[i * 4]} << 24) | (u32{bytes[i * 4 + 1]} << 16) |
                              (u32{bytes[i * 4 + 2]} << 8) | bytes[i * 4 + 3]);
        }
        r.ok = true;
        return r;
    });
    if (!result.ok)
    {
        throw ToolError(result.error);
    }
    return std::move(result.words);
}

std::string Disassemble(u32 word, u32 pc)
{
    std::string text;
    if (!CoreAgentDebugDisassemble(word, pc, text))
    {
        return "?";
    }
    return text;
}

FunctionInfo ScanFunction(u32 entry, u32 max_instructions)
{
    FunctionInfo info;
    info.entry = entry;
    const u32 limit = entry + max_instructions * 4;
    // the furthest address a branch of the function reaches
    u32 furthest = entry;
    bool ending = false;
    constexpr u32 CHUNK = 256;
    u32 i = 0;
    while (i < max_instructions || ending)
    {
        const u32 n = ending ? 1 : std::min(CHUNK, max_instructions - i);
        const std::vector<u32> chunk = ReadCode(entry + i * 4, n);
        for (u32 j = 0; j < n; ++j, ++i)
        {
            const u32 pc = entry + i * 4;
            const u32 w = chunk[j];
            info.words.push_back(w);
            if (IsFloatCompare(w))
            {
                ++info.float_compares;
            }
            if (IsBoolResult(w))
            {
                ++info.bool_results;
            }
            if (ending)
            {
                // the last return's delay slot
                info.complete = true;
                return info;
            }
            if (const std::optional<u32> target = BranchTarget(w, pc); target && *target > furthest && *target < limit)
            {
                furthest = *target;
            }
            if (Op(w) == 2)
            {
                // a jump forward within the function (not a tail call far away)
                const u32 target = JumpTarget(w, pc);
                if (target > pc && target - pc < 0x1000 && target > furthest)
                {
                    furthest = target;
                }
            }
            if (IsJal(w) || IsJalr(w))
            {
                info.calls.push_back(pc);
            }
            if (IsReturn(w))
            {
                info.returns.push_back(pc);
                if (furthest <= pc + 4)
                {
                    ending = true;
                    if (j + 1 < n)
                    {
                        continue;
                    }
                    ++i;
                    break;
                }
            }
        }
    }
    return info;
}

u32 ResolveCodeAddress(const ToolArgs& args, std::string* how)
{
    const RdramInfo rdram = RequireRdram();
    u32 address = ResolveAddressOrPath(args, rdram, how);
    if (address < rdram.size)
    {
        address |= KSEG0;
    }
    if ((address & 3) != 0)
    {
        throw ToolError(std::format("{:08X} is not an instruction's address (a multiple of 4).", address));
    }
    return address;
}

void ClearAgentDebug()
{
    // the agent's breakpoints and profile end with the server; a stopped game goes on
    try
    {
        CoreAgentDebugState state;
        if (CoreHasAgentDebug() && CoreAgentDebugGetState(state) && state.enabled)
        {
            EmuThread::Get().Run<bool>([] { return CoreAgentDebugEnable(false); }, 2s);
        }
    }
    catch (...)
    {
    }
    const int game = GetGameCpu();
    if (game >= 0 && CoreAgentGetCpuEmulator() >= 0)
    {
        // no wait: the change happens at the next interrupt
        CoreAgentSetCpuEmulator(game);
    }
    std::lock_guard lock(s_mutex);
    s_game_cpu = -1;
    s_debug_switched = false;
    s_switch_back = -1;
}

void ForgetAgentDebug()
{
    // the core ended the debugger with the emulation
    std::lock_guard lock(s_mutex);
    s_game_cpu = -1;
    s_debug_switched = false;
    s_switch_back = -1;
}

void RegisterDebugTools(ToolRegistry& registry)
{
    registry.Add({.name = "set_cpu_emulator",
                  .title = "Change the CPU emulator",
                  .description =
                      "The game goes on in another CPU emulator from the next interrupt, without a restart (RMG's "
                      "settings don't change; the next boot uses them again). Breakpoints, watchpoints and traces "
                      "need the pure interpreter: the debugger tools switch to it themselves and back when you remove "
                      "their last breakpoint. mode=game goes back to the emulator the game started in. Paused, one "
                      "frame is stepped.",
                  .input_schema = Schema()
                                      .String("mode", "interpreter (the pure one), cached_interpreter, dynarec, or game.",
                                              {"interpreter", "cached_interpreter", "dynarec", "game"})
                                      .Required({"mode"})
                                      .Build(),
                  .idempotent = true,
                  .handler = SetCpuEmulator});

    registry.Add({.name = "set_breakpoint",
                  .title = "Set a breakpoint",
                  .description =
                      "Stops the game when the CPU is about to run the instruction at an address (KSEG0, e.g. "
                      "80246B30; a path works too), optionally only when a register condition holds "
                      "(\"a0 == 0x80123456\", \"v0 != 0\", \"s1 & 0x10\"; signed < <= > >=, unsigned <u >u...). "
                      "on_return=true takes a function's entry and stops after each of its returns, in the caller, "
                      "with the result in v0/f0 (the condition is checked there). log_only=true records hits "
                      "without stopping. The first breakpoint switches the game to the pure interpreter (no "
                      "restart); the last one removed switches it back. Then continue runs the game until it stops. "
                      "While stopped, the headset shows the last picture: tell the user. structuredContent: {ids}.",
                  .input_schema = Schema()
                                      .Hex("address", "The instruction's address (KSEG0).")
                                      .String("path", "Or a path to it, as [[8033B1AC]+68]+3C.")
                                      .String("condition", "e.g. \"a0 == 0x80123456\".")
                                      .Boolean("on_return", "Stop after the function returns (address = its entry).")
                                      .Boolean("log_only", "Record the hits without stopping.")
                                      .Build(),
                  .handler = SetBreakpoint});

    registry.Add({.name = "set_watchpoint",
                  .title = "Set a watchpoint",
                  .description =
                      "Stops the game when the CPU writes (or reads) bytes of a range of RDRAM: address in KSEG0, "
                      "KSEG1, physical or TLB-mapped (translated now), size in bytes. Only the bytes an access "
                      "touches count (a byte store next to the range does not hit). condition can test \"value\" "
                      "(the bytes read or written, as a number) or registers. On a write, the game stops before "
                      "memory changes; on a read, after the read but before the register is written. log_only=true "
                      "records without stopping (trace_memory does that for some frames). DMA transfers are not "
                      "seen. Switches to the pure interpreter like set_breakpoint. structuredContent: {id, physical}.",
                  .input_schema = Schema()
                                      .Hex("address", "The first byte, e.g. 8033B21E.")
                                      .String("path", "Or a path to it, as [[8033B1AC]+68]+3C.")
                                      .Integer("size", "Bytes watched, default 4.", 1, 65536)
                                      .String("access", "Default write.", {"write", "read", "read_write"})
                                      .String("condition", "e.g. \"value == 0\" or \"value >u 100\".")
                                      .Boolean("log_only", "Record the hits without stopping.")
                                      .Build(),
                  .handler = SetWatchpoint});

    registry.Add({.name = "remove_breakpoint",
                  .title = "Remove breakpoints",
                  .description = "Removes an agent breakpoint or watchpoint by id, or all of them. When none is left, "
                                 "the debugger turns off, a stopped game goes on, and the game goes back to the CPU "
                                 "emulator it ran in.",
                  .input_schema = Schema()
                                      .Integer("id", "As set_breakpoint or list_breakpoints gives it.")
                                      .Boolean("all", "All the agent's breakpoints and watchpoints.")
                                      .Build(),
                  .idempotent = true,
                  .handler = RemoveBreakpoint});

    registry.Add({.name = "list_breakpoints",
                  .title = "List breakpoints",
                  .description = "The breakpoints and watchpoints with their hit counts, and where the game is "
                                 "stopped. structuredContent: {breakpoints: [{id, kind, address, end_address, trace, "
                                 "hits}], stopped}.",
                  .input_schema = Schema().Build(),
                  .read_only = true,
                  .idempotent = true,
                  .handler = ListBreakpointsTool});

    registry.Add({.name = "continue",
                  .title = "Run until the next stop",
                  .description = "Lets a stopped game go on (and resumes a paused one), then waits until a breakpoint "
                                 "or watchpoint stops it, up to timeout_ms. Returns where it stopped, the main "
                                 "registers and the code around. structuredContent: {stopped, pc, breakpoint, kind, "
                                 "address?, value?, size?}.",
                  .input_schema = Schema()
                                      .Integer("timeout_ms", "Default 10000.", 100, 120000)
                                      .Build(),
                  .handler = Continue});

    registry.Add({.name = "step_instruction",
                  .title = "Step instructions",
                  .description = "Runs `count` instructions of a stopped game (a delay slot counts as one; "
                                 "breakpoints are ignored meanwhile), then shows the registers that changed and the "
                                 "code around the new pc.",
                  .input_schema = Schema().Integer("count", "Default 1.", 1, 100000).Build(),
                  .handler = StepInstruction});

    registry.Add({.name = "break_now",
                  .title = "Stop the game now",
                  .description = "Stops the game at its next instruction, wherever it is (switches to the pure "
                                 "interpreter first, like set_breakpoint). continue or step_instruction afterwards.",
                  .input_schema = Schema().Build(),
                  .handler = BreakNow});

    registry.Add({.name = "get_registers",
                  .title = "Read the CPU registers",
                  .description = "The CPU's registers: exact while the game is stopped, otherwise a snapshot at a VI. "
                                 "fpu=true adds the FPU registers as singles and doubles. structuredContent: {pc, "
                                 "gpr: {name: hex}, fpr_single?}.",
                  .input_schema = Schema().Boolean("fpu", "Add the FPU registers.").Build(),
                  .read_only = true,
                  .idempotent = true,
                  .handler = GetRegisters});

    registry.Add({.name = "set_register",
                  .title = "Set a CPU register",
                  .description = "Sets a register of the stopped game: a general register by name (v0, a0, sp, r4...; "
                                 "a 32-bit value is sign-extended), pc (at an execution stop, outside a delay slot), "
                                 "hi, lo, or f0-f31 (as=single or double).",
                  .input_schema = Schema()
                                      .String("name", "e.g. v0, a1, pc, f12.")
                                      .String("value", "Hex 0x..., decimal, or a float for f0-f31.")
                                      .String("as", "For f0-f31: single (default) or double.", {"single", "double"})
                                      .Required({"name", "value"})
                                      .Build(),
                  .handler = SetRegister});

    registry.Add({.name = "get_callstack",
                  .title = "Guess the call stack",
                  .description = "pc, ra, and the return addresses found on the stack right after a call instruction "
                                 "(jal/jalr). A guess: MIPS keeps no frame chain. structuredContent: "
                                 "{return_addresses}.",
                  .input_schema = Schema().Integer("stack_bytes", "Bytes above sp to scan, default 1024.", 64, 16384).Build(),
                  .read_only = true,
                  .idempotent = true,
                  .handler = GetCallstack});

    registry.Add({.name = "disassemble",
                  .title = "Disassemble code",
                  .description = "MIPS code at an address (KSEG0, or TLB-mapped), with calls, returns and branch "
                                 "targets marked; works with any CPU emulator. whole_function=true follows a "
                                 "function from its entry to its last return and counts its returns, calls, float "
                                 "compares and the places setting v0 to 0/1 (bool results): the signs of a culling "
                                 "or visibility test.",
                  .input_schema = Schema()
                                      .Hex("address", "The first instruction (KSEG0).")
                                      .String("path", "Or a path to it.")
                                      .Integer("count", "Instructions, default 32.", 1, 1024)
                                      .Integer("before", "Instructions before the address too, default 0.", 0, 256)
                                      .Boolean("whole_function", "From a function's entry to its last return.")
                                      .Integer("max_instructions", "whole_function: limit, default 2048.", 16, 8192)
                                      .Build(),
                  .read_only = true,
                  .idempotent = true,
                  .handler = DisassembleTool});
}
} // namespace Agent
