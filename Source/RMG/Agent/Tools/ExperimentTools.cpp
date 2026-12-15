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

// Experiments on the game's code: traces of a function or a variable over some VIs, the call
// profile (where a culling hunt starts), code patches measured against a baseline, a patch saved as
// a GameShark code, and the game's frame rate.

#include "../CallGate.hpp"
#include "../LogBuffer.hpp"
#include "../Server.hpp"
#include "../ToolHelpers.hpp"

#include <RMG-Core/Agent.hpp>
#include <RMG-Core/Error.hpp>
#include <RMG-Core/SpeedLimiter.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstring>
#include <format>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace Agent
{
namespace
{
constexpr u32 HITS_PER_READ = 8192;

// ---- running for some VIs ----

struct RunResult
{
    u64 vis = 0;
    u64 frames = 0;
    double seconds = 0;
    bool cancelled = false;
    bool stopped = false; // a breakpoint stopped the game
};

// Lets the game run `vis` VIs (resuming a paused one, which is paused again after), calling
// `drain` about every 30 ms and at the end. Ends early when the call is cancelled or a breakpoint
// stops the game.
RunResult RunFor(u64 vis, const std::function<void()>& drain)
{
    RequireNotStopped("Running the game");
    const bool paused = IsPaused();
    if (paused)
    {
        ResumeEmulation();
    }
    MarkCallRunsEmulation();
    RunResult r;
    const Counters start = GetCounters();
    const auto t0 = std::chrono::steady_clock::now();
    auto last_drain = t0;
    // the interpreter with traces can run well below full speed
    const auto timeout = std::chrono::milliseconds(10000 + vis * 200);
    while (true)
    {
        if (IsCallCancelled())
        {
            r.cancelled = true;
            break;
        }
        if (!IsGameRunning())
        {
            throw ToolError("The game stopped.");
        }
        if (IsStoppedByDebugger())
        {
            r.stopped = true;
            break;
        }
        if (GetCounters().vis - start.vis >= vis)
        {
            break;
        }
        const auto now = std::chrono::steady_clock::now();
        if (now - t0 > timeout)
        {
            throw ToolError(std::format("The game ran {} of {} VIs in {} s: it is stuck (get_status).",
                                        GetCounters().vis - start.vis, vis,
                                        std::chrono::duration_cast<std::chrono::seconds>(timeout).count()));
        }
        if (drain && now - last_drain >= 30ms)
        {
            drain();
            last_drain = now;
        }
        std::this_thread::sleep_for(2ms);
    }
    if (drain)
    {
        drain();
    }
    const Counters end = GetCounters();
    r.vis = end.vis - start.vis;
    r.frames = end.frames - start.frames;
    r.seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    if (paused && !r.stopped && IsGameRunning())
    {
        PauseEmulation();
    }
    return r;
}

std::string DescribeRun(const RunResult& r)
{
    std::string text = std::format("{} VIs ({} game frames, {:.1f} s)", r.vis, r.frames, r.seconds);
    if (r.cancelled)
    {
        text += ", cancelled early";
    }
    if (r.stopped)
    {
        text += ", ended by a breakpoint that stopped the game (" + DescribeDebugStop() + ")";
    }
    return text;
}

// ---- hits ----

// Reads the hits from number `next` on (and moves it), passing each to `add`; `lost` counts the
// ones the core no longer had.
void DrainHits(u64& next, u64& lost, const std::function<void(const CoreAgentHit&)>& add)
{
    for (int round = 0; round < 16; ++round)
    {
        struct Result
        {
            bool ok = false;
            std::vector<CoreAgentHit> hits;
            std::string error;
        };
        const Result result = RunOnEmuThread<Result>([first = next] {
            Result r;
            r.ok = CoreAgentDebugReadHits(first, HITS_PER_READ, r.hits);
            if (!r.ok)
            {
                r.error = CoreGetError();
            }
            return r;
        });
        if (!result.ok)
        {
            throw ToolError("The hits could not be read: " + result.error);
        }
        for (const CoreAgentHit& hit : result.hits)
        {
            if (hit.number > next)
            {
                lost += hit.number - next;
            }
            add(hit);
            next = hit.number + 1;
        }
        if (result.hits.size() < HITS_PER_READ)
        {
            return;
        }
    }
}

int AddBreakpoint(CoreAgentBreakpoint bp)
{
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
        throw ToolError(std::format("The core did not add a trace at {:08X}: {}", bp.address, result.error));
    }
    return result.bp.id;
}

// Removes the trace's breakpoints, then the debugger if nothing else uses it. A sentence.
std::string EndTrace(const std::vector<int>& ids)
{
    try
    {
        RunOnEmuThread<bool>([ids] {
            for (const int id : ids)
            {
                CoreAgentDebugRemoveBreakpoint(id);
            }
            return true;
        });
        return ReleaseDebuggingIfUnused();
    }
    catch (const ToolError& e)
    {
        return std::string("The trace's breakpoints may remain: ") + e.what();
    }
}

// Counts values; keeps the first 4096 distinct ones.
struct Histogram
{
    std::map<u32, u64> counts;
    u64 total = 0;
    bool overflow = false;

    void Add(u32 value)
    {
        ++total;
        if (const auto it = counts.find(value); it != counts.end())
        {
            ++it->second;
        }
        else if (counts.size() < 4096)
        {
            counts[value] = 1;
        }
        else
        {
            overflow = true;
        }
    }

    std::vector<std::pair<u32, u64>> Top(size_t n) const
    {
        std::vector<std::pair<u32, u64>> top(counts.begin(), counts.end());
        std::sort(top.begin(), top.end(), [](const auto& a, const auto& b) {
            return a.second != b.second ? a.second > b.second : a.first < b.first;
        });
        if (top.size() > n)
        {
            top.resize(n);
        }
        return top;
    }

    std::string Format(size_t n, bool as_float = false) const
    {
        if (total == 0)
        {
            return "none";
        }
        std::string text = std::format("{}{} distinct;", counts.size(), overflow ? "+" : "");
        for (const auto& [value, count] : Top(n))
        {
            std::string shown;
            if (as_float)
            {
                float f;
                std::memcpy(&f, &value, 4);
                shown = std::format("{}", f);
            }
            else
            {
                shown = std::format("0x{:X}", value);
            }
            text += std::format(" {} x{} ({:.0f}%)", shown, count, 100.0 * count / total);
        }
        return text;
    }

    picojson::array ToJson(size_t n) const
    {
        picojson::array array;
        for (const auto& [value, count] : Top(n))
        {
            picojson::object entry;
            entry["value"] = JsonString(std::format("{:X}", value));
            entry["count"] = JsonNumber(static_cast<double>(count));
            array.push_back(picojson::value(entry));
        }
        return array;
    }
};

std::string PerVi(u64 count, u64 vis)
{
    return vis ? std::format("{:.1f}", static_cast<double>(count) / vis) : "?";
}

// ---- trace_function ----

ToolResult TraceFunction(const ToolArgs& args)
{
    std::string how;
    const u32 entry = ResolveCodeAddress(args, &how);
    const u64 vis = static_cast<u64>(std::clamp<s64>(args.GetInt("vis", 60), 1, 3600));
    bool returns = args.GetBool("returns", true);
    RequireNotStopped("trace_function");

    std::vector<u32> return_sites;
    std::string scan_note;
    if (returns)
    {
        const FunctionInfo info = ScanFunction(entry);
        if (info.returns.empty() || info.returns.size() > 16)
        {
            returns = false;
            scan_note = std::format(" No return traced: {} return(s) found from {:08X} (is it a function's entry? "
                                    "disassemble whole_function=true).",
                                    info.returns.size(), entry);
        }
        else
        {
            return_sites = info.returns;
        }
    }

    const std::string switched = EnsureDebugging();
    std::vector<int> ids;
    int entry_id = -1;
    std::set<int> return_ids;
    try
    {
        CoreAgentBreakpoint bp;
        bp.flags = CORE_AGENT_BP_EXEC | CORE_AGENT_BP_TRACE;
        bp.address = bp.endAddress = entry;
        entry_id = AddBreakpoint(bp);
        ids.push_back(entry_id);
        for (const u32 site : return_sites)
        {
            bp.flags = CORE_AGENT_BP_EXEC | CORE_AGENT_BP_TRACE | CORE_AGENT_BP_RETURN;
            bp.address = bp.endAddress = site;
            const int id = AddBreakpoint(bp);
            ids.push_back(id);
            return_ids.insert(id);
        }
    }
    catch (...)
    {
        EndTrace(ids);
        throw;
    }

    u64 calls = 0, rets = 0, lost = 0;
    Histogram callers, v0, f0;
    std::array<Histogram, 4> a;
    CoreAgentDebugState state;
    CoreAgentDebugGetState(state);
    u64 next = state.hits + 1;
    RunResult run;
    try
    {
        run = RunFor(vis, [&] {
            DrainHits(next, lost, [&](const CoreAgentHit& hit) {
                if (hit.id == entry_id)
                {
                    ++calls;
                    callers.Add(hit.ra - 8);
                    for (int i = 0; i < 4; ++i)
                    {
                        a[i].Add(hit.a[i]);
                    }
                }
                else if (return_ids.contains(hit.id))
                {
                    ++rets;
                    v0.Add(hit.v0);
                    f0.Add(hit.f0);
                }
            });
        });
    }
    catch (...)
    {
        EndTrace(ids);
        throw;
    }
    const std::string ended = EndTrace(ids);

    std::string text = std::format("Traced {:08X} for {}{}.\n", entry, DescribeRun(run), how.empty() ? "" : "; " + how);
    text += std::format("{} call(s): {} per VI{}.\n", calls, PerVi(calls, run.vis),
                        run.frames ? std::format(", {:.1f} per game frame", static_cast<double>(calls) / run.frames) : "");
    if (calls > 0)
    {
        text += "Call sites (return address - 8): " + callers.Format(8) + "\n";
        for (int i = 0; i < 4; ++i)
        {
            text += std::format("a{}: {}\n", i, a[i].Format(6));
        }
    }
    bool bool_like = false;
    if (returns)
    {
        text += std::format("{} return(s) through {} jr ra.", rets, return_sites.size());
        if (rets > 0)
        {
            bool_like = std::all_of(v0.counts.begin(), v0.counts.end(), [](const auto& e) { return e.first <= 1; }) &&
                        !v0.overflow;
            text += " v0: " + v0.Format(8) + (bool_like ? " -> bool-like (only 0 and 1)." : ".");
            if (f0.counts.size() > 1)
            {
                text += " f0 as a float: " + f0.Format(4, true) + ".";
            }
        }
        text += "\n";
    }
    text += scan_note;
    if (lost > 0)
    {
        text += std::format(" {} hit(s) were lost (more than the core keeps between two reads): counts are low.", lost);
    }
    if (!switched.empty())
    {
        text += " " + switched;
    }
    if (!ended.empty())
    {
        text += " " + ended;
    }

    picojson::object structured;
    structured["calls"] = JsonNumber(static_cast<double>(calls));
    structured["vis"] = JsonNumber(static_cast<double>(run.vis));
    structured["frames"] = JsonNumber(static_cast<double>(run.frames));
    structured["callers"] = picojson::value(callers.ToJson(16));
    structured["returns"] = JsonNumber(static_cast<double>(rets));
    structured["v0"] = picojson::value(v0.ToJson(16));
    structured["bool_like"] = JsonBool(bool_like);
    structured["lost"] = JsonNumber(static_cast<double>(lost));
    return ToolResult::Text(std::move(text)).SetStructured(std::move(structured));
}

// ---- trace_memory ----

ToolResult TraceMemory(const ToolArgs& args)
{
    const RdramInfo rdram = RequireRdram();
    std::string how;
    const u32 address = ResolveAddressOrPath(args, rdram, &how);
    const u32 size = static_cast<u32>(std::clamp<s64>(args.GetInt("size", 4), 1, 0x10000));
    const std::string access = args.GetString("access", "write");
    const u64 vis = static_cast<u64>(std::clamp<s64>(args.GetInt("vis", 60), 1, 3600));
    RequireNotStopped("trace_memory");
    const u32 physical = VirtualToPhysical(address);
    if (physical >= rdram.size || size > rdram.size - physical)
    {
        throw ToolError(std::format("{:08X} (+{} bytes) is not in RDRAM.", address, size));
    }

    const std::string switched = EnsureDebugging();
    CoreAgentBreakpoint bp;
    bp.flags = CORE_AGENT_BP_TRACE | (access == "read" ? CORE_AGENT_BP_READ :
                                      access == "read_write" ? CORE_AGENT_BP_READ | CORE_AGENT_BP_WRITE :
                                                               CORE_AGENT_BP_WRITE);
    bp.address = physical;
    bp.endAddress = physical + size - 1;
    const int id = AddBreakpoint(bp);

    struct Site
    {
        u64 count = 0;
        Histogram values;
        std::set<u32> addresses;
        u32 first = 0, last = 0;
    };
    // by (pc, write)
    std::map<std::pair<u32, bool>, Site> sites;
    u64 total = 0, lost = 0;
    CoreAgentDebugState state;
    CoreAgentDebugGetState(state);
    u64 next = state.hits + 1;
    RunResult run;
    try
    {
        run = RunFor(vis, [&] {
            DrainHits(next, lost, [&](const CoreAgentHit& hit) {
                if (hit.id != id)
                {
                    return;
                }
                ++total;
                Site& site = sites[{hit.pc, (hit.kind & CORE_AGENT_BP_WRITE) != 0}];
                if (site.count == 0)
                {
                    site.first = hit.value;
                }
                ++site.count;
                site.last = hit.value;
                site.values.Add(hit.value);
                if (site.addresses.size() < 64)
                {
                    site.addresses.insert(hit.address);
                }
            });
        });
    }
    catch (...)
    {
        EndTrace({id});
        throw;
    }
    const std::string ended = EndTrace({id});

    std::vector<std::pair<std::pair<u32, bool>, const Site*>> order;
    for (const auto& [key, site] : sites)
    {
        order.emplace_back(key, &site);
    }
    std::sort(order.begin(), order.end(), [](const auto& x, const auto& y) { return x.second->count > y.second->count; });

    std::string text = std::format("Traced {} of {:08X} (+{} bytes{}) for {}{}.\n",
                                   access == "read_write" ? "reads and writes" : access + "s", address, size,
                                   physical != address ? std::format(", physical {:08X}", physical) : "",
                                   DescribeRun(run), how.empty() ? "" : "; " + how);
    text += std::format("{} access(es), {} per VI, by {} instruction(s):\n", total, PerVi(total, run.vis), sites.size());
    picojson::array array;
    for (size_t i = 0; i < order.size() && i < 32; ++i)
    {
        const auto& [key, site] = order[i];
        std::string where;
        for (const u32 a : site->addresses)
        {
            where += std::format("{}{:08X}", where.empty() ? "" : ",", a);
        }
        text += std::format("{:08X} {} x{} ({}/VI) at {}: first 0x{:X}, last 0x{:X}; values {}\n", key.first,
                            key.second ? "write" : "read", site->count, PerVi(site->count, run.vis), where,
                            site->first, site->last, site->values.Format(5));
        picojson::object entry;
        entry["pc"] = JsonString(std::format("{:08X}", key.first));
        entry["write"] = JsonBool(key.second);
        entry["count"] = JsonNumber(static_cast<double>(site->count));
        entry["values"] = picojson::value(site->values.ToJson(8));
        array.push_back(picojson::value(entry));
    }
    if (lost > 0)
    {
        text += std::format("{} hit(s) were lost: counts are low.\n", lost);
    }
    text += "disassemble address=<pc> before=8 shows the code around an instruction.";
    if (!switched.empty())
    {
        text += " " + switched;
    }
    if (!ended.empty())
    {
        text += " " + ended;
    }
    picojson::object structured;
    structured["accesses"] = JsonNumber(static_cast<double>(total));
    structured["vis"] = JsonNumber(static_cast<double>(run.vis));
    structured["sites"] = picojson::value(array);
    return ToolResult::Text(std::move(text)).SetStructured(std::move(structured));
}

// ---- profile_functions ----

ToolResult ProfileFunctions(const ToolArgs& args)
{
    RequireRdram();
    const u64 vis = static_cast<u64>(std::clamp<s64>(args.GetInt("vis", 60), 1, 3600));
    const size_t top = static_cast<size_t>(std::clamp<s64>(args.GetInt("top", 30), 1, 200));
    const double min_per_vi = args.GetNumber("min_calls_per_vi", 0.0);
    const bool analyze = args.GetBool("analyze", true);
    RequireNotStopped("profile_functions");

    const std::string switched = EnsureDebugging();
    const auto profile = [](bool on) {
        struct Result
        {
            bool ok = false;
            std::string error;
        };
        const Result result = RunOnEmuThread<Result>([on] {
            Result r;
            r.ok = CoreAgentDebugProfile(on);
            if (!r.ok)
            {
                r.error = CoreGetError();
            }
            return r;
        });
        if (!result.ok)
        {
            throw ToolError("The call profile failed: " + result.error);
        }
    };
    profile(true);
    RunResult run;
    try
    {
        run = RunFor(vis, nullptr);
    }
    catch (...)
    {
        profile(false);
        ReleaseDebuggingIfUnused();
        throw;
    }
    struct Read
    {
        bool ok = false;
        std::vector<CoreAgentCall> calls;
        u64 lost = 0;
        std::string error;
    };
    const Read read = RunOnEmuThread<Read>([] {
        Read r;
        r.ok = CoreAgentDebugProfile(false) && CoreAgentDebugReadProfile(r.calls, r.lost);
        if (!r.ok)
        {
            r.error = CoreGetError();
        }
        return r;
    });
    const std::string released = ReleaseDebuggingIfUnused();
    if (!read.ok)
    {
        throw ToolError("The call profile could not be read: " + read.error);
    }

    struct Function
    {
        u32 target = 0;
        u64 calls = 0;
        std::map<u32, u64> sites;
    };
    std::map<u32, Function> functions;
    u64 total = 0;
    for (const CoreAgentCall& call : read.calls)
    {
        Function& f = functions[call.target];
        f.target = call.target;
        f.calls += call.count;
        f.sites[call.site] += call.count;
        total += call.count;
    }
    std::vector<const Function*> order;
    for (const auto& [target, f] : functions)
    {
        if (run.vis == 0 || static_cast<double>(f.calls) / run.vis >= min_per_vi)
        {
            order.push_back(&f);
        }
    }
    std::sort(order.begin(), order.end(), [](const Function* x, const Function* y) { return x->calls > y->calls; });
    if (order.size() > top)
    {
        order.resize(top);
    }

    std::string text = std::format("Profiled {}: {} functions called, {} calls{}.\n", DescribeRun(run),
                                   functions.size(), total,
                                   read.lost ? std::format(" ({} not counted: the profile was full)", read.lost) : "");
    text += "target    calls/VI  calls/frame  sites  instr  fcmp  bool  ret  top call site\n";
    picojson::array array;
    for (const Function* f : order)
    {
        const auto top_site = std::max_element(f->sites.begin(), f->sites.end(),
                                               [](const auto& x, const auto& y) { return x.second < y.second; });
        std::string shape = "     ?     ?     ?    ?";
        picojson::object entry;
        if (analyze)
        {
            try
            {
                const FunctionInfo info = ScanFunction(f->target, 2048);
                shape = std::format("{:>6}{} {:>5} {:>5} {:>4}", info.words.size(), info.complete ? " " : "+",
                                    info.float_compares, info.bool_results, info.returns.size());
                entry["instructions"] = JsonNumber(static_cast<double>(info.words.size()));
                entry["float_compares"] = JsonNumber(info.float_compares);
                entry["bool_results"] = JsonNumber(info.bool_results);
                entry["returns"] = JsonNumber(static_cast<double>(info.returns.size()));
            }
            catch (const ToolError&)
            {
            }
        }
        text += std::format("{:08X} {:>9} {:>12} {:>6} {}  {:08X} ({:.0f}%)\n", f->target, PerVi(f->calls, run.vis),
                            run.frames ? std::format("{:.1f}", static_cast<double>(f->calls) / run.frames) : "?",
                            f->sites.size(), shape, top_site->first, 100.0 * top_site->second / f->calls);
        entry["target"] = JsonString(std::format("{:08X}", f->target));
        entry["calls"] = JsonNumber(static_cast<double>(f->calls));
        entry["sites"] = JsonNumber(static_cast<double>(f->sites.size()));
        entry["top_site"] = JsonString(std::format("{:08X}", top_site->first));
        array.push_back(picojson::value(entry));
    }
    text += "instr: instructions to the last return (+ when not found); fcmp: float compares; bool: places setting "
            "v0 to 0/1 or a comparison; ret: returns. Culling tests are called once per object and frame, with "
            "float compares and a bool result: trace_function them, then test_patches.";
    if (!switched.empty())
    {
        text += " " + switched;
    }
    if (!released.empty())
    {
        text += " " + released;
    }
    picojson::object structured;
    structured["vis"] = JsonNumber(static_cast<double>(run.vis));
    structured["frames"] = JsonNumber(static_cast<double>(run.frames));
    structured["functions"] = picojson::value(array);
    return ToolResult::Text(std::move(text)).SetStructured(std::move(structured));
}

// ---- patches ----

struct Patch
{
    std::string label;
    u32 address = 0;     // as the CPU runs it
    bool tlb = false;    // mapped through the game's TLB, which can move or drop its page
    bool mapped = false; // `physical` is known
    u32 physical = 0;    // in RDRAM, when parsed (a TLB page is looked up again at each write)
    std::vector<u32> words;
};

struct Translation
{
    bool ok = false;
    bool elsewhere = false; // run from outside RDRAM
    u32 physical = 0;
};

// In an emulation job: where the CPU finds `size` bytes at a TLB-mapped address now, one stretch of
// RDRAM.
Translation TranslateInJob(u32 address, u32 size)
{
    Translation t;
    if (!CoreAgentVirtualToPhysical(address, t.physical, &t.elsewhere))
    {
        return t;
    }
    const u32 last = address + size - 1;
    u32 physical_last = 0;
    if ((last & ~0xFFFu) != (address & ~0xFFFu) &&
        (!CoreAgentVirtualToPhysical(last, physical_last, &t.elsewhere) ||
         physical_last != t.physical + (size - 1)))
    {
        return t;
    }
    t.ok = true;
    return t;
}

bool IsLikelyBranch(u32 w)
{
    const u32 op = w >> 26;
    const u32 rt = (w >> 16) & 31;
    return (op >= 20 && op <= 23) || (op == 1 && (rt == 2 || rt == 3 || rt == 18 || rt == 19)) ||
           (op == 0x11 && ((w >> 21) & 31) == 8 && (rt & 2) != 0);
}

bool IsConditionalBranch(u32 w)
{
    const u32 op = w >> 26;
    const u32 rt = (w >> 16) & 31;
    return (op >= 4 && op <= 7) || (op >= 20 && op <= 23) || (op == 1 && (rt <= 3 || (rt >= 16 && rt <= 19))) ||
           (op == 0x11 && ((w >> 21) & 31) == 8);
}

// A patch from {address|path, template, words, label}.
Patch ParsePatch(const ToolArgs& item, size_t index)
{
    Patch patch;
    std::string how;
    patch.address = ResolveCodeAddress(item, &how);
    patch.tlb = IsTlbAddress(patch.address);
    if (!patch.tlb)
    {
        patch.physical = VirtualToPhysical(patch.address);
        patch.mapped = true;
    }
    else
    {
        // a page not mapped now may be at the reference; one run from outside RDRAM can't be patched
        const u32 address = patch.address;
        const Translation t = RunOnEmuThread<Translation>([address] { return TranslateInJob(address, 4); });
        if (t.elsewhere)
        {
            throw ToolError(DescribeUnmapped(address, true));
        }
        patch.physical = t.physical;
        patch.mapped = t.ok;
    }
    const std::string kind = item.GetString("template", item.Has("words") ? "words" : "");
    if (kind == "return_0")
    {
        patch.words = {0x03E00008, 0x24020000};
    }
    else if (kind == "return_1")
    {
        patch.words = {0x03E00008, 0x24020001};
    }
    else if (kind == "return_void")
    {
        patch.words = {0x03E00008, 0x00000000};
    }
    else if (kind == "nop")
    {
        patch.words = {0x00000000};
    }
    else if (kind == "branch_always" || kind == "branch_never")
    {
        const u32 w = ReadCode(patch.address, 1)[0];
        if (!IsConditionalBranch(w))
        {
            throw ToolError(std::format("{:08X} holds {:08X} ({}), not a conditional branch: {} needs one.",
                                        patch.address, w, Disassemble(w, patch.address), kind));
        }
        if (kind == "branch_always")
        {
            patch.words = {0x10000000 | (w & 0xFFFF)}; // beq zero, zero
        }
        else
        {
            // a likely branch skips its delay slot when not taken: bnel zero, zero does too
            patch.words = {IsLikelyBranch(w) ? (0x54000000 | (w & 0xFFFF)) : 0x00000000};
        }
    }
    else if (kind == "words")
    {
        for (const u64 value : item.GetHexArray("words"))
        {
            if (value > 0xFFFFFFFF)
            {
                throw ToolError(std::format("{:X} is not a 32-bit word.", value));
            }
            patch.words.push_back(static_cast<u32>(value));
        }
        if (patch.words.empty() || patch.words.size() > 64)
        {
            throw ToolError("words: 1 to 64 instruction words, e.g. [\"03E00008\", \"24020001\"].");
        }
    }
    else
    {
        throw ToolError("template: return_0, return_1, return_void, nop, branch_always, branch_never, or words "
                        "with \"words\".");
    }
    patch.label = item.GetString("label");
    if (patch.label.empty())
    {
        patch.label = std::format("#{} {} at {:08X}", index + 1, kind, patch.address);
    }
    return patch;
}

std::string FormatWords(const std::vector<u32>& words)
{
    std::string text;
    for (const u32 w : words)
    {
        text += std::format("{}{:08X}", text.empty() ? "" : " ", w);
    }
    return text;
}

std::vector<u8> PatchBytes(const Patch& patch)
{
    std::vector<u8> bytes;
    for (const u32 w : patch.words)
    {
        bytes.push_back(static_cast<u8>(w >> 24));
        bytes.push_back(static_cast<u8>(w >> 16));
        bytes.push_back(static_cast<u8>(w >> 8));
        bytes.push_back(static_cast<u8>(w));
    }
    return bytes;
}

// Writes the patch where the CPU runs it now; returns that physical address. Throws ToolError.
u32 WritePatch(const Patch& patch)
{
    struct Written
    {
        bool ok = false;
        Translation where;
        std::string error;
    };
    const Written written = RunOnEmuThread<Written>([patch, bytes = PatchBytes(patch)] {
        Written r;
        r.where.ok = !patch.tlb;
        r.where.physical = patch.physical;
        if (patch.tlb)
        {
            r.where = TranslateInJob(patch.address, static_cast<u32>(bytes.size()));
        }
        if (!r.where.ok)
        {
            return r;
        }
        // the core invalidates the code compiled from there
        r.ok = CoreAgentWriteMemory(r.where.physical, bytes.data(), bytes.size());
        if (!r.ok)
        {
            r.error = CoreGetError();
        }
        return r;
    });
    if (!written.where.ok)
    {
        throw ToolError(DescribeUnmapped(patch.address, written.where.elsewhere));
    }
    if (!written.ok)
    {
        throw ToolError(std::format("The patch at {:08X} was not written: {}", patch.address, written.error));
    }
    return written.where.physical;
}

// After a run: whether a TLB-mapped patch is still where the CPU runs that code (`physical` is where
// it was written). Empty when it held; otherwise why it did not, or may not have.
std::string CheckPatchHeld(const Patch& patch, u32 physical)
{
    struct Check
    {
        Translation where;
        std::vector<u8> bytes;
    };
    const std::vector<u8> expected = PatchBytes(patch);
    const Check check = RunOnEmuThread<Check>([address = patch.address, size = static_cast<u32>(expected.size())] {
        Check c;
        c.where = TranslateInJob(address, size);
        if (c.where.ok)
        {
            c.bytes.resize(size);
            if (!CoreAgentReadMemory(c.where.physical, c.bytes.data(), size))
            {
                c.bytes.clear();
            }
        }
        return c;
    });
    if (!check.where.ok)
    {
        return check.where.elsewhere
                   ? "the CPU now runs that code from the cartridge (the recompiler's GoldenEye speed hack): the "
                     "patch may have had no effect"
                   : "its page is not mapped at the end of the run (the game pages that code in and out): the "
                     "patch may not have held";
    }
    if (check.where.physical != physical)
    {
        return std::format("the game loaded that page to {:08X} during the run (the patch went to {:08X}): the "
                           "patch did not hold",
                           check.where.physical & ~0xFFFu, physical & ~0xFFFu);
    }
    if (check.bytes != expected)
    {
        return "the game loaded that page again during the run (the original code is back): the patch did not hold";
    }
    return "";
}

// ---- test_patches ----

ToolResult TestPatches(const ToolArgs& args)
{
    RequireRdram();
    RequireNotStopped("test_patches");
    const picojson::array* items = args.GetArray("candidates");
    if (items == nullptr || items->empty() || items->size() > 12)
    {
        throw ToolError("candidates: 1 to 12 patches {address, template, words?, label?}.");
    }
    std::vector<Patch> patches;
    for (size_t i = 0; i < items->size(); ++i)
    {
        if (!(*items)[i].is<picojson::object>())
        {
            throw ToolError("Each candidate is an object {address, template, words?, label?}.");
        }
        patches.push_back(ParsePatch(ToolArgs((*items)[i].get<picojson::object>()), i));
    }
    std::string reference = args.GetString("reference");
    std::vector<std::string> notes;
    if (reference.empty())
    {
        reference = "test_patches";
        PauseEmulation();
        SaveAgentState(reference);
        notes.push_back("the runs start from the agent savestate \"test_patches\", made now");
    }
    else if (!HasAgentState(reference))
    {
        throw ToolError(std::format("There is no agent savestate \"{}\" for this game: make one with save_state "
                                    "label={} first.",
                                    reference, reference));
    }
    const u32 settle = static_cast<u32>(std::clamp<s64>(args.GetInt("settle_frames", 10), 0, 600));
    const u32 measure = static_cast<u32>(std::clamp<s64>(args.GetInt("measure_frames", 30), 1, 1200));
    const auto hang = std::chrono::milliseconds(std::clamp<s64>(args.GetInt("hang_ms", 3000), 500, 30000));
    const bool turbo = args.GetBool("turbo", true);
    const bool count_draws = args.GetBool("count_draws", true);
    const size_t screenshots = static_cast<size_t>(std::clamp<s64>(args.GetInt("screenshots", 3), 0, 12));
    const std::string eyes = args.GetString("eyes", "auto");
    const int max_width = static_cast<int>(std::clamp<s64>(args.GetInt("max_width", 256), 64, 1280));

    MarkCallRunsEmulation();
    const bool was_paused = IsPaused();
    const bool limiter = CoreIsSpeedLimiterEnabled();

    struct Run
    {
        Measure m;
        std::optional<ToolResult> shot;
        std::string error;
        std::string skipped; // not run: why
        std::string held;    // a TLB-mapped patch that did not hold, or may not have: why
    };
    const auto run = [&](const Patch* patch, const std::string& caption) {
        Run r;
        PauseEmulation();
        LoadAgentState(reference);
        u32 physical = 0;
        if (patch != nullptr)
        {
            try
            {
                physical = WritePatch(*patch);
            }
            catch (const ToolError& e)
            {
                r.skipped = e.what();
                return r;
            }
        }
        if (turbo)
        {
            CoreSetSpeedLimiterState(false);
        }
        ResumeEmulation();
        r.m = RunMeasure(settle, measure, hang);
        if (!r.m.hung && !r.m.cancelled)
        {
            if (count_draws)
            {
                r.m.draws = CountDrawsOfOneFrame(&r.m.draws_note);
            }
            if (screenshots > 0)
            {
                try
                {
                    r.shot = TakeScreenshot(eyes, max_width, caption);
                }
                catch (const ToolError& e)
                {
                    r.error = std::string("no screenshot: ") + e.what();
                }
            }
        }
        if (turbo)
        {
            CoreSetSpeedLimiterState(limiter);
        }
        PauseEmulation();
        if (patch != nullptr && patch->tlb)
        {
            r.held = CheckPatchHeld(*patch, physical);
        }
        return r;
    };

    std::optional<Run> base;
    std::vector<Run> results;
    std::string aborted;
    try
    {
        base = run(nullptr, "Baseline");
        for (const Patch& patch : patches)
        {
            if (IsCallCancelled())
            {
                aborted = "cancelled";
                break;
            }
            results.push_back(run(&patch, patch.label));
        }
    }
    catch (const ToolError& e)
    {
        aborted = e.what();
    }
    // the unpatched game again
    try
    {
        if (turbo)
        {
            CoreSetSpeedLimiterState(limiter);
        }
        if (IsGameRunning() && !DescribeStuckEmulation().empty())
        {
            notes.push_back(std::format("\"{}\" was not loaded again: the emulation thread is stuck (see get_status)",
                                        reference));
        }
        else if (IsGameRunning() && !IsStoppedByDebugger())
        {
            PauseEmulation();
            LoadAgentState(reference);
            notes.push_back(std::format("\"{}\" was loaded again (no patch left)", reference));
            if (!was_paused)
            {
                ResumeEmulation();
            }
        }
    }
    catch (const ToolError& e)
    {
        notes.push_back(std::string("the reference did not load again: ") + e.what() +
                        " (restart_game recovers a stuck game)");
    }
    if (!base)
    {
        throw ToolError("The baseline run failed: " + aborted);
    }

    std::string text = "Baseline: " + FormatMeasure(base->m, std::nullopt) + "\n";
    picojson::array array;
    for (size_t i = 0; i < results.size(); ++i)
    {
        const Patch& patch = patches[i];
        picojson::object entry;
        entry["label"] = JsonString(patch.label);
        entry["address"] = JsonString(std::format("{:08X}", patch.address));
        entry["words"] = JsonString(FormatWords(patch.words));
        if (!results[i].skipped.empty())
        {
            text += std::format("{} ({:08X} <- {}): not tested: {}\n", patch.label, patch.address,
                                FormatWords(patch.words), results[i].skipped);
            entry["skipped"] = JsonString(results[i].skipped);
            array.push_back(picojson::value(entry));
            continue;
        }
        text += std::format("{} ({:08X} <- {}): {}\n", patch.label, patch.address, FormatWords(patch.words),
                            FormatMeasure(results[i].m, base->m));
        if (patch.tlb)
        {
            text += results[i].held.empty() ? "  The TLB-mapped patch held to the end of the run.\n"
                                            : "  Careful: " + results[i].held + ".\n";
            entry["held"] = JsonBool(results[i].held.empty());
        }
        entry["hung"] = JsonBool(results[i].m.hung);
        entry["frames_per_vi"] =
            JsonNumber(results[i].m.vis ? static_cast<double>(results[i].m.frames) / results[i].m.vis : 0.0);
        if (results[i].m.draws)
        {
            entry["draws"] = JsonNumber(*results[i].m.draws);
        }
        array.push_back(picojson::value(entry));
    }
    if (!aborted.empty())
    {
        text += std::format("Stopped after {} of {} candidates: {}\n", results.size(), patches.size(), aborted);
    }
    if (!notes.empty())
    {
        std::string joined;
        for (const std::string& note : notes)
        {
            joined += (joined.empty() ? "" : "; ") + note;
        }
        text += "Then " + joined + ".\n";
    }
    text += "More draws with a patch mean less culling; a hang or a broken picture rules it out. Show the user the "
            "best one in the headset (set_temporary_code with save_patch_as_code's lines holds it) before saving it.";

    ToolResult result = ToolResult::Text(std::move(text));
    // the baseline, then the candidates whose draws changed most (or the first ones)
    std::vector<size_t> shown;
    for (size_t i = 0; i < results.size(); ++i)
    {
        if (results[i].shot)
        {
            shown.push_back(i);
        }
    }
    if (base->m.draws)
    {
        const u32 b = *base->m.draws;
        std::stable_sort(shown.begin(), shown.end(), [&](size_t x, size_t y) {
            const auto change = [&](size_t i) {
                const u32 d = results[i].m.draws.value_or(b);
                return d > b ? d - b : b - d;
            };
            return change(x) > change(y);
        });
    }
    if (shown.size() > screenshots)
    {
        shown.resize(screenshots);
    }
    const auto add_images = [&](const ToolResult& shot, const std::string& caption) {
        result.AddText(caption + ":");
        for (const picojson::value& block : shot.content)
        {
            if (block.is<picojson::object>() && block.contains("type") && block.get("type").to_str() == "image")
            {
                result.content.push_back(block);
            }
        }
    };
    if (screenshots > 0 && base->shot)
    {
        add_images(*base->shot, "Baseline");
    }
    for (const size_t i : shown)
    {
        add_images(*results[i].shot, patches[i].label);
    }
    picojson::object structured;
    structured["baseline_frames_per_vi"] =
        JsonNumber(base->m.vis ? static_cast<double>(base->m.frames) / base->m.vis : 0.0);
    if (base->m.draws)
    {
        structured["baseline_draws"] = JsonNumber(*base->m.draws);
    }
    structured["candidates"] = picojson::value(array);
    return result.SetStructured(std::move(structured));
}

// ---- save_patch_as_code ----

ToolResult SavePatchAsCode(const ToolArgs& args)
{
    RequireRdram();
    const std::string name = std::string(StripWhitespace(args.RequireString("name")));
    const Patch patch = ParsePatch(args, 0);
    if (!patch.mapped)
    {
        throw ToolError(DescribeUnmapped(patch.address, false));
    }
    std::vector<std::string> lines;
    for (size_t i = 0; i < patch.words.size(); ++i)
    {
        // 81: a halfword written at every VI to the KSEG0 address
        const u32 address = (patch.physical + static_cast<u32>(i) * 4) & 0x00FFFFFF;
        lines.push_back(std::format("81{:06X} {:04X}", address, patch.words[i] >> 16));
        lines.push_back(std::format("81{:06X} {:04X}", address + 2, patch.words[i] & 0xFFFF));
    }
    std::string note = std::string(StripWhitespace(args.GetString("note")));
    if (note.empty())
    {
        note = std::format("patch {} at {:08X}", FormatWords(patch.words), patch.address);
    }
    const std::string added = AddUserCode(name, lines, note);
    std::string joined;
    for (const std::string& line : lines)
    {
        joined += (joined.empty() ? "" : ", ") + line;
    }
    std::string text = std::format("{} Lines: {}.", added, joined);
    if (patch.tlb)
    {
        text += std::format(" {:08X} is TLB-mapped: the code writes physical {:08X} (as KSEG0), valid while the game "
                            "maps that page there (test_patches says whether a patch held during its runs).",
                            patch.address, patch.physical);
    }
    text += " A code at a fixed address patches code that moves (overlays) wrongly: check that it always holds "
            "the original instruction there, or add a D0/D1 condition on it.";
    picojson::object structured;
    picojson::array code_lines;
    for (const std::string& line : lines)
    {
        code_lines.push_back(JsonString(line));
    }
    structured["codes"] = picojson::value(code_lines);
    return ToolResult::Text(std::move(text)).SetStructured(std::move(structured));
}

// ---- measure_frame_rate ----

ToolResult MeasureFrameRate(const ToolArgs& args)
{
    RequireGame();
    RequireAgentCore();
    const u64 vis = static_cast<u64>(std::clamp<s64>(args.GetInt("vis", 120), 10, 3600));
    const RunResult run = RunFor(vis, nullptr);
    if (run.vis == 0)
    {
        throw ToolError("No VI ran.");
    }
    const double per_vi = static_cast<double>(run.frames) / run.vis;
    bool pal = false;
    if (const std::optional<RomInfo> info = GetRomInfo())
    {
        for (const char* name : {"Europe", "Germany", "France", "Italy", "Spain", "Australia", "PAL"})
        {
            pal = pal || info->region.find(name) != std::string::npos;
        }
    }
    const int rate = pal ? 50 : 60;
    std::string text = std::format("{} game frames in {} VIs: {:.2f} frames per VI, {:.1f} fps at {} VI/s ({}); one "
                                   "frame every {:.2f} VIs. Emulation ran at {:.0f} VI/s meanwhile ({}).",
                                   run.frames, run.vis, per_vi, per_vi * rate, rate, pal ? "PAL" : "NTSC",
                                   run.frames ? static_cast<double>(run.vis) / run.frames : 0.0,
                                   run.seconds > 0 ? run.vis / run.seconds : 0.0,
                                   CoreIsSpeedLimiterEnabled() ? "speed limiter on" : "turbo");
    if (run.cancelled || run.stopped)
    {
        text += " " + DescribeRun(run) + ".";
    }
    text += " Frames are the pictures the video plugin presents: a game that draws the same picture twice counts "
            "it twice.";
    picojson::object structured;
    structured["frames"] = JsonNumber(static_cast<double>(run.frames));
    structured["vis"] = JsonNumber(static_cast<double>(run.vis));
    structured["frames_per_vi"] = JsonNumber(per_vi);
    structured["fps"] = JsonNumber(per_vi * rate);
    return ToolResult::Text(std::move(text)).SetStructured(std::move(structured));
}
} // namespace

void RegisterExperimentTools(ToolRegistry& registry)
{
    registry.Add({.name = "trace_function",
                  .title = "Trace a function",
                  .description =
                      "Records each call of a function for some VIs without stopping the game: calls per VI and "
                      "per frame, the call sites, the arguments a0-a3, and at its returns v0 (bool-like when only "
                      "0 and 1) and f0. Runs in the pure interpreter (switched and back, no restart); a paused game "
                      "runs and is paused again. structuredContent: {calls, vis, frames, callers, returns, v0, "
                      "bool_like, lost}.",
                  .input_schema = Schema()
                                      .Hex("address", "The function's entry (KSEG0).")
                                      .String("path", "Or a path to it.")
                                      .Integer("vis", "VIs to run, default 60 (one second NTSC).", 1, 3600)
                                      .Boolean("returns", "Trace its returns too (default true).")
                                      .Build(),
                  .handler = TraceFunction});

    registry.Add({.name = "trace_memory",
                  .title = "Trace memory accesses",
                  .description = "Records the CPU's writes (or reads) of a range of RDRAM for some VIs without "
                                 "stopping the game, grouped by instruction: counts, rate, the values (first, last, "
                                 "most frequent). Finds what writes a variable found with cheat_search. Runs in the "
                                 "pure interpreter like trace_function. structuredContent: {accesses, vis, sites: "
                                 "[{pc, write, count, values}]}.",
                  .input_schema = Schema()
                                      .Hex("address", "The first byte (KSEG0, physical, or TLB-mapped).")
                                      .String("path", "Or a path to it.")
                                      .Integer("size", "Bytes, default 4.", 1, 65536)
                                      .String("access", "Default write.", {"write", "read", "read_write"})
                                      .Integer("vis", "VIs to run, default 60.", 1, 3600)
                                      .Build(),
                  .handler = TraceMemory});

    registry.Add({.name = "profile_functions",
                  .title = "Profile the function calls",
                  .description =
                      "Counts every call the CPU makes for some VIs (jal, jalr) by target, then lists the most "
                      "called functions with calls per VI and per frame, their call sites, and (analyze) their "
                      "size, float compares, bool results and returns. A culling hunt starts here: a culling test is "
                      "called once per object every frame, compares floats and returns a bool. Runs in the pure "
                      "interpreter like trace_function. structuredContent: {vis, frames, functions: [{target, "
                      "calls, sites, top_site, instructions?, float_compares?, bool_results?, returns?}]}.",
                  .input_schema = Schema()
                                      .Integer("vis", "VIs to run, default 60.", 1, 3600)
                                      .Integer("top", "Functions listed, default 30.", 1, 200)
                                      .Number("min_calls_per_vi", "List only functions called this often.")
                                      .Boolean("analyze", "Read each listed function's code (default true).")
                                      .Build(),
                  .handler = ProfileFunctions});

    const picojson::object patch_schema =
        Schema()
            .Hex("address", "Where the patch goes (KSEG0): a function's entry for return_*, a branch for branch_*.")
            .String("path", "Or a path to it.")
            .String("template",
                    "return_0 (jr ra; v0 = 0), return_1 (v0 = 1), return_void, nop (one instruction), branch_always, "
                    "branch_never (the branch at the address), or words.",
                    {"return_0", "return_1", "return_void", "nop", "branch_always", "branch_never", "words"})
            .HexArray("words", "Instruction words for template=words, e.g. [\"03E00008\", \"24020001\"].")
            .String("label", "A name for the results.")
            .Build();

    registry.Add({.name = "test_patches",
                  .title = "Test code patches",
                  .description =
                      "Measures code patches against a baseline: each run loads a reference agent savestate (made "
                      "now as \"test_patches\" when none is given), writes the patch (none for the baseline), runs "
                      "settle_frames then measure_frames game frames (frames per VI, hang detection), counts the "
                      "draws of one frame in a VR session and takes a screenshot. Then the reference is loaded "
                      "again: no patch stays. Templates: return_0/return_1/return_void at a function's entry, "
                      "branch_always/branch_never on a branch, nop, or raw words. Works in any CPU emulator. A "
                      "TLB-mapped patch (7Fxxxxxx) is written where the game maps that code at the reference, and "
                      "the result says whether it held (a game that pages its code in and out loses it). "
                      "structuredContent: {baseline_frames_per_vi, baseline_draws?, candidates: [{label, address, "
                      "words, skipped?, held? (TLB-mapped), hung, frames_per_vi, draws?}]}.",
                  .input_schema =
                      Schema()
                          .ArrayOf("candidates", "1 to 12 patches.", patch_schema)
                          .String("reference", "An agent savestate label to start each run from.")
                          .Integer("settle_frames", "Game frames before measuring, default 10.", 0, 600)
                          .Integer("measure_frames", "Game frames measured, default 30.", 1, 1200)
                          .Integer("hang_ms", "A run is hung after this long without a new frame, default 3000.", 500,
                                   30000)
                          .Boolean("turbo", "Unthrottled while measuring (default true).")
                          .Boolean("count_draws", "Count the draws of one frame (VR session; default true).")
                          .Integer("screenshots", "Candidates shown, those whose draws changed most (default 3).", 0, 12)
                          .String("eyes", "Screenshots: auto (default), desktop, left, right or both.",
                                  {"auto", "desktop", "left", "right", "both"})
                          .Integer("max_width", "Screenshot width per picture (default 256).", 64, 1280)
                          .Required({"candidates"})
                          .Build(),
                  .handler = TestPatches});

    registry.Add({.name = "save_patch_as_code",
                  .title = "Save a patch as a GameShark code",
                  .description = "Writes a code patch (as test_patches takes it) as GameShark 81 lines (two per "
                                 "instruction) to the user's cheat file for this game, and enables it, as add_code. "
                                 "This changes the user's files: ask the user first. The code writes a fixed address: "
                                 "fine for the game's main code, wrong for code that moves (overlays). "
                                 "structuredContent: {codes}.",
                  .input_schema = Schema()
                                      .String("name", "The code's name, unique for the game.")
                                      .Hex("address", "Where the patch goes (KSEG0).")
                                      .String("path", "Or a path to it.")
                                      .String("template", "As in test_patches.",
                                              {"return_0", "return_1", "return_void", "nop", "branch_always",
                                               "branch_never", "words"})
                                      .HexArray("words", "For template=words.")
                                      .String("note", "One line (default: the patch).")
                                      .Required({"name"})
                                      .Build(),
                  .destructive = true,
                  .handler = SavePatchAsCode});

    registry.Add({.name = "measure_frame_rate",
                  .title = "Measure the frame rate",
                  .description = "Runs the game for some VIs (a paused one is paused again after) and counts the "
                                 "frames the video plugin presents: frames per VI, the frame rate at the game's VI "
                                 "rate (60 NTSC, 50 PAL), and the emulation speed. For 60 fps codes: 0.5 frames per VI "
                                 "is 30 fps. structuredContent: {frames, vis, frames_per_vi, fps}.",
                  .input_schema = Schema().Integer("vis", "VIs to run, default 120.", 10, 3600).Build(),
                  .read_only = true,
                  .handler = MeasureFrameRate});
}
} // namespace Agent
