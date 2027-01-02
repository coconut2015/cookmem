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
#include <cookmem/generalcontext.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <map>
#include <mutex>
#include <new>
#include <set>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#if defined (__unix__) || defined (__APPLE__)
#include <sys/mman.h>
#ifndef MAP_NORESERVE
// FreeBSD does not have it.
#define MAP_NORESERVE 0
#endif
#endif

#include "unittest.h"

typedef cookmem::SimpleGeneralMemContext<>  Context;

// These must compile, also for arenas that cannot resize segments.
template class cookmem::GeneralMemPool<cookmem::MallocArena>;
template class cookmem::GeneralMemContext<cookmem::MallocArena>;
template class cookmem::GeneralMemContext<cookmem::MmapArena, cookmem::StatsLogger>;

/** Run a function on another thread, and wait for it. */
static void
runThread (const std::function<void ()>& function)
{
    std::thread thread (function);
    thread.join ();
}

/** Expect that a function reports an error. */
static int
expectError (cookmem::MemError_et error, const std::function<void ()>& function)
{
    try
    {
        function ();
    }
    catch (const cookmem::Exception& e)
    {
        ASSERT_EQ ((int) error, (int) e.getError ());
        return 0;
    }
    throw unittest::UnitTestAssertException (__FILE__, __LINE__);
}

/** Count the allocations of all threads. */
static std::size_t
countAllocations (Context& context)
{
    std::size_t count = 0;
    std::size_t result = context.forEachAllocation ([&] (void*, std::size_t)
    {
        ++count;
    });
    ASSERT_EQ (count, result);
    return result;
}

/** A thread that runs functions one at a time, and does not exit in between. */
class Worker
{
public:
    Worker ()
    : m_function (nullptr),
      m_state (IDLE),
      m_thread (&Worker::loop, this)
    {
    }

    ~Worker ()
    {
        m_state = EXIT;
        m_thread.join ();
    }

    void
    run (const std::function<void ()>& function)
    {
        m_function = &function;
        m_state = RUN;
        while (m_state != IDLE)
        {
            std::this_thread::yield ();
        }
    }

private:
    enum State { IDLE, RUN, EXIT };

    void
    loop ()
    {
        for (;;)
        {
            const State state = m_state;
            if (state == EXIT)
            {
                return;
            }
            if (state == RUN)
            {
                (*m_function) ();
                m_state = IDLE;
            }
            std::this_thread::yield ();
        }
    }

    const std::function<void ()>*   m_function;
    std::atomic<State>              m_state;
    std::thread                     m_thread;
};

struct Counter
{
    static int      count;
    std::uint64_t   value;

    explicit Counter (std::uint64_t v)
    : value (v)
    {
        if (v == 0)
        {
            throw 1;
        }
        ++count;
    }

    ~Counter ()
    {
        --count;
    }
};

int Counter::count = 0;

/** The same functions as MemContext, with all sizes. */
static int
test1 ()
{
    for (int padding = 0; padding <= cookmem::MAX_PADDING_SIZE; padding += cookmem::MAX_PADDING_SIZE)
    {
        Context context (static_cast<std::uint8_t> (padding));
        ASSERT_EQ (padding, (int) context.getPaddingSize ());
        context.deallocate (nullptr);
        ASSERT_EQ ((std::size_t) 0, context.getSize (nullptr));
        ASSERT_EQ (false, context.resizeInPlace (nullptr, 10));

        std::vector<std::pair<unsigned char*, std::size_t>> blocks;
        for (std::size_t size = 0; size < 12000000; size += 1 + size / 50)
        {
            unsigned char* ptr = static_cast<unsigned char*> (context.allocate (size));
            ASSERT_EQ (true, ptr != nullptr);
            ASSERT_EQ ((std::size_t) 0, reinterpret_cast<std::uintptr_t> (ptr) % cookmem::ALLOCATION_ALIGNMENT);
            const std::size_t userSize = context.getSize (ptr);
            ASSERT_EQ (true, padding == 0 ? userSize >= size : userSize == size);
            // All of the size can be used.
            std::memset (ptr, static_cast<int> (blocks.size () % 251), userSize);
            blocks.push_back (std::make_pair (ptr, userSize));
        }
        context.validate ();
        ASSERT_EQ (blocks.size (), countAllocations (context));
        for (std::size_t i = 0; i < blocks.size (); ++i)
        {
            unsigned char* ptr = blocks[i].first;
            ASSERT_EQ (true, context.contains (ptr));
            ASSERT_EQ (true, context.contains (ptr, true));
            ASSERT_EQ (false, context.contains (ptr + 1, true));
            for (std::size_t k = 0; k < blocks[i].second; k += 1 + k / 8)
            {
                ASSERT_EQ ((int) (i % 251), (int) ptr[k]);
            }
            context.deallocate (ptr);
        }
        ASSERT_EQ ((std::size_t) 0, countAllocations (context));
        context.validate ();
        context.releaseEmptySegments ();
        ASSERT_EQ ((std::size_t) 0, context.getFootprint ());
        ASSERT_EQ (true, context.getMaxFootprint () > 12000000);

        // Reused memory is zeroed too.
        void* dirty = context.allocate (400);
        std::memset (dirty, 1, 400);
        context.deallocate (dirty);
        unsigned char* zeros = static_cast<unsigned char*> (context.callocate (100, 4));
        ASSERT_EQ (dirty, (void*) zeros);
        for (int i = 0; i < 400; ++i)
        {
            ASSERT_EQ (0, (int) zeros[i]);
        }

        // Sizes that cannot be satisfied, or that would overflow.
        const std::size_t MAX_SIZE = ~static_cast<std::size_t> (0);
        for (std::size_t size : { MAX_SIZE, MAX_SIZE - 7, MAX_SIZE - 20, MAX_SIZE - 5000, MAX_SIZE / 2 + 1, MAX_SIZE / 4 + 1 })
        {
            ASSERT_EQ (true, context.allocate (size) == nullptr);
            ASSERT_EQ (true, context.allocateAligned (size, 64) == nullptr);
            ASSERT_EQ (true, context.reallocate (zeros, size) == nullptr);
            ASSERT_EQ (true, context.callocate (size, 1) == nullptr);
            ASSERT_EQ (true, context.callocate (2, size) == nullptr);
            ASSERT_EQ (false, context.resizeInPlace (zeros, size));
        }
        ASSERT_EQ (true, context.callocate (0, MAX_SIZE) != nullptr);
        ASSERT_EQ (0, (int) zeros[399]);
        context.deallocate (zeros);
        context.validate ();
    }
    return 0;
}

/** create () and destroy (), with the object destroyed by another thread. */
static int
test2 ()
{
    Context context;
    Counter* counter = context.create<Counter> (5u);
    ASSERT_EQ (1, Counter::count);
    runThread ([&] { context.destroy (counter); });
    ASSERT_EQ (0, Counter::count);
    context.destroy (static_cast<Counter*> (nullptr));

    bool caught = false;
    try
    {
        context.create<Counter> (0u);
    }
    catch (int)
    {
        caught = true;
    }
    ASSERT_EQ (true, caught);
    ASSERT_EQ ((std::size_t) 0, countAllocations (context));

    // Without memory.
    context.releaseAll ();
    context.setFootprintLimit (1);
    ASSERT_EQ ((std::size_t) 1, context.getFootprintLimit ());
    caught = false;
    try
    {
        context.create<Counter> (1u);
    }
    catch (const std::bad_alloc&)
    {
        caught = true;
    }
    ASSERT_EQ (true, caught);
    ASSERT_EQ (true, context.allocate (100000) == nullptr);
    ASSERT_EQ (true, context.allocate (10000000) == nullptr);
    context.setFootprintLimit (0);
    ASSERT_EQ (true, context.allocate (10) != nullptr);
    return 0;
}

/** All alignments. */
static int
test3 ()
{
    for (int padding = 0; padding < 8; padding += 5)
    {
        Context context (static_cast<std::uint8_t> (padding));
        ASSERT_EQ (true, context.allocateAligned (10, 0) == nullptr);
        ASSERT_EQ (true, context.allocateAligned (10, 48) == nullptr);
        ASSERT_EQ (true, context.allocateAligned (10, ~static_cast<std::size_t> (0) / 2 + 1) == nullptr);
        std::vector<void*> blocks;
        for (std::size_t alignment = 1; alignment <= 8 * 1024 * 1024; alignment *= 2)
        {
            for (std::size_t size : { 0, 1, 40, 100, 1000, 4100, 20000, 32768, 40000, 100000, 5000000 })
            {
                void* ptr = context.allocateAligned (size, alignment);
                ASSERT_EQ (true, ptr != nullptr);
                ASSERT_EQ ((std::size_t) 0, reinterpret_cast<std::uintptr_t> (ptr) % alignment);
                ASSERT_EQ (true, context.getSize (ptr) >= size);
                std::memset (ptr, 1, size);
                blocks.push_back (ptr);
            }
            context.validate ();
        }
        for (void* ptr : blocks)
        {
            context.deallocate (ptr);
        }
        ASSERT_EQ ((std::size_t) 0, countAllocations (context));
        context.releaseEmptySegments ();
        ASSERT_EQ ((std::size_t) 0, context.getFootprint ());
    }
    return 0;
}

/**
 * Count how often memory moves while it grows by small steps.  Arenas that can resize
 * segments may move larger memory than this each time, but without copying it.
 */
template<class Arena>
static int
countMoves (std::size_t maxSize)
{
    cookmem::SimpleGeneralMemContext<Arena> context;
    void* ptr = nullptr;
    int numMoves = 0;
    for (std::size_t size = 100000; size < maxSize; size += 10000)
    {
        void* newPtr = context.reallocate (ptr, size);
        ASSERT_EQ (true, newPtr != nullptr);
        numMoves += newPtr != ptr;
        ptr = newPtr;
        // Something else that needs the memory after it.
        context.allocate (33000);
    }
    context.validate ();
    return numMoves;
}

/** Resizing keeps the data. */
template<class C>
static int
resizeRandomly (C& context)
{
    struct Item
    {
        unsigned char*  ptr;
        std::size_t     size;
    };
    std::vector<Item> items (20);
    for (Item& item : items)
    {
        item.ptr = nullptr;
        item.size = 0;
    }
    std::uint32_t random = 12345;
    for (int i = 0; i < 6000; ++i)
    {
        random ^= random << 13;
        random ^= random >> 17;
        random ^= random << 5;
        const std::size_t index = (random >> 8) % items.size ();
        Item& item = items[index];
        std::size_t size = (random >> 4) % (static_cast<std::size_t> (1) << (random % 21));
        if (random % 500 == 0)
        {
            size += 5000000;
        }
        else if (random % 3 == 0)
        {
            size = item.size + size % 5000;
        }
        const std::size_t oldSize = item.size;
        if (random % 5 == 0)
        {
            const bool isResized = context.resizeInPlace (item.ptr, size);
            ASSERT_EQ (true, isResized || item.ptr == nullptr || size > oldSize);
            size = isResized ? size : oldSize;
        }
        else
        {
            item.ptr = static_cast<unsigned char*> (context.reallocate (item.ptr, size));
            ASSERT_EQ (true, item.ptr != nullptr);
        }
        item.size = size;
        ASSERT_EQ (true, context.getSize (item.ptr) >= size);
        const std::size_t end = oldSize < size ? oldSize : size;
        for (std::size_t k = 0; k < end; k += 1 + k / 16)
        {
            ASSERT_EQ ((int) index, (int) item.ptr[k]);
        }
        if (end != 0)
        {
            ASSERT_EQ ((int) index, (int) item.ptr[end - 1]);
        }
        if (size > end)
        {
            std::memset (item.ptr + end, (int) index, size - end);
        }
        if (i % 100 == 0)
        {
            context.validate ();
        }
    }
    return 0;
}

static int
test4 ()
{
    {
        Context context;
        resizeRandomly (context);
    }
    {
        Context context (3);
        resizeRandomly (context);
    }
    {
        // This arena cannot resize segments.
        cookmem::SimpleGeneralMemContext<cookmem::MallocArena> context;
        resizeRandomly (context);
    }

    // Shrinking a lot gives back the memory.
    Context context;
    void* ptr = context.allocate (30000);
    ASSERT_NE (ptr, context.reallocate (ptr, 100));
    ptr = context.allocate (10000000);
    ptr = context.reallocate (ptr, 10);
    context.releaseEmptySegments ();
    ASSERT_EQ (true, context.getFootprint () < 5000000);
    // But not if the block has the same size.
    ASSERT_EQ (ptr, context.reallocate (ptr, 9));
    // Large memory does not keep a frame for a few bytes.
    context.releaseAll ();
    for (int i = 0; i < 1000; ++i)
    {
        char* chars = static_cast<char*> (context.allocate (40000));
        chars[99] = 'x';
        chars = static_cast<char*> (context.reallocate (chars, 100));
        ASSERT_EQ ('x', chars[99]);
        ASSERT_EQ (true, context.getSize (chars) < 200);
    }
    context.releaseEmptySegments ();
    ASSERT_EQ (true, context.getFootprint () < 5000000);
    // It stays in place if at least half of the frame is used.
    ptr = context.allocate (40000);
    ASSERT_EQ (ptr, context.reallocate (ptr, 8192));
    void* moved = context.reallocate (ptr, 8191);
    ASSERT_EQ (true, moved != nullptr);
    ASSERT_NE (ptr, moved);

    // Large memory grows in place if there is free memory after it, and gives it
    // back when it shrinks.
    context.releaseAll ();
    char* large = static_cast<char*> (context.allocate (100000));
    ASSERT_EQ (true, context.resizeInPlace (large, 300000));
    char* next = static_cast<char*> (context.allocate (100000));
    ASSERT_EQ (true, next >= large + 300000);
    ASSERT_EQ (false, context.resizeInPlace (large, 400000));
    ASSERT_EQ (true, context.resizeInPlace (large, 100000));
    ASSERT_EQ (true, context.getSize (large) < 150000);
    void* between = context.allocate (190000);
    ASSERT_EQ (true, between > large && between < next);
    // It also grows if exactly all of the free memory is needed.
    context.deallocate (between);
    ASSERT_EQ (true, context.resizeInPlace (large, static_cast<std::size_t> (next - large)));
    ASSERT_EQ (static_cast<std::size_t> (next - large), context.getSize (large));
    context.validate ();

    // Without memory for a copy, shrinking works in place.
    ptr = context.allocate (30000);
    for (std::size_t size = 100; size != 0; size = 0)
    {
        context.setFootprintLimit (1);
        while (context.allocate (size) != nullptr)
        {
        }
        ASSERT_EQ (ptr, context.reallocate (ptr, size));
        ASSERT_EQ (true, context.reallocate (ptr, 1000000) == nullptr);
        ASSERT_EQ (true, context.contains (ptr, true));
    }
    context.setFootprintLimit (0);
    context.releaseAll ();
    ptr = context.allocate (40000);
    context.setFootprintLimit (1);
    while (context.allocate (100) != nullptr)
    {
    }
    ASSERT_EQ (ptr, context.reallocate (ptr, 100));
    ASSERT_EQ ((std::size_t) 16384, context.getSize (ptr));
    context.validate ();

    // Memory that grows by small steps is not copied each time.
    ASSERT_EQ (true, countMoves<cookmem::MmapArena> (cookmem::GeneralMemPool<cookmem::MmapArena>::MIN_DIRECT_SIZE) < 100);
    ASSERT_EQ (true, countMoves<cookmem::MallocArena> (9000000) < 100);
    return 0;
}

/** Errors are detected. */
static int
test5 ()
{
    for (std::size_t size : { 10, 300, 32000, 100000, 5000000 })
    {
        // The memory is freed by this thread or another one, and then again.
        Context context (4);
        Worker worker;
        void* ptrs[3];
        for (void*& ptr : ptrs)
        {
            ptr = context.allocate (size);
        }
        context.deallocate (ptrs[0]);
        worker.run ([&] { context.deallocate (ptrs[1]); });
        for (int i = 0; i < 2; ++i)
        {
            // The segment of very large memory is gone.
            const cookmem::MemError_et error = size == 5000000 ? cookmem::MEM_ERROR_GENERAL : cookmem::MEM_ERROR_DOUBLE_FREE;
            const auto test = [&]
            {
                expectError (error, [&] { context.deallocate (ptrs[i]); });
                expectError (error, [&] { context.reallocate (ptrs[i], 5); });
                expectError (error, [&] { context.resizeInPlace (ptrs[i], 5); });
                ASSERT_EQ ((std::size_t) 0, context.getSize (ptrs[i]));
                ASSERT_EQ (false, context.contains (ptrs[i], true));
            };
            test ();
            worker.run (test);
        }

        // Bytes after the memory were overwritten.
        char* chars = static_cast<char*> (ptrs[2]);
        for (std::size_t i = 0; i < 4; ++i)
        {
            const char old = chars[size + i];
            chars[size + i] = 0;
            expectError (cookmem::MEM_ERROR_PADDING, [&] { context.deallocate (chars); });
            expectError (cookmem::MEM_ERROR_PADDING, [&] { context.reallocate (chars, 5); });
            chars[size + i] = old;
        }
        ASSERT_EQ (size, context.getSize (chars));
        context.deallocate (chars);
        ASSERT_EQ ((std::size_t) 0, countAllocations (context));
        context.validate ();
    }

    {
        // The exact size after the padding was overwritten too.
        Context context (1);
        char* chars = static_cast<char*> (context.allocate (32768 - 1 - sizeof (std::size_t)));
        std::memset (chars + 32768 - sizeof (std::size_t), 0, sizeof (std::size_t));
        expectError (cookmem::MEM_ERROR_PADDING, [&] { context.getSize (chars); });
        expectError (cookmem::MEM_ERROR_PADDING, [&] { countAllocations (context); });
        expectError (cookmem::MEM_ERROR_PADDING, [&] { context.deallocate (chars); });
    }

    {
        // Memory that was written after it was freed is only found later.
        Context context;
        void* ptr = context.allocate (100);
        context.deallocate (ptr);
        std::memset (ptr, 1, 100);
        context.deallocate (ptr);
        expectError (cookmem::MEM_ERROR_DOUBLE_FREE, [&] { context.releaseEmptySegments (); });
    }
    {
        // An exiting thread cannot report it.
        Context context;
        std::atomic<int> numThreads (0);
        std::vector<std::thread> threads;
        for (int i = 0; i < 10; ++i)
        {
            threads.emplace_back ([&]
            {
                void* ptr = context.allocate (100);
                ++numThreads;
                while (numThreads < 10)
                {
                    std::this_thread::yield ();
                }
                context.deallocate (ptr);
                std::memset (ptr, 1, 100);
                context.deallocate (ptr);
            });
        }
        for (std::thread& thread : threads)
        {
            thread.join ();
        }
        expectError (cookmem::MEM_ERROR_DOUBLE_FREE, [&] { context.releaseEmptySegments (); });
    }

    // A context reports a wrong padding size.
    expectError (cookmem::MEM_ERROR_GENERAL, [] { Context context (cookmem::MAX_PADDING_SIZE + 1); });

    // Pointers of another context, and pointers into large memory.
    Context context;
    Context other;
    context.allocate (10);
    for (std::size_t size : { 10, 100000, 5000000 })
    {
        void* ptr = other.allocate (size);
        ASSERT_EQ (false, context.contains (ptr));
        ASSERT_EQ (false, context.contains (ptr, true));
        ASSERT_EQ ((std::size_t) 0, context.getSize (ptr));
        expectError (cookmem::MEM_ERROR_GENERAL, [&] { context.deallocate (ptr); });
        expectError (cookmem::MEM_ERROR_GENERAL, [&] { context.reallocate (ptr, 20); });
        if (size > 10)
        {
            void* inside = static_cast<char*> (ptr) + 64;
            expectError (cookmem::MEM_ERROR_DOUBLE_FREE, [&] { other.deallocate (inside); });
        }
        other.deallocate (ptr);
    }
    int local = 0;
    expectError (cookmem::MEM_ERROR_GENERAL, [&] { context.deallocate (&local); });
    context.validate ();
    other.validate ();
    return 0;
}

/** Each block has its size and a pattern, which are checked before it is freed. */
struct Block
{
    std::uint32_t   size;
    std::uint32_t   seed;

    static Block*
    create (Context& context, std::uint32_t seed)
    {
        std::uint32_t size = static_cast<std::uint32_t> (sizeof (Block)) + seed % 400;
        if (seed % 97 == 0)
        {
            size += seed % 20000;
        }
        if (seed % 4999 == 0)
        {
            size += 300000;
        }
        Block* block = static_cast<Block*> (context.allocate (size));
        ASSERT_EQ (true, block != nullptr);
        block->seed = seed;
        block->fill (size, sizeof (Block));
        return block;
    }

    void
    fill (std::uint32_t newSize, std::size_t start)
    {
        size = newSize;
        unsigned char* bytes = reinterpret_cast<unsigned char*> (this);
        for (std::size_t i = start; i < size; ++i)
        {
            bytes[i] = static_cast<unsigned char> (seed + i);
        }
    }

    void
    check (std::size_t end) const
    {
        const unsigned char* bytes = reinterpret_cast<const unsigned char*> (this);
        for (std::size_t i = sizeof (Block); i < end; ++i)
        {
            if (bytes[i] != static_cast<unsigned char> (seed + i))
            {
                throw unittest::UnitTestAssertException (__FILE__, __LINE__);
            }
        }
    }
};

/** Many threads allocate, resize and free blocks of each other. */
static int
test6 ()
{
    const int NUM_THREADS = 6;
    const int NUM_SLOTS = 512;
    for (std::uint8_t padding = 0; padding < 8; padding += 7)
    {
        Context context (padding);
        std::vector<std::atomic<Block*>> slots (NUM_SLOTS);
        for (std::atomic<Block*>& slot : slots)
        {
            slot = nullptr;
        }
        std::atomic<int> numErrors (0);
        for (int round = 0; round < 3; ++round)
        {
            std::vector<std::thread> threads;
            for (int t = 0; t < NUM_THREADS; ++t)
            {
                threads.emplace_back ([&, t]
                {
                    std::uint32_t random = static_cast<std::uint32_t> (round * NUM_THREADS + t + 1) * 2654435769u;
                    try
                    {
                        for (int i = 0; i < 20000; ++i)
                        {
                            random ^= random << 13;
                            random ^= random >> 17;
                            random ^= random << 5;
                            Block* block = (random & 3) != 0 ? Block::create (context, random >> 4) : nullptr;
                            block = slots[(random >> 8) % NUM_SLOTS].exchange (block);
                            if (block == nullptr)
                            {
                                continue;
                            }
                            block->check (block->size);
                            if ((random & 0x70) == 0)
                            {
                                const std::uint32_t oldSize = block->size;
                                const std::uint32_t newSize = static_cast<std::uint32_t> (sizeof (Block)) + (random >> 12) % 2000;
                                block = static_cast<Block*> (context.reallocate (block, newSize));
                                block->check (oldSize < newSize ? oldSize : newSize);
                                block->fill (newSize, sizeof (Block));
                                block->check (newSize);
                            }
                            context.deallocate (block);
                        }
                    }
                    catch (...)
                    {
                        ++numErrors;
                    }
                });
            }
            for (std::thread& thread : threads)
            {
                thread.join ();
            }
            ASSERT_EQ (0, numErrors.load ());
            context.validate ();

            std::size_t numUsed = 0;
            for (std::atomic<Block*>& slot : slots)
            {
                numUsed += slot != nullptr;
            }
            ASSERT_EQ (numUsed, countAllocations (context));
            context.validate ();
        }
        ASSERT_EQ (true, context.getNumThreadCaches () <= NUM_THREADS + 1u);

        for (std::atomic<Block*>& slot : slots)
        {
            if (slot != nullptr)
            {
                context.deallocate (slot);
            }
        }
        context.releaseEmptySegments ();
        ASSERT_EQ ((std::size_t) 0, context.getFootprint ());
    }
    return 0;
}


/** The cache of a thread that exits is used by the next one. */
static int
test7 ()
{
    Context context;
    std::vector<void*> ptrs;
    for (int i = 0; i < 50; ++i)
    {
        runThread ([&]
        {
            for (void* ptr : ptrs)
            {
                context.deallocate (ptr);
            }
            ptrs.clear ();
            for (int j = 0; j < 2000; ++j)
            {
                ptrs.push_back (context.allocate (1000));
            }
        });
        ASSERT_EQ (1u, context.getNumThreadCaches ());
        context.validate ();
        ASSERT_EQ (ptrs.size (), countAllocations (context));
    }
    ASSERT_EQ (true, context.getMaxFootprint () < 5000000);
    runThread ([&]
    {
        for (void* ptr : ptrs)
        {
            context.deallocate (ptr);
        }
    });
    // Nothing stays in the caches of exited threads.
    context.releaseEmptySegments ();
    ASSERT_EQ ((std::size_t) 0, context.getFootprint ());

    // Many threads that exit at the same time.
    for (int round = 0; round < 3; ++round)
    {
        std::vector<std::thread> threads;
        for (int t = 0; t < 20; ++t)
        {
            threads.emplace_back ([&]
            {
                for (int i = 0; i < 300; ++i)
                {
                    context.deallocate (context.allocate (i * 7));
                }
            });
        }
        for (std::thread& thread : threads)
        {
            thread.join ();
        }
        context.validate ();
        ASSERT_EQ ((std::size_t) 0, countAllocations (context));
    }
    ASSERT_EQ (true, context.getNumThreadCaches () <= 21);
    return 0;
}

/** Threads that outlive contexts, and contexts that are used by turns. */
static int
test8 ()
{
    Worker worker;
    for (int i = 0; i < 100; ++i)
    {
        Context context1;
        Context context2;
        void* ptr1 = nullptr;
        void* ptr2 = nullptr;
        worker.run ([&]
        {
            for (int j = 0; j < 5; ++j)
            {
                ptr1 = context1.allocate (10);
                ptr2 = context2.allocate (10);
                context1.deallocate (context1.allocate (20));
            }
        });
        context2.deallocate (context2.allocate (10));
        ASSERT_EQ (true, context1.contains (ptr1, true));
        ASSERT_EQ (false, context1.contains (ptr2));
        ASSERT_EQ (true, context2.contains (ptr2, true));
        context1.deallocate (ptr1);
        ASSERT_EQ (2u, context1.getNumThreadCaches ());
        ASSERT_EQ (2u, context2.getNumThreadCaches ());
        ASSERT_EQ ((std::size_t) 4, countAllocations (context1));
    }

    // Threads that exit while the context is destroyed.
    for (int i = 0; i < 200; ++i)
    {
        std::vector<std::thread> threads;
        std::atomic<int> numDone (0);
        {
            Context context;
            for (int t = 0; t < 3; ++t)
            {
                threads.emplace_back ([&]
                {
                    context.deallocate (context.allocate (10));
                    ++numDone;
                });
            }
            while (numDone != 3)
            {
                std::this_thread::yield ();
            }
            if (i % 2 == 0)
            {
                // These functions do not count exiting threads as users either.
                context.releaseAll ();
                context.validate ();
                ASSERT_EQ ((std::size_t) 0, countAllocations (context));
            }
        }
        for (std::thread& thread : threads)
        {
            thread.join ();
        }
    }

    // A visitor can use other contexts for the first time in its thread, also while
    // the thread still refers to a context that was destroyed.
    runThread ([&]
    {
        Context context;
        context.allocate (10);
        {
            Context destroyed;
            destroyed.allocate (10);
        }
        Context other1;
        Context other2;
        std::size_t total = 0;
        context.forEachAllocation ([&] (void*, std::size_t size)
        {
            total += size;
            other1.allocate (size);
            other2.deallocate (other2.allocate (size));
        });
        ASSERT_EQ (true, total >= 10);
        ASSERT_EQ ((std::size_t) 1, countAllocations (other1));
        ASSERT_EQ ((std::size_t) 0, countAllocations (other2));
    });
    return 0;
}

/** The footprint limit, and what can be found when it is reached. */
static int
test9 ()
{
    const std::size_t LIMIT = 8 * 1024 * 1024;
    Context context;
    context.setFootprintLimit (LIMIT);
    for (std::size_t size : { 40, 1000, 20000, 200000 })
    {
        // All of the memory is available for each size after the one before, also
        // if other threads freed it.
        std::vector<void*> ptrs;
        void* ptr;
        while ((ptr = context.allocate (size)) != nullptr)
        {
            ptrs.push_back (ptr);
        }
        ASSERT_EQ (true, ptrs.size () * size > LIMIT * 7 / 10);
        ASSERT_EQ (true, context.getFootprint () <= LIMIT);
        ASSERT_EQ (true, context.allocateAligned (LIMIT / 4, 32768) == nullptr);
        runThread ([&]
        {
            for (void* p : ptrs)
            {
                context.deallocate (p);
            }
        });
        context.validate ();
    }
    ASSERT_EQ (true, context.getMaxFootprint () <= LIMIT);
    ASSERT_EQ (true, context.allocate (LIMIT + 1) == nullptr);
    ASSERT_EQ (true, context.allocate (LIMIT * 3 / 4) != nullptr);
    return 0;
}

/** Threads give back what is in their caches when it is asked for. */
static int
test10 ()
{
    Context context;
    Worker worker;
    // The slab for this size is in the first segment, which is small.
    context.allocate (20);
    worker.run ([&]
    {
        // The last blocks that it frees stay in its cache, and are in different
        // segments.
        std::vector<void*> ptrs;
        for (int i = 0; i < 4000; ++i)
        {
            ptrs.push_back (context.allocate (8000));
        }
        for (std::size_t i = 0; i < ptrs.size (); ++i)
        {
            if (i % 500 != 0)
            {
                context.deallocate (ptrs[i]);
            }
        }
        for (std::size_t i = 0; i < ptrs.size (); i += 500)
        {
            context.deallocate (ptrs[i]);
        }
    });
    context.releaseEmptySegments ();
    ASSERT_EQ (true, context.getFootprint () > 5000000);
    // This size is not in its cache.
    worker.run ([&] { context.allocate (20); });
    context.releaseEmptySegments ();
    ASSERT_EQ (true, context.getFootprint () < 5000000);
    ASSERT_EQ ((std::size_t) 2, countAllocations (context));
    context.releaseAll ();

    // Blocks that a thread does not need anymore leave its cache.
    std::vector<void*> ptrs;
    for (int i = 0; i < 100; ++i)
    {
        ptrs.push_back (context.allocate (100));
    }
    const std::set<void*> unused (ptrs.begin (), ptrs.end ());
    for (void* p : ptrs)
    {
        context.deallocate (p);
    }
    for (int round = 0; round < 200; ++round)
    {
        for (void*& p : ptrs)
        {
            p = context.allocate (30000);
        }
        for (void* p : ptrs)
        {
            context.deallocate (p);
        }
    }
    // So another thread gets them.
    int numShared = 0;
    runThread ([&]
    {
        for (int i = 0; i < 1000; ++i)
        {
            numShared += unused.count (context.allocate (100)) != 0 ? 1 : 0;
        }
    });
    ASSERT_EQ (true, numShared > 90);
    context.validate ();
    ASSERT_EQ ((std::size_t) 1000, countAllocations (context));
    return 0;
}

/** All threads can allocate again after releaseAll (). */
static int
test11 ()
{
    Context context;
    Worker workers[3];
    void* ptrs[3];
    for (int round = 0; round < 20; ++round)
    {
        for (int i = 0; i < 3; ++i)
        {
            workers[i].run ([&]
            {
                ptrs[i] = context.allocate (100);
                for (int j = 0; j < 1000; ++j)
                {
                    void* ptr = context.allocate (j * 50);
                    if (j % 3 == 0)
                    {
                        context.deallocate (ptr);
                    }
                }
                context.allocate (5000000);
            });
        }
        workers[0].run ([&] { context.deallocate (ptrs[1]); });
        context.validate ();
        if (round % 2 == 0)
        {
            context.releaseAll ();
        }
        else
        {
            context.releaseAllToSystem ();
        }
        ASSERT_EQ ((std::size_t) 0, context.getFootprint ());
        ASSERT_EQ (false, context.contains (ptrs[0]));
        ASSERT_EQ (false, context.contains (ptrs[0], true));
        ASSERT_EQ ((std::size_t) 0, countAllocations (context));
        context.validate ();
    }
    return 0;
}

/** The context locks an arena that is not thread-safe. */
static int
test12 ()
{
    typedef cookmem::CachedArena<cookmem::MmapArena>    Cache;
    cookmem::MmapArena mmapArena;
    Cache cache (mmapArena);
    {
        cookmem::GeneralMemContext<Cache> context (cache);
        ASSERT_EQ (&cache, &context.getArena ());
        const cookmem::GeneralMemContext<Cache>& constContext = context;
        ASSERT_EQ ((const Cache*) &cache, &constContext.getArena ());
        ASSERT_EQ (constContext.getPool ().getPaddingSize (), context.getPool ().getPaddingSize ());
        std::vector<std::thread> threads;
        for (int t = 0; t < 4; ++t)
        {
            threads.emplace_back ([&]
            {
                for (int i = 0; i < 200; ++i)
                {
                    void* ptr = context.allocate (5000000);
                    ptr = context.reallocate (ptr, 6000000);
                    context.deallocate (context.allocate (900000));
                    context.deallocate (ptr);
                }
            });
        }
        for (std::thread& thread : threads)
        {
            thread.join ();
        }
        context.validate ();
    }
    ASSERT_EQ (true, cache.getCachedSize () > 0);
    {
        cookmem::GeneralMemContext<Cache> context (cache);
        context.allocate (10);
        context.releaseAllToSystem ();
    }
    ASSERT_EQ ((std::size_t) 0, cache.getCachedSize ());
    return 0;
}

/** The logger gets matching sizes from all threads. */
static int
test13 ()
{
    for (int padding = 0; padding < 2; ++padding)
    {
        cookmem::SimpleGeneralMemContext<cookmem::MmapArena, cookmem::StatsLogger> context (static_cast<std::uint8_t> (padding));
        std::vector<std::thread> threads;
        std::atomic<void*> slots[16];
        for (std::atomic<void*>& slot : slots)
        {
            slot = nullptr;
        }
        for (int t = 0; t < 4; ++t)
        {
            threads.emplace_back ([&, t]
            {
                for (int i = 0; i < 2000; ++i)
                {
                    void* ptr = context.allocate ((i * 131 + t) % 50000);
                    if (i % 4 == 0)
                    {
                        ptr = context.reallocate (ptr, (i * 577 + t) % 100000);
                    }
                    if (i % 500 == 0)
                    {
                        ptr = context.reallocate (ptr, 5000000);
                        ptr = context.reallocate (ptr, 7000000);
                        context.resizeInPlace (ptr, 6999000);
                    }
                    context.deallocate (slots[(i * 7 + t) % 16].exchange (ptr));
                }
            });
        }
        for (std::thread& thread : threads)
        {
            thread.join ();
        }
        std::size_t used = 0;
        const std::size_t count = context.forEachAllocation ([&] (void*, std::size_t size) { used += size; });
        int numLoggers = 0;
        const auto check = [&] (cookmem::StatsLogger& logger)
        {
            const cookmem::MemStatistics& stats = logger.getStats ();
            ++numLoggers;
            ASSERT_EQ (count, stats.getNumAllocations () - stats.getNumDeallocations ());
            ASSERT_EQ (used, stats.getCurrentAllocated ());
            ASSERT_EQ (context.getFootprint (), stats.getCurrentSegmentSize ());
        };
        context.forEachLogger (check);
        ASSERT_EQ (1, numLoggers);

        ASSERT_EQ (true, context.callocate (~static_cast<std::size_t> (0), 2) == nullptr);
        context.releaseEmptySegments ();
        context.releaseAll ();
        used = 0;
        context.forEachLogger ([&] (cookmem::StatsLogger& logger)
        {
            ASSERT_EQ ((std::size_t) 0, logger.getStats ().getCurrentAllocated ());
            ASSERT_EQ ((std::size_t) 0, logger.getStats ().getCurrentSegments ());
            ASSERT_EQ (true, logger.getStats ().getNumTrimEmptySegments () >= 1);
        });
    }
    return 0;
}

/** Uses the context while its thread exits. */
struct LateUser
{
    Context*    context;
    void*       ptr;

    LateUser ()
    : context (nullptr),
      ptr (nullptr)
    {
    }

    ~LateUser ()
    {
        if (context != nullptr)
        {
            context->deallocate (ptr);
            context->deallocate (context->allocate (100));
            ptr = context->reallocate (context->allocate (100), 200);
        }
    }
};

/** thread_local objects can use the context while the thread exits. */
static int
test14 ()
{
    Context context;
    for (int i = 0; i < 10; ++i)
    {
        runThread ([&]
        {
            // Destroyed after the cache was given back.
            static thread_local LateUser user;
            user.context = &context;
            user.ptr = context.allocate (100);
        });
    }
    ASSERT_EQ ((std::size_t) 10, countAllocations (context));
    ASSERT_EQ (1u, context.getNumThreadCaches ());
    context.validate ();
    return 0;
}

/** STL containers of several threads use one context. */
static int
test15 ()
{
    typedef cookmem::MemContextProvider<Context>            Provider;
    typedef cookmem::Allocator<char, Provider>              CharAllocator;
    typedef std::basic_string<char, std::char_traits<char>, CharAllocator>  String;
    typedef cookmem::Allocator<std::pair<const int, String>, Provider>      MapAllocator;
    typedef std::map<int, String, std::less<int>, MapAllocator>             Map;

    Context context;
    {
        Provider provider (context);
        Map map ((std::less<int> ()), MapAllocator (provider));
        std::mutex mutex;
        std::vector<std::thread> threads;
        for (int t = 0; t < 4; ++t)
        {
            threads.emplace_back ([&, t]
            {
                for (int i = 0; i < 2000; ++i)
                {
                    String text (100 + i % 50, 'a', CharAllocator (provider));
                    std::lock_guard<std::mutex> lock (mutex);
                    map.erase ((i * 7 + t) % 500);
                    map.emplace (i % 500, std::move (text));
                }
            });
        }
        for (std::thread& thread : threads)
        {
            thread.join ();
        }
        ASSERT_EQ (true, !map.empty ());
    }
    ASSERT_EQ ((std::size_t) 0, countAllocations (context));
    context.validate ();
    return 0;
}

/** An arena whose segments have any size and address, and which fails at times. */
class OddArena
{
public:
    OddArena ()
    : m_numCalls (0),
      m_failInterval (0),
      m_size (0)
    {
    }

    void*
    getSegment (std::size_t& size)
    {
        if (++m_numCalls, m_failInterval != 0 && m_numCalls % m_failInterval == 0)
        {
            return nullptr;
        }
        const std::size_t offset = (m_numCalls * 7 % 1000 + 1) * cookmem::ALLOCATION_ALIGNMENT;
        size += m_numCalls * 13 % 3000;
        char* mem = static_cast<char*> (std::malloc (size + offset));
        if (mem == nullptr)
        {
            return nullptr;
        }
        // Segments can have any content.
        std::memset (mem, 0xff, size + offset);
        std::memcpy (mem + offset - sizeof (offset), &offset, sizeof (offset));
        m_size += size;
        return mem + offset;
    }

    bool
    freeSegment (void* ptr, std::size_t size)
    {
        std::size_t offset;
        std::memcpy (&offset, static_cast<char*> (ptr) - sizeof (offset), sizeof (offset));
        std::free (static_cast<char*> (ptr) - offset);
        m_size -= size;
        return false;
    }

    void
    releaseAll ()
    {
    }

    unsigned int    m_numCalls;
    unsigned int    m_failInterval;
    std::size_t     m_size;
};

static int
test16 ()
{
    OddArena arena;
    {
        cookmem::GeneralMemContext<OddArena> context (arena, 2);
        resizeRandomly (context);
        ASSERT_EQ (arena.m_size, context.getFootprint ());
        context.releaseAll ();
        ASSERT_EQ ((std::size_t) 0, arena.m_size);

        // Failures do not damage anything.
        std::vector<void*> ptrs (300, nullptr);
        int numFailed = 0;
        for (int i = 0; i < 6000; ++i)
        {
            arena.m_failInterval = 1 + i % 3;
            void*& ptr = ptrs[(i * 37) % 300];
            const std::size_t size = (i * 7919) % (i % 10 == 0 ? 5000000 : 50000);
            void* newPtr = i % 3 == 0 ? context.reallocate (ptr, size) : context.allocate (size);
            if (newPtr == nullptr)
            {
                ++numFailed;
                continue;
            }
            if (i % 3 != 0)
            {
                context.deallocate (ptr);
            }
            ptr = newPtr;
            std::memset (ptr, 1, size);
            if (i % 50 == 0)
            {
                context.validate ();
                context.releaseEmptySegments ();
            }
        }
        ASSERT_EQ (true, numFailed > 0);
        ASSERT_EQ (arena.m_size, context.getFootprint ());
    }
    ASSERT_EQ ((std::size_t) 0, arena.m_size);
    return 0;
}

/** Large memory of many threads, while others release and look at memory. */
static int
test17 ()
{
    Context context;
    void* fixed = context.allocate (10);
    std::atomic<int> numErrors (0);
    std::vector<std::thread> threads;
    std::atomic<void*> slots[8];
    for (std::atomic<void*>& slot : slots)
    {
        slot = nullptr;
    }
    for (int t = 0; t < 8; ++t)
    {
        threads.emplace_back ([&, t]
        {
            try
            {
                for (int i = 0; i < 3000; ++i)
                {
                    const std::size_t size = 33000 + (i * 7919 + t) % 900000;
                    char* ptr = static_cast<char*> (i % 5 == 0 ? context.allocateAligned (size, 65536) : context.allocate (size));
                    ptr[0] = ptr[size - 1] = 1;
                    if (i % 7 == 0)
                    {
                        ptr = static_cast<char*> (context.reallocate (ptr, size + 50000));
                        ptr[size + 49999] = 1;
                    }
                    context.deallocate (slots[(i + t) % 8].exchange (ptr));
                    if (i % 300 == t)
                    {
                        context.releaseEmptySegments ();
                        ASSERT_EQ (true, context.contains (fixed));
                        ASSERT_EQ (true, context.contains (fixed, true));
                        context.getNumThreadCaches ();
                    }
                }
            }
            catch (...)
            {
                ++numErrors;
            }
        });
    }
    for (std::thread& thread : threads)
    {
        thread.join ();
    }
    ASSERT_EQ (0, numErrors.load ());
    context.validate ();
    for (std::atomic<void*>& slot : slots)
    {
        context.deallocate (slot);
    }
    ASSERT_EQ ((std::size_t) 1, countAllocations (context));
    context.deallocate (fixed);
    context.releaseEmptySegments ();
    ASSERT_EQ ((std::size_t) 0, context.getFootprint ());
    return 0;
}

/** Memory that always moves from one thread to another comes back. */
static int
test18 ()
{
    Context context;
    std::atomic<void**> box (nullptr);
    std::atomic<int> numFreed (0);
    std::thread consumer ([&]
    {
        for (int i = 0; i < 2000; ++i)
        {
            void** batch;
            while ((batch = box.exchange (nullptr)) == nullptr)
            {
                std::this_thread::yield ();
            }
            for (int k = 0; k < 100; ++k)
            {
                numFreed += batch[k] != nullptr ? 1 : 0;
                context.deallocate (batch[k]);
            }
            context.deallocate (batch);
        }
    });
    for (int i = 0; i < 2000; ++i)
    {
        void** batch = static_cast<void**> (context.allocate (100 * sizeof (void*)));
        for (int k = 0; k < 100; ++k)
        {
            batch[k] = context.allocate (500);
        }
        while (box != nullptr)
        {
            std::this_thread::yield ();
        }
        box = batch;
    }
    consumer.join ();
    // 100 MB went through it.
    ASSERT_EQ (200000, numFreed.load ());
    ASSERT_EQ (true, context.getMaxFootprint () < 10000000);
    ASSERT_EQ ((std::size_t) 0, countAllocations (context));
    context.validate ();
    return 0;
}

/** Memory that is empty for some time is given back without being asked. */
static int
test19 ()
{
    Context context;
    std::vector<void*> ptrs;
    for (int i = 0; i < 100; ++i)
    {
        ptrs.push_back (context.allocate (900000));
    }
    ASSERT_EQ (true, context.getFootprint () > 90000000);
    for (void* ptr : ptrs)
    {
        context.deallocate (ptr);
    }
    // There is a limit without waiting.
    ASSERT_EQ (true, context.getFootprint () < 60000000);
    const std::chrono::steady_clock::time_point begin = std::chrono::steady_clock::now ();
    while (context.getFootprint () > 10000000)
    {
        context.deallocate (context.allocate (100000));
        ASSERT_EQ (true, std::chrono::steady_clock::now () - begin < std::chrono::seconds (60));
    }
    context.validate ();
    return 0;
}

/** Errors that leave the memory as it was. */
static int
test20 ()
{
    expectError (cookmem::MEM_ERROR_GENERAL, [] { Context context (255); });

    Context context;
    context.setFootprintLimit (8000000);
    char* ptr = static_cast<char*> (context.allocate (5000000));
    std::memset (ptr, 1, 5000000);
    ASSERT_EQ (true, context.reallocate (ptr, 10000000) == nullptr);
    ASSERT_EQ (true, context.contains (ptr, true));
    ASSERT_EQ (false, context.contains (ptr + 16, true));
    ASSERT_EQ (1, (int) ptr[4999999]);
    context.deallocate (ptr);
    ASSERT_EQ (false, context.contains (ptr, true));
    ASSERT_EQ ((std::size_t) 0, context.getFootprint ());
    return 0;
}

/** An arena with addresses that are larger than the pool supports. */
class HighArena
{
public:
    /** Whether new segments are at a high address too, not only those that grow. */
    bool        isHigh = false;
    /** How far high addresses start below the limit. */
    std::size_t offset = 0;
    int         numSegments = 0;
    /** Called once, by the next call of getSegment (). */
    std::function<void ()>  callback;

    void*
    getSegment (std::size_t& size)
    {
        ++numSegments;
        if (callback)
        {
            std::function<void ()> function;
            function.swap (callback);
            function ();
        }
        return isHigh ? getHighAddress () : m_arena.getSegment (size);
    }

    bool
    freeSegment (void* ptr, std::size_t size)
    {
        --numSegments;
        return ptr >= getHighAddress () ? false : m_arena.freeSegment (ptr, size);
    }

    void*
    resizeSegment (void* ptr, std::size_t oldSize, std::size_t)
    {
        m_arena.freeSegment (ptr, oldSize);
        return getHighAddress ();
    }

    void
    releaseAll () { }

private:
    cookmem::MmapArena  m_arena;

    // Nothing is there, so the pool must not use it.
    void*
    getHighAddress () const
    {
        return reinterpret_cast<void*> ((static_cast<std::uintptr_t> (1) << (sizeof (void*) * 6)) - offset);
    }
};

namespace cookmem
{
template<>
struct ArenaTraits<HighArena>
{
    // The tests never call it from two threads at once.
    static const unsigned int flags = ARENA_RESIZE | ARENA_THREAD_SAFE;
};
}

/** Addresses that are too large are not mixed up with others. */
static int
test21 ()
{
    if (sizeof (void*) < 8)
    {
        return 0;
    }
    HighArena arena;
    {
        cookmem::GeneralMemContext<HighArena> context (arena);
        arena.isHigh = true;
        ASSERT_EQ (true, context.allocate (100) == nullptr);
        ASSERT_EQ (true, context.allocate (5000000) == nullptr);
        // This one starts below the limit.
        arena.offset = 1048576;
        ASSERT_EQ (true, context.allocate (5000000) == nullptr);
        arena.offset = 0;
        ASSERT_EQ (0, arena.numSegments);
        arena.isHigh = false;
        void* ptr = context.allocate (5000000);
        ASSERT_EQ (true, ptr != nullptr);
        expectError (cookmem::MEM_ERROR_GENERAL, [&] { context.reallocate (ptr, 10000000); });
        ASSERT_EQ (1, arena.numSegments);
    }
    ASSERT_EQ (0, arena.numSegments);
    {
        // The memory moves to addresses that start below the limit.
        cookmem::GeneralMemContext<HighArena> context (arena);
        void* ptr = context.allocate (5000000);
        ASSERT_EQ (true, ptr != nullptr);
        arena.offset = 1048576;
        expectError (cookmem::MEM_ERROR_GENERAL, [&] { context.reallocate (ptr, 10000000); });
    }
    ASSERT_EQ (0, arena.numSegments);
    return 0;
}

/** Releasing memory at an address that is too large does not affect other memory. */
static int
test22 ()
{
    if (sizeof (void*) < 8)
    {
        return 0;
    }
    HighArena arena;
    {
        cookmem::GeneralMemContext<HighArena> context (arena);
        // The first heap is locked while it gets a segment, so the worker uses another.
        void* other = nullptr;
        arena.callback = [&]
        {
            std::thread ([&] { other = context.allocate (50000); }).join ();
        };
        ASSERT_EQ (true, context.allocate (50000) != nullptr);
        ASSERT_EQ (true, other != nullptr);
        ASSERT_EQ (2, arena.numSegments);

        // Move memory to an address with the same lower 48 bits.
        void* ptr = context.allocate (5000000);
        ASSERT_EQ (true, ptr != nullptr);
        arena.offset = 0 - reinterpret_cast<std::size_t> (other);
        expectError (cookmem::MEM_ERROR_GENERAL, [&] { context.reallocate (ptr, 10000000); });
    }
    ASSERT_EQ (0, arena.numSegments);
    return 0;
}

/** An arena that is slow to fail, so that another thread gets a segment then. */
struct SlowArena : public cookmem::MmapArena
{
    std::function<void ()>  onLarge;

    void*
    getSegment (std::size_t& size)
    {
        if (size > 100000000)
        {
            onLarge ();
            return nullptr;
        }
        return cookmem::MmapArena::getSegment (size);
    }
};

namespace cookmem
{
template<>
struct ArenaTraits<SlowArena>
{
    static const unsigned int flags = ARENA_THREAD_SAFE;
};
}

/** Requests that fail do not count for the maximum footprint. */
static int
test23 ()
{
    SlowArena slowArena;
    cookmem::FootprintArena<SlowArena> arena (slowArena);
    slowArena.onLarge = [&]
    {
        std::size_t size = 100000;
        void* ptr = arena.getSegment (size);
        ASSERT_EQ (size, arena.getFootprint ());
        arena.freeSegment (ptr, size);
    };
    std::size_t size = 200000000;
    ASSERT_EQ ((void*) nullptr, arena.getSegment (size));
    ASSERT_EQ ((std::size_t) 0, arena.getFootprint ());
    ASSERT_EQ ((std::size_t) 100000, arena.getMaxFootprint ());
    return 0;
}

/** An arena that returns larger segments than requested. */
struct GenerousArena : public cookmem::MmapArena
{
    std::size_t numFreed = 0;

    void*
    getSegment (std::size_t& size)
    {
        size += 1000000;
        return cookmem::MmapArena::getSegment (size);
    }

    bool
    freeSegment (void* ptr, std::size_t size)
    {
        ++numFreed;
        return cookmem::MmapArena::freeSegment (ptr, size);
    }
};

/** The footprint limit holds for larger segments, and for all threads together. */
static int
test24 ()
{
    // The segment is given back if the larger size exceeds the limit.
    GenerousArena generousArena;
    cookmem::FootprintArena<GenerousArena> generous (generousArena);
    generous.setLimit (500000);
    std::size_t size = 100000;
    ASSERT_EQ ((void*) nullptr, generous.getSegment (size));
    ASSERT_EQ ((std::size_t) 1, generousArena.numFreed);
    ASSERT_EQ ((std::size_t) 0, generous.getFootprint ());
    // Nothing stays reserved, or this would exceed the limit.
    generous.setLimit (1190000);
    void* ptr = generous.getSegment (size);
    ASSERT_NE (nullptr, ptr);
    ASSERT_EQ (true, size >= 1100000);
    ASSERT_EQ (size, generous.getFootprint ());
    generous.freeSegment (ptr, size);

    // Threads that get segments at the same time do not exceed it together.
    cookmem::MmapArena mmapArena;
    cookmem::FootprintArena<cookmem::MmapArena> arena (mmapArena);
    const std::size_t SEGMENT = 65536;
    arena.setLimit (SEGMENT * 10);
    std::atomic<int> numSegments (0);
    std::vector<std::thread> threads;
    std::vector<std::vector<void*>> segments (4);
    for (std::vector<void*>& mine : segments)
    {
        threads.emplace_back ([&]
        {
            std::size_t segSize = SEGMENT;
            while (void* segment = arena.getSegment (segSize))
            {
                mine.push_back (segment);
                ++numSegments;
            }
        });
    }
    for (std::thread& thread : threads)
    {
        thread.join ();
    }
    ASSERT_EQ (10, numSegments.load ());
    ASSERT_EQ (SEGMENT * 10, arena.getFootprint ());
    ASSERT_EQ (SEGMENT * 10, arena.getMaxFootprint ());
    for (const std::vector<void*>& mine : segments)
    {
        for (void* segment : mine)
        {
            arena.freeSegment (segment, SEGMENT);
        }
    }
    ASSERT_EQ ((std::size_t) 0, arena.getFootprint ());
    return 0;
}

/** A logger that checks that memory in use is in a segment, and never overlaps. */
class TrackingLogger : public cookmem::NoActionMemLogger
{
public:
    typedef std::map<const char*, std::size_t>  Ranges;

    Ranges      allocations;
    Ranges      segments;
    int         numErrors = 0;

    void
    logGetSegment (void* segment, std::size_t size)
    {
        if (segment != nullptr)
        {
            add (segments, segment, size);
        }
    }

    void
    logFreeSegment (void* segment, std::size_t size) { remove (segments, segment, size); }

    void
    logAllocation (void* ptr, std::size_t size, cookmem::MemAllocType_et)
    {
        if (ptr != nullptr)
        {
            const std::uintptr_t start = toNumber (static_cast<const char*> (ptr));
            Ranges::iterator it = segments.upper_bound (static_cast<const char*> (ptr));
            if (it == segments.begin () ||
                start + size > toNumber ((--it)->first) + it->second)
            {
                ++numErrors;
            }
            add (allocations, ptr, size);
        }
    }

    void
    logReallocation (void* ptr, std::size_t oldSize, std::size_t newSize)
    {
        remove (allocations, ptr, oldSize);
        add (allocations, ptr, newSize);
    }

    void
    logDeallocation (void* ptr, std::size_t size)
    {
        if (ptr != nullptr)
        {
            remove (allocations, ptr, size);
        }
    }

private:
    static std::uintptr_t
    toNumber (const char* ptr) { return reinterpret_cast<std::uintptr_t> (ptr); }

    void
    add (Ranges& ranges, void* ptr, std::size_t size)
    {
        const char* start = static_cast<const char*> (ptr);
        const Ranges::iterator next = ranges.lower_bound (start);
        if (next != ranges.end () &&
            toNumber (next->first) - toNumber (start) < size)
        {
            ++numErrors;
        }
        if (next != ranges.begin ())
        {
            Ranges::iterator prev = next;
            --prev;
            if (toNumber (start) - toNumber (prev->first) < prev->second)
            {
                ++numErrors;
            }
        }
        ranges[start] = size;
    }

    void
    remove (Ranges& ranges, void* ptr, std::size_t size)
    {
        const Ranges::iterator it = ranges.find (static_cast<const char*> (ptr));
        if (it == ranges.end () || it->second != size)
        {
            ++numErrors;
            return;
        }
        ranges.erase (it);
    }
};

/** An arena that moves segments, and then gives the old address to the next caller. */
class MovingArena
{
public:
    /** Whether resizeSegment () fails. */
    bool                    isFailing = false;
    /** Called by resizeSegment () after the segment moved. */
    std::function<void ()>  onMoved;

    ~MovingArena ()
    {
        if (m_old != nullptr)
        {
            m_arena.freeSegment (m_old, m_oldSize);
        }
    }

    void*
    getSegment (std::size_t& size)
    {
        if (m_old != nullptr && size == m_oldSize)
        {
            void* segment = m_old;
            m_old = nullptr;
            return segment;
        }
        return m_arena.getSegment (size);
    }

    bool
    freeSegment (void* ptr, std::size_t size) { return m_arena.freeSegment (ptr, size); }

    void*
    resizeSegment (void* ptr, std::size_t oldSize, std::size_t newSize)
    {
        void* segment = isFailing ? nullptr : m_arena.getSegment (newSize);
        if (segment == nullptr)
        {
            return nullptr;
        }
        std::memcpy (segment, ptr, oldSize);
        if (m_old != nullptr)
        {
            m_arena.freeSegment (m_old, m_oldSize);
        }
        m_old = ptr;
        m_oldSize = oldSize;
        onMoved ();
        return segment;
    }

    void
    releaseAll () { }

private:
    cookmem::MmapArena  m_arena;
    void*               m_old = nullptr;
    std::size_t         m_oldSize = 0;
};

namespace cookmem
{
template<>
struct ArenaTraits<MovingArena>
{
    // The tests never use it from two threads at once.
    static const unsigned int flags = ARENA_RESIZE | ARENA_THREAD_SAFE;
};
}

/** Memory that moves is logged as freed before another thread can get its address. */
static int
test25 ()
{
    for (int padding = 0; padding < 2; ++padding)
    {
        MovingArena arena;
        cookmem::GeneralMemContext<MovingArena, TrackingLogger> context (arena, static_cast<std::uint8_t> (padding));
        const auto check = [&] (std::size_t numAllocations)
        {
            context.forEachLogger ([&] (TrackingLogger& logger)
            {
                ASSERT_EQ (0, logger.numErrors);
                ASSERT_EQ (numAllocations, logger.allocations.size ());
                ASSERT_EQ (numAllocations, logger.segments.size ());
            });
        };
        char* ptr = static_cast<char*> (context.allocate (5000000));
        ASSERT_EQ (true, ptr != nullptr);
        ptr[4999999] = 'x';
        void* other = nullptr;
        arena.onMoved = [&]
        {
            runThread ([&] { other = context.allocate (5000000); });
        };
        char* moved = static_cast<char*> (context.reallocate (ptr, 9000000));
        ASSERT_EQ (true, moved != nullptr);
        ASSERT_EQ ('x', moved[4999999]);
        ASSERT_EQ (true, other == ptr);
        check (2);

        // If the arena cannot resize the segment, it is logged as in use again.
        arena.isFailing = true;
        ptr = static_cast<char*> (context.reallocate (moved, 15000000));
        ASSERT_EQ (true, ptr != nullptr);
        ASSERT_EQ ('x', ptr[4999999]);
        check (2);
        // Now there is no memory for a copy either.
        context.setFootprintLimit (context.getFootprint ());
        ASSERT_EQ (true, context.reallocate (ptr, 25000000) == nullptr);
        check (2);
        ASSERT_EQ ('x', ptr[4999999]);
        context.deallocate (ptr);
        context.deallocate (other);
        check (0);
    }

    // At the footprint limit, the segment can grow once the empty ones are released.
    const std::size_t MB = 1024 * 1024;
    MovingArena arena;
    arena.onMoved = [] {};
    cookmem::GeneralMemContext<MovingArena> context (arena);
    void* ptrs[10];
    for (void*& ptr : ptrs)
    {
        ptr = context.allocate (MB);
        ASSERT_EQ (true, ptr != nullptr);
    }
    char* large = static_cast<char*> (context.allocate (20 * MB));
    ASSERT_EQ (true, large != nullptr);
    large[20 * MB - 1] = 'x';
    for (void* ptr : ptrs)
    {
        context.deallocate (ptr);
    }
    ASSERT_EQ (true, context.getFootprint () > 24 * MB);
    context.setFootprintLimit (context.getFootprint ());
    large = static_cast<char*> (context.reallocate (large, 24 * MB));
    ASSERT_EQ (true, large != nullptr);
    ASSERT_EQ ('x', large[20 * MB - 1]);
    ASSERT_EQ (true, context.getFootprint () <= context.getFootprintLimit ());
    context.validate ();
    return 0;
}

/** A logger that lets a test run a function while memory is resized in place. */
class CallbackLogger : public cookmem::NoActionMemLogger
{
public:
    std::function<void ()>  onReallocation;

    void
    logReallocation (void*, std::size_t, std::size_t) { onReallocation (); }
};

/** Large memory that shrinks is logged before another thread can get the rest. */
static int
test26 ()
{
    cookmem::SimpleGeneralMemContext<cookmem::MmapArena, CallbackLogger> context;
    char* ptr = static_cast<char*> (context.allocate (400000));
    ASSERT_EQ (true, ptr != nullptr);
    void* other = nullptr;
    std::thread thread;
    bool isRestUsed = false;
    context.forEachLogger ([&] (CallbackLogger& logger)
    {
        logger.onReallocation = [&]
        {
            // The other thread waits for a lock until this function returns, but it could
            // already have the memory.
            std::atomic<bool> isStarted (false);
            thread = std::thread ([&]
            {
                isStarted = true;
                other = context.allocate (300000);
            });
            while (!isStarted)
            {
                std::this_thread::yield ();
            }
            char* rest = ptr + context.getSize (ptr);
            for (int i = 0; i < 100 && !isRestUsed; ++i)
            {
                std::this_thread::sleep_for (std::chrono::milliseconds (1));
                isRestUsed = context.getSize (rest) != 0;
            }
        };
    });
    const bool isResized = context.resizeInPlace (ptr, 40000);
    thread.join ();
    ASSERT_EQ (true, isResized);
    ASSERT_EQ (false, isRestUsed);
    ASSERT_EQ (true, other != nullptr);
    context.deallocate (ptr);
    context.deallocate (other);
    return 0;
}

#if defined (__unix__) || defined (__APPLE__)
/**
 * The steps of two threads that add a segment at the same time.  All of its operations are
 * relaxed, so that they do not hide a missing synchronization from ThreadSanitizer.
 */
class RelaxedSteps
{
public:
    RelaxedSteps ()
    : m_step (0)
    {
    }

    void
    set (int step) { m_step.store (step, std::memory_order_relaxed); }

    void
    waitFor (int step) const
    {
        while (m_step.load (std::memory_order_relaxed) < step)
        {
            std::this_thread::yield ();
        }
    }

private:
    std::atomic<int>    m_step;
};

/**
 * Gives two segments in the address range of one leaf of the frame map.  The second one
 * is at its start, since ThreadSanitizer does not check the middle of a new leaf.
 */
class LeafArena
{
public:
    static RelaxedSteps*    steps;

    LeafArena ()
    : m_raw (mmap (nullptr, 2 * LEAF_SIZE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON | MAP_NORESERVE, -1, 0)),
      m_numSegments (0)
    {
        if (m_raw == MAP_FAILED)
        {
            throw std::bad_alloc ();
        }
    }

    ~LeafArena () { munmap (m_raw, 2 * LEAF_SIZE); }

    LeafArena (const LeafArena&) = delete;
    LeafArena& operator= (const LeafArena&) = delete;

    void*
    getSegment (std::size_t&)
    {
        char* start = reinterpret_cast<char*> ((reinterpret_cast<std::uintptr_t> (m_raw) + LEAF_SIZE - 1) & ~(LEAF_SIZE - 1));
        if (m_numSegments.fetch_add (1, std::memory_order_relaxed) == 0)
        {
            // The first heap is locked now, so the other thread uses another one.
            steps->set (1);
            steps->waitFor (2);
            return start + LEAF_SIZE / 2;
        }
        steps->set (2);
        steps->waitFor (3);
        return start;
    }

    bool
    freeSegment (void*, std::size_t) { return true; }

private:
    /** The address range of a leaf: 2 GB, or 16 MB on 32-bit platforms. */
    static const std::uintptr_t LEAF_SIZE = static_cast<std::uintptr_t> (1) << (sizeof (void*) >= 8 ? 31 : 24);

    void*               m_raw;
    std::atomic<int>    m_numSegments;
};

RelaxedSteps* LeafArena::steps = nullptr;

namespace cookmem
{
template<>
struct ArenaTraits<LeafArena>
{
    static const unsigned int flags = ARENA_THREAD_SAFE;
};
}

/** A thread uses a leaf of the frame map that another one just added.  This needs ThreadSanitizer to fail. */
static int
test27 ()
{
    RelaxedSteps steps;
    LeafArena::steps = &steps;
    cookmem::SimpleGeneralMemContext<LeafArena> context;
    void* first = nullptr;
    void* second = nullptr;
    std::thread firstThread ([&]
    {
        first = context.allocate (100000);
        steps.set (3);
    });
    std::thread secondThread ([&]
    {
        steps.waitFor (1);
        second = context.allocate (100000);
    });
    firstThread.join ();
    secondThread.join ();
    ASSERT_EQ (true, first != nullptr);
    ASSERT_EQ (true, second != nullptr);
    ASSERT_EQ (true, context.getSize (first) >= 100000);
    ASSERT_EQ (true, context.getSize (second) >= 100000);
    context.deallocate (first);
    context.deallocate (second);
    return 0;
}
#endif

/** An arena that can fail. */
class FailingArena
{
public:
    bool    isFailing = false;

    void*
    getSegment (std::size_t& size)
    {
        if (isFailing)
        {
            // Arenas can round the size up before they fail.
            size += 4096;
            return nullptr;
        }
        return m_arena.getSegment (size);
    }

    bool
    freeSegment (void* ptr, std::size_t size) { return m_arena.freeSegment (ptr, size); }

    void*
    resizeSegment (void* ptr, std::size_t oldSize, std::size_t newSize)
    {
        void* segment = getSegment (newSize);
        if (segment != nullptr)
        {
            std::memcpy (segment, ptr, oldSize);
            m_arena.freeSegment (ptr, oldSize);
        }
        return segment;
    }

    void
    releaseAll () { }

private:
    cookmem::MmapArena  m_arena;
};

namespace cookmem
{
template<>
struct ArenaTraits<FailingArena>
{
    static const unsigned int flags = ARENA_RESIZE;
};
}

/** Requests that fail in the arena do not use up the footprint limit. */
static int
test28 ()
{
    const std::size_t MB = 1024 * 1024;
    FailingArena arena;
    cookmem::GeneralMemContext<FailingArena> context (arena);
    context.setFootprintLimit (32 * MB);
    arena.isFailing = true;
    for (int i = 0; i < 10; ++i)
    {
        ASSERT_EQ (true, context.allocate (100) == nullptr);
        ASSERT_EQ (true, context.allocate (8 * MB) == nullptr);
    }
    ASSERT_EQ ((std::size_t) 0, context.getFootprint ());
    arena.isFailing = false;
    void* ptr = context.allocate (16 * MB);
    ASSERT_EQ (true, ptr != nullptr);

    // The same for a segment that cannot be resized.
    arena.isFailing = true;
    for (int i = 0; i < 10; ++i)
    {
        ASSERT_EQ (true, context.reallocate (ptr, 24 * MB) == nullptr);
    }
    arena.isFailing = false;
    // The segment still counts.
    ASSERT_EQ (true, context.allocate (20 * MB) == nullptr);
    ptr = context.reallocate (ptr, 24 * MB);
    ASSERT_EQ (true, ptr != nullptr);
    ASSERT_EQ (true, context.getFootprint () <= 32 * MB);
    context.deallocate (ptr);
    return 0;
}

struct BaseA
{
    virtual ~BaseA () noexcept (false) {}
    int a = 1;
};

struct BaseB
{
    virtual ~BaseB () noexcept (false) {}
    int b = 2;
};

/** A BaseB* points into the object, and the destructor throws. */
struct alignas (256) Derived : public BaseA, public BaseB
{
    ~Derived () noexcept (false)
    {
        if (value != 0)
        {
            throw value;
        }
    }

    int  value = 1;
    char data[300];
};

/** Objects and allocators with a large alignment, and destructors that throw. */
static int
test29 ()
{
    Context context (4);
    Derived* ptrs[10];
    for (Derived*& ptr : ptrs)
    {
        ptr = context.create<Derived> ();
        ASSERT_EQ ((std::uintptr_t) 0, reinterpret_cast<std::uintptr_t> (ptr) % alignof (Derived));
    }
    ASSERT_EQ ((std::size_t) 10, countAllocations (context));
    int numThrown = 0;
    for (Derived* ptr : ptrs)
    {
        BaseB* base = ptr;
        ASSERT_EQ (true, static_cast<void*> (base) != static_cast<void*> (ptr));
        try
        {
            context.destroy (base);
        }
        catch (int)
        {
            ++numThrown;
        }
    }
    ASSERT_EQ (10, numThrown);
    ASSERT_EQ ((std::size_t) 0, countAllocations (context));

    struct alignas (256) Aligned
    {
        char data[256];
    };
    typedef cookmem::Allocator<Aligned, cookmem::MemContextProvider<Context>> AlignedAllocator;
    AlignedAllocator allocator (context);
    Aligned* blocks[10];
    for (Aligned*& block : blocks)
    {
        block = allocator.allocate (1);
        ASSERT_EQ ((std::uintptr_t) 0, reinterpret_cast<std::uintptr_t> (block) % alignof (Aligned));
    }
    for (Aligned* block : blocks)
    {
        allocator.deallocate (block, 1);
    }
    context.validate ();
    return 0;
}

/** The first two threads that need a segment wait for each other, so they use different heaps. */
struct MeetingArena : public cookmem::MmapArena
{
    void*
    getSegment (std::size_t& size)
    {
        if (++m_numCalls <= 2)
        {
            // This has a time limit, so that the test cannot hang.
            for (int i = 0; i < 10000 && m_numCalls < 2; ++i)
            {
                std::this_thread::sleep_for (std::chrono::milliseconds (1));
            }
        }
        return cookmem::MmapArena::getSegment (size);
    }

    std::atomic<int>    m_numCalls { 0 };
};

/** Uses the context itself while a heap is locked. */
struct CallbackArena : public cookmem::MmapArena
{
    void*
    getSegment (std::size_t& size)
    {
        if (m_callback)
        {
            std::function<void ()> callback;
            callback.swap (m_callback);
            callback ();
        }
        return cookmem::MmapArena::getSegment (size);
    }

    std::function<void ()>  m_callback;
};

namespace cookmem
{
template<>
struct ArenaTraits<MeetingArena>
{
    static const unsigned int flags = ARENA_THREAD_SAFE;
};

template<>
struct ArenaTraits<CallbackArena>
{
    // The test uses only one thread.
    static const unsigned int flags = ARENA_THREAD_SAFE;
};
}

/** A thread uses the free memory of other heaps before it gets more segments. */
static int
test30 ()
{
    const std::size_t size = 1000000;
    cookmem::SimpleGeneralMemContext<MeetingArena> context;
    std::atomic<int> numReady (0);
    std::atomic<bool> isFreed (false);
    std::size_t footprint = 0;
    bool isAllocated = true;
    std::thread thread ([&] {
        void* first = context.allocate (size);
        isAllocated = first != nullptr;
        ++numReady;
        while (!isFreed)
        {
            std::this_thread::yield ();
        }
        footprint = context.getFootprint ();
        std::vector<void*> ptrs;
        for (int i = 0; i < 10; ++i)
        {
            ptrs.push_back (context.allocate (size));
        }
        footprint = context.getFootprint () - footprint;
        for (void* ptr : ptrs)
        {
            isAllocated = isAllocated && ptr != nullptr;
            context.deallocate (ptr);
        }
        context.deallocate (first);
    });
    std::vector<void*> ptrs;
    for (int i = 0; i < 80; ++i)
    {
        ptrs.push_back (context.allocate (size));
    }
    const bool isFilled = std::find (ptrs.begin (), ptrs.end (), nullptr) == ptrs.end ();
    while (numReady == 0)
    {
        std::this_thread::yield ();
    }
    // Some blocks stay, so that the segments are not released.
    for (std::size_t i = 0; i < ptrs.size (); ++i)
    {
        if (i % 8 != 0)
        {
            context.deallocate (ptrs[i]);
        }
    }
    isFreed = true;
    thread.join ();
    ASSERT_EQ (true, isFilled);
    ASSERT_EQ (true, isAllocated);
    // At most one segment for a part of the blocks.
    ASSERT_EQ (true, footprint <= (static_cast<std::size_t> (4) << 20));
    context.validate ();
    for (std::size_t i = 0; i < ptrs.size (); i += 8)
    {
        context.deallocate (ptrs[i]);
    }
    context.validate ();
    return 0;
}

/** If one thread allocates and another one frees, the memory is used again. */
static int
test31 ()
{
    const std::size_t maxUsed = static_cast<std::size_t> (40) << 20;
    Context context;
    std::mutex mutex;
    std::vector<std::pair<void*, std::size_t>> blocks;
    std::atomic<std::size_t> used (0);
    std::atomic<bool> isDone (false);
    std::thread consumer ([&] {
        unsigned int random = 1;
        for (;;)
        {
            const bool isLast = isDone;
            std::pair<void*, std::size_t> block (nullptr, 0);
            {
                std::lock_guard<std::mutex> lock (mutex);
                if (!blocks.empty ())
                {
                    random = random * 1103515245u + 12345u;
                    std::swap (blocks[(random >> 8) % blocks.size ()], blocks.back ());
                    block = blocks.back ();
                    blocks.pop_back ();
                }
            }
            if (block.first != nullptr)
            {
                context.deallocate (block.first);
                used -= block.second;
            }
            else if (isLast)
            {
                return;
            }
        }
    });
    int numFailed = 0;
    unsigned int random = 7;
    for (int i = 0; i < 100000; ++i)
    {
        while (used > maxUsed)
        {
            std::this_thread::yield ();
        }
        random = random * 1103515245u + 12345u;
        const std::size_t size = 33000 + (random >> 8) % 170000;
        used += size;
        void* ptr = context.allocate (size);
        if (ptr == nullptr)
        {
            // This fails below, after the other thread has ended.
            used -= size;
            ++numFailed;
            continue;
        }
        std::lock_guard<std::mutex> lock (mutex);
        blocks.push_back (std::make_pair (ptr, size));
    }
    isDone = true;
    consumer.join ();
    ASSERT_EQ (0, numFailed);
    // It is much less, unless the system stops a thread at a bad time.
    ASSERT_EQ (true, context.getMaxFootprint () <= maxUsed * 4);
    context.validate ();
    return 0;
}

/**
 * A thread does not wait forever for the lock of a heap that it has itself.  An arena must not
 * use the context, but this is the simplest way to get there.
 */
static int
test32 ()
{
    CallbackArena arena;
    cookmem::GeneralMemContext<CallbackArena> context (arena);
    void* ptr1 = context.allocate (1000000);
    void* ptr2 = nullptr;
    bool isCalled = false;
    arena.m_callback = [&] {
        isCalled = true;
        ptr2 = context.allocate (1000000);
    };
    std::vector<void*> ptrs;
    while (!isCalled)
    {
        ptrs.push_back (context.allocate (1000000));
    }
    ASSERT_EQ (true, ptr2 != nullptr);
    context.validate ();
    for (void* ptr : ptrs)
    {
        context.deallocate (ptr);
    }
    context.deallocate (ptr1);
    context.deallocate (ptr2);
    context.validate ();
    return 0;
}

/** Using a context with fewer heaps does not make a thread leave its heap. */
static int
test33 ()
{
    const std::size_t size = 1000000;
    MeetingArena arena;
    MeetingArena arena2;
    // There is nothing to wait for.
    arena2.m_numCalls = 2;
    cookmem::GeneralMemContext<MeetingArena> context (arena);
    cookmem::GeneralMemContext<MeetingArena> context2 (arena2);
    std::mutex mutex;
    std::atomic<int> numReady { 0 };
    int numSame = 0;
    const auto useBoth = [&] {
        // The threads get a segment at the same time, so they use two heaps.
        void* first = context.allocate (size);
        // A heap that is still locked would also make the other thread leave it.
        ++numReady;
        while (numReady < 2)
        {
            std::this_thread::yield ();
        }
        std::lock_guard<std::mutex> lock (mutex);
        void* ptr1 = context.allocate (size);
        context.deallocate (ptr1);
        context2.deallocate (context2.allocate (size));
        void* ptr2 = context.allocate (size);
        numSame += ptr1 != nullptr && ptr1 == ptr2;
        context.deallocate (ptr2);
        context.deallocate (first);
    };
    std::thread thread (useBoth);
    useBoth ();
    thread.join ();
    ASSERT_EQ (2, numSame);
    context.validate ();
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
        test10 ();
        test11 ();
        test12 ();
        test13 ();
        test14 ();
        test15 ();
        test16 ();
        test17 ();
        test18 ();
        test19 ();
        test20 ();
        test21 ();
        test22 ();
        test23 ();
        test24 ();
        test25 ();
        test26 ();
#if defined (__unix__) || defined (__APPLE__)
        test27 ();
#endif
        test28 ();
        test29 ();
        test30 ();
        test31 ();
        test32 ();
        test33 ();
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
