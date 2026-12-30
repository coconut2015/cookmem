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
#include <cookmem.h>
#include <cookmem/footprintarena.h>
#include <cookmem/sharedlock.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <iostream>
#include <mutex>
#include <new>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

#include "unittest.h"

/** The number of calls until malloc () or calloc () of the pool fails.  0 is never. */
static std::atomic<int> s_countdown (0);
/** Whether all later calls fail too. */
static bool             s_isLasting = false;
static std::atomic<int> s_numFailed (0);

static bool
isFailure ()
{
    if (s_countdown.load () > 0 && --s_countdown == 0)
    {
        ++s_numFailed;
        return true;
    }
    return s_isLasting &&
           s_numFailed.load () > 0;
}

namespace std
{
static void*
testMalloc (size_t size) { return isFailure () ? nullptr : malloc (size); }

static void*
testCalloc (size_t num, size_t size) { return isFailure () ? nullptr : calloc (num, size); }
}

// Everything else was included before, so this only changes the general pool.
#define malloc testMalloc
#define calloc testCalloc
#include <cookmem/generalcontext.h>
#undef malloc
#undef calloc

typedef cookmem::GeneralMemContext<cookmem::MmapArena>  Context;
typedef std::vector<std::pair<unsigned char*, std::size_t>> Blocks;

/** Every page of large memory is enough to see if two blocks share memory. */
static std::size_t
getStep (std::size_t size) { return size > 100000 ? 4096 : 1; }

static void
fill (Blocks& blocks, void* ptr, std::size_t size)
{
    if (ptr != nullptr)
    {
        unsigned char* bytes = static_cast<unsigned char*> (ptr);
        for (std::size_t i = 0; i < size; i += getStep (size))
        {
            bytes[i] = static_cast<unsigned char> (blocks.size () % 251);
        }
        blocks.push_back (std::make_pair (bytes, size));
    }
}

static bool
isFilled (const Blocks& blocks, std::size_t index)
{
    const std::size_t size = blocks[index].second;
    for (std::size_t i = 0; i < size; i += getStep (size))
    {
        if (blocks[index].first[i] != index % 251)
        {
            return false;
        }
    }
    return true;
}

/** Only the number of visits matters. */
static void
visit (void*, std::size_t) { }

/** Allocate memory of all kinds, and count the failures. */
static void
allocateAll (Context& context, Blocks& blocks, int& numFailures)
{
    const std::size_t sizes[] = { 1, 100, 5000, 30000, 100000, 1000000, 5000000 };
    for (std::size_t size : sizes)
    {
        const std::size_t before = blocks.size ();
        fill (blocks, context.allocate (size), size);
        fill (blocks, context.allocateAligned (size, 65536), size);
        numFailures += static_cast<int> (before + 2 - blocks.size ());
    }
}

/**
 * Use a context while one call of malloc () fails, or also all later ones.
 *
 * @return  the number of allocations that failed, or -1 if the constructor did.
 */
static int
run (int countdown, bool isLasting, std::uint8_t paddingSize)
{
    s_numFailed = 0;
    s_isLasting = isLasting;
    s_countdown = countdown;
    cookmem::MmapArena arena;
    bool isConstructed = false;
    try
    {
        Context context (arena, paddingSize);
        isConstructed = true;
        Blocks blocks;
        int numFailures = 0;
        allocateAll (context, blocks, numFailures);
        std::thread thread (allocateAll, std::ref (context), std::ref (blocks), std::ref (numFailures));
        thread.join ();
        // Growing moves the segment, or needs a new one.
        for (std::size_t i = 0; i < blocks.size (); ++i)
        {
            if (blocks[i].second == 5000000)
            {
                void* ptr = context.reallocate (blocks[i].first, 50000000);
                if (ptr != nullptr)
                {
                    blocks[i].first = static_cast<unsigned char*> (ptr);
                }
                else
                {
                    ++numFailures;
                }
            }
        }
        context.validate ();
        for (std::size_t i = 0; i < blocks.size (); ++i)
        {
            ASSERT_EQ (true, isFilled (blocks, i));
            // Split large blocks.
            context.resizeInPlace (blocks[i].first, blocks[i].second / 2);
        }
        for (const std::pair<unsigned char*, std::size_t>& block : blocks)
        {
            context.deallocate (block.first);
        }
        context.validate ();
        ASSERT_EQ ((std::size_t) 0, context.forEachAllocation (visit));
        context.releaseEmptySegments ();
        ASSERT_EQ ((std::size_t) 0, context.getFootprint ());
        return numFailures;
    }
    catch (const std::bad_alloc&)
    {
        // Only the constructor throws it.
        ASSERT_EQ (false, isConstructed);
        return -1;
    }
}

/** Each call of malloc () can fail without losing or damaging memory. */
static int
test1 ()
{
    for (int i = 0; i < 4; ++i)
    {
        const bool isLasting = i % 2 != 0;
        const std::uint8_t paddingSize = i < 2 ? 0 : 8;
        ASSERT_EQ (0, run (0, isLasting, paddingSize));
        int numBadAllocs = 0;
        int numFailed = 0;
        int countdown = 1;
        for (; ; ++countdown)
        {
            const int result = run (countdown, isLasting, paddingSize);
            if (s_numFailed.load () == 0)
            {
                // There were not that many calls.
                ASSERT_EQ (0, result);
                break;
            }
            numBadAllocs += result < 0 ? 1 : 0;
            numFailed += result > 0 ? 1 : 0;
        }
        s_countdown = 0;
        ASSERT_EQ (true, countdown > 5);
        ASSERT_EQ (true, numBadAllocs > 0);
        // A single failure can be hidden by trying it again.
        ASSERT_EQ (true, !isLasting || numFailed > 0);
    }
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
