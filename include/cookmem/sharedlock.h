/*
 * Copyright (c) 2026 Heng Yuan
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *     http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */
#ifndef COOK_MEM_SHAREDLOCK_H
#define COOK_MEM_SHAREDLOCK_H

#include <atomic>
#include <chrono>
#include <mutex>
#include <new>
#include <thread>

namespace cookmem
{

/// @cond INTERNAL
/**
 * Internal use.  Try to get a lock for about 10 ms, such as before fork ().  See
 * ForkHandler.
 *
 * @param   tryLock
 *          called as tryLock (), and returns whether it got the lock.
 */
template<class TryLock>
inline bool
tryLockForShortTime (TryLock tryLock)
{
    if (tryLock ())
    {
        return true;
    }
    // Not a number of tries, since yield () can take milliseconds if other threads use
    // all processors.
    typedef std::chrono::steady_clock Clock;
    const Clock::time_point end = Clock::now () + std::chrono::milliseconds (10);
    for (unsigned int i = 0; Clock::now () < end; ++i)
    {
        if (tryLock ())
        {
            return true;
        }
        if (i < 1000)
        {
            std::this_thread::yield ();
        }
        else
        {
            std::this_thread::sleep_for (std::chrono::microseconds (100));
        }
    }
    return false;
}

/**
 * Internal use.  A lock for data that is only used for a short time.
 *
 * All operations are sequentially consistent, which std::mutex does not promise.
 */
class SharedLock
{
public:
    constexpr SharedLock ()
    : m_locked (false)
    {
    }

    SharedLock (const SharedLock&) = delete;
    SharedLock& operator= (const SharedLock&) = delete;

    bool
    tryLock ()
    {
        // Reading it first avoids taking the cache line from the other thread.
        return !m_locked.load (std::memory_order_seq_cst) &&
               !m_locked.exchange (true, std::memory_order_seq_cst);
    }

    void
    lock ()
    {
        for (unsigned int i = 0; !tryLock (); ++i)
        {
            // It is usually locked for less than a microsecond.  Getting a segment from
            // the arena can take much longer.
            if (i < 1000)
            {
                std::this_thread::yield ();
            }
            else
            {
                std::this_thread::sleep_for (std::chrono::microseconds (100));
            }
        }
    }

    void
    unlock () { m_locked.store (false, std::memory_order_seq_cst); }

    bool
    lockForFork () { return tryLockForShortTime ([this] { return tryLock (); }); }

    void
    unlockAfterFork (bool) { unlock (); }

private:
    std::atomic<bool>   m_locked;
};

/**
 * Internal use.  A mutex that can stay locked while a function of the user runs.  If this
 * function calls fork (), the thread already has the mutex, and keeps it.
 */
class OwnedLock
{
public:
    OwnedLock ()
    : m_mutex (),
      m_owner (std::thread::id ()),
      m_isForkWaiting (false),
      m_isOwnedByFork (false)
    {
    }

    OwnedLock (const OwnedLock&) = delete;
    OwnedLock& operator= (const OwnedLock&) = delete;

    void
    lock ()
    {
        // A thread that locks it again and again would leave no time for fork ().  This
        // ends after about 10 ms, so the thread can already have other locks.
        while (m_isForkWaiting.load (std::memory_order_relaxed))
        {
            std::this_thread::sleep_for (std::chrono::microseconds (100));
        }
        m_mutex.lock ();
        m_owner.store (std::this_thread::get_id (), std::memory_order_relaxed);
    }

    void
    unlock ()
    {
        m_owner.store (std::thread::id (), std::memory_order_relaxed);
        m_mutex.unlock ();
    }

    bool
    lockForFork ()
    {
        // No other thread can store the id of this one.
        if (m_owner.load (std::memory_order_relaxed) == std::this_thread::get_id ())
        {
            return true;
        }
        m_isForkWaiting.store (true, std::memory_order_relaxed);
        const bool isLocked = tryLockForShortTime ([this] { return m_mutex.try_lock (); });
        m_isForkWaiting.store (false, std::memory_order_relaxed);
        if (isLocked)
        {
            m_isOwnedByFork = true;
        }
        return isLocked;
    }

    void
    unlockAfterFork (bool isChild)
    {
        const bool isOwnedByFork = m_isOwnedByFork;
        m_isOwnedByFork = false;
        if (isChild)
        {
            // Threads that wait for it do not exist here.  Unlocking it could give it to
            // one of them, so this replaces it.
            new (&m_mutex) std::mutex ();
            if (!isOwnedByFork)
            {
                // The function that called fork () still needs it.
                m_mutex.lock ();
            }
        }
        else if (isOwnedByFork)
        {
            m_mutex.unlock ();
        }
    }

private:
    std::mutex                      m_mutex;
    std::atomic<std::thread::id>    m_owner;
    std::atomic<bool>               m_isForkWaiting;
    /** Only used by the thread that has the lock. */
    bool                            m_isOwnedByFork;
};

/// @endcond

}   // namespace cookmem

#endif  // COOK_MEM_SHAREDLOCK_H
