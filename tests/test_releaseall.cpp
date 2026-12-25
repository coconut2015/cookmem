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
// Tests for using a memory context again after releaseAll () and
// releaseAllToSystem ().
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <random>
#include <utility>
#include <vector>

#include <cookmem.h>
#include <cookmem/avltree.h>
#include "unittest.h"

/**
 * releaseAll () also forgets the free chunks of the context: the ones in the
 * small bins and in the tree bins, and the designated victim.  They are in
 * segments that no longer belong to the context, so later allocations must
 * not use them.
 */
template<class Context>
static int
testReuse ()
{
    static const std::size_t sizes[] = { 8, 24, 40, 100, 300, 900, 2000, 5000, 20000 };
    const std::size_t numSizes = sizeof (sizes) / sizeof (sizes[0]);

    Context memCtx;
    for (int round = 0; round < 3; ++round)
    {
        std::vector<void*> ptrs;
        for (std::size_t i = 0; i < 3 * numSizes; ++i)
        {
            void* ptr = memCtx.allocate (sizes[i % numSizes]);
            ASSERT_NE (nullptr, ptr);
            ASSERT_EQ (true, memCtx.contains (ptr, true));
            std::memset (ptr, 0xff, sizes[i % numSizes]);
            ptrs.push_back (ptr);
        }
        // Free every second allocation, which leaves free chunks of every
        // size between the ones in use.
        for (std::size_t i = 0; i < ptrs.size (); i += 2)
        {
            memCtx.deallocate (ptrs[i]);
        }
        memCtx.validate ();

        memCtx.releaseAll ();
        ASSERT_EQ (0u, memCtx.getFootprint ());
        memCtx.validate ();
    }
    return 0;
}

/** An allocation in use, whose bytes are all set to the same value. */
struct Allocation
{
    unsigned char*  ptr;
    std::size_t     size;
    unsigned char   value;
};

static bool
isFilled (const unsigned char* ptr, std::size_t size, unsigned char value)
{
    for (std::size_t i = 0; i < size; ++i)
    {
        if (ptr[i] != value)
        {
            return false;
        }
    }
    return true;
}

/**
 * Allocate, resize and free at random, with calls to releaseAll () and
 * releaseAllToSystem () in between, also several in a row.  The totals are
 * checked after each step, and the list of allocations every 16 steps.
 *
 * @param   seed
 *          the seed of the random numbers.  Each seed gives the same steps on
 *          every run, wherever the segments are placed.
 */
template<class Context>
static int
testRandom (unsigned int seed)
{
    std::mt19937 random (seed);
    Context memCtx (static_cast<std::uint8_t> (seed % 4));
    memCtx.setStoringExactSize (true);
    // Release segments often, both ways.
    memCtx.setTrimEmptySegmentsInterval (1 + seed % 20);
    memCtx.setImmediateReleaseThreshold (10000);

    // In the order of the steps rather than by address, which can change
    // between runs.
    std::vector<Allocation> allocations;
    std::size_t allocated = 0;
    for (unsigned int step = 0; step < 3000; ++step)
    {
        const unsigned int action = random () % 100;
        const unsigned int maxSize = random () % 4 == 0 ? 40000 : 600;
        const std::size_t size = random () % maxSize;
        const unsigned char value = static_cast<unsigned char> (step);

        if (action < 2)
        {
            for (unsigned int i = random () % 3 + 1; i > 0; --i)
            {
                if (random () % 2 == 0)
                {
                    memCtx.releaseAll ();
                }
                else
                {
                    memCtx.releaseAllToSystem ();
                }
                ASSERT_EQ (0u, memCtx.getFootprint ());
                memCtx.validate ();
            }
            allocations.clear ();
            allocated = 0;
        }
        else if (action < 50 || allocations.empty ())
        {
            const std::size_t alignment = static_cast<std::size_t> (1) << (random () % 10);
            void* ptr = action < 10 ? memCtx.allocateAligned (size, alignment) : memCtx.allocate (size);
            ASSERT_NE (nullptr, ptr);
            std::memset (ptr, value, size);
            allocations.push_back (Allocation { static_cast<unsigned char*> (ptr), size, value });
            allocated += size;
        }
        else
        {
            const std::size_t index = random () % allocations.size ();
            const Allocation old = allocations[index];
            ASSERT_EQ (true, isFilled (old.ptr, old.size, old.value));
            allocated -= old.size;

            if (action < 65)
            {
                void* newPtr = memCtx.reallocate (old.ptr, size);
                ASSERT_NE (nullptr, newPtr);
                unsigned char* ptr = static_cast<unsigned char*> (newPtr);
                ASSERT_EQ (true, isFilled (ptr, old.size < size ? old.size : size, old.value));
                std::memset (ptr, value, size);
                allocations[index] = Allocation { ptr, size, value };
                allocated += size;
            }
            else
            {
                memCtx.deallocate (old.ptr);
                allocations[index] = allocations.back ();
                allocations.pop_back ();
            }
        }

        ASSERT_EQ (allocated, memCtx.getLogger ().getStats ().getCurrentAllocated ());
        ASSERT_EQ (memCtx.getFootprint (), memCtx.getLogger ().getStats ().getCurrentSegmentSize ());
        if (step % 16 == 0)
        {
            memCtx.validate ();
            std::vector<std::pair<std::uintptr_t, std::size_t>> expected;
            for (std::size_t i = 0; i < allocations.size (); ++i)
            {
                expected.push_back (std::make_pair (reinterpret_cast<std::uintptr_t> (allocations[i].ptr), allocations[i].size));
            }
            std::vector<std::pair<std::uintptr_t, std::size_t>> found;
            memCtx.forEachAllocation ([&] (void* ptr, std::size_t foundSize)
            {
                found.push_back (std::make_pair (reinterpret_cast<std::uintptr_t> (ptr), foundSize));
            });
            std::sort (expected.begin (), expected.end ());
            std::sort (found.begin (), found.end ());
            ASSERT_EQ (true, expected == found);
        }
    }
    return 0;
}

int
main (int argc, const char* argv[])
{
    try
    {
        ASSERT_EQ (0, testReuse<cookmem::SimpleMemContext<>> ());
        ASSERT_EQ (0, testReuse<cookmem::CachedMemContext<>> ());
        typedef cookmem::SimpleMemContext<cookmem::MmapArena, cookmem::NoActionMemLogger, cookmem::PtrAVLTree> AVLContext;
        ASSERT_EQ (0, testReuse<AVLContext> ());

        for (unsigned int seed = 1; seed <= 8; ++seed)
        {
            ASSERT_EQ (0, (testRandom<cookmem::SimpleMemContext<cookmem::MmapArena, cookmem::StatsLogger>> (seed)));
            ASSERT_EQ (0, (testRandom<cookmem::CachedMemContext<cookmem::MmapArena, cookmem::StatsLogger, cookmem::PtrAVLTree>> (seed)));
        }
    }
    catch (const unittest::UnitTestException& ex)
    {
        std::cout << "Assertion failed at " << ex.getFile () << ":" << ex.getLine () << std::endl;
        return 1;
    }
    return 0;
}
