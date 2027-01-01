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
#ifndef COOK_MEM_GENERALLOGGER_H
#define COOK_MEM_GENERALLOGGER_H

#include <atomic>
#include <cstddef>

#include "logger.h"

namespace cookmem
{

/**
 * A StatsLogger for a GeneralMemContext that is used by several threads at the same
 * time.  It has the flag LOGGER_THREAD_SAFE, so threads do not wait for each other.
 *
 * Each thread has its own counters, which getStats () adds up.  If more than 64
 * threads use memory contexts, some of them share counters, which is slower but still
 * correct.  The logger needs about 13 KB for them.
 *
 * All numbers are exact while no other thread uses the context, except for the peak
 * number of allocated bytes, which can be off by up to 16 KB for each thread.  For the
 * peak, memory counts as allocated until its deallocation was logged completely.  While
 * other threads use the context, the numbers may not be from exactly the same moment,
 * and the current and the peak number of bytes can be too large.
 *
 * As with StatsLogger, a subclass that overrides logGetSegment () or logFreeSegment ()
 * must pass every call on.  It also needs its own LoggerTraits.
 *
 * This class implements the interface of MemLogger without explicitly inheriting from
 * it.
 */
class GeneralStatsLogger
{
public:
    GeneralStatsLogger ()
    : m_segmentStats (),
      m_counters (),
      m_current ()
    {
    }

    GeneralStatsLogger (const GeneralStatsLogger&) = delete;
    GeneralStatsLogger& operator= (const GeneralStatsLogger&) = delete;

    /** @copydoc MemLogger::logTrimEmptySegments */
    void
    logTrimEmptySegments () { m_segmentStats.logTrimEmptySegments (); }

    /** @copydoc MemLogger::logGetSegment */
    void
    logGetSegment (void* segment, std::size_t segmentSize) { m_segmentStats.logGetSegment (segment, segmentSize); }

    /** @copydoc MemLogger::logFreeSegment */
    void
    logFreeSegment (void* segment, std::size_t segmentSize)
    {
        m_segmentStats.logFreeSegment (segment, segmentSize);
        if (segment != nullptr &&
            m_segmentStats.getStats ().getCurrentSegments () == 0)
        {
            releaseAllocations ();
        }
    }

    /** @copydoc MemLogger::logAllocation */
    void
    logAllocation (void* userPtr, std::size_t userSize, MemAllocType_et allocType)
    {
        if (userPtr != nullptr)
        {
            Counters& counters = getCounters ();
            counters.numAllocations[allocType].fetch_add (1, std::memory_order_relaxed);
            addAllocated (counters, userSize);
        }
    }

    /** @copydoc MemLogger::logReallocation */
    void
    logReallocation (void* userPtr, std::size_t oldUserSize, std::size_t newUserSize)
    {
        if (userPtr == nullptr)
        {
            return;
        }
        if (newUserSize > oldUserSize)
        {
            addAllocated (getCounters (), newUserSize - oldUserSize);
        }
        else
        {
            addDeallocated (getCounters (), oldUserSize - newUserSize);
        }
    }

    /** @copydoc MemLogger::logDeallocation */
    void
    logDeallocation (void* userPtr, std::size_t userSize)
    {
        if (userPtr != nullptr)
        {
            Counters& counters = getCounters ();
            counters.numDeallocations.fetch_add (1, std::memory_order_release);
            addDeallocated (counters, userSize);
        }
    }

    /** @copydoc NoActionMemLogger::logError */
    void
    logError (void*,
              MemError_et error,
              const char* message,
              const char* file = __FILE__,
              int line = __LINE__)
    {
        throw Exception (error, message, file, line);
    }

    /**
     * Get the statistics.  Use GeneralMemContext::forEachLogger () to call this.
     *
     * @return  a copy of the statistics gathered so far by all threads.
     */
    MemStatistics
    getStats () const
    {
        MemStatistics stats = m_segmentStats.getStats ();
        std::size_t numDeallocations = 0;
        std::size_t totalDeallocated = 0;
        // Memory is logged as allocated before it is logged as freed.  In this order,
        // there are never more deallocations than allocations.
        for (const Counters& counters : m_counters)
        {
            numDeallocations += counters.numDeallocations.load (std::memory_order_acquire);
            totalDeallocated += counters.totalDeallocated.load (std::memory_order_acquire);
        }
        std::size_t numAllocations = 0;
        std::size_t totalAllocated = 0;
        for (unsigned int type = 0; type < MEM_ALLOC_COUNT; ++type)
        {
            std::size_t count = 0;
            for (const Counters& counters : m_counters)
            {
                count += counters.numAllocations[type].load (std::memory_order_relaxed);
            }
            stats.setNumAllocations (static_cast<MemAllocType_et> (type), count);
            numAllocations += count;
        }
        for (const Counters& counters : m_counters)
        {
            totalAllocated += counters.totalAllocated.load (std::memory_order_relaxed);
        }
        const std::size_t current = totalAllocated - totalDeallocated;
        const std::size_t peak = m_current.peak.load (std::memory_order_relaxed);
        stats.setNumAllocations (numAllocations);
        stats.setNumDeallocations (numDeallocations);
        stats.setTotalAllocated (totalAllocated);
        stats.setTotalDeallocated (totalDeallocated);
        stats.setCurrentAllocated (current);
        stats.setPeakAllocated (peak < current ? current : peak);
        return stats;
    }

private:
    typedef std::atomic<std::size_t>    Counter;

    static const unsigned int   NUM_COUNTERS = 64;
    /** At least the size of a cache line, or of two that are fetched together. */
    static const std::size_t    CACHE_LINE = 128;
    /** m_current.size is updated each time a total passes a multiple of this. */
    static const std::size_t    STEP = 16384;

    /** The counters of a thread.  The padding keeps them apart from other data. */
    struct Counters
    {
        char        padding[CACHE_LINE];
        Counter     numAllocations[MEM_ALLOC_COUNT];
        Counter     totalAllocated;
        Counter     numDeallocations;
        Counter     totalDeallocated;

        Counters ()
        : numAllocations {},
          totalAllocated (0),
          numDeallocations (0),
          totalDeallocated (0)
        {
        }
    };

    /** About the number of allocated bytes, and its peak. */
    struct Current
    {
        char        padding1[CACHE_LINE];
        Counter     size;
        Counter     peak;
        char        padding2[CACHE_LINE];

        Current ()
        : size (0),
          peak (0)
        {
        }
    };

    Counters&
    getCounters ()
    {
        static std::atomic<unsigned int> numThreads (0);
        // 0 is no number yet.
        static thread_local unsigned int number = 0;
        if (number == 0)
        {
            number = numThreads.fetch_add (1, std::memory_order_relaxed) % NUM_COUNTERS + 1;
        }
        return m_counters[number - 1];
    }

    static std::size_t
    roundDown (std::size_t size) { return size & ~(STEP - 1); }

    void
    addAllocated (Counters& counters, std::size_t size)
    {
        const std::size_t total = counters.totalAllocated.fetch_add (size, std::memory_order_relaxed);
        const std::size_t change = roundDown (total + size) - roundDown (total);
        if (change != 0)
        {
            updatePeak (m_current.size.fetch_add (change, std::memory_order_relaxed) + change);
        }
    }

    void
    addDeallocated (Counters& counters, std::size_t size)
    {
        // See getStats () for the memory order.
        const std::size_t total = counters.totalDeallocated.fetch_add (size, std::memory_order_release);
        const std::size_t change = roundDown (total + size) - roundDown (total);
        if (change != 0)
        {
            m_current.size.fetch_sub (change, std::memory_order_relaxed);
        }
    }

    void
    updatePeak (std::size_t current)
    {
        // What is not in m_current.size yet can make it slightly negative.
        if (current > ~static_cast<std::size_t> (0) - 2 * NUM_COUNTERS * STEP)
        {
            return;
        }
        std::size_t peak = m_current.peak.load (std::memory_order_relaxed);
        while (peak < current &&
               !m_current.peak.compare_exchange_weak (peak, current, std::memory_order_relaxed))
        {
        }
    }

    /**
     * Count what is still allocated as freed.  releaseAll () and destroying a context
     * free the segments without logging this.
     *
     * Without segments, no thread can log an allocation or deallocation now: a new
     * segment is logged before memory in it, and the context does not do this at the
     * same time.
     */
    void
    releaseAllocations ()
    {
        const MemStatistics stats = getStats ();
        updatePeak (stats.getCurrentAllocated ());
        Counters& own = getCounters ();
        own.numDeallocations.fetch_add (stats.getNumAllocations () - stats.getNumDeallocations (), std::memory_order_release);
        own.totalDeallocated.fetch_add (stats.getCurrentAllocated (), std::memory_order_release);
        std::size_t current = 0;
        for (const Counters& counters : m_counters)
        {
            current += roundDown (counters.totalAllocated.load (std::memory_order_relaxed)) -
                       roundDown (counters.totalDeallocated.load (std::memory_order_relaxed));
        }
        m_current.size.store (current, std::memory_order_relaxed);
    }

    /** Only for segments and trimming, which are logged by one thread at a time. */
    StatsLogger     m_segmentStats;
    Counters        m_counters[NUM_COUNTERS];
    Current         m_current;
};

/** Several threads can use a GeneralStatsLogger at the same time. */
template<>
struct LoggerTraits<GeneralStatsLogger>
{
    /** A combination of LoggerFlags. */
    static const unsigned int flags = LOGGER_THREAD_SAFE;
};

}   // namespace cookmem

#endif  // COOK_MEM_GENERALLOGGER_H
