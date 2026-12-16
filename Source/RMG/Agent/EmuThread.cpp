/*
 * Rosalie's Mupen GUI - https://github.com/Rosalie241/RMG
 *  Copyright (C) 2026 iChris4
 *
 *  This program is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License version 3.
 *  You should have received a copy of the GNU General Public License
 *  along with this program. If not, see <https://www.gnu.org/licenses/>.
 */
#include "EmuThread.hpp"
#include "LogBuffer.hpp"

#include <RMG-Core/Agent.hpp>

#include <exception>
#include <vector>

namespace Agent
{
EmuThread& EmuThread::Get()
{
    static EmuThread thread;
    return thread;
}

bool EmuThread::Acquire()
{
    std::lock_guard lock(m_users_mutex);
    if (m_users == 0 && !Install())
    {
        return false;
    }
    m_users++;
    return true;
}

void EmuThread::Release()
{
    std::lock_guard lock(m_users_mutex);
    if (m_users == 0)
    {
        return;
    }
    if (--m_users == 0)
    {
        Uninstall();
    }
}

bool EmuThread::Install()
{
    if (m_installed.load())
    {
        return true;
    }
    if (!CoreAgentSetTick(&EmuThread::Tick, this))
    {
        return false;
    }
    m_installed.store(true);
    return true;
}

void EmuThread::Uninstall()
{
    if (!m_installed.exchange(false))
    {
        return;
    }
    // once this returns, the core calls the tick no more
    CoreAgentSetTick(nullptr, nullptr);

    std::lock_guard lock(m_mutex);
    for (const std::shared_ptr<Entry>& entry : m_jobs)
    {
        entry->state.store(2);
    }
    m_jobs.clear();
    m_vi_hook.reset();
}

void EmuThread::SetViHook(std::function<void()> hook)
{
    std::lock_guard lock(m_mutex);
    if (hook)
    {
        m_vi_hook = std::make_shared<const std::function<void()>>(std::move(hook));
    }
    else
    {
        m_vi_hook.reset();
    }
}

std::chrono::steady_clock::time_point EmuThread::GetLastTickTime() const
{
    return std::chrono::steady_clock::time_point(std::chrono::steady_clock::duration(m_last_tick.load()));
}

namespace
{
// the point of the tick running on this thread
thread_local EmuThread::Point t_point = EmuThread::Point::AfterVI;
} // namespace

EmuThread::Point EmuThread::CurrentPoint()
{
    return t_point;
}

void EmuThread::Queue(std::function<void()> job, When when)
{
    if (!m_installed.load())
    {
        return;
    }
    auto entry = std::make_shared<Entry>();
    entry->run = std::move(job);
    entry->when = when;
    Post(entry);
}

void EmuThread::Post(const std::shared_ptr<Entry>& entry)
{
    std::lock_guard lock(m_mutex);
    m_jobs.push_back(entry);
}

void EmuThread::Tick(void* context, int point)
{
    EmuThread* thread = static_cast<EmuThread*>(context);
    const Point where = static_cast<Point>(point);
    t_point = where;
    if (where != Point::BeforeSwap)
    {
        thread->m_last_tick.store(std::chrono::steady_clock::now().time_since_epoch().count());
    }
    if (where == Point::Paused)
    {
        thread->m_paused_ticks.fetch_add(1);
    }

    if (where == Point::AfterVI)
    {
        std::shared_ptr<const std::function<void()>> hook;
        {
            std::lock_guard lock(thread->m_mutex);
            hook = thread->m_vi_hook;
        }
        if (hook)
        {
            try
            {
                (*hook)();
            }
            catch (...)
            {
                LogBuffer::Get().AddServerLine("emulation thread VI hook failed");
            }
        }
    }

    // before a present only the jobs that read the picture, after a VI the others
    std::vector<std::shared_ptr<Entry>> jobs;
    {
        std::lock_guard lock(thread->m_mutex);
        if (thread->m_jobs.empty())
        {
            return;
        }
        for (auto it = thread->m_jobs.begin(); it != thread->m_jobs.end();)
        {
            const bool picture = (*it)->when == When::Picture;
            if (where == Point::Paused || where == Point::AtBreak || (where == Point::BeforeSwap) == picture)
            {
                jobs.push_back(*it);
                it = thread->m_jobs.erase(it);
            }
            else
            {
                ++it;
            }
        }
    }

    for (const std::shared_ptr<Entry>& entry : jobs)
    {
        int queued = 0;
        if (!entry->state.compare_exchange_strong(queued, 1))
        {
            continue; // dropped
        }
        // nothing may unwind into the core
        try
        {
            entry->run();
        }
        catch (const std::exception& e)
        {
            LogBuffer::Get().AddServerLine(std::string("emulation thread job failed: ") + e.what());
        }
        catch (...)
        {
            LogBuffer::Get().AddServerLine("emulation thread job failed");
        }
        entry->state.store(2);
    }
}
} // namespace Agent
