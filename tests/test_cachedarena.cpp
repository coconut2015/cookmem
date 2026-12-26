/*
 * Copyright (c) 2018-2026 Heng Yuan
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
#include <cstring>
#include <iostream>
#include <map>
#include <random>
#include <vector>

#include <cookmem.h>
#include "unittest.h"

// Allocation sizes go from 30 bytes up by factors of 10: up to 3 GB on 64-bit
// platforms, and up to 300 MB on 32-bit platforms, which cannot address 3 GB.
#define NUM_ENTRIES (sizeof (void*) == 8 ? 9 : 8)

/**
 * An arena that counts the segments it has handed out and not yet freed.
 */
class CountingArena
{
public:
    CountingArena ()
    : m_numSegments (0)
    {
    }

    void*
    getSegment (std::size_t& size)
    {
        void* ptr = m_arena.getSegment (size);
        if (ptr != nullptr)
        {
            ++m_numSegments;
            ++s_totalSegments;
        }
        return ptr;
    }

    bool
    freeSegment (void* ptr, std::size_t size)
    {
        --m_numSegments;
        --s_totalSegments;
        return m_arena.freeSegment (ptr, size);
    }

    void
    releaseAll ()
    {
    }

    int
    getNumSegments () const
    {
        return m_numSegments;
    }

    /** The number of live segments across all CountingArena instances. */
    static int
    getTotalSegments ()
    {
        return s_totalSegments;
    }

private:
    static int              s_totalSegments;

    cookmem::MallocArena    m_arena;
    int                     m_numSegments;
};

int CountingArena::s_totalSegments = 0;

static int
test1 ()
{
    cookmem::MallocArena arena;
    cookmem::CachedArena<cookmem::MallocArena> cachedArena (arena);
    cookmem::NoActionMemLogger logger;

    {
        cookmem::MemContext<cookmem::CachedArena<cookmem::MallocArena>, cookmem::NoActionMemLogger> memCtx (cachedArena, logger);

        void* ptrs[9];

        std::size_t size = 3;
        for (int i = 0; i < NUM_ENTRIES; ++i)
        {
            size *= 10;
            ptrs[i] = memCtx.allocate (size);
            ASSERT_EQ (true, memCtx.contains (ptrs[i]));
            ASSERT_NE (nullptr, ptrs[i]);
        }

        for (int i = 0; i < NUM_ENTRIES; ++i)
        {
            memCtx.deallocate (ptrs[i]);
        }

        memCtx.releaseAll ();
        for (int i = 0; i < NUM_ENTRIES; ++i)
        {
            ASSERT_EQ (false, memCtx.contains (ptrs[i]));
        }
    }

    {
        cookmem::MemContext<cookmem::CachedArena<cookmem::MallocArena>, cookmem::NoActionMemLogger> memCtx(cachedArena, logger);

        void* ptrs[9];

        std::size_t size = 3;
        for (int i = 0; i < NUM_ENTRIES; ++i)
        {
            size *= 10;
            ptrs[i] = memCtx.allocate (size);
            ASSERT_EQ (true, memCtx.contains (ptrs[i]));
            ASSERT_NE (nullptr, ptrs[i]);
        }

        for (int i = 0; i < NUM_ENTRIES; ++i)
        {
            memCtx.deallocate (ptrs[i]);
        }

        memCtx.releaseAll();
        for (int i = 0; i < NUM_ENTRIES; ++i)
        {
            ASSERT_EQ (false, memCtx.contains (ptrs[i]));
        }
    }

    return 0;
}


/**
 * CachedArena::releaseAll () and the destructor return the cached segments
 * to the underlying arena.
 */
template<class TreeType>
static int
testReleaseAll ()
{
    CountingArena arena;
    {
        cookmem::CachedArena<CountingArena, TreeType> cachedArena (arena);

        void* ptrs[9];
        std::size_t sizes[9];
        for (int i = 0; i < NUM_ENTRIES; ++i)
        {
            // Two segments of each size, to fill the lists of equal sizes.
            sizes[i] = 4096 * (1 + i / 2);
            ptrs[i] = cachedArena.getSegment (sizes[i]);
            ASSERT_NE (nullptr, ptrs[i]);
        }
        ASSERT_EQ (NUM_ENTRIES, arena.getNumSegments ());

        for (int i = 0; i < NUM_ENTRIES; ++i)
        {
            cachedArena.freeSegment (ptrs[i], sizes[i]);
        }
        // Freed segments are cached, not returned.
        ASSERT_EQ (NUM_ENTRIES, arena.getNumSegments ());

        cachedArena.releaseAll ();
        ASSERT_EQ (0, arena.getNumSegments ());

        // The arena is still usable after releaseAll ().
        std::size_t size = 4096;
        void* ptr = cachedArena.getSegment (size);
        ASSERT_NE (nullptr, ptr);
        cachedArena.freeSegment (ptr, size);
        ASSERT_EQ (1, arena.getNumSegments ());
    }
    // The destructor returns the remaining cached segment.
    ASSERT_EQ (0, arena.getNumSegments ());
    return 0;
}

/**
 * Destroying a CachedMemContext returns all of its segments to the
 * underlying arena, which the context owns.  Regression test for
 * https://github.com/coconut2015/cookmem/issues/14.
 */
static int
testCachedMemContext ()
{
    const int numSegments = CountingArena::getTotalSegments ();
    {
        cookmem::CachedMemContext<CountingArena> memCtx;
        for (int i = 0; i < NUM_ENTRIES; ++i)
        {
            ASSERT_NE (nullptr, memCtx.allocate (1 << 20));
        }
        ASSERT_EQ (true, numSegments < CountingArena::getTotalSegments ());

        // releaseAll () on the context only moves the segments to the cache.
        memCtx.releaseAll ();
        ASSERT_EQ (true, numSegments < CountingArena::getTotalSegments ());

        // releaseAll () on the arena returns them.
        memCtx.getArena ().releaseAll ();
        ASSERT_EQ (numSegments, CountingArena::getTotalSegments ());

        for (int i = 0; i < NUM_ENTRIES; ++i)
        {
            ASSERT_NE (nullptr, memCtx.allocate (1 << 20));
        }
        ASSERT_EQ (true, numSegments < CountingArena::getTotalSegments ());

        // releaseAllToSystem () does both.
        memCtx.releaseAllToSystem ();
        ASSERT_EQ (numSegments, CountingArena::getTotalSegments ());

        for (int i = 0; i < NUM_ENTRIES; ++i)
        {
            ASSERT_NE (nullptr, memCtx.allocate (1 << 20));
        }
    }
    // Destroying the context returns the rest.
    ASSERT_EQ (numSegments, CountingArena::getTotalSegments ());
    return 0;
}

/**
 * With an arena shared by two contexts, releaseAll () keeps the segments in
 * the cache for the other context, and releaseAllToSystem () empties the
 * cache.
 */
static int
testSharedArena ()
{
    typedef cookmem::CachedArena<CountingArena> ArenaType;
    typedef cookmem::MemContext<ArenaType, cookmem::NoActionMemLogger> ContextType;

    CountingArena arena;
    ArenaType cachedArena (arena);
    cookmem::NoActionMemLogger logger;
    ContextType memCtx1 (cachedArena, logger);
    ContextType memCtx2 (cachedArena, logger);

    ASSERT_NE (nullptr, memCtx1.allocate (1 << 20));
    const int numSegments = arena.getNumSegments ();
    ASSERT_NE (0, numSegments);

    // The segments go to the cache, and memCtx2 reuses them.
    memCtx1.releaseAll ();
    ASSERT_EQ (numSegments, arena.getNumSegments ());
    void* ptr = memCtx2.allocate (1 << 20);
    ASSERT_NE (nullptr, ptr);
    ASSERT_EQ (numSegments, arena.getNumSegments ());

    // memCtx1 empties the cache, without affecting the segments of memCtx2.
    ASSERT_NE (nullptr, memCtx1.allocate (1 << 20));
    memCtx1.releaseAllToSystem ();
    ASSERT_EQ (numSegments, arena.getNumSegments ());
    ASSERT_EQ (true, memCtx2.contains (ptr));

    memCtx2.releaseAllToSystem ();
    ASSERT_EQ (0, arena.getNumSegments ());
    ASSERT_EQ (false, memCtx2.contains (ptr));

    return 0;
}

/**
 * MallocArena::releaseAll () does nothing, and releaseAllToSystem () of a
 * context that uses MallocArena works like releaseAll ().
 */
static int
testMallocArena ()
{
    cookmem::MallocArena arena;
    std::size_t size = 4096;
    char* seg = static_cast<char*> (arena.getSegment (size));
    ASSERT_NE (nullptr, seg);
    arena.releaseAll ();
    // The segment is still usable.
    seg[0] = 1;
    seg[size - 1] = 2;
    ASSERT_EQ (1, seg[0]);
    ASSERT_EQ (false, arena.freeSegment (seg, size));

    cookmem::SimpleMemContext<cookmem::MallocArena> memCtx;
    void* ptr = memCtx.allocate (1000);
    ASSERT_NE (nullptr, ptr);
    memCtx.releaseAllToSystem ();
    ASSERT_EQ (false, memCtx.contains (ptr));
    ASSERT_EQ (0u, memCtx.getFootprint ());

    ptr = memCtx.allocate (1000);
    ASSERT_NE (nullptr, ptr);
    ASSERT_EQ (true, memCtx.contains (ptr));

    return 0;
}

/**
 * One buffer at a time, each slightly larger than the one before, so that no
 * cached segment is ever large enough.  The cache must not keep all of them.
 */
template<class TreeType>
static int
testLimitCache ()
{
    CountingArena arena;
    {
        typedef cookmem::CachedArena<CountingArena, TreeType> Arena;
        Arena cachedArena (arena);
        cookmem::NoActionMemLogger logger;
        cookmem::MemContext<Arena, cookmem::NoActionMemLogger> memCtx (cachedArena, logger);

        for (std::size_t i = 0; i < 200; ++i)
        {
            void* ptr = memCtx.allocate (300000 + i * 16);
            ASSERT_NE (nullptr, ptr);
            memCtx.deallocate (ptr);
            ASSERT_EQ (true, arena.getNumSegments () <= 2);
        }
    }
    ASSERT_EQ (0, arena.getNumSegments ());

    // Segments that were in use together all stay in the cache, also when a
    // larger one is requested.
    {
        cookmem::CachedArena<CountingArena, TreeType> cachedArena (arena);
        const int NUM_SEGMENTS = 10;
        const std::size_t SIZE = 65536;
        void* segments[NUM_SEGMENTS];
        for (int round = 0; round < 3; ++round)
        {
            for (int i = 0; i < NUM_SEGMENTS; ++i)
            {
                std::size_t size = SIZE;
                segments[i] = cachedArena.getSegment (size);
                ASSERT_NE (nullptr, segments[i]);
                ASSERT_EQ (SIZE + 0, size);
            }
            for (int i = 0; i < NUM_SEGMENTS; ++i)
            {
                cachedArena.freeSegment (segments[i], SIZE);
            }
            ASSERT_EQ (NUM_SEGMENTS + 0, arena.getNumSegments ());
        }

        std::size_t size = 2 * SIZE;
        void* large = cachedArena.getSegment (size);
        ASSERT_NE (nullptr, large);
        ASSERT_EQ (NUM_SEGMENTS + 1, arena.getNumSegments ());

        // With this one, the size of 16 segments is in use, and all 10 can
        // stay in the cache.
        std::size_t size2 = 14 * SIZE;
        void* large2 = cachedArena.getSegment (size2);
        ASSERT_NE (nullptr, large2);
        ASSERT_EQ (NUM_SEGMENTS + 2, arena.getNumSegments ());

        cachedArena.freeSegment (large, size);
        cachedArena.freeSegment (large2, size2);

        // 26 are cached, and the peak is 16.  With 15 requested, 17 can stay
        // in the cache, so 9 of the 10 small ones are released.
        std::size_t size3 = 15 * SIZE;
        void* large3 = cachedArena.getSegment (size3);
        ASSERT_NE (nullptr, large3);
        ASSERT_EQ (4, arena.getNumSegments ());
        // The larger ones are still in the cache.
        ASSERT_EQ (large, cachedArena.getSegment (size));
        ASSERT_EQ (large2, cachedArena.getSegment (size2));
        ASSERT_EQ (4, arena.getNumSegments ());
        cachedArena.freeSegment (large, size);
        cachedArena.freeSegment (large2, size2);
        cachedArena.freeSegment (large3, size3);
        cachedArena.releaseAll ();
        ASSERT_EQ (0, arena.getNumSegments ());
    }
    ASSERT_EQ (0, arena.getNumSegments ());
    return 0;
}

/**
 * A request that the underlying arena cannot satisfy does not count as used.
 */
static int
testFailedRequest ()
{
    alignas (16) static char buffer[4096];
    cookmem::FixedArena arena (buffer, sizeof (buffer));
    cookmem::CachedArena<cookmem::FixedArena> cachedArena (arena);

    std::size_t size = 2 * sizeof (buffer);
    ASSERT_EQ (nullptr, cachedArena.getSegment (size));
    size = 1000;
    void* segment = cachedArena.getSegment (size);
    ASSERT_NE (nullptr, segment);
    ASSERT_EQ (sizeof (buffer), size);

    // Too much to add to the size in use.
    std::size_t hugeSize = ~static_cast<std::size_t> (0);
    ASSERT_EQ (nullptr, cachedArena.getSegment (hugeSize));

    // The cached segment is returned to make room, which is not enough.  The
    // buffer can be used again after that.
    cachedArena.freeSegment (segment, size);
    std::size_t largeSize = 2 * sizeof (buffer);
    ASSERT_EQ (nullptr, cachedArena.getSegment (largeSize));
    ASSERT_EQ (segment, cachedArena.getSegment (size));
    cachedArena.freeSegment (segment, size);
    return 0;
}

/**
 * A failed request does not raise the limit of the cache.
 */
static int
testFailedRequestLimit ()
{
    struct FailingArena : CountingArena
    {
        bool fail;

        void*
        getSegment (std::size_t& size)
        {
            return fail ? nullptr : CountingArena::getSegment (size);
        }
    };
    FailingArena arena;
    cookmem::CachedArena<FailingArena> cachedArena (arena);

    arena.fail = true;
    std::size_t size = 100 * 1024 * 1024;
    ASSERT_EQ (nullptr, cachedArena.getSegment (size));

    arena.fail = false;
    for (std::size_t i = 0; i < 20; ++i)
    {
        size = 300000 + i * 16;
        void* segment = cachedArena.getSegment (size);
        ASSERT_NE (nullptr, segment);
        cachedArena.freeSegment (segment, size);
        ASSERT_EQ (true, arena.getNumSegments () <= 2);
    }
    return 0;
}

/**
 * An arena that remembers its segments, to check what is returned to it.  It
 * rounds sizes up to pages, so that segments are larger than requested.
 */
class TrackingArena
{
public:
    static const std::size_t PAGE_SIZE_BYTES = 4096;

    TrackingArena ()
    : m_totalSize (0),
      m_numRequests (0),
      m_numErrors (0)
    {
    }

    void*
    getSegment (std::size_t& size)
    {
        ++m_numRequests;
        size = (size + PAGE_SIZE_BYTES - 1) / PAGE_SIZE_BYTES * PAGE_SIZE_BYTES;
        void* ptr = m_arena.getSegment (size);
        if (ptr != nullptr)
        {
            m_segments[ptr] = size;
            m_totalSize += size;
        }
        return ptr;
    }

    bool
    freeSegment (void* ptr, std::size_t size)
    {
        if (!isSegment (ptr, size))
        {
            // Do not throw, since this can be called by a destructor.
            ++m_numErrors;
            return false;
        }
        m_segments.erase (ptr);
        m_totalSize -= size;
        return m_arena.freeSegment (ptr, size);
    }

    /** Check if there is a segment with exactly this address and size. */
    bool
    isSegment (void* ptr, std::size_t size) const
    {
        std::map<void*, std::size_t>::const_iterator iter = m_segments.find (ptr);
        return iter != m_segments.end () && iter->second == size;
    }

    /** The total size of the segments that were not returned. */
    std::size_t getTotalSize () const { return m_totalSize; }
    /** The number of calls to getSegment (). */
    int getNumRequests () const { return m_numRequests; }
    /** The number of wrong calls to freeSegment (). */
    int getNumErrors () const { return m_numErrors; }

private:
    cookmem::MallocArena            m_arena;
    std::map<void*, std::size_t>    m_segments;
    std::size_t                     m_totalSize;
    int                             m_numRequests;
    int                             m_numErrors;
};

/**
 * Random sizes, so that some of the segments in use come from the cache, and
 * others are new.
 *
 * @param   maxCachedSize
 *          the limit for the cache.  0 for the automatic limit.
 */
template<class TreeType>
static int
testMixedSegments (std::size_t maxCachedSize)
{
    struct Segment
    {
        unsigned char*  ptr;
        std::size_t     size;
        unsigned char   value;

        /** Another segment would have written a different value. */
        bool
        isIntact () const
        {
            return ptr[0] == value && std::memcmp (ptr, ptr + 1, size - 1) == 0;
        }
    };

    int numCached = 0;
    int numNew = 0;
    for (unsigned int seed = 0; seed < 20; ++seed)
    {
        std::mt19937 random (seed);
        TrackingArena arena;
        {
            cookmem::CachedArena<TrackingArena, TreeType> cachedArena (arena);
            cachedArena.setMaxCachedSize (maxCachedSize);
            std::vector<Segment> segments;
            std::size_t usedSize = 0;
            std::size_t peakSize = 0;
            // From one segment at a time to many.
            const std::size_t maxSegments = 1 + seed;

            for (std::size_t i = 0; i < 1000; ++i)
            {
                if (segments.empty () ||
                    (segments.size () < maxSegments && random () % 2 == 0))
                {
                    std::size_t requestSize = 1 + random () % 100000;
                    if (random () % 4 == 0)
                    {
                        // These tend to grow, so that the cache has to release some.
                        requestSize += i * 64;
                    }
                    const int numRequests = arena.getNumRequests ();
                    std::size_t size = requestSize;
                    Segment segment;
                    segment.ptr = static_cast<unsigned char*> (cachedArena.getSegment (size));
                    ASSERT_NE (nullptr, segment.ptr);
                    ASSERT_EQ (true, size >= requestSize);
                    // The real size of the segment is reported.
                    ASSERT_EQ (true, arena.isSegment (segment.ptr, size));
                    segment.size = size;
                    segment.value = static_cast<unsigned char> (i);
                    std::memset (segment.ptr, segment.value, size);
                    segments.push_back (segment);

                    usedSize += size;
                    peakSize = (usedSize > peakSize) ? usedSize : peakSize;
                    if (arena.getNumRequests () == numRequests)
                    {
                        ++numCached;
                    }
                    else
                    {
                        ++numNew;
                        if (maxCachedSize == 0)
                        {
                            ASSERT_EQ (true, arena.getTotalSize () <= 2 * peakSize);
                        }
                    }
                }
                else
                {
                    const std::size_t index = random () % segments.size ();
                    const Segment segment = segments[index];
                    // A segment in use must not be returned to the arena.
                    ASSERT_EQ (true, arena.isSegment (segment.ptr, segment.size));
                    ASSERT_EQ (true, segment.isIntact ());
                    segments[index] = segments.back ();
                    segments.pop_back ();
                    cachedArena.freeSegment (segment.ptr, segment.size);
                    usedSize -= segment.size;
                }

                ASSERT_EQ (arena.getTotalSize () - usedSize, cachedArena.getCachedSize ());
                if (maxCachedSize != 0)
                {
                    ASSERT_EQ (true, cachedArena.getCachedSize () <= maxCachedSize);
                }

                if (i == 500)
                {
                    // Only the cached segments are returned.
                    cachedArena.releaseAll ();
                    ASSERT_EQ (usedSize, arena.getTotalSize ());
                    ASSERT_EQ (true, cachedArena.getCachedSize () == 0);
                }
            }

            for (std::size_t i = 0; i < segments.size (); ++i)
            {
                ASSERT_EQ (true, arena.isSegment (segments[i].ptr, segments[i].size));
                ASSERT_EQ (true, segments[i].isIntact ());
                cachedArena.freeSegment (segments[i].ptr, segments[i].size);
            }
        }
        ASSERT_EQ (true, arena.getTotalSize () == 0);
        ASSERT_EQ (0, arena.getNumErrors ());
    }
    // The test is only useful if both happen often.
    ASSERT_EQ (true, numCached > 100);
    ASSERT_EQ (true, numNew > 100);
    return 0;
}

/**
 * The size of the cached segments is limited with setMaxCachedSize ().
 */
template<class TreeType>
static int
testMaxCachedSize ()
{
    const std::size_t SIZE = 65536;
    const int NUM_SEGMENTS = 4;

    TrackingArena arena;
    cookmem::CachedArena<TrackingArena, TreeType> cachedArena (arena);
    ASSERT_EQ (true, cachedArena.getMaxCachedSize () == 0);
    cachedArena.setMaxCachedSize (6 * SIZE);
    ASSERT_EQ (6 * SIZE, cachedArena.getMaxCachedSize ());

    // The sizes are 1 to 4 times SIZE.
    void* segments[NUM_SEGMENTS];
    std::size_t sizes[NUM_SEGMENTS];
    for (int i = 0; i < NUM_SEGMENTS; ++i)
    {
        sizes[i] = (i + 1) * SIZE;
        segments[i] = cachedArena.getSegment (sizes[i]);
        ASSERT_NE (nullptr, segments[i]);
    }
    ASSERT_EQ (10 * SIZE, arena.getTotalSize ());
    ASSERT_EQ (true, cachedArena.getCachedSize () == 0);

    // Segments in use do not count, and the cache can be exactly full.
    for (int i = 0; i < 3; ++i)
    {
        ASSERT_EQ (false, cachedArena.freeSegment (segments[i], sizes[i]));
    }
    ASSERT_EQ (10 * SIZE, arena.getTotalSize ());
    ASSERT_EQ (6 * SIZE, cachedArena.getCachedSize ());

    // The smallest ones are returned until the rest fits.
    ASSERT_EQ (false, cachedArena.freeSegment (segments[3], sizes[3]));
    ASSERT_EQ (4 * SIZE, arena.getTotalSize ());
    ASSERT_EQ (true, arena.isSegment (segments[3], sizes[3]));

    // A segment larger than the limit is not cached, and the others stay.
    std::size_t largeSize = 7 * SIZE;
    void* large = cachedArena.getSegment (largeSize);
    ASSERT_NE (nullptr, large);
    ASSERT_EQ (11 * SIZE, arena.getTotalSize ());
    ASSERT_EQ (false, cachedArena.freeSegment (large, largeSize));
    ASSERT_EQ (4 * SIZE, arena.getTotalSize ());
    ASSERT_EQ (true, arena.isSegment (segments[3], sizes[3]));

    // A lower limit applies right away.
    cachedArena.setMaxCachedSize (4 * SIZE);
    ASSERT_EQ (4 * SIZE, arena.getTotalSize ());
    // A segment of exactly this size can still be cached.
    ASSERT_EQ (segments[3], cachedArena.getSegment (sizes[3]));
    ASSERT_EQ (false, cachedArena.freeSegment (segments[3], sizes[3]));
    ASSERT_EQ (4 * SIZE, arena.getTotalSize ());
    cachedArena.setMaxCachedSize (4 * SIZE - 1);
    ASSERT_EQ (true, arena.getTotalSize () == 0);

    // The fixed limit replaces the automatic one, so all segments are kept
    // even if none is large enough for the next request.
    cachedArena.setMaxCachedSize (1000 * SIZE);
    for (std::size_t i = 1; i <= 10; ++i)
    {
        std::size_t size = i * SIZE;
        void* segment = cachedArena.getSegment (size);
        ASSERT_NE (nullptr, segment);
        ASSERT_EQ (false, cachedArena.freeSegment (segment, size));
    }
    ASSERT_EQ (55 * SIZE, arena.getTotalSize ());

    // Back to the automatic limit, which applies to the next request that
    // needs a new segment: twice its size, since it is the largest one.
    cachedArena.setMaxCachedSize (0);
    ASSERT_EQ (55 * SIZE, arena.getTotalSize ());
    std::size_t size = 11 * SIZE;
    void* segment = cachedArena.getSegment (size);
    ASSERT_NE (nullptr, segment);
    ASSERT_EQ (true, arena.getTotalSize () <= 22 * SIZE);
    cachedArena.freeSegment (segment, size);

    cachedArena.releaseAll ();
    ASSERT_EQ (true, arena.getTotalSize () == 0);
    ASSERT_EQ (0, arena.getNumErrors ());
    return 0;
}

/**
 * The limit of the default cached context can be set through its arena.
 */
static int
testMaxCachedSizeContext ()
{
    cookmem::CachedMemContext<CountingArena> memCtx;
    memCtx.getArena ().setMaxCachedSize (1);

    const int numSegments = CountingArena::getTotalSegments ();
    void* ptr = memCtx.allocate (1024 * 1024);
    ASSERT_NE (nullptr, ptr);
    ASSERT_EQ (numSegments + 1, CountingArena::getTotalSegments ());
    // A segment of this size is released right away, and is not cached.
    memCtx.deallocate (ptr);
    ASSERT_EQ (numSegments + 0, CountingArena::getTotalSegments ());
    return 0;
}

/**
 * An arena with a limited amount of memory.  It changes the size even if a
 * request fails.
 */
class LimitedArena
{
public:
    LimitedArena (std::size_t maxSize = 3 * 1024 * 1024)
    : m_maxSize (maxSize)
    {
    }

    void*
    getSegment (std::size_t& size)
    {
        void* ptr = m_arena.getSegment (size);
        // The segment can be larger than requested, so check it afterwards.
        if (ptr != nullptr &&
            m_arena.getTotalSize () > m_maxSize)
        {
            m_arena.freeSegment (ptr, size);
            ptr = nullptr;
        }
        if (ptr == nullptr)
        {
            size = 1;
        }
        return ptr;
    }

    bool
    freeSegment (void* ptr, std::size_t size)
    {
        return m_arena.freeSegment (ptr, size);
    }

    void
    releaseAll ()
    {
    }

    const TrackingArena&
    getTrackingArena () const
    {
        return m_arena;
    }

private:
    TrackingArena   m_arena;
    std::size_t     m_maxSize;
};

/**
 * Cached segments must not make a request fail that would fit without them.
 *
 * @param   maxCachedSize
 *          the limit for the cache.  0 for the automatic limit.
 */
template<class TreeType>
static int
testReleaseForRequest (std::size_t maxCachedSize)
{
    const std::size_t SIZE = 65536;
    const int NUM_SEGMENTS = 4;

    LimitedArena arena (5 * SIZE);
    const TrackingArena& trackingArena = arena.getTrackingArena ();
    cookmem::CachedArena<LimitedArena, TreeType> cachedArena (arena);
    cachedArena.setMaxCachedSize (maxCachedSize);

    void* segments[NUM_SEGMENTS];
    for (int i = 0; i < NUM_SEGMENTS; ++i)
    {
        std::size_t size = SIZE;
        segments[i] = cachedArena.getSegment (size);
        ASSERT_NE (nullptr, segments[i]);
    }
    for (int i = 0; i < NUM_SEGMENTS; ++i)
    {
        cachedArena.freeSegment (segments[i], SIZE);
    }
    ASSERT_EQ (4 * SIZE, trackingArena.getTotalSize ());

    // Only one has to be returned, and the other three stay in the cache.
    std::size_t size = 2 * SIZE;
    void* segment = cachedArena.getSegment (size);
    ASSERT_NE (nullptr, segment);
    ASSERT_EQ (2 * SIZE, size);
    ASSERT_EQ (5 * SIZE, trackingArena.getTotalSize ());

    // This does not fit in any case.  The segment in use is not affected.
    std::size_t largeSize = 4 * SIZE;
    ASSERT_EQ (nullptr, cachedArena.getSegment (largeSize));
    ASSERT_EQ (2 * SIZE, trackingArena.getTotalSize ());
    ASSERT_EQ (true, trackingArena.isSegment (segment, size));

    // This only fits if there is nothing left in the cache.
    std::size_t restSize = 3 * SIZE;
    void* rest = cachedArena.getSegment (restSize);
    ASSERT_NE (nullptr, rest);
    cachedArena.freeSegment (rest, restSize);
    cachedArena.freeSegment (segment, size);
    cachedArena.releaseAll ();
    ASSERT_EQ (true, trackingArena.getTotalSize () == 0);

    // The smallest cached segment is returned first.
    std::size_t smallSize = SIZE;
    void* small1 = cachedArena.getSegment (smallSize);
    segment = cachedArena.getSegment (size);
    ASSERT_NE (nullptr, small1);
    ASSERT_NE (nullptr, segment);
    cachedArena.freeSegment (small1, smallSize);
    cachedArena.freeSegment (segment, size);
    rest = cachedArena.getSegment (restSize);
    ASSERT_NE (nullptr, rest);
    ASSERT_EQ (5 * SIZE, trackingArena.getTotalSize ());
    ASSERT_EQ (true, trackingArena.isSegment (segment, size));
    cachedArena.freeSegment (rest, restSize);

    cachedArena.releaseAll ();
    ASSERT_EQ (true, trackingArena.getTotalSize () == 0);
    ASSERT_EQ (0, trackingArena.getNumErrors ());
    return 0;
}

/**
 * The same with a memory context.
 */
static int
testReleaseForRequestContext ()
{
    cookmem::CachedMemContext<LimitedArena> memCtx;
    void* ptr1 = memCtx.allocate (1000000);
    void* ptr2 = memCtx.allocate (1000000);
    ASSERT_NE (nullptr, ptr1);
    ASSERT_NE (nullptr, ptr2);
    memCtx.deallocate (ptr1);
    memCtx.deallocate (ptr2);

    // The arena has 3 MB, of which 2 MB are now in the cache.
    void* ptr3 = memCtx.allocate (1900000);
    ASSERT_NE (nullptr, ptr3);
    memCtx.deallocate (ptr3);
    return 0;
}

int
main (int argc, const char* argv[])
{
    try
    {
        ASSERT_EQ (0, test1 ());
        ASSERT_EQ (0, testReleaseAll<cookmem::PtrRBTree> ());
        ASSERT_EQ (0, testReleaseAll<cookmem::PtrAVLTree> ());
        ASSERT_EQ (0, testCachedMemContext ());
        ASSERT_EQ (0, testSharedArena ());
        ASSERT_EQ (0, testMallocArena ());
        ASSERT_EQ (0, testLimitCache<cookmem::PtrRBTree> ());
        ASSERT_EQ (0, testLimitCache<cookmem::PtrAVLTree> ());
        ASSERT_EQ (0, testFailedRequest ());
        ASSERT_EQ (0, testFailedRequestLimit ());
        ASSERT_EQ (0, testMixedSegments<cookmem::PtrRBTree> (0));
        ASSERT_EQ (0, testMixedSegments<cookmem::PtrAVLTree> (0));
        ASSERT_EQ (0, testMixedSegments<cookmem::PtrRBTree> (300000));
        ASSERT_EQ (0, testMixedSegments<cookmem::PtrAVLTree> (300000));
        ASSERT_EQ (0, testMaxCachedSize<cookmem::PtrRBTree> ());
        ASSERT_EQ (0, testMaxCachedSize<cookmem::PtrAVLTree> ());
        ASSERT_EQ (0, testMaxCachedSizeContext ());
        ASSERT_EQ (0, testReleaseForRequest<cookmem::PtrRBTree> (0));
        ASSERT_EQ (0, testReleaseForRequest<cookmem::PtrAVLTree> (0));
        ASSERT_EQ (0, testReleaseForRequest<cookmem::PtrRBTree> (1000000));
        ASSERT_EQ (0, testReleaseForRequest<cookmem::PtrAVLTree> (1000000));
        ASSERT_EQ (0, testReleaseForRequestContext ());
    }
    catch (const unittest::UnitTestException& ex)
    {
        std::cout << "Assertion failed at " << ex.getFile () << ":" << ex.getLine () << std::endl;
        return 1;
    }

    return 0;
}
