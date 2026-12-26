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
// Tests for resizing in place, preferring the designated victim
// when it fits better than the tree bins, and releasing large segments as
// soon as they are freed, and the tree bin index of large sizes.
#include <cstdint>
#include <cstring>
#include <iostream>
#include <vector>

#include <cookmem.h>
#include "unittest.h"

/**
 * A context whose arena returns segments of exactly the requested size, so
 * that every new segment holds one allocation and leaves no free remainder.
 */
template<class TreeType = cookmem::PtrRBTree>
struct ExactContext
{
    cookmem::MmapArena          arena;
    cookmem::NoActionMemLogger  logger;
    cookmem::MemContext<cookmem::MmapArena, cookmem::NoActionMemLogger, TreeType> memCtx;

    ExactContext (std::uint8_t paddingSize = 0)
    : arena (0),
      logger (),
      memCtx (arena, logger, paddingSize)
    {
        memCtx.setTrimEmptySegmentsInterval (~static_cast<std::size_t> (0));
    }
};

static bool
isFilled (const void* ptr, std::size_t size, unsigned char value)
{
    const unsigned char* p = static_cast<const unsigned char*> (ptr);
    for (std::size_t i = 0; i < size; ++i)
    {
        if (p[i] != value)
        {
            return false;
        }
    }
    return true;
}

/**
 * reallocate () grows into a free next chunk without moving.
 */
template<class TreeType>
static int
testGrowInPlace (std::uint8_t paddingSize)
{
    cookmem::SimpleMemContext<cookmem::MmapArena, cookmem::NoActionMemLogger, TreeType> memCtx (paddingSize);
    memCtx.setStoringExactSize (true);

    // Growing into a free chunk in a bin, leaving a remainder.
    void* a = memCtx.allocate (1000);
    void* b = memCtx.allocate (1000);
    void* c = memCtx.allocate (100);
    ASSERT_NE (nullptr, c);
    std::memset (a, 0x5a, 1000);
    memCtx.deallocate (b);

    void* grown = memCtx.reallocate (a, 1500);
    ASSERT_EQ (a, grown);
    ASSERT_EQ (1500u, memCtx.getSize (a));
    ASSERT_EQ (true, isFilled (a, 1000, 0x5a));
    std::memset (a, 0x6b, 1500);
    memCtx.validate ();

    // Growing as far as c, which is in use, allows.
    std::size_t limit = reinterpret_cast<char*> (c) - reinterpret_cast<char*> (a) -
                        2 * sizeof (std::size_t) - paddingSize - (paddingSize ? 1 : 0);
    grown = memCtx.reallocate (a, limit);
    ASSERT_EQ (a, grown);
    ASSERT_EQ (limit, memCtx.getSize (a));
    ASSERT_EQ (true, isFilled (a, 1500, 0x6b));
    memCtx.validate ();

    // One more byte does not fit, so the memory moves.
    grown = memCtx.reallocate (a, limit + 1);
    ASSERT_NE (nullptr, grown);
    ASSERT_NE (a, grown);
    ASSERT_EQ (true, isFilled (grown, 1500, 0x6b));
    memCtx.validate ();

    // deallocate () checks the padding of every chunk.
    memCtx.deallocate (grown);
    memCtx.deallocate (c);
    memCtx.validate ();

    // Growing into the designated victim.  In a new context, the first
    // allocation is followed by the free rest of its segment, which is the
    // designated victim.
    cookmem::SimpleMemContext<cookmem::MmapArena, cookmem::NoActionMemLogger, TreeType> newCtx (paddingSize);
    void* f = newCtx.allocate (300);
    ASSERT_NE (nullptr, f);
    std::memset (f, 0x7c, 300);
    void* grownF = newCtx.reallocate (f, 10000);
    ASSERT_EQ (f, grownF);
    ASSERT_EQ (true, isFilled (f, 300, 0x7c));
    newCtx.validate ();
    newCtx.deallocate (f);
    newCtx.validate ();
    return 0;
}

/**
 * resizeInPlace () resizes without moving, and leaves the memory unchanged
 * when it cannot.
 */
template<class TreeType>
static int
testResizeInPlace (std::uint8_t paddingSize)
{
    cookmem::SimpleMemContext<cookmem::MmapArena, cookmem::NoActionMemLogger, TreeType> memCtx (paddingSize);
    memCtx.setStoringExactSize (true);

    void* a = memCtx.allocate (1000);
    void* b = memCtx.allocate (1000);
    void* c = memCtx.allocate (100);
    ASSERT_NE (nullptr, c);
    std::memset (a, 0x5a, 1000);

    // Growing fails while the next chunk is in use.
    ASSERT_EQ (false, memCtx.resizeInPlace (a, 1500));
    ASSERT_EQ (1000u, memCtx.getSize (a));
    ASSERT_EQ (true, isFilled (a, 1000, 0x5a));
    memCtx.validate ();

    // Shrinking always succeeds, and frees the tail.
    ASSERT_EQ (true, memCtx.resizeInPlace (a, 100));
    ASSERT_EQ (100u, memCtx.getSize (a));
    ASSERT_EQ (true, isFilled (a, 100, 0x5a));
    memCtx.validate ();

    // Growing back into the freed tail succeeds.
    ASSERT_EQ (true, memCtx.resizeInPlace (a, 1000));
    ASSERT_EQ (1000u, memCtx.getSize (a));
    ASSERT_EQ (true, isFilled (a, 100, 0x5a));
    std::memset (a, 0x5a, 1000);
    memCtx.validate ();

    // Growing into a free next chunk succeeds, up to the size of both.
    memCtx.deallocate (b);
    std::size_t limit = reinterpret_cast<char*> (c) - reinterpret_cast<char*> (a) -
                        2 * sizeof (std::size_t) - paddingSize - (paddingSize ? 1 : 0);
    ASSERT_EQ (false, memCtx.resizeInPlace (a, limit + 1));
    ASSERT_EQ (1000u, memCtx.getSize (a));
    ASSERT_EQ (true, memCtx.resizeInPlace (a, limit));
    ASSERT_EQ (limit, memCtx.getSize (a));
    ASSERT_EQ (true, isFilled (a, 1000, 0x5a));
    memCtx.validate ();

    // Shrinking to 0 keeps the memory.
    ASSERT_EQ (true, memCtx.resizeInPlace (c, 0));
    ASSERT_EQ (true, memCtx.contains (c, true));
    ASSERT_EQ (0u, memCtx.getSize (c));

    // nullptr, and sizes too large to represent, fail.
    ASSERT_EQ (false, memCtx.resizeInPlace (nullptr, 100));
    ASSERT_EQ (false, memCtx.resizeInPlace (a, ~static_cast<std::size_t> (0)));
    ASSERT_EQ (false, memCtx.resizeInPlace (a, ~static_cast<std::size_t> (0) - 8));
    ASSERT_EQ (limit, memCtx.getSize (a));

    // deallocate () checks the padding.
    memCtx.deallocate (a);
    memCtx.deallocate (c);
    memCtx.validate ();
    return 0;
}

/**
 * Random reallocations keep the data and the pool consistent.
 */
static int
testRandomReallocate ()
{
    cookmem::SimpleMemContext<cookmem::MmapArena> memCtx (4);

    struct Block
    {
        unsigned char*  ptr;
        std::size_t     size;
        unsigned char   value;
    };
    std::vector<Block> blocks (50);
    for (std::size_t i = 0; i < blocks.size (); ++i)
    {
        blocks[i].size = 0;
        blocks[i].ptr = nullptr;
        blocks[i].value = static_cast<unsigned char> (i + 1);
    }

    std::uint32_t seed = 4321;
    for (int i = 0; i < 20000; ++i)
    {
        seed = seed * 1664525u + 1013904223u;
        Block& block = blocks[(seed >> 8) % blocks.size ()];
        seed = seed * 1664525u + 1013904223u;
        std::size_t newSize = (seed >> 8) % ((seed & 1) ? 400 : 30000);

        ASSERT_EQ (true, block.ptr == nullptr || isFilled (block.ptr, block.size, block.value));
        unsigned char* ptr = static_cast<unsigned char*> (memCtx.reallocate (block.ptr, newSize));
        ASSERT_NE (nullptr, ptr);
        std::size_t kept = block.size < newSize ? block.size : newSize;
        ASSERT_EQ (true, isFilled (ptr, kept, block.value));
        std::memset (ptr, block.value, newSize);
        block.ptr = ptr;
        block.size = newSize;

        if ((i % 1000) == 0)
        {
            memCtx.validate ();
        }
    }

    for (Block& block : blocks)
    {
        memCtx.deallocate (block.ptr);
    }
    memCtx.validate ();
    return 0;
}

/**
 * For a large request, the designated victim is used when it fits better
 * than the best tree chunk, and the tree chunk otherwise.
 */
template<class TreeType>
static int
testPreferBetterFit ()
{
    {
        ExactContext<TreeType> ctx;
        void* bigPtr = ctx.memCtx.allocate (20000);
        void* smallPtr = ctx.memCtx.allocate (5000);
        ASSERT_NE (nullptr, smallPtr);

        // small becomes the designated victim, and big goes to a tree.
        ctx.memCtx.deallocate (smallPtr);
        ctx.memCtx.deallocate (bigPtr);
        ctx.memCtx.validate ();

        // Both fit, and the designated victim fits better.
        ASSERT_EQ (smallPtr, ctx.memCtx.allocate (4000));
        // Only the tree chunk fits.
        ASSERT_EQ (bigPtr, ctx.memCtx.allocate (6000));
        ctx.memCtx.validate ();
    }
    {
        ExactContext<TreeType> ctx;
        void* bigPtr = ctx.memCtx.allocate (20000);
        void* smallPtr = ctx.memCtx.allocate (5000);
        ASSERT_NE (nullptr, smallPtr);

        // big becomes the designated victim, and small goes to a tree.
        ctx.memCtx.deallocate (bigPtr);
        ctx.memCtx.deallocate (smallPtr);
        ctx.memCtx.validate ();

        // Both fit, and the tree chunk fits better.
        ASSERT_EQ (smallPtr, ctx.memCtx.allocate (4000));
        ASSERT_EQ (bigPtr, ctx.memCtx.allocate (6000));
        ctx.memCtx.validate ();
    }
    return 0;
}

/**
 * A large allocation in a segment of its own releases the segment as soon
 * as it is freed.
 */
static int
testImmediateRelease ()
{
    // The default threshold.
    {
        cookmem::SimpleMemContext<cookmem::MmapArena> memCtx;
        ASSERT_EQ (cookmem::DEFAULT_IMMEDIATE_RELEASE_THRESHOLD, memCtx.getImmediateReleaseThreshold ());

        void* smallPtr = memCtx.allocate (100);
        ASSERT_NE (nullptr, smallPtr);
        std::size_t footprint = memCtx.getFootprint ();

        void* bigPtr = memCtx.allocate (1024 * 1024);
        ASSERT_NE (nullptr, bigPtr);
        ASSERT_EQ (true, memCtx.getFootprint () > footprint);
        memCtx.deallocate (bigPtr);
        ASSERT_EQ (footprint, memCtx.getFootprint ());
        ASSERT_EQ (false, memCtx.contains (bigPtr));
        ASSERT_EQ (false, memCtx.contains (bigPtr, true));
        memCtx.validate ();

        // A smaller allocation keeps its segment until the trimming pass.
        void* medium = memCtx.allocate (100000);
        ASSERT_NE (nullptr, medium);
        std::size_t mediumFootprint = memCtx.getFootprint ();
        ASSERT_EQ (true, mediumFootprint > footprint);
        memCtx.deallocate (medium);
        ASSERT_EQ (mediumFootprint, memCtx.getFootprint ());

        // A lower threshold releases it.
        memCtx.setImmediateReleaseThreshold (50000);
        medium = memCtx.allocate (100000);
        ASSERT_EQ (mediumFootprint, memCtx.getFootprint ());
        memCtx.deallocate (medium);
        ASSERT_EQ (footprint, memCtx.getFootprint ());
        memCtx.deallocate (smallPtr);
        memCtx.validate ();
    }

    // 0 disables the immediate release.
    {
        cookmem::SimpleMemContext<cookmem::MmapArena> memCtx;
        memCtx.setImmediateReleaseThreshold (0);
        ASSERT_EQ (0u, memCtx.getImmediateReleaseThreshold ());

        void* bigPtr = memCtx.allocate (1024 * 1024);
        std::size_t footprint = memCtx.getFootprint ();
        memCtx.deallocate (bigPtr);
        ASSERT_EQ (footprint, memCtx.getFootprint ());
        memCtx.validate ();
    }

    // A segment shared with other allocations is kept until all of them are
    // freed, and a small allocation does not release it either.
    {
        cookmem::MmapArena arena (4 * 1024 * 1024);
        cookmem::NoActionMemLogger logger;
        cookmem::MemContext<cookmem::MmapArena, cookmem::NoActionMemLogger> memCtx (arena, logger);

        void* bigPtr = memCtx.allocate (1024 * 1024);
        void* smallPtr = memCtx.allocate (100);
        ASSERT_NE (nullptr, smallPtr);
        std::size_t footprint = memCtx.getFootprint ();

        memCtx.deallocate (bigPtr);
        ASSERT_EQ (footprint, memCtx.getFootprint ());
        memCtx.deallocate (smallPtr);
        ASSERT_EQ (footprint, memCtx.getFootprint ());
        memCtx.validate ();

        // Freed last, a large allocation releases the shared segment, after
        // merging with the free chunks on both sides.
        smallPtr = memCtx.allocate (300000);
        bigPtr = memCtx.allocate (1024 * 1024);
        ASSERT_EQ (footprint, memCtx.getFootprint ());
        memCtx.deallocate (smallPtr);
        memCtx.deallocate (bigPtr);
        ASSERT_EQ (0u, memCtx.getFootprint ());
        memCtx.validate ();
    }

    // A large allocation that fills the rest of a segment is merged into the
    // free chunk before it in place, then releases the segment.
    {
        static char buffer[2 * 1024 * 1024];
        cookmem::FixedArena arena (buffer, sizeof (buffer));
        cookmem::NoActionMemLogger logger;
        cookmem::MemContext<cookmem::FixedArena, cookmem::NoActionMemLogger> memCtx (arena, logger);

        void* first = memCtx.allocate (1000);
        ASSERT_NE (nullptr, first);

        // Find the largest allocation that fits in the rest of the buffer.
        std::size_t low = 0;
        std::size_t high = sizeof (buffer);
        while (low + 1 < high)
        {
            std::size_t mid = low + (high - low) / 2;
            void* ptr = memCtx.allocate (mid);
            if (ptr != nullptr)
            {
                memCtx.deallocate (ptr);
                low = mid;
            }
            else
            {
                high = mid;
            }
        }
        void* rest = memCtx.allocate (low);
        ASSERT_NE (nullptr, rest);
        ASSERT_EQ (nullptr, memCtx.allocate (1));

        memCtx.deallocate (first);
        memCtx.deallocate (rest);
        ASSERT_EQ (0u, memCtx.getFootprint ());
        memCtx.validate ();

        // The buffer can be used again.
        void* again = memCtx.allocate (1024 * 1024);
        ASSERT_NE (nullptr, again);
        memCtx.deallocate (again);
    }

    // CachedArena keeps the released segment for reuse.
    {
        cookmem::CachedMemContext<> memCtx;
        void* bigPtr = memCtx.allocate (1024 * 1024);
        ASSERT_NE (nullptr, bigPtr);
        memCtx.deallocate (bigPtr);
        ASSERT_EQ (0u, memCtx.getFootprint ());
        ASSERT_EQ (bigPtr, memCtx.allocate (1024 * 1024));
    }

    return 0;
}

/**
 * Check the tree bin index of large chunk sizes.  Sizes at or just above a
 * multiple of 1 TB used to be put in a small tree bin with GCC and Clang
 * on x86_64.
 */
static int
testTreeBinIndex ()
{
    typedef cookmem::MemPool<cookmem::MmapArena, cookmem::NoActionMemLogger> Pool;
    const std::size_t MB = 1024 * 1024;

    // Each bin starts at a power of two, or 1.5 times a power of two.
    std::size_t binSize = 256;
    for (unsigned int i = 0; i < 31; i += 2)
    {
        ASSERT_EQ (i, Pool::getTreeBinIndex (binSize));
        ASSERT_EQ (i, Pool::getTreeBinIndex (binSize + binSize / 2 - 1));
        ASSERT_EQ (i + 1, Pool::getTreeBinIndex (binSize + binSize / 2));
        ASSERT_EQ (i + 1, Pool::getTreeBinIndex (binSize * 2 - 1));
        binSize *= 2;
    }
    ASSERT_EQ (31u, Pool::getTreeBinIndex (16 * MB));
    ASSERT_EQ (31u, Pool::getTreeBinIndex (~static_cast<std::size_t> (0)));

    if (sizeof (std::size_t) > 4)
    {
        // Shift in two steps to avoid a warning about the shift width on
        // 32-bit platforms.
        const std::size_t TB = (static_cast<std::size_t> (1) << 20) << 20;
        ASSERT_EQ (31u, Pool::getTreeBinIndex (TB - MB));
        ASSERT_EQ (31u, Pool::getTreeBinIndex (TB));
        ASSERT_EQ (31u, Pool::getTreeBinIndex (TB + 4096));
        ASSERT_EQ (31u, Pool::getTreeBinIndex (TB + MB));
        ASSERT_EQ (31u, Pool::getTreeBinIndex (TB + 16 * MB - 1));
        ASSERT_EQ (31u, Pool::getTreeBinIndex (2 * TB + MB));
    }
    return 0;
}

/**
 * An arena that has no segments larger than a maximum size.
 */
class MaxSizeArena
{
public:
    MaxSizeArena ()
    : m_arena (0),
      m_maxSize (~static_cast<std::size_t> (0)),
      m_numRefused (0)
    {
    }

    void*
    getSegment (std::size_t& size)
    {
        if (size > m_maxSize)
        {
            ++m_numRefused;
            return nullptr;
        }
        return m_arena.getSegment (size);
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

    cookmem::MmapArena  m_arena;
    std::size_t         m_maxSize;
    int                 m_numRefused;
};

/**
 * If the arena refuses the segment with extra room, reallocate () asks for
 * the size needed.
 */
static int
testGrowWithoutRoom ()
{
    const std::size_t SIZE = 100000;
    MaxSizeArena arena;
    cookmem::NoActionMemLogger logger;
    cookmem::MemContext<MaxSizeArena, cookmem::NoActionMemLogger> memCtx (arena, logger);

    void* ptr = memCtx.allocate (SIZE);
    ASSERT_NE (nullptr, ptr);
    std::memset (ptr, 1, SIZE);

    arena.m_maxSize = SIZE + 1000;
    ptr = memCtx.reallocate (ptr, SIZE + 100);
    ASSERT_NE (nullptr, ptr);
    ASSERT_EQ (1, arena.m_numRefused);
    ASSERT_EQ (true, isFilled (ptr, SIZE, 1));

    // Both sizes are refused, and the memory is unchanged.
    ASSERT_EQ (nullptr, memCtx.reallocate (ptr, SIZE + 2000));
    ASSERT_EQ (3, arena.m_numRefused);
    ASSERT_EQ (true, isFilled (ptr, SIZE, 1));
    memCtx.validate ();
    return 0;
}

/**
 * Large memory that grows in small steps is not moved at each step, but
 * larger steps and other allocations get no extra room.
 */
template<class Context>
static int
testGrowInSmallSteps ()
{
    const std::size_t SIZE = 100000;
    {
        Context memCtx;
        memCtx.setImmediateReleaseThreshold (1);
        unsigned char* ptr = static_cast<unsigned char*> (memCtx.allocate (SIZE));
        ASSERT_NE (nullptr, ptr);
        std::memset (ptr, 1, SIZE);
        int numMoves = 0;
        for (std::size_t size = SIZE + 16; size <= 3 * SIZE; size += 16)
        {
            const std::uintptr_t oldAddress = reinterpret_cast<std::uintptr_t> (ptr);
            ptr = static_cast<unsigned char*> (memCtx.reallocate (ptr, size));
            ASSERT_NE (nullptr, ptr);
            numMoves += reinterpret_cast<std::uintptr_t> (ptr) != oldAddress;
            std::memset (ptr + size - 16, 1, 16);
        }
        // 1/8 more at each move: about 10 moves.
        ASSERT_EQ (true, numMoves < 20);
        ASSERT_EQ (true, isFilled (ptr, 3 * SIZE, 1));
        memCtx.validate ();
        memCtx.deallocate (ptr);
        ASSERT_EQ (0u, memCtx.getFootprint ());
    }

    // The footprint of memory of twice the size.
    std::size_t footprint;
    {
        Context memCtx;
        ASSERT_NE (nullptr, memCtx.allocate (2 * SIZE));
        footprint = memCtx.getFootprint ();
        ASSERT_EQ (true, footprint < 2 * SIZE + 100);
    }

    // Doubling the size gives no extra room.
    {
        Context memCtx;
        memCtx.setImmediateReleaseThreshold (1);
        void* ptr = memCtx.allocate (SIZE);
        ptr = memCtx.reallocate (ptr, 2 * SIZE);
        ASSERT_NE (nullptr, ptr);
        ASSERT_EQ (footprint, memCtx.getFootprint ());
    }

    // The extra room is left out if it does not fit in the footprint limit.
    {
        Context memCtx;
        memCtx.setImmediateReleaseThreshold (1);
        void* ptr = memCtx.allocate (SIZE);
        ASSERT_NE (nullptr, ptr);
        std::memset (ptr, 1, SIZE);
        const std::size_t oldFootprint = memCtx.getFootprint ();
        memCtx.setFootprintLimit (2 * oldFootprint + 100);
        ptr = memCtx.reallocate (ptr, SIZE + 16);
        ASSERT_NE (nullptr, ptr);
        ASSERT_EQ (true, isFilled (ptr, SIZE, 1));
        ASSERT_EQ (true, memCtx.getFootprint () <= oldFootprint + 32);

        // Without room for the memory itself, it is unchanged.
        ASSERT_EQ (nullptr, memCtx.reallocate (ptr, SIZE + 1000));
        ASSERT_EQ (true, isFilled (ptr, SIZE, 1));
        memCtx.validate ();
    }
    return 0;
}

int
main (int argc, const char* argv[])
{
    try
    {
        ASSERT_EQ (0, testGrowInPlace<cookmem::PtrRBTree> (0));
        ASSERT_EQ (0, testGrowInPlace<cookmem::PtrRBTree> (cookmem::MAX_PADDING_SIZE));
        ASSERT_EQ (0, testGrowInPlace<cookmem::PtrAVLTree> (1));
        ASSERT_EQ (0, testResizeInPlace<cookmem::PtrRBTree> (0));
        ASSERT_EQ (0, testResizeInPlace<cookmem::PtrRBTree> (cookmem::MAX_PADDING_SIZE));
        ASSERT_EQ (0, testResizeInPlace<cookmem::PtrAVLTree> (1));
        ASSERT_EQ (0, testRandomReallocate ());
        ASSERT_EQ (0, testPreferBetterFit<cookmem::PtrRBTree> ());
        ASSERT_EQ (0, testPreferBetterFit<cookmem::PtrAVLTree> ());
        ASSERT_EQ (0, testImmediateRelease ());
        ASSERT_EQ (0, testTreeBinIndex ());
        ASSERT_EQ (0, testGrowWithoutRoom ());
        ASSERT_EQ (0, testGrowInSmallSteps<cookmem::SimpleMemContext<>> ());
        ASSERT_EQ (0, testGrowInSmallSteps<cookmem::SimpleMemContext<cookmem::MallocArena>> ());
    }
    catch (const unittest::UnitTestException& ex)
    {
        std::cout << "Assertion failed at " << ex.getFile () << ":" << ex.getLine () << std::endl;
        return 1;
    }

    return 0;
}
