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
#ifndef COOK_MEM_FOOTPRINTARENA_H
#define COOK_MEM_FOOTPRINTARENA_H

#include <atomic>
#include <cstddef>
#include <mutex>
#include <type_traits>

#include "arena.h"
#include "sharedlock.h"

namespace cookmem
{

/// @cond INTERNAL
/** Internal use.  The lock for an arena that is thread-safe, which does nothing. */
struct NoMutex
{
    void
    lock () { }

    void
    unlock () { }

    bool
    lockForFork () { return true; }

    void
    unlockAfterFork (bool) { }
};

/**
 * Internal use.  Counts the segments that all threads get from the arena of a
 * GeneralMemPool, and applies the footprint limit to them together.  It has a lock for
 * the arena, unless the arena has the flag ARENA_THREAD_SAFE.
 */
template<class Arena>
class FootprintArena
{
    typedef typename std::conditional<(ArenaTraits<Arena>::flags & ARENA_THREAD_SAFE) != 0,
                                      NoMutex, OwnedLock>::type    Mutex;
    typedef std::lock_guard<Mutex>  Lock;

public:
    explicit FootprintArena (Arena& arena)
    : m_arena (arena),
      m_mutex (),
      m_limit (0),
      m_reserved (0),
      m_footprint (0),
      m_maxFootprint (0)
    {
    }

    void*
    getSegment (std::size_t& size)
    {
        // Reserve the size before asking the arena, so that threads that do this
        // at the same time cannot exceed the limit together.
        const std::size_t requestedSize = size;
        if (!reserve (requestedSize))
        {
            return nullptr;
        }
        std::size_t segSize = requestedSize;
        void* ptr;
        {
            Lock lock (m_mutex);
            ptr = m_arena.getSegment (segSize);
        }
        if (ptr == nullptr)
        {
            unreserve (requestedSize);
            return nullptr;
        }
        // The arena can return a larger segment.
        if (segSize > requestedSize &&
            !reserve (segSize - requestedSize))
        {
            {
                Lock lock (m_mutex);
                m_arena.freeSegment (ptr, segSize);
            }
            unreserve (requestedSize);
            return nullptr;
        }
        addFootprint (segSize);
        size = segSize;
        return ptr;
    }

    bool
    freeSegment (void* ptr, std::size_t size)
    {
        m_footprint.fetch_sub (size, std::memory_order_relaxed);
        bool error;
        {
            Lock lock (m_mutex);
            error = m_arena.freeSegment (ptr, size);
        }
        unreserve (size);
        return error;
    }

    void*
    resizeSegment (void* ptr, std::size_t oldSize, std::size_t newSize)
    {
        if (!reserve (newSize - oldSize))
        {
            return nullptr;
        }
        void* newPtr;
        {
            Lock lock (m_mutex);
            newPtr = m_arena.resizeSegment (ptr, oldSize, newSize);
        }
        if (newPtr == nullptr)
        {
            unreserve (newSize - oldSize);
            return nullptr;
        }
        addFootprint (newSize - oldSize);
        return newPtr;
    }

    void
    releaseAll ()
    {
        Lock lock (m_mutex);
        m_arena.releaseAll ();
    }

    void
    setLimit (std::size_t limit) { m_limit.store (limit, std::memory_order_relaxed); }

    std::size_t
    getLimit () const { return m_limit.load (std::memory_order_relaxed); }

    std::size_t
    getFootprint () const { return m_footprint.load (std::memory_order_relaxed); }

    std::size_t
    getMaxFootprint () const
    {
        // Another thread may have only updated the footprint so far.
        const std::size_t footprint = getFootprint ();
        const std::size_t maxFootprint = m_maxFootprint.load (std::memory_order_relaxed);
        return footprint > maxFootprint ? footprint : maxFootprint;
    }

    /** Get the lock before fork ().  See ForkHandler. */
    bool
    lockForFork () { return m_mutex.lockForFork (); }

    void
    unlockAfterFork (bool isChild)
    {
        if (isChild)
        {
            // The child process has no threads that are asking the arena for memory.
            m_reserved.store (getFootprint (), std::memory_order_relaxed);
        }
        m_mutex.unlockAfterFork (isChild);
    }

private:
    bool
    reserve (std::size_t size)
    {
        const std::size_t limit = getLimit ();
        std::size_t reserved = m_reserved.load (std::memory_order_relaxed);
        do
        {
            if (limit != 0 &&
                (reserved >= limit || size > limit - reserved))
            {
                return false;
            }
        }
        while (!m_reserved.compare_exchange_weak (reserved, reserved + size, std::memory_order_relaxed));
        return true;
    }

    void
    unreserve (std::size_t size) { m_reserved.fetch_sub (size, std::memory_order_relaxed); }

    void
    addFootprint (std::size_t size)
    {
        const std::size_t footprint = m_footprint.fetch_add (size, std::memory_order_relaxed) + size;
        std::size_t maxFootprint = m_maxFootprint.load (std::memory_order_relaxed);
        while (footprint > maxFootprint &&
               !m_maxFootprint.compare_exchange_weak (maxFootprint, footprint, std::memory_order_relaxed))
        {
        }
    }

    Arena&                      m_arena;
    Mutex                       m_mutex;
    std::atomic<std::size_t>    m_limit;
    // The footprint, and the sizes that threads are asking the arena for.
    std::atomic<std::size_t>    m_reserved;
    std::atomic<std::size_t>    m_footprint;
    std::atomic<std::size_t>    m_maxFootprint;
};

/** Internal use. */
template<class Arena>
struct ArenaTraits<FootprintArena<Arena>>
{
    /** A combination of ArenaFlags. */
    static const unsigned int flags = ArenaTraits<Arena>::flags;
};

/// @endcond

}   // namespace cookmem

#endif  // COOK_MEM_FOOTPRINTARENA_H
