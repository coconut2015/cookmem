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
#ifndef COOK_MEM_FORKHANDLER_H
#define COOK_MEM_FORKHANDLER_H

#include <chrono>
#include <mutex>
#include <new>
#include <thread>

#if defined (__unix__) || defined (__APPLE__)
#include <pthread.h>
#endif  // defined (__unix__) || defined (__APPLE__)

#include "sharedlock.h"

namespace cookmem
{

/// @cond INTERNAL
/**
 * Internal use.  Lets a child process use a pool after fork ().
 *
 * The child process only has the thread that called fork (), so a lock of any other
 * thread would stay locked there.  The locks of all pools are therefore taken before
 * fork (), and released in both processes after it.  Then the data that they protect is
 * complete in the child process too.
 */
class ForkHandler
{
#if defined (__unix__) || defined (__APPLE__)
public:
    /**
     * Get all locks of a pool.  It must not wait for long.
     *
     * @return  false if this is not possible now.  Then it holds none.
     */
    typedef bool (*LockFunction) (void* pool);
    /** Release all locks of a pool. */
    typedef void (*UnlockFunction) (void* pool, bool isChild);

    ForkHandler (void* pool, LockFunction lock, UnlockFunction unlock)
    : m_pool (pool),
      m_lock (lock),
      m_unlock (unlock),
      m_prev (nullptr),
      m_next (nullptr)
    {
    }

    ForkHandler (const ForkHandler&) = delete;
    ForkHandler& operator= (const ForkHandler&) = delete;

    /** Prepare the process.  This throws std::bad_alloc if there is no memory. */
    static void
    initialize ()
    {
        // If this throws, the next call tries it again.
        static const bool isRegistered = registerFunctions ();
        (void) isRegistered;
    }

    /** Add the pool, once it can be used. */
    void
    add ()
    {
        Registry& registry = getRegistry ();
        std::lock_guard<SharedLock> lock (registry.lock);
        link (registry);
    }

    /** Remove the pool, before it is destroyed. */
    void
    remove ()
    {
        Registry& registry = getRegistry ();
        std::lock_guard<SharedLock> lock (registry.lock);
        unlink (registry);
    }

private:
    struct Registry
    {
        constexpr Registry ()
        : lock (),
          first (nullptr)
        {
        }

        SharedLock      lock;
        ForkHandler*    first;
    };

    static Registry&
    getRegistry ()
    {
        // It has no destructor, so pools can use it until the process ends.
        static Registry registry;
        return registry;
    }

    void
    link (Registry& registry)
    {
        m_prev = nullptr;
        m_next = registry.first;
        if (m_next != nullptr)
        {
            m_next->m_prev = this;
        }
        registry.first = this;
    }

    void
    unlink (Registry& registry)
    {
        (m_prev != nullptr ? m_prev->m_next : registry.first) = m_next;
        if (m_next != nullptr)
        {
            m_next->m_prev = m_prev;
        }
    }

    static bool
    registerFunctions ()
    {
        if (pthread_atfork (prepare, afterForkInParent, afterForkInChild) != 0)
        {
            throw std::bad_alloc ();
        }
        return true;
    }

    // The registry stays locked during fork ().
    static void
    prepare ()
    {
        Registry& registry = getRegistry ();
        for (;;)
        {
            registry.lock.lock ();
            ForkHandler* handler = registry.first;
            while (handler != nullptr && handler->m_lock (handler->m_pool))
            {
                handler = handler->m_next;
            }
            if (handler == nullptr)
            {
                return;
            }
            // Another thread can have a lock of this pool while it waits for one of
            // another pool, for example in a visitor or in an arena.  Release them all,
            // and get those of this pool first the next time.
            for (ForkHandler* locked = registry.first; locked != handler; locked = locked->m_next)
            {
                locked->m_unlock (locked->m_pool, false);
            }
            handler->unlink (registry);
            handler->link (registry);
            registry.lock.unlock ();
            // This is longer than threads sleep that wait for a lock.
            std::this_thread::sleep_for (std::chrono::milliseconds (1));
        }
    }

    static void
    afterForkInParent () { unlockAll (false); }

    static void
    afterForkInChild () { unlockAll (true); }

    static void
    unlockAll (bool isChild)
    {
        Registry& registry = getRegistry ();
        for (ForkHandler* handler = registry.first; handler != nullptr; handler = handler->m_next)
        {
            handler->m_unlock (handler->m_pool, isChild);
        }
        registry.lock.unlock ();
    }

    void* const             m_pool;
    const LockFunction      m_lock;
    const UnlockFunction    m_unlock;
    ForkHandler*            m_prev;
    ForkHandler*            m_next;

#else   // defined (__unix__) || defined (__APPLE__)
public:
    template<class Lock, class Unlock>
    ForkHandler (void*, Lock, Unlock) { }

    ForkHandler (const ForkHandler&) = delete;
    ForkHandler& operator= (const ForkHandler&) = delete;

    static void
    initialize () { }

    void
    add () { }

    void
    remove () { }
#endif  // defined (__unix__) || defined (__APPLE__)
};

/// @endcond

}   // namespace cookmem

#endif  // COOK_MEM_FORKHANDLER_H
