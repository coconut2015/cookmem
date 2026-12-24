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
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <stdexcept>

#include <cookmem.h>
#include "unittest.h"

static int
test1 ()
{
    cookmem::SimpleMemContext<cookmem::MallocArena> memCtx;

    void* ptr;

    ptr = memCtx.allocate (30);
    ASSERT_NE (nullptr, ptr);
    memCtx.deallocate (ptr);

    ptr = memCtx.allocate (300);
    ASSERT_NE (nullptr, ptr);
    ptr = memCtx.allocate (3000);
    ASSERT_NE (nullptr, ptr);
    ptr = memCtx.allocate (30000);
    ASSERT_NE (nullptr, ptr);
    ptr = memCtx.allocate (30000);
    ASSERT_NE (nullptr, ptr);
    ptr = memCtx.allocate (30000);
    ASSERT_NE (nullptr, ptr);

    return 0;
}

static int
test2 ()
{
    cookmem::SimpleMemContext<cookmem::MallocArena> memCtx;

    void* ptr[10000];

    int size = 8;
    for (int i = 0; i < 10000; ++i)
    {
        size += 8;
        ptr[i] = memCtx.allocate (size);
        ASSERT_NE (nullptr, ptr[i]);
    }

    for (int i = 0; i < 10000; ++i)
    {
        memCtx.deallocate (ptr[i]);
    }

    size = 8;
    for (int i = 0; i < 10000; ++i)
    {
        size += 8;
        ptr[i] = memCtx.allocate (size);
        ASSERT_NE (nullptr, ptr[i]);
    }

    for (int i = 0; i < 10000; ++i)
    {
        memCtx.deallocate (ptr[i]);
    }

    return 0;
}

static int
test3 ()
{
    cookmem::SimpleMemContext<cookmem::MallocArena> memCtx;

    void* ptr[300];

    int size = 300;
    for (int i = 0; i < 300; ++i)
    {
        size += 8;
        ptr[i] = memCtx.allocate (size);
        ASSERT_NE (nullptr, ptr[i]);
    }

    for (int i = 0; i < 300; ++i)
    {
        memCtx.deallocate (ptr[i]);
    }

    size = 300;
    for (int i = 0; i < 300; ++i)
    {
        size += 8;
        ptr[i] = memCtx.allocate (size);
        ASSERT_NE (nullptr, ptr[i]);
    }

    for (int i = 0; i < 300; ++i)
    {
        memCtx.deallocate (ptr[i]);
    }

    return 0;
}

static int
test4 ()
{
    cookmem::SimpleMemContext<cookmem::MallocArena> memCtx;

    memCtx.setTrimEmptySegmentsInterval (2);

    void* ptr[3];

    int size = 8;
    for (int i = 0; i < 3; ++i)
    {
        ptr[i] = memCtx.allocate (size);
        ASSERT_NE (nullptr, ptr[i]);
    }

    memCtx.validate ();

    for (int i = 2; i >= 0; --i)
    {
        memCtx.deallocate (ptr[i]);
    }

    memCtx.validate ();

    return 0;
}

static int
test5 ()
{
    cookmem::SimpleMemContext<cookmem::MallocArena> memCtx;
    const int NUM = 3;

    memCtx.setTrimEmptySegmentsInterval (2);

    void* ptr[NUM];

    int size = 8;
    for (int i = 0; i < NUM; ++i)
    {
        ptr[i] = memCtx.allocate (size);
        ASSERT_NE (nullptr, ptr[i]);
    }

    memCtx.validate ();

    for (int i = 0; i < NUM; ++i)
    {
        memCtx.deallocate (ptr[i]);
    }

    memCtx.validate ();

    size = 8;
    for (int i = 0; i < NUM; ++i)
    {
        ptr[i] = memCtx.allocate (size);
        ASSERT_NE (nullptr, ptr[i]);
    }

    memCtx.validate ();

    for (int i = 0; i < NUM; ++i)
    {
        memCtx.deallocate (ptr[i]);
    }

    memCtx.validate ();

    return 0;
}

static int
test6 ()
{
    cookmem::MallocArena arena (256);
    cookmem::NoActionMemLogger logger;
    cookmem::MemContext<cookmem::MallocArena, cookmem::NoActionMemLogger> memCtx (arena, logger);

    memCtx.getPool ().setFootprintLimit (256);
    memCtx.setTrimEmptySegmentsInterval (100);

    void* first = memCtx.allocate (8);
    void* second = memCtx.allocate (8);
    void* third = memCtx.allocate (8);
    void* last = memCtx.allocate (112);
    ASSERT_NE (nullptr, first);
    ASSERT_NE (nullptr, second);
    ASSERT_NE (nullptr, third);
    ASSERT_NE (nullptr, last);

    // A request that needs two adjacent small chunks merged into one.  The
    // chunk header is two size_t.
    const std::size_t overhead = 2 * sizeof (std::size_t);
    const std::size_t mergedSize = 2 * memCtx.getSize (first) + overhead;

    memCtx.deallocate (first);
    memCtx.deallocate (second);
    memCtx.validate ();

    void* merged = memCtx.allocate (mergedSize);
    ASSERT_EQ (first, merged);

    memCtx.deallocate (third);
    memCtx.deallocate (last);
    memCtx.deallocate (merged);
    memCtx.validate ();

    first = memCtx.allocate (8);
    second = memCtx.allocate (8);
    third = memCtx.allocate (8);
    last = memCtx.allocate (112);
    ASSERT_NE (nullptr, first);
    ASSERT_NE (nullptr, second);
    ASSERT_NE (nullptr, third);
    ASSERT_NE (nullptr, last);

    memCtx.deallocate (third);
    memCtx.deallocate (second);
    memCtx.validate ();

    merged = memCtx.allocate (mergedSize);
    ASSERT_EQ (second, merged);

    memCtx.deallocate (first);
    memCtx.deallocate (last);
    memCtx.deallocate (merged);
    memCtx.validate ();

    return 0;
}

/**
 * Free memory in allocation order, so that each freed chunk merges into the
 * free chunk before it.  This exercises growing free chunks in place, both
 * for the designated victim and for chunks in the tree bins.
 */
template<class MemCtx>
static int
freeInAllocationOrder (MemCtx& memCtx)
{
    const int count = 2000;
    void* ptrs[count];

    for (int round = 0; round < 3; ++round)
    {
        for (int i = 0; i < count; ++i)
        {
            // Mostly small blocks, with a large block every 50 to break the
            // merged chunks into different tree bins.
            ptrs[i] = memCtx.allocate ((i % 50 == 49) ? 3000 : 24 + (i % 3) * 40);
            ASSERT_NE (nullptr, ptrs[i]);
        }
        memCtx.validate ();

        // Keep every 400th block, so the merged chunks stay in the bins
        // instead of becoming one empty segment.
        for (int i = 0; i < count; ++i)
        {
            if (i % 400 != 399)
            {
                memCtx.deallocate (ptrs[i]);
                ptrs[i] = nullptr;
            }
            if (i % 97 == 0)
            {
                memCtx.validate ();
            }
        }
        memCtx.validate ();

        for (int i = 0; i < count; ++i)
        {
            memCtx.deallocate (ptrs[i]);
        }
        memCtx.validate ();
    }

    return 0;
}

static int
test7 ()
{
    cookmem::SimpleMemContext<cookmem::MallocArena> rbCtx;
    ASSERT_EQ (0, freeInAllocationOrder (rbCtx));

    cookmem::SimpleMemContext<cookmem::MallocArena, cookmem::NoActionMemLogger, cookmem::PtrAVLTree> avlCtx;
    ASSERT_EQ (0, freeInAllocationOrder (avlCtx));

    return 0;
}

/**
 * Random allocation sizes and free orders, checked with validate ().  The
 * contents of each block are also checked before it is freed.
 */
template<class MemCtx>
static int
randomAllocations (MemCtx& memCtx, unsigned int seed)
{
    const int maxBlocks = 600;
    unsigned char* ptrs[maxBlocks];
    std::size_t sizes[maxBlocks];
    int numBlocks = 0;

    for (int round = 0; round < 8; ++round)
    {
        // allocate
        const int numAllocs = 100 + (int) ((seed >> 8) % 400);
        for (int i = 0; i < numAllocs && numBlocks < maxBlocks; ++i)
        {
            seed = seed * 1664525u + 1013904223u;
            const unsigned int r = seed >> 8;
            const std::size_t size = (r % 8 == 0) ? 1 + r % 70000 : 1 + r % 2000;
            unsigned char* ptr = static_cast<unsigned char*> (memCtx.allocate (size));
            ASSERT_NE (nullptr, ptr);
            std::memset (ptr, (unsigned char) size, size);
            ptrs[numBlocks] = ptr;
            sizes[numBlocks] = size;
            ++numBlocks;
        }
        memCtx.validate ();

        // free some of the blocks, in allocation order, in reverse order or
        // in random order
        const int numFrees = numBlocks * (1 + round % 3) / 4;
        for (int i = 0; i < numFrees; ++i)
        {
            seed = seed * 1664525u + 1013904223u;
            int index;
            switch (round % 3)
            {
                case 0: index = 0; break;
                case 1: index = numBlocks - 1; break;
                default: index = (int) ((seed >> 8) % numBlocks); break;
            }

            for (std::size_t j = 0; j < sizes[index]; ++j)
            {
                ASSERT_EQ ((unsigned char) sizes[index], ptrs[index][j]);
            }
            memCtx.deallocate (ptrs[index]);

            // keep the remaining blocks in allocation order
            --numBlocks;
            for (int j = index; j < numBlocks; ++j)
            {
                ptrs[j] = ptrs[j + 1];
                sizes[j] = sizes[j + 1];
            }

            if (i % 23 == 0)
            {
                memCtx.validate ();
            }
        }
        memCtx.validate ();
    }

    for (int i = 0; i < numBlocks; ++i)
    {
        memCtx.deallocate (ptrs[i]);
    }
    memCtx.validate ();

    return 0;
}

static int
test8 ()
{
    for (unsigned int seed = 1; seed <= 6; ++seed)
    {
        cookmem::SimpleMemContext<cookmem::MallocArena> rbCtx;
        ASSERT_EQ (0, randomAllocations (rbCtx, seed * 7919u));

        cookmem::SimpleMemContext<cookmem::MallocArena, cookmem::NoActionMemLogger, cookmem::PtrAVLTree> avlCtx;
        ASSERT_EQ (0, randomAllocations (avlCtx, seed * 7919u));
    }

    return 0;
}

/**
 * The footprint goes down when empty segments are released, so a context
 * with a footprint limit keeps working when memory is freed and reused.
 */
static int
test9 ()
{
    cookmem::SimpleMemContext<cookmem::MallocArena> memCtx;
    const std::size_t limit = 1024 * 1024;

    memCtx.setFootprintLimit (limit);
    ASSERT_EQ (limit, memCtx.getFootprintLimit ());
    ASSERT_EQ (std::size_t (0), memCtx.getFootprint ());

    // Each block needs its own segment.
    void* ptrs[4];
    for (int i = 0; i < 4; ++i)
    {
        ptrs[i] = memCtx.allocate (200 * 1024);
        ASSERT_NE (nullptr, ptrs[i]);
    }
    const std::size_t footprint = memCtx.getFootprint ();
    ASSERT_EQ (true, footprint >= 4 * 200 * 1024);
    ASSERT_EQ (true, footprint <= limit);
    ASSERT_EQ (footprint, memCtx.getMaxFootprint ());

    // Release empty segments on every deallocation.
    memCtx.setTrimEmptySegmentsInterval (1);
    for (int i = 0; i < 4; ++i)
    {
        memCtx.deallocate (ptrs[i]);
    }
    ASSERT_EQ (std::size_t (0), memCtx.getFootprint ());
    ASSERT_EQ (footprint, memCtx.getMaxFootprint ());
    memCtx.validate ();

    // Allocate and free repeatedly, releasing the segment every time.  The
    // footprint must not keep growing toward the limit.
    for (int round = 0; round < 50; ++round)
    {
        void* ptr = memCtx.allocate (500 * 1024);
        ASSERT_NE (nullptr, ptr);
        memCtx.deallocate (ptr);
        ASSERT_EQ (std::size_t (0), memCtx.getFootprint ());
    }
    memCtx.validate ();

    return 0;
}

/**
 * Empty segments count toward the footprint until they are released, so an
 * allocation that would go over the footprint limit must release them
 * first instead of failing.  This uses the default trimming interval.
 */
static int
test10 ()
{
    const std::size_t limit = 1024 * 1024;
    {
        cookmem::SimpleMemContext<cookmem::MallocArena> memCtx;
        memCtx.setFootprintLimit (limit);

        // Blocks below the immediate release threshold, each in a segment
        // of its own, which stays after the block is freed.
        void* ptrs[4];
        for (int i = 0; i < 4; ++i)
        {
            ptrs[i] = memCtx.allocate (200 * 1024);
            ASSERT_NE (nullptr, ptrs[i]);
        }
        for (int i = 0; i < 4; ++i)
        {
            memCtx.deallocate (ptrs[i]);
        }
        ASSERT_EQ (true, memCtx.getFootprint () >= 4 * 200 * 1024);

        // Nothing is in use, so a large block fits once the empty segments
        // are released.
        void* big = memCtx.allocate (900 * 1024);
        ASSERT_NE (nullptr, big);
        ASSERT_EQ (true, memCtx.getFootprint () <= limit);
        memCtx.validate ();
        memCtx.deallocate (big);
    }

    // A buffer that grows by reallocation moves to a new segment again and
    // again, leaving empty segments behind.
    {
        cookmem::SimpleMemContext<> memCtx;
        memCtx.setFootprintLimit (limit);
        void* buffer = nullptr;
        std::size_t size = 0;
        for (;;)
        {
            void* grown = memCtx.reallocate (buffer, size + 4096);
            if (grown == nullptr)
            {
                break;
            }
            buffer = grown;
            size += 4096;
        }
        // Moving needs the old and the new buffer at the same time, so the
        // buffer can reach about half of the limit.
        ASSERT_EQ (true, size >= 400 * 1024);
        ASSERT_EQ (true, memCtx.getFootprint () <= limit);
        memCtx.validate ();
        memCtx.deallocate (buffer);
    }
    return 0;
}

/**
 * An arena like one written by a user, without the getSegment () that takes
 * a maximum size.  It rounds segments up to 64 KB and counts them.
 */
class RoundingArena
{
public:
    void*
    getSegment (std::size_t& size)
    {
        size = (size + 65535) & ~static_cast<std::size_t> (65535);
        ++m_numSegments;
        return malloc (size);
    }

    bool
    freeSegment (void* ptr, std::size_t)
    {
        --m_numSegments;
        free (ptr);
        return false;
    }

    int m_numSegments = 0;
};

/**
 * An arena with an unrelated getSegment () that takes two arguments, which the
 * pool must not use.
 */
class UnrelatedOverloadArena : public RoundingArena
{
public:
    using RoundingArena::getSegment;

    void*
    getSegment (std::size_t&, std::size_t, bool = false)
    {
        throw std::logic_error ("unrelated function called");
    }
};

/** An arena that only inherits the functions of MmapArena. */
class InheritedArena : public cookmem::MmapArena
{
};

/**
 * An arena that replaces the getSegment () of MmapArena.  The pool must not
 * go past it to the one with the maximum size.
 */
class ReplacedArena : public cookmem::MmapArena
{
public:
    void*
    getSegment (std::size_t& size)
    {
        ++m_numCalls;
        return cookmem::MmapArena::getSegment (size);
    }

    int m_numCalls = 0;
};

/** A cache tree that only has the functions CachedArena needs. */
class MinimalTree
{
public:
    void*
    remove (std::size_t& size)
    {
        return m_tree.remove (size);
    }

    void
    add (void* ptr, std::size_t size)
    {
        m_tree.add (ptr, size);
    }

private:
    cookmem::PtrRBTree m_tree;
};

/** Counts how often the arena was asked for a segment without success. */
class FailureLogger : public cookmem::NoActionMemLogger
{
public:
    void
    logGetSegment (void* segment, std::size_t)
    {
        if (segment == nullptr)
        {
            ++m_numFailures;
        }
    }

    int m_numFailures = 0;
};

/**
 * Allocate until the footprint limit is reached.  The footprint must never go
 * over the limit, even though arenas return segments larger than requested.
 */
template<class Context>
static void
checkFootprintLimit (Context& memCtx, std::size_t limit, std::size_t size)
{
    memCtx.setFootprintLimit (limit);
    std::size_t count = 0;
    while (memCtx.allocate (size) != nullptr)
    {
        ++count;
        ASSERT_EQ (true, memCtx.getFootprint () <= limit);
    }
    ASSERT_EQ (true, count > 0);
    memCtx.validate ();
}

/**
 * The footprint limit applies to the size of the segment the arena returns,
 * not only to the size requested.
 */
static int
test11 ()
{
    // The minimum segment size, 64 KB, does not fit in the limit, or in what
    // is left of it after the first segments.  Odd limits must work too.
    const std::size_t limits[] = { 1024, 1029, 65536, 100000, 200001 };
    for (std::size_t limit : limits)
    {
        cookmem::SimpleMemContext<cookmem::MmapArena> mmapCtx;
        checkFootprintLimit (mmapCtx, limit, 100);
        cookmem::SimpleMemContext<cookmem::MallocArena> mallocCtx;
        checkFootprintLimit (mallocCtx, limit, 100);
        cookmem::CachedMemContext<> cachedCtx;
        checkFootprintLimit (cachedCtx, limit, 100);
        cookmem::SimpleMemContext<InheritedArena> inheritedCtx;
        checkFootprintLimit (inheritedCtx, limit, 100);
    }
    {
        cookmem::SimpleMemContext<ReplacedArena> memCtx;
        memCtx.setFootprintLimit (1024);
        ASSERT_EQ (nullptr, memCtx.allocate (100));
        ASSERT_EQ (1, memCtx.getArena ().m_numCalls);
        memCtx.setFootprintLimit (65536);
        ASSERT_NE (nullptr, memCtx.allocate (100));
        ASSERT_EQ (2, memCtx.getArena ().m_numCalls);
    }

    // A cached segment that is too large is left in the cache, and a new one
    // that fits is obtained instead.
    {
        cookmem::CachedMemContext<> memCtx;
        memCtx.deallocate (memCtx.allocate (1024 * 1024));
        ASSERT_EQ (std::size_t (0), memCtx.getFootprint ());
        checkFootprintLimit (memCtx, 200000, 50000);

        // It is still there for a request that needs it.
        memCtx.releaseAll ();
        memCtx.setFootprintLimit (0);
        ASSERT_NE (nullptr, memCtx.allocate (900 * 1024));
        ASSERT_EQ (true, memCtx.getFootprint () > 1024 * 1024);
    }

    // The buffer of a FixedArena is always used whole.
    {
        static char buffer[8192];
        cookmem::FixedArena arena (buffer, sizeof (buffer));
        cookmem::NoActionMemLogger logger;
        cookmem::MemContext<cookmem::FixedArena, cookmem::NoActionMemLogger> memCtx (arena, logger);
        memCtx.setFootprintLimit (4096);
        ASSERT_EQ (nullptr, memCtx.allocate (100));
        ASSERT_EQ (std::size_t (0), memCtx.getFootprint ());
        // The rejected segment went back to the arena.
        memCtx.setFootprintLimit (sizeof (buffer));
        ASSERT_NE (nullptr, memCtx.allocate (100));
    }

    // An arena without the maximum size: a segment that is too large is
    // returned to it, after empty segments are released to make room.
    {
        RoundingArena arena;
        cookmem::StatsLogger logger;
        cookmem::MemContext<RoundingArena, cookmem::StatsLogger> memCtx (arena, logger);
        memCtx.setFootprintLimit (150000);
        ASSERT_NE (nullptr, memCtx.allocate (40000));
        void* second = memCtx.allocate (40000);
        ASSERT_NE (nullptr, second);
        ASSERT_EQ (2, arena.m_numSegments);
        // The estimate fits in what is left, but the segment does not.
        memCtx.setFootprintLimit (190000);
        ASSERT_EQ (nullptr, memCtx.allocate (50000));
        ASSERT_EQ (2, arena.m_numSegments);
        ASSERT_EQ (std::size_t (131072), memCtx.getFootprint ());
        ASSERT_EQ (std::size_t (131072), logger.getStats ().getCurrentSegmentSize ());

        // This request needs 128 KB, which only fits after the segment that
        // became empty is released.
        memCtx.deallocate (second);
        memCtx.setFootprintLimit (65536 * 2 + 70000);
        ASSERT_NE (nullptr, memCtx.allocate (66000));
        ASSERT_EQ (std::size_t (65536 * 3), memCtx.getFootprint ());
        memCtx.validate ();
    }

    // The logger is told when the arena has no suitable segment, but not when
    // the limit is reached without asking the arena.
    {
        UnrelatedOverloadArena arena;
        FailureLogger logger;
        cookmem::MemContext<UnrelatedOverloadArena, FailureLogger> memCtx (arena, logger);
        memCtx.setFootprintLimit (1024);
        ASSERT_EQ (nullptr, memCtx.allocate (2000));
        ASSERT_EQ (0, logger.m_numFailures);
        ASSERT_EQ (nullptr, memCtx.allocate (100));
        ASSERT_EQ (1, logger.m_numFailures);
        ASSERT_EQ (0, arena.m_numSegments);
        memCtx.setFootprintLimit (65536);
        ASSERT_NE (nullptr, memCtx.allocate (100));
    }

    // A cached segment is used if its size is exactly what is left.
    {
        typedef cookmem::CachedArena<RoundingArena, MinimalTree> Cache;
        RoundingArena arena;
        Cache cache (arena);
        cookmem::NoActionMemLogger logger;
        {
            cookmem::MemContext<Cache, cookmem::NoActionMemLogger> memCtx (cache, logger);
            ASSERT_NE (nullptr, memCtx.allocate (100000));
            memCtx.releaseAll ();
            ASSERT_EQ (1, arena.m_numSegments);

            memCtx.setFootprintLimit (131072 - 16);
            ASSERT_NE (nullptr, memCtx.allocate (100));
            ASSERT_EQ (std::size_t (65536), memCtx.getFootprint ());
            ASSERT_EQ (2, arena.m_numSegments);

            memCtx.setFootprintLimit (65536 + 131072);
            ASSERT_NE (nullptr, memCtx.allocate (100000));
            ASSERT_EQ (std::size_t (65536 + 131072), memCtx.getFootprint ());
            ASSERT_EQ (2, arena.m_numSegments);
            memCtx.validate ();
        }
        cache.releaseAll ();
        ASSERT_EQ (0, arena.m_numSegments);
    }
    return 0;
}

/**
 * Arenas keep to the maximum size when they are called directly, and only
 * change the size when they return a segment.
 */
template<class Arena>
static void
checkMaxSegmentSize ()
{
    Arena arena;

    // The minimum size is reduced to the maximum size.
    std::size_t size = 1024;
    void* segment = arena.getSegment (size, 4096);
    ASSERT_NE (nullptr, segment);
    ASSERT_EQ (std::size_t (4096), size);
    arena.freeSegment (segment, size);

    // A maximum size above the minimum size changes nothing.
    size = 1024;
    segment = arena.getSegment (size, 1024 * 1024);
    ASSERT_NE (nullptr, segment);
    ASSERT_EQ (cookmem::DEFAULT_MIN_SEGMENT_SIZE, size);
    arena.freeSegment (segment, size);

    size = 4096;
    segment = arena.getSegment (size, 4096);
    ASSERT_NE (nullptr, segment);
    ASSERT_EQ (std::size_t (4096), size);
    arena.freeSegment (segment, size);

    // An odd maximum size is rounded down, so that the segment is aligned.
    size = 1024;
    segment = arena.getSegment (size, 4097);
    ASSERT_NE (nullptr, segment);
    ASSERT_EQ (std::size_t (4096), size);
    arena.freeSegment (segment, size);

    // A request above the maximum size fails.
    size = 8192;
    ASSERT_EQ (nullptr, arena.getSegment (size, 4096));
    ASSERT_EQ (std::size_t (8192), size);

    // The system cannot provide the minimum size.
    // It is volatile, since GCC warns if it sees the size.
    volatile std::size_t hugeSize = ~static_cast<std::size_t> (0) - 65535;
    Arena hugeArena (hugeSize);
    size = 1024;
    ASSERT_EQ (nullptr, hugeArena.getSegment (size));
    ASSERT_EQ (std::size_t (1024), size);
    ASSERT_EQ (nullptr, hugeArena.getSegment (size, hugeSize));
    ASSERT_EQ (std::size_t (1024), size);
}

static int
test12 ()
{
    checkMaxSegmentSize<cookmem::MallocArena> ();
    checkMaxSegmentSize<cookmem::MmapArena> ();

    // The size does not change either when the segment of the underlying arena
    // is too large, and the segment is returned.
    RoundingArena arena;
    cookmem::CachedArena<RoundingArena> cachedArena (arena);
    std::size_t size = 1024;
    ASSERT_EQ (nullptr, cachedArena.getSegment (size, 4096));
    ASSERT_EQ (std::size_t (1024), size);
    ASSERT_EQ (0, arena.m_numSegments);
    return 0;
}

int
main (int argc, const char* argv[])
{
    try
    {
        ASSERT_EQ (0, test1 ());
        ASSERT_EQ (0, test2 ());
        ASSERT_EQ (0, test3 ());
        ASSERT_EQ (0, test4 ());
        ASSERT_EQ (0, test5 ());
        ASSERT_EQ (0, test6 ());
        ASSERT_EQ (0, test7 ());
        ASSERT_EQ (0, test8 ());
        ASSERT_EQ (0, test9 ());
        ASSERT_EQ (0, test10 ());
        ASSERT_EQ (0, test11 ());
        ASSERT_EQ (0, test12 ());
    }
    catch (const unittest::UnitTestException& ex)
    {
        std::cout << "Assertion failed at " << ex.getFile () << ":" << ex.getLine () << std::endl;
        return 1;
    }
    return 0;
}
