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
#include <cookmem_mt.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <thread>
#include <vector>

#include "unittest.h"

typedef cookmem::GeneralStatsLogger                                         Logger;
typedef cookmem::SimpleGeneralMemContext<cookmem::MmapArena, Logger>        Context;

template class cookmem::GeneralMemContext<cookmem::MmapArena, Logger>;

static const std::size_t    STEP = 16384;

struct StatsVisitor
{
    cookmem::MemStatistics& stats;

    template<class AnyLogger>
    void
    operator() (const AnyLogger& logger) const { stats = logger.getStats (); }
};

template<class MemCtx>
static cookmem::MemStatistics
getStats (MemCtx& context)
{
    cookmem::MemStatistics stats;
    context.forEachLogger (StatsVisitor { stats });
    return stats;
}

static void
runThreads (int numThreads, const std::function<void (int)>& function)
{
    std::vector<std::thread> threads;
    for (int t = 0; t < numThreads; ++t)
    {
        threads.emplace_back (function, t);
    }
    for (std::thread& thread : threads)
    {
        thread.join ();
    }
}

/** Check the numbers against the memory in use, while no other thread uses the context. */
static void
checkStats (Context& context)
{
    std::size_t used = 0;
    const std::size_t count = context.forEachAllocation ([&] (void*, std::size_t size) { used += size; });
    const cookmem::MemStatistics stats = getStats (context);
    ASSERT_EQ (count, stats.getNumAllocations () - stats.getNumDeallocations ());
    ASSERT_EQ (used, stats.getCurrentAllocated ());
    ASSERT_EQ (used, stats.getTotalAllocated () - stats.getTotalDeallocated ());
    ASSERT_EQ (context.getFootprint (), stats.getCurrentSegmentSize ());
    ASSERT_EQ (true, stats.getPeakAllocated () >= used);
    std::size_t numByType = 0;
    for (unsigned int type = 0; type < cookmem::MEM_ALLOC_COUNT; ++type)
    {
        numByType += stats.getNumAllocations (static_cast<cookmem::MemAllocType_et> (type));
    }
    ASSERT_EQ (stats.getNumAllocations (), numByType);
}

/** Use memory in all ways, and keep some of it. */
template<class MemCtx>
static void
useMemory (MemCtx& context)
{
    void* slots[50] = { };
    for (int i = 0; i < 5000; ++i)
    {
        void*& slot = slots[i * 7 % 50];
        context.deallocate (slot);
        slot = context.allocate (static_cast<std::size_t> (i * 131 % 40000));
        if (i % 3 == 0)
        {
            slot = context.reallocate (slot, static_cast<std::size_t> (i * 577 % 90000));
        }
        if (i % 500 == 0)
        {
            slot = context.reallocate (slot, 5000000);
            slot = context.reallocate (slot, 7000000);
            context.resizeInPlace (slot, 100);
        }
    }
    context.deallocate (nullptr);
    context.callocate (~static_cast<std::size_t> (0), 2);
}

/** Passes all events to both loggers. */
class BothLoggers : public cookmem::NoActionMemLogger
{
public:
    Logger                  general;
    cookmem::StatsLogger    expected;

    void
    logTrimEmptySegments ()
    {
        general.logTrimEmptySegments ();
        expected.logTrimEmptySegments ();
    }

    void
    logGetSegment (void* segment, std::size_t size)
    {
        general.logGetSegment (segment, size);
        expected.logGetSegment (segment, size);
    }

    void
    logFreeSegment (void* segment, std::size_t size)
    {
        general.logFreeSegment (segment, size);
        expected.logFreeSegment (segment, size);
    }

    void
    logAllocation (void* ptr, std::size_t size, cookmem::MemAllocType_et type)
    {
        general.logAllocation (ptr, size, type);
        expected.logAllocation (ptr, size, type);
    }

    void
    logReallocation (void* ptr, std::size_t oldSize, std::size_t newSize)
    {
        general.logReallocation (ptr, oldSize, newSize);
        expected.logReallocation (ptr, oldSize, newSize);
    }

    void
    logDeallocation (void* ptr, std::size_t size)
    {
        general.logDeallocation (ptr, size);
        expected.logDeallocation (ptr, size);
    }
};

/** Check that the numbers are those of StatsLogger for the same events. */
static void
compareStats (const BothLoggers& loggers)
{
    const cookmem::MemStatistics stats = loggers.general.getStats ();
    const cookmem::MemStatistics& expected = loggers.expected.getStats ();
    ASSERT_EQ (expected.getNumAllocations (), stats.getNumAllocations ());
    ASSERT_EQ (expected.getNumDeallocations (), stats.getNumDeallocations ());
    ASSERT_EQ (expected.getTotalAllocated (), stats.getTotalAllocated ());
    ASSERT_EQ (expected.getTotalDeallocated (), stats.getTotalDeallocated ());
    ASSERT_EQ (expected.getCurrentAllocated (), stats.getCurrentAllocated ());
    ASSERT_EQ (true, stats.getPeakAllocated () + STEP > expected.getPeakAllocated ());
    ASSERT_EQ (true, stats.getPeakAllocated () < expected.getPeakAllocated () + STEP);
    ASSERT_EQ (expected.getNumGetSegments (), stats.getNumGetSegments ());
    ASSERT_EQ (expected.getNumFreeSegments (), stats.getNumFreeSegments ());
    ASSERT_EQ (expected.getCurrentSegmentSize (), stats.getCurrentSegmentSize ());
    ASSERT_EQ (expected.getPeakSegmentSize (), stats.getPeakSegmentSize ());
    ASSERT_EQ (expected.getNumTrimEmptySegments (), stats.getNumTrimEmptySegments ());
    for (unsigned int i = 0; i < cookmem::MEM_ALLOC_COUNT; ++i)
    {
        const cookmem::MemAllocType_et type = static_cast<cookmem::MemAllocType_et> (i);
        ASSERT_EQ (expected.getNumAllocations (type), stats.getNumAllocations (type));
    }
}

/** With one thread, the numbers are those of StatsLogger. */
static int
test1 ()
{
    cookmem::SimpleGeneralMemContext<cookmem::MmapArena, BothLoggers> both;
    Context context;
    for (int i = 0; i < 3; ++i)
    {
        useMemory (both);
        both.forEachLogger (compareStats);
        both.releaseEmptySegments ();
        both.forEachLogger (compareStats);
        // This frees the rest without logging each allocation.
        both.releaseAll ();
        both.forEachLogger (compareStats);
        both.forEachLogger ([] (const BothLoggers& loggers)
        {
            ASSERT_EQ ((std::size_t) 0, loggers.general.getStats ().getCurrentAllocated ());
        });

        useMemory (context);
        checkStats (context);
        context.releaseAll ();
        checkStats (context);
        ASSERT_EQ ((std::size_t) 0, getStats (context).getCurrentAllocated ());
    }
    return 0;
}

/** Threads free the memory of each other, and more threads than sets of counters. */
static int
test2 ()
{
    Context context;
    std::atomic<void*> slots[16];
    for (std::atomic<void*>& slot : slots)
    {
        slot = nullptr;
    }
    std::atomic<bool> isDone (false);
    std::atomic<int> numWrong (0);
    std::thread reader ([&]
    {
        while (!isDone)
        {
            const cookmem::MemStatistics stats = getStats (context);
            if (stats.getNumDeallocations () > stats.getNumAllocations () ||
                stats.getTotalDeallocated () > stats.getTotalAllocated ())
            {
                ++numWrong;
            }
        }
    });
    runThreads (80, [&] (int t)
    {
        for (int i = 0; i < 1000; ++i)
        {
            void* ptr = context.allocate (static_cast<std::size_t> ((i * 131 + t) % 50000));
            if (i % 4 == 0)
            {
                ptr = context.reallocate (ptr, static_cast<std::size_t> ((i * 577 + t) % 100000));
            }
            context.deallocate (slots[(i * 7 + t) % 16].exchange (ptr));
        }
    });
    isDone = true;
    reader.join ();
    ASSERT_EQ (0, numWrong.load ());
    checkStats (context);
    return 0;
}

/** The peak is that of all threads together. */
static int
test3 ()
{
    const int numThreads = 8;
    const std::size_t numBlocks = 2000;
    Context context;
    std::vector<std::vector<void*>> blocks (numThreads);
    runThreads (numThreads, [&] (int t)
    {
        for (std::size_t i = 0; i < numBlocks; ++i)
        {
            blocks[t].push_back (context.allocate (1024));
        }
    });
    const std::size_t peak = getStats (context).getCurrentAllocated ();
    ASSERT_EQ (true, peak >= numThreads * numBlocks * 1024);
    // The memory of each thread is freed by another one.
    runThreads (numThreads, [&] (int t)
    {
        for (void* ptr : blocks[(t + 1) % numThreads])
        {
            context.deallocate (ptr);
        }
    });
    checkStats (context);
    ASSERT_EQ ((std::size_t) 0, getStats (context).getCurrentAllocated ());
    // Up to 16 threads were used, and a smaller amount does not change the peak.
    context.deallocate (context.allocate (1000000));
    const std::size_t result = getStats (context).getPeakAllocated ();
    ASSERT_EQ (true, result + 2 * numThreads * STEP > peak);
    ASSERT_EQ (true, result < peak + 2 * numThreads * STEP);
    return 0;
}

/** Threads get and free the only segment again and again. */
static int
test4 ()
{
    Context context;
    runThreads (4, [&] (int)
    {
        for (int i = 0; i < 2000; ++i)
        {
            // It has a segment of its own.
            void* ptr = context.allocate (40000000);
            ASSERT_NE (nullptr, ptr);
            context.deallocate (ptr);
        }
    });
    checkStats (context);
    const cookmem::MemStatistics stats = getStats (context);
    ASSERT_EQ ((std::size_t) 8000, stats.getNumAllocations ());
    ASSERT_EQ ((std::size_t) 8000, stats.getNumDeallocations ());
    ASSERT_EQ (true, stats.getPeakAllocated () >= 40000000);
    ASSERT_EQ (true, stats.getPeakAllocated () < 200000000);
    return 0;
}

/** Without memory, nothing is counted, and errors are thrown. */
static int
test5 ()
{
    Logger logger;
    logger.logGetSegment (nullptr, 100);
    logger.logFreeSegment (nullptr, 100);
    logger.logAllocation (nullptr, 100, cookmem::MEM_ALLOC_BIG);
    logger.logReallocation (nullptr, 100, 200);
    logger.logDeallocation (nullptr, 100);
    ASSERT_EQ ((std::size_t) 0, logger.getStats ().getNumAllocations ());
    ASSERT_EQ ((std::size_t) 0, logger.getStats ().getNumDeallocations ());
    ASSERT_EQ ((std::size_t) 0, logger.getStats ().getTotalAllocated ());
    ASSERT_EQ ((std::size_t) 0, logger.getStats ().getNumGetSegments ());
    ASSERT_EQ ((std::size_t) 0, logger.getStats ().getNumFreeSegments ());

    Context context;
    void* ptr = context.allocate (100);
    context.deallocate (ptr);
    bool isReported = false;
    try
    {
        context.deallocate (ptr);
    }
    catch (const cookmem::Exception& e)
    {
        isReported = e.getError () == cookmem::MEM_ERROR_DOUBLE_FREE;
    }
    ASSERT_EQ (true, isReported);
    // The error did not leave a lock behind.
    checkStats (context);
    return 0;
}

/** Releasing memory without logging each allocation does not make the peak less exact. */
static int
test7 ()
{
    // Each thread has other counters.
    runThreads (2, [] (int)
    {
        Logger logger;
        char segment;
        const std::size_t size = STEP - 16;
        logger.logGetSegment (&segment, 100000);
        logger.logAllocation (&segment, size, cookmem::MEM_ALLOC_SMALL);
        logger.logFreeSegment (&segment, 100000);
        ASSERT_EQ ((std::size_t) 0, logger.getStats ().getCurrentAllocated ());
        logger.logGetSegment (&segment, 100000);
        logger.logAllocation (&segment, size, cookmem::MEM_ALLOC_SMALL);
        logger.logDeallocation (&segment, size);
        logger.logAllocation (&segment, 2 * STEP + 32, cookmem::MEM_ALLOC_SMALL);
        ASSERT_EQ (2 * STEP + 32, logger.getStats ().getCurrentAllocated ());
        ASSERT_EQ (true, logger.getStats ().getPeakAllocated () < 3 * STEP + 32);

        // A very large size is not taken for a negative one.
        const std::size_t large = ~static_cast<std::size_t> (0) - 200 * STEP;
        logger.logDeallocation (&segment, 2 * STEP + 32);
        logger.logAllocation (&segment, large, cookmem::MEM_ALLOC_SMALL);
        logger.logDeallocation (&segment, large);
        ASSERT_EQ (true, logger.getStats ().getPeakAllocated () > large - STEP);
    });
    return 0;
}

/** The peak includes sizes that are too small to update the shared counter. */
static int
test9 ()
{
    char segment[5];
    {
        Logger logger;
        logger.logGetSegment (segment, 100000);
        logger.logAllocation (segment, 100, cookmem::MEM_ALLOC_SMALL);
        ASSERT_EQ ((std::size_t) 100, logger.getStats ().getPeakAllocated ());
        // Also after it was released without logging each allocation.
        logger.logFreeSegment (segment, 100000);
        ASSERT_EQ ((std::size_t) 0, logger.getStats ().getCurrentAllocated ());
        ASSERT_EQ ((std::size_t) 100, logger.getStats ().getPeakAllocated ());
    }

    // One thread frees what several others allocated.  The shared counter is then
    // below 0 for a while, which is not a peak.
    Logger logger;
    const std::size_t size = STEP - 16;
    logger.logGetSegment (segment, 100000);
    const auto run = [] (const std::function<void ()>& function)
    {
        // Each thread has other counters.
        std::thread thread (function);
        thread.join ();
    };
    for (int i = 0; i < 4; ++i)
    {
        run ([&] { logger.logAllocation (&segment[i], size, cookmem::MEM_ALLOC_SMALL); });
    }
    run ([&]
    {
        for (int i = 0; i < 4; ++i)
        {
            logger.logDeallocation (&segment[i], size);
        }
    });
    run ([&] { logger.logAllocation (&segment[4], STEP, cookmem::MEM_ALLOC_SMALL); });
    ASSERT_EQ (STEP, logger.getStats ().getCurrentAllocated ());
    ASSERT_EQ (true, logger.getStats ().getPeakAllocated () < 5 * STEP);
    return 0;
}

/** A logger that checks whether two threads log an allocation at the same time. */
class MeetingLogger : public cookmem::NoActionMemLogger
{
public:
    std::atomic<bool>   isEnabled;
    std::atomic<int>    numThreads;
    std::atomic<bool>   hasMet;

    MeetingLogger ()
    : isEnabled (false),
      numThreads (0),
      hasMet (false)
    {
    }

    void
    logAllocation (void*, std::size_t, cookmem::MemAllocType_et) { meet (); }

    void
    logReallocation (void*, std::size_t, std::size_t) { meet (); }

    void
    logDeallocation (void*, std::size_t) { meet (); }

private:
    void
    meet ()
    {
        if (!isEnabled)
        {
            return;
        }
        if (++numThreads == 2)
        {
            hasMet = true;
        }
        // Without the flag, the other thread cannot come.
        const std::chrono::steady_clock::time_point end = std::chrono::steady_clock::now () +
                                                          std::chrono::milliseconds (m_isLong ? 60000 : 100);
        while (!hasMet && std::chrono::steady_clock::now () < end)
        {
            std::this_thread::yield ();
        }
        --numThreads;
    }

protected:
    bool                m_isLong = false;
};

/** The same, with the flag. */
class ParallelLogger : public MeetingLogger
{
public:
    ParallelLogger () { m_isLong = true; }
};

/** The flag is not inherited. */
class DerivedLogger : public ParallelLogger
{
public:
    DerivedLogger () { m_isLong = false; }
};

namespace cookmem
{
template<>
struct LoggerTraits<ParallelLogger>
{
    static const unsigned int flags = LOGGER_THREAD_SAFE;
};
}

template<class AnyLogger>
static bool
canMeet (int function)
{
    cookmem::SimpleGeneralMemContext<cookmem::MmapArena, AnyLogger> context;
    void* blocks[2] = { context.allocate (100), context.allocate (100) };
    AnyLogger* logger = nullptr;
    context.forEachLogger ([&] (AnyLogger& l) { logger = &l; });
    logger->isEnabled = true;
    runThreads (2, [&] (int t)
    {
        switch (function)
        {
            case 0:
                context.allocate (100);
                break;
            case 1:
                context.resizeInPlace (blocks[t], 90);
                break;
            default:
                context.deallocate (blocks[t]);
                break;
        }
    });
    logger->isEnabled = false;
    return logger->hasMet;
}

/** Only a logger with the flag is used by several threads at the same time. */
static int
test6 ()
{
    for (int function = 0; function < 3; ++function)
    {
        ASSERT_EQ (false, canMeet<MeetingLogger> (function));
        ASSERT_EQ (true, canMeet<ParallelLogger> (function));
        ASSERT_EQ (false, canMeet<DerivedLogger> (function));
    }
    return 0;
}

/** A logger that counts the calls of its functions. */
class CountingLogger
{
public:
    int numCalls = 0;
    int numErrors = 0;

    void
    logGetSegment (void*, std::size_t) { ++numCalls; }

    void
    logFreeSegment (void*, std::size_t) { ++numCalls; }

    void
    logTrimEmptySegments () { ++numCalls; }

    void
    logAllocation (void*, std::size_t, cookmem::MemAllocType_et) { ++numCalls; }

    void
    logReallocation (void*, std::size_t, std::size_t) { ++numCalls; }

    void
    logDeallocation (void*, std::size_t) { ++numCalls; }

    void
    logError (void*, cookmem::MemError_et, const char*, const char*, int) { ++numErrors; }
};

/** The same, with the flag LOGGER_NO_ACTION. */
class ErrorLogger : public CountingLogger { };

/** With both flags. */
class ParallelErrorLogger : public CountingLogger { };

/** The flag is not inherited. */
class DerivedErrorLogger : public ErrorLogger { };

namespace cookmem
{
template<>
struct LoggerTraits<ErrorLogger>
{
    static const unsigned int flags = LOGGER_NO_ACTION;
};

template<>
struct LoggerTraits<ParallelErrorLogger>
{
    static const unsigned int flags = LOGGER_NO_ACTION | LOGGER_THREAD_SAFE;
};
}

/** Call every function of a logger, and return it. */
template<class AnyLogger>
static AnyLogger
useLogger (std::uint8_t paddingSize)
{
    cookmem::SimpleGeneralMemContext<cookmem::MmapArena, AnyLogger> context (paddingSize);
    for (std::size_t size : { 100, 100000, 5000000 })
    {
        void* ptr = context.allocate (size);
        ASSERT_NE (nullptr, ptr);
        ASSERT_EQ (true, context.resizeInPlace (ptr, size - 10));
        ptr = context.reallocate (ptr, size * 2);
        ASSERT_NE (nullptr, ptr);
        context.deallocate (ptr);
    }
    context.releaseEmptySegments ();

    int numThrown = 0;
    void* ptr = context.allocate (100);
    context.deallocate (ptr);
    try
    {
        context.deallocate (ptr);
    }
    catch (const cookmem::Exception&)
    {
        ++numThrown;
    }
    ASSERT_EQ (1, numThrown);
    AnyLogger result;
    context.forEachLogger ([&result] (const AnyLogger& logger) { result = logger; });
    return result;
}

/** A logger with the flag LOGGER_NO_ACTION is only used for errors. */
static int
test8 ()
{
    const std::uint8_t paddingSizes[] = { 0, 8 };
    for (std::uint8_t paddingSize : paddingSizes)
    {
        const ErrorLogger logger = useLogger<ErrorLogger> (paddingSize);
        ASSERT_EQ (0, logger.numCalls);
        ASSERT_EQ (1, logger.numErrors);
        const ParallelErrorLogger parallel = useLogger<ParallelErrorLogger> (paddingSize);
        ASSERT_EQ (0, parallel.numCalls);
        ASSERT_EQ (1, parallel.numErrors);
        const DerivedErrorLogger derived = useLogger<DerivedErrorLogger> (paddingSize);
        ASSERT_EQ (true, derived.numCalls >= 12);
        ASSERT_EQ (1, derived.numErrors);
    }
    ASSERT_EQ (true, cookmem::LoggerTraits<cookmem::NoActionMemLogger>::flags == cookmem::LOGGER_NO_ACTION);
    return 0;
}

int
main (int argc, const char* argv[])
{
    (void) argc;
    (void) argv;
    try
    {
        test1 ();
        test2 ();
        test3 ();
        test4 ();
        test5 ();
        test6 ();
        test7 ();
        test8 ();
        test9 ();
    }
    catch (const unittest::UnitTestException& e)
    {
        std::cout << "Assertion failed at " << e.getFile () << ":" << e.getLine () << std::endl;
        return 1;
    }
    catch (const cookmem::Exception& e)
    {
        std::cout << e.getMessage () << " " << e.getFile () << ":" << e.getLine () << std::endl;
        return 1;
    }
    return 0;
}
