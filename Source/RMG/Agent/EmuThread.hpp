/*
 * Rosalie's Mupen GUI - https://github.com/Rosalie241/RMG
 *  Copyright (C) 2026 iChris4
 *
 *  This program is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License version 3.
 *  You should have received a copy of the GNU General Public License
 *  along with this program. If not, see <https://www.gnu.org/licenses/>.
 */
#ifndef AGENT_EMUTHREAD_HPP
#define AGENT_EMUTHREAD_HPP

#include <atomic>
#include <chrono>
#include <deque>
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <optional>

#include "Common.hpp"

namespace Agent
{
// Work for the emulation thread, which owns the emulated machine and the video plugin's context.
// The core calls our tick on that thread after each VI, before the video plugin presents a
// picture, and about every 10 ms while paused or stopped by the debugger (Agent_SetTick); queued
// jobs run there.
//
// Jobs capture what they use by value: a job whose caller gave up waiting may still run later.
// A job must not wait for the UI thread or a tool call's thread.
class EmuThread final
{
  public:
    // m64p_agent_point
    enum class Point
    {
        AfterVI = 0,
        Paused = 1,
        BeforeSwap = 2,
        // stopped by the debugger: as in the pause loop
        AtBreak = 3,
    };

    enum class When
    {
        // after the next VI, or in the pause loop (or a debugger stop)
        AnyTick,
        // with a picture to read: before the next present, or in the pause loop (or a debugger stop)
        Picture,
    };

    static EmuThread& Get();

    // Installs the tick (the core needs Agent_SetTick) for one user: the server while it runs, an
    // issue report while it captures. The tick stays until the last user releases it. False (and not
    // counted) when the core has no tick.
    bool Acquire();
    void Release();
    bool IsInstalled() const { return m_installed.load(); }

    // Runs `job` at the next tick of the kind `when` asks for and returns its result, or nullopt
    // when no tick ran it within `timeout` (no game, or the emulation thread is stuck). A job that
    // has not started by then is dropped.
    template <typename T>
    std::optional<T> Run(std::function<T()> job, std::chrono::milliseconds timeout, When when = When::AnyTick)
    {
        auto task = std::make_shared<std::packaged_task<T()>>(std::move(job));
        std::future<T> future = task->get_future();
        auto entry = std::make_shared<Entry>();
        entry->run = [task] { (*task)(); };
        entry->when = when;
        Post(entry);
        if (future.wait_for(timeout) != std::future_status::ready && !Withdraw(entry, future, timeout))
        {
            return std::nullopt;
        }
        return future.get();
    }

    // Runs `job` at the next tick of the kind `when` asks for, without waiting for it: from the
    // emulation thread too (an input hook). Dropped when the tick is not installed, or removed first.
    void Queue(std::function<void()> job, When when = When::AnyTick);
    // In a job: the point of the tick running it (a Picture job runs before a present, or paused).
    static Point CurrentPoint();

    // Calls `hook` on the emulation thread after each VI (not while paused), before the queued
    // jobs; nullptr removes it. One hook at a time: the last one set wins. Once this returns, the
    // previous hook may still be finishing a call. The hook must be quick and must not throw.
    void SetViHook(std::function<void()> hook);

    // When the last VI or pause loop tick ran.
    std::chrono::steady_clock::time_point GetLastTickTime() const;
    // Pause loop ticks so far: one more than a value read after a pause request means that
    // emulation sits in the pause loop.
    u64 GetPausedTicks() const { return m_paused_ticks.load(); }

  private:
    struct Entry
    {
        std::function<void()> run;
        When when = When::AnyTick;
        // 0 queued, 1 running, 2 done or dropped
        std::atomic<int> state{0};
    };

    EmuThread() = default;
    bool Install();
    void Uninstall();
    static void Tick(void* context, int point);
    void Post(const std::shared_ptr<Entry>& entry);
    // After a timeout: drops the job if it has not started; if it runs, waits a little more for it.
    template <typename T>
    bool Withdraw(const std::shared_ptr<Entry>& entry, std::future<T>& future, std::chrono::milliseconds timeout)
    {
        int queued = 0;
        if (entry->state.compare_exchange_strong(queued, 2))
        {
            return false;
        }
        return future.wait_for(timeout) == std::future_status::ready;
    }

    std::mutex m_mutex;
    std::deque<std::shared_ptr<Entry>> m_jobs;
    std::shared_ptr<const std::function<void()>> m_vi_hook;
    std::atomic<bool> m_installed{false};
    std::mutex m_users_mutex;
    int m_users = 0;
    std::atomic<std::chrono::steady_clock::rep> m_last_tick{0};
    std::atomic<u64> m_paused_ticks{0};
};
} // namespace Agent

#endif // AGENT_EMUTHREAD_HPP
