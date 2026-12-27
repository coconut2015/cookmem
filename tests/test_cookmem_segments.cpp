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
// Tests for releasing single segments of a memory context with many segments.
#include <algorithm>
#include <chrono>
#include <cstddef>
#include <iostream>
#include <map>
#include <random>
#include <set>
#include <vector>

#include <cookmem.h>
#include "unittest.h"

/**
 * An arena that hands out segments of exactly the requested size from one
 * buffer, one after another, and does nothing to free them.  The time to free
 * an allocation is then only the time that the memory pool needs.
 */
class BufferArena
{
public:
    BufferArena (std::size_t size)
    : m_buffer (size / sizeof (Unit)),
      m_used (0)
    {
    }

    void*
    getSegment (std::size_t& size)
    {
        std::size_t count = (size + sizeof (Unit) - 1) / sizeof (Unit);
        if (count > m_buffer.size () - m_used)
        {
            return nullptr;
        }
        void* ptr = &m_buffer[m_used];
        m_used += count;
        size = count * sizeof (Unit);
        return ptr;
    }

    bool
    freeSegment (void*, std::size_t)
    {
        return false;
    }

    void
    releaseAll ()
    {
    }

private:
    struct alignas (cookmem::ALLOCATION_ALIGNMENT) Unit
    {
        char data[cookmem::ALLOCATION_ALIGNMENT];
    };

    std::vector<Unit>   m_buffer;
    std::size_t         m_used;
};

typedef cookmem::MemContext<BufferArena, cookmem::NoActionMemLogger> BufferContext;

/** The size of the allocations.  Each one gets a segment of its own. */
static const std::size_t ALLOC_SIZE = 512;

/**
 * Free many allocations that each have a segment.
 *
 * @param   oldestFirst
 *          whether to free the oldest allocation first, or the newest.
 * @return  the time in seconds that freeing took.
 */
static double
timeFree (bool oldestFirst)
{
    const std::size_t count = 20000;
    BufferArena arena (count * (ALLOC_SIZE + 128));
    cookmem::NoActionMemLogger logger;
    BufferContext memCtx (arena, logger);
    memCtx.setImmediateReleaseThreshold (1);
    memCtx.setTrimEmptySegmentsInterval (~static_cast<std::size_t> (0));

    std::vector<void*> ptrs (count);
    for (std::size_t i = 0; i < count; ++i)
    {
        ptrs[i] = memCtx.allocate (ALLOC_SIZE);
        ASSERT_NE (nullptr, ptrs[i]);
    }
    if (!oldestFirst)
    {
        std::reverse (ptrs.begin (), ptrs.end ());
    }

    std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now ();
    for (std::size_t i = 0; i < count; ++i)
    {
        memCtx.deallocate (ptrs[i]);
    }
    std::chrono::duration<double> elapsed = std::chrono::steady_clock::now () - start;
    ASSERT_EQ (0u, memCtx.getFootprint ());
    return elapsed.count ();
}

/**
 * The time to release a segment does not depend on how many segments were
 * obtained after it.  Walking the list of segments made freeing the oldest
 * allocation first hundreds of times slower than freeing the newest first.
 */
static int
testReleaseTime ()
{
    double oldestFirst = timeFree (true);
    double newestFirst = timeFree (false);
    // Use the best of a few runs, since other programs can slow down any run.
    for (int i = 0; i < 4; ++i)
    {
        oldestFirst = (std::min) (oldestFirst, timeFree (true));
        newestFirst = (std::min) (newestFirst, timeFree (false));
    }
    std::cout << "oldest first: " << oldestFirst << " s, newest first: " << newestFirst << " s" << std::endl;
    ASSERT_EQ (true, oldestFirst < newestFirst * 20);
    return 0;
}

/**
 * Release segments at the start, in the middle and at the end of the list of
 * segments, in every order.
 *
 * @param   immediate
 *          whether deallocate () releases the segments, or a trimming pass.
 */
static int
testReleaseOrder (bool immediate)
{
    std::vector<std::size_t> order;
    for (std::size_t i = 0; i < 4; ++i)
    {
        order.push_back (i);
    }

    do
    {
        BufferArena arena (16 * (ALLOC_SIZE + 128));
        cookmem::NoActionMemLogger logger;
        BufferContext memCtx (arena, logger);
        memCtx.setImmediateReleaseThreshold (immediate ? 1 : 0);
        memCtx.setTrimEmptySegmentsInterval (immediate ? ~static_cast<std::size_t> (0) : 1);

        std::vector<void*> ptrs;
        for (std::size_t i = 0; i < order.size (); ++i)
        {
            ptrs.push_back (memCtx.allocate (ALLOC_SIZE));
            ASSERT_NE (nullptr, ptrs.back ());
        }
        const std::size_t segmentSize = memCtx.getFootprint () / order.size ();

        for (std::size_t i = 0; i < order.size (); ++i)
        {
            memCtx.deallocate (ptrs[order[i]]);
            memCtx.validate ();
            ASSERT_EQ ((order.size () - i - 1) * segmentSize, memCtx.getFootprint ());
            for (std::size_t j = 0; j < order.size (); ++j)
            {
                ASSERT_EQ (j > i, memCtx.contains (ptrs[order[j]]));
            }
        }

        // The context can still get a new segment.
        ASSERT_NE (nullptr, memCtx.allocate (ALLOC_SIZE));
        memCtx.validate ();
        ASSERT_EQ (segmentSize, memCtx.getFootprint ());
    }
    while (std::next_permutation (order.begin (), order.end ()));
    return 0;
}

/**
 * One trimming pass releases every empty segment and keeps the others, for
 * every combination of empty segments.
 */
static int
testTrim ()
{
    const std::size_t count = 5;
    for (unsigned int emptyMask = 1; emptyMask < (1u << count); ++emptyMask)
    {
        BufferArena arena (count * (ALLOC_SIZE + 128));
        cookmem::NoActionMemLogger logger;
        BufferContext memCtx (arena, logger);
        memCtx.setImmediateReleaseThreshold (0);

        std::vector<void*> ptrs;
        std::size_t numEmpty = 0;
        for (std::size_t i = 0; i < count; ++i)
        {
            ptrs.push_back (memCtx.allocate (ALLOC_SIZE));
            ASSERT_NE (nullptr, ptrs.back ());
            numEmpty += (emptyMask >> i) & 1;
        }
        const std::size_t segmentSize = memCtx.getFootprint () / count;

        // The last deallocation runs the trimming pass.
        memCtx.setTrimEmptySegmentsInterval (numEmpty);
        for (std::size_t i = 0; i < count; ++i)
        {
            if (((emptyMask >> i) & 1) != 0)
            {
                ASSERT_EQ (count * segmentSize, memCtx.getFootprint ());
                memCtx.deallocate (ptrs[i]);
            }
        }
        memCtx.validate ();
        ASSERT_EQ ((count - numEmpty) * segmentSize, memCtx.getFootprint ());
        for (std::size_t i = 0; i < count; ++i)
        {
            ASSERT_EQ (((emptyMask >> i) & 1) == 0, memCtx.contains (ptrs[i]));
        }
    }
    return 0;
}

/**
 * One buffer at a time, each slightly larger than the one before, so that the
 * empty segments are always too small.  They must not pile up until the next
 * trimming pass.
 */
template<class TreeType>
static int
testGrowingSizes (std::uint8_t paddingSize, bool afterLarge)
{
    cookmem::SimpleMemContext<cookmem::MmapArena, cookmem::StatsLogger, TreeType> memCtx (paddingSize);
    if (afterLarge)
    {
        // Run a pass while the footprint is large, then release the memory.
        const std::size_t LARGE_SIZE = 32 * cookmem::DEFAULT_TRIM_FOOTPRINT;
        void* large = memCtx.allocate (LARGE_SIZE);
        ASSERT_NE (nullptr, large);
        void* large2 = memCtx.allocate (cookmem::DEFAULT_TRIM_FOOTPRINT);
        ASSERT_NE (nullptr, large2);
        ASSERT_EQ (1u, memCtx.getLogger ().getStats ().getNumTrimEmptySegments ());
        memCtx.deallocate (large);
        memCtx.deallocate (large2);
        ASSERT_EQ (0u, memCtx.getFootprint ());
    }
    std::size_t maxFootprint = 0;
    for (std::size_t i = 0; i < 1000; ++i)
    {
        void* ptr = memCtx.allocate (70000 + i * 16);
        ASSERT_NE (nullptr, ptr);
        if (memCtx.getFootprint () > maxFootprint)
        {
            maxFootprint = memCtx.getFootprint ();
        }
        memCtx.deallocate (ptr);
    }
    memCtx.validate ();
    ASSERT_EQ (true, maxFootprint < 2 * cookmem::DEFAULT_TRIM_FOOTPRINT);
    ASSERT_EQ (memCtx.getFootprint (), memCtx.getLogger ().getStats ().getCurrentSegmentSize ());
    return 0;
}

/**
 * When the segments are in use, there are only a few passes, since the
 * footprint has to double each time.
 */
static int
testNumTrimPasses ()
{
    cookmem::SimpleMemContext<cookmem::MmapArena, cookmem::StatsLogger> memCtx;
    for (int round = 0; round < 2; ++round)
    {
        const std::size_t numPasses = memCtx.getLogger ().getStats ().getNumTrimEmptySegments ();
        for (int i = 0; i < 1000; ++i)
        {
            ASSERT_NE (nullptr, memCtx.allocate (70000));
        }
        // About 70 MB, from 1 MB: 1, 2, 4, ... 64.
        ASSERT_EQ (numPasses + 7, memCtx.getLogger ().getStats ().getNumTrimEmptySegments ());
        memCtx.releaseAll ();
    }
    return 0;
}

/** The number of deallocations between two passes is always the one set. */
static int
testInterval ()
{
    typedef cookmem::MemContext<BufferArena, cookmem::StatsLogger> Context;
    const std::size_t defaultInterval = cookmem::DEFAULT_TRIM_EMPTY_SEGMENTS_INTERVAL;
    // More segments than the default interval.
    const std::size_t count = 2 * defaultInterval;
    BufferArena arena (count * (ALLOC_SIZE + 128));
    cookmem::StatsLogger logger;
    Context memCtx (arena, logger);
    for (std::size_t i = 0; i < count; ++i)
    {
        ASSERT_NE (nullptr, memCtx.allocate (ALLOC_SIZE));
    }
    const std::size_t intervals[] = { 1, 7, defaultInterval, 3 * defaultInterval };
    void* ptr = memCtx.allocate (16);
    for (std::size_t interval : intervals)
    {
        // Start counting from a pass.
        memCtx.setTrimEmptySegmentsInterval (1);
        memCtx.deallocate (ptr);
        ptr = memCtx.allocate (16);
        memCtx.setTrimEmptySegmentsInterval (interval);
        const std::size_t numPasses = logger.getStats ().getNumTrimEmptySegments ();
        for (std::size_t i = 1; i <= 2 * interval; ++i)
        {
            memCtx.deallocate (ptr);
            ptr = memCtx.allocate (16);
            ASSERT_EQ (i / interval, logger.getStats ().getNumTrimEmptySegments () - numPasses);
        }
    }
    return 0;
}

/**
 * Time allocations that fail at the footprint limit.
 *
 * @param   numSegments
 *          the number of segments, which are all in use.
 * @return  the time in seconds.
 */
static double
timeFail (std::size_t numSegments)
{
    BufferArena arena ((numSegments + 1) * (ALLOC_SIZE + 128));
    cookmem::NoActionMemLogger logger;
    BufferContext memCtx (arena, logger);
    for (std::size_t i = 0; i < numSegments; ++i)
    {
        ASSERT_NE (nullptr, memCtx.allocate (ALLOC_SIZE));
    }
    memCtx.setFootprintLimit (memCtx.getFootprint ());
    // The first one still visits the new segments.
    ASSERT_EQ (nullptr, memCtx.allocate (ALLOC_SIZE));

    std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now ();
    for (int i = 0; i < 2000; ++i)
    {
        ASSERT_EQ (nullptr, memCtx.allocate (ALLOC_SIZE));
    }
    return std::chrono::duration<double> (std::chrono::steady_clock::now () - start).count ();
}

/**
 * A failed allocation looks for empty segments to release.  Visiting all of
 * the segments each time made it thousands of times slower with many segments.
 */
static int
testFailTime ()
{
    double few = timeFail (20);
    double many = timeFail (20000);
    // Use the best of a few runs, since other programs can slow down any run.
    for (int i = 0; i < 4; ++i)
    {
        few = (std::min) (few, timeFail (20));
        many = (std::min) (many, timeFail (20000));
    }
    std::cout << "failing with few segments: " << few << " s, with many: " << many << " s" << std::endl;
    ASSERT_EQ (true, many < few * 20);
    return 0;
}

/** An arena that knows its segments. */
class TrackingArena : public cookmem::MallocArena
{
public:
    TrackingArena ()
    : cookmem::MallocArena (4096)
    {
    }

    void*
    getSegment (std::size_t& size)
    {
        void* ptr = cookmem::MallocArena::getSegment (size);
        if (ptr != nullptr)
        {
            m_segments[static_cast<char*> (ptr)] = size;
        }
        return ptr;
    }

    bool
    freeSegment (void* ptr, std::size_t size)
    {
        m_segments.erase (static_cast<char*> (ptr));
        return cookmem::MallocArena::freeSegment (ptr, size);
    }

    /** Count the segments without any of the allocations. */
    std::size_t
    countEmpty (const std::vector<void*>& ptrs) const
    {
        std::set<char*> used;
        for (void* ptr : ptrs)
        {
            used.insert ((--m_segments.upper_bound (static_cast<char*> (ptr)))->first);
        }
        return m_segments.size () - used.size ();
    }

private:
    std::map<char*, std::size_t> m_segments;
};

/**
 * After a trimming pass there are no empty segments, however they became empty.
 */
static int
testNoEmptySegments (unsigned int seed)
{
    std::mt19937 random (seed);
    TrackingArena arena;
    cookmem::StatsLogger logger;
    cookmem::MemContext<TrackingArena, cookmem::StatsLogger> memCtx (arena, logger);
    memCtx.setTrimEmptySegmentsInterval (1 + random () % 100);
    memCtx.setImmediateReleaseThreshold ((seed & 1) != 0 ? 3000 : 0);
    memCtx.setFootprintLimit ((seed & 2) != 0 ? 300000 : 0);

    std::vector<void*> ptrs;
    std::size_t numPasses = 0;
    std::size_t numFound = 0;
    for (int i = 0; i < 20000; ++i)
    {
        // Grow and shrink in turn, so that segments become empty.
        const bool grow = random () % 10 < ((i / 1000) % 2 == 0 ? 7u : 3u);
        const std::size_t size = random () % (random () % 8 == 0 ? 10000 : 1000);
        bool failed = false;
        const std::size_t numSegments = logger.getStats ().getCurrentSegments ();
        if (grow || ptrs.empty ())
        {
            void* ptr = memCtx.allocate (size);
            failed = ptr == nullptr;
            if (!failed)
            {
                ptrs.push_back (ptr);
            }
        }
        else
        {
            const std::size_t index = random () % ptrs.size ();
            if (random () % 4 == 0)
            {
                void* ptr = memCtx.reallocate (ptrs[index], size + 1);
                if (ptr != nullptr)
                {
                    ptrs[index] = ptr;
                }
            }
            else
            {
                std::swap (ptrs[index], ptrs.back ());
                memCtx.deallocate (ptrs.back ());
                ptrs.pop_back ();
                if (logger.getStats ().getNumTrimEmptySegments () != numPasses)
                {
                    ASSERT_EQ (std::size_t (0), arena.countEmpty (ptrs));
                    numFound += numSegments - logger.getStats ().getCurrentSegments ();
                }
            }
        }
        if (failed)
        {
            ASSERT_EQ (std::size_t (0), arena.countEmpty (ptrs));
        }
        numPasses = logger.getStats ().getNumTrimEmptySegments ();
        if (i % 5000 == 4999)
        {
            memCtx.validate ();
            memCtx.releaseAll ();
            ptrs.clear ();
        }
    }
    // Make sure that the passes had something to do.
    ASSERT_EQ (true, numFound > 0);
    return 0;
}

int
main (int argc, const char* argv[])
{
    try
    {
        ASSERT_EQ (0, testReleaseOrder (true));
        ASSERT_EQ (0, testReleaseOrder (false));
        ASSERT_EQ (0, testTrim ());
        ASSERT_EQ (0, testReleaseTime ());
        ASSERT_EQ (0, testGrowingSizes<cookmem::PtrRBTree> (0, false));
        ASSERT_EQ (0, testGrowingSizes<cookmem::PtrRBTree> (0, true));
        ASSERT_EQ (0, testGrowingSizes<cookmem::PtrAVLTree> (1, true));
        ASSERT_EQ (0, testNumTrimPasses ());
        ASSERT_EQ (0, testInterval ());
        ASSERT_EQ (0, testFailTime ());
        for (unsigned int seed = 0; seed < 8; ++seed)
        {
            ASSERT_EQ (0, testNoEmptySegments (seed));
        }
    }
    catch (const unittest::UnitTestException& ex)
    {
        std::cout << "Assertion failed at " << ex.getFile () << ":" << ex.getLine () << std::endl;
        return 1;
    }
    return 0;
}
