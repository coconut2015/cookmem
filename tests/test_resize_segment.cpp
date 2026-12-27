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
// Tests for ArenaTraits, and for growing memory by resizing its segment.
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <map>
#include <random>
#include <vector>

#include <cookmem.h>
#include "unittest.h"

/**
 * An arena that can resize segments.  A resized segment always moves, and the
 * old one is freed, so AddressSanitizer finds any use of an old address.
 */
class ResizeArena
{
public:
    ResizeArena ()
    : m_maxSize (~static_cast<std::size_t> (0)),
      m_maxTotalSize (~static_cast<std::size_t> (0)),
      m_numGets (0),
      m_numResizes (0),
      m_numErrors (0)
    {
    }

    ~ResizeArena ()
    {
        for (std::map<void*, std::size_t>::iterator iter = m_segments.begin (); iter != m_segments.end (); ++iter)
        {
            std::free (iter->first);
        }
    }

    void*
    getSegment (std::size_t& size)
    {
        if (size > m_maxTotalSize - getTotalSize ())
        {
            return nullptr;
        }
        void* ptr = std::malloc (size);
        if (ptr != nullptr)
        {
            ++m_numGets;
            m_segments[ptr] = size;
        }
        return ptr;
    }

    bool
    freeSegment (void* ptr, std::size_t size)
    {
        if (!isSegment (ptr, size))
        {
            ++m_numErrors;
            return true;
        }
        m_segments.erase (ptr);
        std::free (ptr);
        return false;
    }

    void
    releaseAll ()
    {
    }

    void*
    resizeSegment (void* ptr, std::size_t oldSize, std::size_t newSize)
    {
        if (!isSegment (ptr, oldSize))
        {
            ++m_numErrors;
            return nullptr;
        }
        if (newSize > m_maxSize ||
            newSize - oldSize > m_maxTotalSize - getTotalSize ())
        {
            return nullptr;
        }
        void* newPtr = std::malloc (newSize);
        if (newPtr == nullptr)
        {
            return nullptr;
        }
        std::memcpy (newPtr, ptr, oldSize < newSize ? oldSize : newSize);
        m_segments.erase (ptr);
        std::free (ptr);
        m_segments[newPtr] = newSize;
        ++m_numResizes;
        return newPtr;
    }

    /** Make resizeSegment () fail for larger sizes. */
    void setMaxSize (std::size_t maxSize) { m_maxSize = maxSize; }

    /** Limit the total size of the segments, like a system without memory. */
    void setMaxTotalSize (std::size_t maxTotalSize) { m_maxTotalSize = maxTotalSize; }

    std::size_t getNumGets () const { return m_numGets; }
    std::size_t getNumResizes () const { return m_numResizes; }
    std::size_t getNumErrors () const { return m_numErrors; }
    std::size_t getNumSegments () const { return m_segments.size (); }

    std::size_t
    getTotalSize () const
    {
        std::size_t total = 0;
        for (std::map<void*, std::size_t>::const_iterator iter = m_segments.begin (); iter != m_segments.end (); ++iter)
        {
            total += iter->second;
        }
        return total;
    }

private:
    bool
    isSegment (void* ptr, std::size_t size) const
    {
        std::map<void*, std::size_t>::const_iterator iter = m_segments.find (ptr);
        return iter != m_segments.end () &&
               iter->second == size;
    }

    std::map<void*, std::size_t>    m_segments;
    std::size_t                     m_maxSize;
    std::size_t                     m_maxTotalSize;
    std::size_t                     m_numGets;
    std::size_t                     m_numResizes;
    std::size_t                     m_numErrors;
};

/** A derived arena, which does not inherit the flags. */
class DerivedArena : public cookmem::MmapArena
{
};

/** A derived arena that uses the flags of its base class. */
class DerivedResizeArena : public cookmem::MmapArena
{
};

namespace cookmem
{

template<>
struct ArenaTraits<ResizeArena>
{
    static const unsigned int flags = ARENA_RESIZE;
};

template<>
struct ArenaTraits<DerivedResizeArena> : ArenaTraits<MmapArena>
{
};

}   // namespace cookmem

// These instantiate every function, but must not need the ones that the arena
// does not have.
template class cookmem::CachedArena<cookmem::MallocArena>;
template class cookmem::MemPool<cookmem::MallocArena, cookmem::NoActionMemLogger>;
template class cookmem::MemPool<ResizeArena, cookmem::NoActionMemLogger>;

typedef cookmem::SimpleMemContext<ResizeArena> ResizeContext;

static const std::size_t KB = 1024;

template<class Arena>
static bool
canResize ()
{
    return (cookmem::ArenaTraits<Arena>::flags & cookmem::ARENA_RESIZE) != 0;
}

static void
fill (void* ptr, std::size_t size, unsigned int seed)
{
    unsigned char* data = static_cast<unsigned char*> (ptr);
    for (std::size_t i = 0; i < size; ++i)
    {
        data[i] = static_cast<unsigned char> (i * 7 + (i >> 8) + seed);
    }
}

static bool
isFilled (const void* ptr, std::size_t size, unsigned int seed)
{
    const unsigned char* data = static_cast<const unsigned char*> (ptr);
    for (std::size_t i = 0; i < size; ++i)
    {
        if (data[i] != static_cast<unsigned char> (i * 7 + (i >> 8) + seed))
        {
            return false;
        }
    }
    return true;
}

/**
 * Arenas have no flags unless ArenaTraits is specialized for exactly that type.
 */
static int
testFlags ()
{
    ASSERT_EQ (false, canResize<cookmem::MemArena> ());
    ASSERT_EQ (false, canResize<cookmem::FixedArena> ());
    ASSERT_EQ (false, canResize<cookmem::MallocArena> ());
    ASSERT_EQ (false, canResize<DerivedArena> ());
    ASSERT_EQ (false, canResize<cookmem::CachedArena<cookmem::MallocArena> > ());
    ASSERT_EQ (false, canResize<cookmem::CachedArena<DerivedArena> > ());

    ASSERT_EQ (true, canResize<ResizeArena> ());
    ASSERT_EQ (true, canResize<cookmem::CachedArena<ResizeArena> > ());
    ASSERT_EQ (true, (canResize<cookmem::CachedArena<cookmem::CachedArena<ResizeArena>, cookmem::PtrAVLTree> > ()));

#if defined(__linux__) && defined(MREMAP_MAYMOVE)
    const bool expected = true;
#else
    const bool expected = false;
#endif
    ASSERT_EQ (expected, canResize<cookmem::MmapArena> ());
    ASSERT_EQ (expected, canResize<DerivedResizeArena> ());
    ASSERT_EQ (expected, canResize<cookmem::CachedArena<cookmem::MmapArena> > ());
    return 0;
}

/**
 * Resize the first, a middle and the last segment of the segment list.
 */
static int
testSegmentList ()
{
    for (int index = 0; index < 3; ++index)
    {
        ResizeContext memCtx;
        const std::size_t size = 300 * KB;
        void* ptrs[3];
        for (int i = 0; i < 3; ++i)
        {
            ptrs[i] = memCtx.allocate (size);
            fill (ptrs[i], size, i);
        }
        ASSERT_EQ (3u, memCtx.getArena ().getNumGets ());

        void* oldPtr = ptrs[index];
        ptrs[index] = memCtx.reallocate (oldPtr, 2 * size);
        ASSERT_NE (nullptr, ptrs[index]);
        memCtx.validate ();
        ASSERT_EQ (3u, memCtx.getArena ().getNumGets ());
        ASSERT_EQ (1u, memCtx.getArena ().getNumResizes ());
        ASSERT_EQ (memCtx.getArena ().getTotalSize (), memCtx.getFootprint ());
        ASSERT_EQ (memCtx.getFootprint (), memCtx.getMaxFootprint ());
        for (int i = 0; i < 3; ++i)
        {
            ASSERT_EQ (true, memCtx.contains (ptrs[i], true));
            ASSERT_EQ (true, isFilled (ptrs[i], size, i));
        }
        fill (ptrs[index], 2 * size, index);
        memCtx.validate ();

        for (int i = 0; i < 3; ++i)
        {
            memCtx.deallocate (ptrs[i]);
            memCtx.validate ();
        }
        ASSERT_EQ (0u, memCtx.getFootprint ());
        ASSERT_EQ (0u, memCtx.getArena ().getNumSegments ());
        ASSERT_EQ (0u, memCtx.getArena ().getNumErrors ());
    }
    return 0;
}

/**
 * Memory is copied if it is small, or if other memory is in its segment.
 */
static int
testCopied ()
{
    {
        ResizeContext memCtx;
        void* ptr = memCtx.allocate (cookmem::MIN_RESIZE_SEGMENT_SIZE - 64);
        fill (ptr, 1000, 1);
        ptr = memCtx.reallocate (ptr, 1000 * KB);
        ASSERT_EQ (true, isFilled (ptr, 1000, 1));
        ASSERT_EQ (0u, memCtx.getArena ().getNumResizes ());
    }
    // Get a segment of 900 KB, and put two or three allocations in it.
    for (int mode = 0; mode < 4; ++mode)
    {
        ResizeContext memCtx;
        const std::size_t size = 300 * KB;
        void* big = memCtx.allocate (900 * KB);
        ASSERT_EQ (true, memCtx.resizeInPlace (big, size));
        void* second = memCtx.allocate (size - 1 * KB);
        void* third = memCtx.allocate (200 * KB);
        ASSERT_EQ (1u, memCtx.getArena ().getNumGets ());

        void* ptr = big;
        switch (mode)
        {
            case 0:     // The next chunk is in use.
                break;
            case 1:     // The next chunk is free, but not the last one.
                memCtx.deallocate (second);
                break;
            case 2:     // The chunk before it is in use.
                ptr = second;
                memCtx.deallocate (third);
                break;
            case 3:     // The chunk before it is free.
                ptr = second;
                memCtx.deallocate (big);
                memCtx.deallocate (third);
                break;
        }
        fill (ptr, size - 1 * KB, mode);
        ptr = memCtx.reallocate (ptr, 1000 * KB);
        ASSERT_NE (nullptr, ptr);
        memCtx.validate ();
        ASSERT_EQ (true, isFilled (ptr, size - 1 * KB, mode));
        ASSERT_EQ (0u, memCtx.getArena ().getNumResizes ());
        ASSERT_EQ (2u, memCtx.getArena ().getNumGets ());
        ASSERT_EQ (0u, memCtx.getArena ().getNumErrors ());
        ASSERT_EQ (memCtx.getArena ().getTotalSize (), memCtx.getFootprint ());
    }
    return 0;
}

/**
 * The free memory after the allocation is used or stays free, also if the
 * segment cannot be resized.
 */
static int
testFreeRest ()
{
    // The free rest is a small or a large chunk.  With another large free
    // chunk, a large one is in a tree instead of the designated victim.
    const std::size_t restSizes[] = { 100, 100 * KB };
    for (int mode = 0; mode < 8; ++mode)
    {
        const std::size_t restSize = restSizes[mode & 1];
        const bool otherFree = (mode & 2) != 0;
        const bool fails = (mode & 4) != 0;

        ResizeContext memCtx;
        if (otherFree)
        {
            memCtx.deallocate (memCtx.allocate (200 * KB));
        }
        const std::size_t size = 300 * KB;
        void* ptr = memCtx.allocate (size + restSize);
        fill (ptr, size, mode);
        ASSERT_EQ (true, memCtx.resizeInPlace (ptr, size));
        memCtx.validate ();

        if (fails)
        {
            memCtx.getArena ().setMaxSize (0);
        }
        void* newPtr = memCtx.reallocate (ptr, 900 * KB);
        ASSERT_NE (nullptr, newPtr);
        memCtx.validate ();
        ASSERT_EQ (true, isFilled (newPtr, size, mode));
        ASSERT_EQ (fails ? 0u : 1u, memCtx.getArena ().getNumResizes ());
        ASSERT_EQ (memCtx.getArena ().getTotalSize (), memCtx.getFootprint ());
        fill (newPtr, 900 * KB, mode);
        memCtx.validate ();
        memCtx.deallocate (newPtr);
        memCtx.validate ();
        ASSERT_EQ (0u, memCtx.getArena ().getNumErrors ());
    }
    return 0;
}

/**
 * Small steps leave free room after the memory, unless the arena or the
 * footprint limit only allows the size needed.
 */
static int
testRoom ()
{
    const std::size_t size = 800 * KB;
    const std::size_t newSize = size + 1 * KB;
    for (int mode = 0; mode < 3; ++mode)
    {
        ResizeContext memCtx;
        void* ptr = memCtx.allocate (size);
        fill (ptr, size, 5);
        if (mode == 1)
        {
            memCtx.getArena ().setMaxSize (newSize + 1 * KB);
        }
        else if (mode == 2)
        {
            memCtx.setFootprintLimit (newSize + 1 * KB);
        }
        ptr = memCtx.reallocate (ptr, newSize);
        ASSERT_NE (nullptr, ptr);
        memCtx.validate ();
        ASSERT_EQ (true, isFilled (ptr, size, 5));
        ASSERT_EQ (1u, memCtx.getArena ().getNumGets ());
        ASSERT_EQ (1u, memCtx.getArena ().getNumResizes ());
        ASSERT_EQ (mode == 0, memCtx.getFootprint () > newSize + 64 * KB);
        ASSERT_EQ (mode == 0, memCtx.resizeInPlace (ptr, newSize + 64 * KB));
    }
    return 0;
}

/**
 * With a footprint limit, only the added size must fit.
 */
static int
testFootprintLimit ()
{
    const std::size_t limit = 1000 * KB;
    ResizeContext memCtx;
    memCtx.setFootprintLimit (limit);
    void* ptr = memCtx.allocate (600 * KB);
    fill (ptr, 600 * KB, 9);

    // An empty segment counts, until it is released to make room.
    memCtx.deallocate (memCtx.allocate (200 * KB));
    ASSERT_EQ (2u, memCtx.getArena ().getNumSegments ());

    ptr = memCtx.reallocate (ptr, 990 * KB);
    ASSERT_NE (nullptr, ptr);
    memCtx.validate ();
    ASSERT_EQ (true, isFilled (ptr, 600 * KB, 9));
    ASSERT_EQ (1u, memCtx.getArena ().getNumSegments ());
    ASSERT_EQ (true, memCtx.getFootprint () <= limit);

    // Over the limit, the memory is unchanged.
    ASSERT_EQ (nullptr, memCtx.reallocate (ptr, limit));
    memCtx.setFootprintLimit (500 * KB);
    ASSERT_EQ (nullptr, memCtx.reallocate (ptr, limit));
    memCtx.setFootprintLimit (0);
    ASSERT_EQ (nullptr, memCtx.reallocate (ptr, ~static_cast<std::size_t> (0) - 100));
    memCtx.validate ();
    ASSERT_EQ (true, memCtx.contains (ptr, true));
    ASSERT_EQ (true, isFilled (ptr, 600 * KB, 9));
    ASSERT_EQ (1u, memCtx.getArena ().getNumResizes ());
    return 0;
}

/**
 * Padding is checked before the segment is resized, and written again.
 */
static int
testPadding ()
{
    const std::size_t size = 300 * KB;
    {
        ResizeContext memCtx (8);
        memCtx.setPaddingByte (0x5a);
        ASSERT_EQ (0x5a, memCtx.getPaddingByte ());
        ASSERT_EQ (cookmem::DEFAULT_TRIM_EMPTY_SEGMENTS_INTERVAL, memCtx.getTrimEmptySegmentsInterval ());
        char* ptr = static_cast<char*> (memCtx.allocate (size));
        fill (ptr, size, 3);
        ptr = static_cast<char*> (memCtx.reallocate (ptr, 2 * size + 1));
        ASSERT_EQ (1u, memCtx.getArena ().getNumResizes ());
        ASSERT_EQ (2 * size + 1, memCtx.getSize (ptr));
        ASSERT_EQ (true, isFilled (ptr, size, 3));
        for (int i = 1; i <= 8; ++i)
        {
            ASSERT_EQ (0x5a, ptr[2 * size + i]);
        }
        memCtx.validate ();
        memCtx.deallocate (ptr);
    }
    {
        ResizeContext memCtx (8);
        char* ptr = static_cast<char*> (memCtx.allocate (size));
        ptr[size] = 0;
        bool caught = false;
        try
        {
            memCtx.reallocate (ptr, 2 * size);
        }
        catch (const cookmem::Exception& ex)
        {
            caught = true;
            ASSERT_EQ (cookmem::MEM_ERROR_PADDING, ex.getError ());
        }
        ASSERT_EQ (true, caught);
        ASSERT_EQ (0u, memCtx.getArena ().getNumResizes ());
    }
    return 0;
}

/**
 * Growing memory that was freed is reported as before.
 */
static int
testFreed ()
{
    ResizeContext memCtx;
    memCtx.setImmediateReleaseThreshold (0);
    void* ptr = memCtx.allocate (300 * KB);
    memCtx.deallocate (ptr);
    bool caught = false;
    try
    {
        memCtx.reallocate (ptr, 600 * KB);
    }
    catch (const cookmem::Exception& ex)
    {
        caught = true;
        ASSERT_EQ (cookmem::MEM_ERROR_DOUBLE_FREE, ex.getError ());
    }
    ASSERT_EQ (true, caught);
    ASSERT_EQ (0u, memCtx.getArena ().getNumResizes ());
    return 0;
}

/**
 * The statistics count a resized segment as a new one.
 */
static int
testStats ()
{
    cookmem::SimpleMemContext<ResizeArena, cookmem::StatsLogger> memCtx;
    memCtx.setStoringExactSize (true);
    const cookmem::MemStatistics& stats = memCtx.getLogger ().getStats ();

    for (int i = 0; i < 2; ++i)
    {
        // The second time, there is another segment.
        const std::size_t other = i * 200 * KB;
        void* otherPtr = i == 0 ? nullptr : memCtx.allocate (other);
        void* ptr = memCtx.allocate (300 * KB);
        ptr = memCtx.reallocate (ptr, 900 * KB);
        ASSERT_EQ (i + 1u, memCtx.getArena ().getNumResizes ());
        ASSERT_EQ (i + 1u, stats.getCurrentSegments ());
        ASSERT_EQ (memCtx.getFootprint (), stats.getCurrentSegmentSize ());
        ASSERT_EQ (memCtx.getMaxFootprint (), stats.getPeakSegmentSize ());
        ASSERT_EQ (900 * KB + other, stats.getCurrentAllocated ());
        ASSERT_EQ (900 * KB + other, stats.getPeakAllocated ());
        ASSERT_EQ (i + 1u, stats.getNumAllocations () - stats.getNumDeallocations ());
        memCtx.deallocate (ptr);
        ASSERT_EQ (other, stats.getCurrentAllocated ());
        if (otherPtr != nullptr)
        {
            memCtx.deallocate (otherPtr);
        }
        ASSERT_EQ (stats.getNumAllocations (), stats.getNumDeallocations ());
        ASSERT_EQ (stats.getTotalAllocated (), stats.getTotalDeallocated ());
        memCtx.releaseAll ();
    }
    return 0;
}

/**
 * CachedArena passes the request on, and counts the new size.
 */
template<class TreeType>
static int
testCachedArena ()
{
    {
        // The underlying arena cannot resize segments.
        cookmem::MallocArena arena;
        cookmem::CachedArena<cookmem::MallocArena, TreeType> cachedArena (arena);
        std::size_t size = 100 * KB;
        void* seg = cachedArena.getSegment (size);
        ASSERT_EQ (nullptr, cachedArena.resizeSegment (seg, size, 2 * size));
        cachedArena.freeSegment (seg, size);
    }

    ResizeArena arena;
    cookmem::CachedArena<ResizeArena, TreeType> cachedArena (arena);
    void* segments[5];
    for (int i = 0; i < 5; ++i)
    {
        std::size_t size = 100 * KB;
        segments[i] = cachedArena.getSegment (size);
    }
    for (int i = 2; i < 5; ++i)
    {
        cachedArena.freeSegment (segments[i], 100 * KB);
    }
    ASSERT_EQ (300 * KB, cachedArena.getCachedSize ());

    // Then 800 KB are in use, which is the new peak.
    fill (segments[0], 100 * KB, 2);
    void* seg = cachedArena.resizeSegment (segments[0], 100 * KB, 700 * KB);
    ASSERT_NE (nullptr, seg);
    ASSERT_EQ (true, isFilled (seg, 100 * KB, 2));
    ASSERT_EQ (300 * KB, cachedArena.getCachedSize ());
    ASSERT_EQ (1100 * KB, arena.getTotalSize ());

    cachedArena.freeSegment (seg, 700 * KB);
    ASSERT_EQ (1000 * KB, cachedArena.getCachedSize ());

    // The segments in use and in the cache can be twice the peak, 1600 KB.
    seg = cachedArena.resizeSegment (segments[1], 100 * KB, 600 * KB);
    ASSERT_NE (nullptr, seg);
    ASSERT_EQ (1000 * KB, cachedArena.getCachedSize ());
    seg = cachedArena.resizeSegment (seg, 600 * KB, 650 * KB);
    ASSERT_NE (nullptr, seg);
    ASSERT_EQ (900 * KB, cachedArena.getCachedSize ());
    ASSERT_EQ (1550 * KB, arena.getTotalSize ());

    // A failure changes nothing that is in use, but empties the cache.
    arena.setMaxSize (0);
    ASSERT_EQ (nullptr, cachedArena.resizeSegment (seg, 650 * KB, 700 * KB));
    ASSERT_EQ (std::size_t (0), cachedArena.getCachedSize ());
    ASSERT_EQ (650 * KB, arena.getTotalSize ());

    cachedArena.freeSegment (seg, 650 * KB);
    cachedArena.releaseAll ();
    ASSERT_EQ (0u, arena.getNumSegments ());
    ASSERT_EQ (0u, arena.getNumErrors ());
    return 0;
}

/**
 * Buffers grow in the default contexts, which use mremap () on Linux.
 */
template<class Context>
static int
testMmap (int paddingSize)
{
    Context memCtx (static_cast<std::uint8_t> (paddingSize));
    const int NUM = 3;
    void* ptrs[NUM];
    std::size_t size = 1000;
    for (int i = 0; i < NUM; ++i)
    {
        ptrs[i] = memCtx.allocate (size);
        fill (ptrs[i], size, i);
    }
    while (size < 8000 * KB)
    {
        const std::size_t newSize = size + size / 2 + 1;
        for (int i = 0; i < NUM; ++i)
        {
            ptrs[i] = memCtx.reallocate (ptrs[i], newSize);
            ASSERT_NE (nullptr, ptrs[i]);
            ASSERT_EQ (true, isFilled (ptrs[i], size, i));
            fill (ptrs[i], newSize, i);
        }
        memCtx.validate ();
        size = newSize;
    }
    for (int i = 0; i < NUM; ++i)
    {
        ASSERT_EQ (true, isFilled (ptrs[i], size, i));
        memCtx.deallocate (ptrs[i]);
    }
    memCtx.validate ();
    return 0;
}

#if defined(__linux__) && defined(MREMAP_MAYMOVE)
/**
 * MmapArena resizes a segment only if it has the default flags.
 */
static int
testMmapArena ()
{
    {
        cookmem::MmapArena arena;
        std::size_t size = 300 * KB;
        void* seg = arena.getSegment (size);
        fill (seg, size, 4);
        void* newSeg = arena.resizeSegment (seg, size, 3000 * KB);
        ASSERT_NE (nullptr, newSeg);
        ASSERT_EQ (true, isFilled (newSeg, size, 4));
        fill (newSeg, 3000 * KB, 4);
        // Too large for the address space.
        ASSERT_EQ (nullptr, arena.resizeSegment (newSeg, 3000 * KB, ~static_cast<std::size_t> (0) - 1000 * KB));
        ASSERT_EQ (true, isFilled (newSeg, 3000 * KB, 4));
        ASSERT_EQ (false, arena.freeSegment (newSeg, 3000 * KB));
    }
    {
        // The new part of a shared segment would crash when it is used.
        typedef cookmem::MemContext<cookmem::MmapArena, cookmem::NoActionMemLogger> Context;
        cookmem::MmapArena arena (64 * KB, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS);
        cookmem::NoActionMemLogger logger;
        Context memCtx (arena, logger);
        void* ptr = memCtx.allocate (300 * KB);
        fill (ptr, 300 * KB, 6);
        ptr = memCtx.reallocate (ptr, 900 * KB);
        ASSERT_NE (nullptr, ptr);
        ASSERT_EQ (true, isFilled (ptr, 300 * KB, 6));
        fill (ptr, 900 * KB, 6);
    }
    {
        // With the limit, the memory cannot be copied, so this needs mremap ().
        cookmem::SimpleMemContext<> memCtx;
        memCtx.setFootprintLimit (1000 * KB);
        void* ptr = memCtx.allocate (600 * KB);
        fill (ptr, 600 * KB, 8);
        ptr = memCtx.reallocate (ptr, 900 * KB);
        ASSERT_NE (nullptr, ptr);
        ASSERT_EQ (true, isFilled (ptr, 600 * KB, 8));
    }
    return 0;
}
#endif

/**
 * Random allocations of all sizes, compared with what they should contain.
 */
template<class Context>
static int
testRandom (unsigned int seed, int paddingSize, std::size_t footprintLimit)
{
    struct Block
    {
        void*           ptr;
        std::size_t     size;
        unsigned int    seed;
    };

    std::mt19937 random (seed);
    Context memCtx (static_cast<std::uint8_t> (paddingSize));
    memCtx.setFootprintLimit (footprintLimit);
    std::vector<Block> blocks;

    for (int i = 0; i < 600; ++i)
    {
        std::size_t size = 1 + random () % (16u << (random () % 17));
        if (blocks.empty () ||
            random () % 4 == 0)
        {
            Block block = { memCtx.allocate (size), size, i + 0u };
            if (block.ptr != nullptr)
            {
                fill (block.ptr, size, block.seed);
                blocks.push_back (block);
            }
        }
        else
        {
            const std::size_t index = random () % blocks.size ();
            Block& block = blocks[index];
            if (random () % 4 == 0)
            {
                ASSERT_EQ (true, isFilled (block.ptr, block.size, block.seed));
                memCtx.deallocate (block.ptr);
                blocks[index] = blocks.back ();
                blocks.pop_back ();
            }
            else
            {
                if (random () % 2 == 0)
                {
                    size = block.size + block.size / (1 + random () % 20);
                }
                void* ptr = memCtx.reallocate (block.ptr, size);
                if (ptr != nullptr)
                {
                    block.ptr = ptr;
                    ASSERT_EQ (true, isFilled (ptr, block.size < size ? block.size : size, block.seed));
                    block.size = size;
                    fill (ptr, size, block.seed);
                }
            }
        }
        memCtx.validate ();
        ASSERT_EQ (true, footprintLimit == 0 || memCtx.getFootprint () <= footprintLimit);
    }

    for (std::size_t i = 0; i < blocks.size (); ++i)
    {
        ASSERT_EQ (true, isFilled (blocks[i].ptr, blocks[i].size, blocks[i].seed));
        memCtx.deallocate (blocks[i].ptr);
    }
    memCtx.validate ();
    return 0;
}

/**
 * Memory can only grow after segments that are not in use are released.  A copy
 * does not fit even then.
 *
 * @param   footprintLimit
 *          the footprint limit of the context.
 * @param   canRelease
 *          false to keep the other segment in use, so that growing fails.
 */
template<class Context>
static int
testRelease (Context& memCtx, ResizeArena& arena, std::size_t footprintLimit, bool canRelease)
{
    arena.setMaxTotalSize (1000 * KB);
    memCtx.setFootprintLimit (footprintLimit);
    memCtx.setStoringExactSize (true);
    // Keep an empty segment in the pool if there is no cache.
    memCtx.setImmediateReleaseThreshold (footprintLimit != 0 ? 0 : 1);

    char* ptr = static_cast<char*> (memCtx.allocate (600 * KB));
    ASSERT_NE (nullptr, ptr);
    fill (ptr, 600 * KB, 5);
    void* other = memCtx.allocate (300 * KB);
    ASSERT_NE (nullptr, other);
    if (canRelease)
    {
        memCtx.deallocate (other);
    }
    ASSERT_EQ (std::size_t (2), arena.getNumSegments ());

    char* newPtr = static_cast<char*> (memCtx.reallocate (ptr, 900 * KB));
    ASSERT_EQ (canRelease, newPtr != nullptr);
    if (!canRelease)
    {
        // The memory is unchanged.
        ASSERT_EQ (std::size_t (0), arena.getNumResizes ());
        ASSERT_EQ (600 * KB, memCtx.getSize (ptr));
        ASSERT_EQ (true, isFilled (ptr, 600 * KB, 5));
        memCtx.deallocate (other);
        newPtr = ptr;
    }
    else
    {
        ASSERT_EQ (std::size_t (1), arena.getNumResizes ());
        ASSERT_EQ (std::size_t (1), arena.getNumSegments ());
        ASSERT_EQ (900 * KB, memCtx.getSize (newPtr));
        ASSERT_EQ (true, isFilled (newPtr, 600 * KB, 5));
    }
    memCtx.validate ();
    memCtx.deallocate (newPtr);
    memCtx.releaseAllToSystem ();
    ASSERT_EQ (std::size_t (0), arena.getNumSegments ());
    ASSERT_EQ (std::size_t (0), arena.getNumErrors ());
    return 0;
}

static int
testReleaseBeforeResize ()
{
    for (int i = 0; i < 6; ++i)
    {
        const bool canRelease = (i & 1) == 0;
        ResizeArena arena;
        cookmem::NoActionMemLogger logger;
        if (i >= 4)
        {
            // The pool releases the other segment to the cache, and the
            // footprint limit does not allow a copy.
            cookmem::CachedArena<ResizeArena> cachedArena (arena);
            cookmem::MemContext<cookmem::CachedArena<ResizeArena>, cookmem::NoActionMemLogger> memCtx (cachedArena, logger);
            ASSERT_EQ (0, testRelease (memCtx, arena, 1300 * KB, canRelease));
        }
        else if (i < 2)
        {
            // The other segment is in the cache.
            cookmem::CachedArena<ResizeArena> cachedArena (arena);
            cookmem::MemContext<cookmem::CachedArena<ResizeArena>, cookmem::NoActionMemLogger> memCtx (cachedArena, logger);
            ASSERT_EQ (0, testRelease (memCtx, arena, 0, canRelease));
        }
        else
        {
            // The other segment is in the pool, which releases it if there is a
            // footprint limit.
            cookmem::MemContext<ResizeArena, cookmem::NoActionMemLogger> memCtx (arena, logger);
            ASSERT_EQ (0, testRelease (memCtx, arena, 1300 * KB, canRelease));
        }
    }
    return 0;
}

/**
 * CachedArena returns cached segments, smallest first, if the arena has no
 * memory to resize a segment, and only as many as needed.
 */
static int
testCachedRelease ()
{
    ResizeArena arena;
    cookmem::CachedArena<ResizeArena> cachedArena (arena);
    std::size_t sizes[] = { 400 * KB, 100 * KB, 200 * KB, 300 * KB };
    void* segments[4];
    for (int i = 0; i < 4; ++i)
    {
        segments[i] = cachedArena.getSegment (sizes[i]);
        ASSERT_NE (nullptr, segments[i]);
    }
    fill (static_cast<char*> (segments[0]), sizes[0], 7);
    for (int i = 1; i < 4; ++i)
    {
        cachedArena.freeSegment (segments[i], sizes[i]);
    }
    ASSERT_EQ (600 * KB, cachedArena.getCachedSize ());

    // There is enough memory, so the cache is kept.
    arena.setMaxTotalSize (1050 * KB);
    void* ptr = cachedArena.resizeSegment (segments[0], 400 * KB, 450 * KB);
    ASSERT_NE (nullptr, ptr);
    ASSERT_EQ (600 * KB, cachedArena.getCachedSize ());

    // This needs the memory of the smallest cached segment.
    ptr = cachedArena.resizeSegment (ptr, 450 * KB, 500 * KB);
    ASSERT_NE (nullptr, ptr);
    ASSERT_EQ (500 * KB, cachedArena.getCachedSize ());

    // This needs the memory of both others.
    ptr = cachedArena.resizeSegment (ptr, 500 * KB, 900 * KB);
    ASSERT_NE (nullptr, ptr);
    ASSERT_EQ (std::size_t (0), cachedArena.getCachedSize ());
    ASSERT_EQ (std::size_t (1), arena.getNumSegments ());

    // This does not fit even without a cache.
    ASSERT_EQ (nullptr, cachedArena.resizeSegment (ptr, 900 * KB, 1100 * KB));
    ASSERT_EQ (900 * KB, arena.getTotalSize ());
    ASSERT_EQ (true, isFilled (static_cast<char*> (ptr), 400 * KB, 7));

    ASSERT_EQ (false, cachedArena.freeSegment (ptr, 900 * KB));
    cachedArena.releaseAll ();
    ASSERT_EQ (std::size_t (0), arena.getNumSegments ());
    ASSERT_EQ (std::size_t (0), arena.getNumErrors ());
    return 0;
}

int
main (int argc, const char* argv[])
{
    try
    {
        ASSERT_EQ (0, testFlags ());
        ASSERT_EQ (0, testSegmentList ());
        ASSERT_EQ (0, testCopied ());
        ASSERT_EQ (0, testFreeRest ());
        ASSERT_EQ (0, testRoom ());
        ASSERT_EQ (0, testFootprintLimit ());
        ASSERT_EQ (0, testPadding ());
        ASSERT_EQ (0, testFreed ());
        ASSERT_EQ (0, testStats ());
        ASSERT_EQ (0, testCachedArena<cookmem::PtrRBTree> ());
        ASSERT_EQ (0, testCachedArena<cookmem::PtrAVLTree> ());
        ASSERT_EQ (0, testReleaseBeforeResize ());
        ASSERT_EQ (0, testCachedRelease ());
        ASSERT_EQ (0, testMmap<cookmem::SimpleMemContext<> > (0));
        ASSERT_EQ (0, testMmap<cookmem::SimpleMemContext<> > (8));
        ASSERT_EQ (0, testMmap<cookmem::SimpleMemContext<DerivedArena> > (0));
        ASSERT_EQ (0, testMmap<cookmem::SimpleMemContext<DerivedResizeArena> > (0));
        ASSERT_EQ (0, testMmap<cookmem::CachedMemContext<> > (0));
#if defined(__linux__) && defined(MREMAP_MAYMOVE)
        ASSERT_EQ (0, testMmapArena ());
#endif
        for (unsigned int seed = 0; seed < 4; ++seed)
        {
            const std::size_t limit = (seed & 2) != 0 ? 8000 * KB : 0;
            const int paddingSize = (seed & 1) != 0 ? 3 : 0;
            ASSERT_EQ (0, testRandom<ResizeContext> (seed, paddingSize, limit));
            ASSERT_EQ (0, testRandom<cookmem::CachedMemContext<ResizeArena> > (seed, paddingSize, limit));
            ASSERT_EQ (0, (testRandom<cookmem::SimpleMemContext<cookmem::MmapArena, cookmem::NoActionMemLogger, cookmem::PtrAVLTree> > (seed, paddingSize, limit)));
        }
    }
    catch (const unittest::UnitTestException& ex)
    {
        std::cout << "Assertion failed at " << ex.getFile () << ":" << ex.getLine () << std::endl;
        return 1;
    }
    return 0;
}
