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
#include <thread>

namespace cookmem
{

/// @cond INTERNAL
/**
 * Internal use.  A lock for data that is only used for a short time.
 *
 * All operations are sequentially consistent, which std::mutex does not promise.
 */
class SharedLock
{
public:
    SharedLock ()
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

private:
    std::atomic<bool>   m_locked;
};

/// @endcond

}   // namespace cookmem

#endif  // COOK_MEM_SHAREDLOCK_H
