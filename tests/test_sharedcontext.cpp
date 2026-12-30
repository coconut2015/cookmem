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
#include <cookmem/sharedcontext.h>

#include <atomic>
#include <cstdint>
#include <cstring>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "unittest.h"

typedef cookmem::SimpleSharedMemContext<>   Context;

// These must compile, also for arenas that cannot resize segments.
template class cookmem::SharedMemPool<cookmem::MallocArena>;
template class cookmem::SharedMemContext<cookmem::MallocArena>;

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

/** One thread: the same functions as MemContext. */
static int
test1 ()
{
    Context context;
    ASSERT_EQ (0u, context.getNumRegions ());
    context.deallocate (nullptr);
    ASSERT_EQ (0u, context.getNumRegions ());

    void* ptr = context.allocate (100);
    ASSERT_NE (nullptr, ptr);
    ASSERT_EQ (1u, context.getNumRegions ());
    context.deallocate (nullptr);
    ASSERT_EQ (true, context.getSize (ptr) >= 100);
    ASSERT_EQ ((std::size_t) 0, context.getSize (nullptr));
    ASSERT_EQ (true, context.contains (ptr, true));
    std::memset (ptr, 7, 100);
    context.validate ();

    ptr = context.reallocate (ptr, 300000);
    ptr = context.reallocate (ptr, 3000000);
    for (int i = 0; i < 100; ++i)
    {
        ASSERT_EQ (7, (int) static_cast<char*> (ptr)[i]);
    }
    ASSERT_EQ (true, context.resizeInPlace (ptr, 200));
    ASSERT_EQ (false, context.resizeInPlace (nullptr, 200));

    void* aligned = context.allocateAligned (100, 256);
    ASSERT_EQ ((std::uintptr_t) 0, reinterpret_cast<std::uintptr_t> (aligned) % 256);
    ASSERT_EQ ((void*) nullptr, context.allocateAligned (100, 3));

    const std::size_t maxSize = ~static_cast<std::size_t> (0);
    ASSERT_EQ ((void*) nullptr, context.allocate (maxSize));
    ASSERT_EQ ((void*) nullptr, context.allocate (maxSize - 100000));
    ASSERT_EQ ((void*) nullptr, context.callocate (maxSize / 2, 3));
    ASSERT_EQ ((void*) nullptr, context.reallocate (ptr, maxSize));
    unsigned char* zeros = static_cast<unsigned char*> (context.callocate (10, 20));
    for (int i = 0; i < 200; ++i)
    {
        ASSERT_EQ (0, (int) zeros[i]);
    }

    std::size_t total = 0;
    ASSERT_EQ ((std::size_t) 3, context.forEachAllocation ([&] (void*, std::size_t size) { total += size; }));
    ASSERT_EQ (true, total >= 500);
    context.validate ();

    context.deallocate (zeros);
    context.deallocate (aligned);
    context.deallocate (ptr);
    ASSERT_EQ ((std::size_t) 0, countAllocations (context));
    context.releaseEmptySegments ();
    ASSERT_EQ ((std::size_t) 0, context.getFootprint ());
    ASSERT_EQ (true, context.getMaxFootprint () >= 3000000);
    ASSERT_EQ (false, context.contains (ptr));
    ASSERT_EQ ((int) cookmem::DEFAULT_PADDING_SIZE, (int) context.getPaddingSize ());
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

    bool thrown = false;
    try
    {
        context.create<Counter> (0u);
    }
    catch (int)
    {
        thrown = true;
    }
    ASSERT_EQ (true, thrown);

    context.setFootprintLimit (1);
    context.releaseAll ();
    thrown = false;
    try
    {
        context.create<Counter> (1u);
    }
    catch (const std::bad_alloc&)
    {
        thrown = true;
    }
    ASSERT_EQ (true, thrown);
    ASSERT_EQ ((std::size_t) 0, countAllocations (context));
    return 0;
}

/** Memory freed by another thread is reused. */
static int
test3 ()
{
    Context context;
    Worker worker;
    // Without reusing the memory, this would need 100 MB.
    for (int round = 0; round < 1000; ++round)
    {
        void* ptrs[100];
        for (void*& ptr : ptrs)
        {
            ptr = context.allocate (1000);
            std::memset (ptr, round & 0xff, 1000);
        }
        worker.run ([&]
        {
            for (void* ptr : ptrs)
            {
                context.deallocate (ptr);
            }
        });
    }
    // The threads never used the context at the same time.
    ASSERT_EQ (1u, context.getNumRegions ());
    ASSERT_EQ (true, context.getMaxFootprint () < 1024 * 1024);
    ASSERT_EQ ((std::size_t) 0, countAllocations (context));
    context.validate ();
    return 0;
}

/** Memory of another thread can be resized, also in place. */
static int
test4 ()
{
    Context context (4);
    char* ptr = static_cast<char*> (context.allocate (1000));
    std::memset (ptr, 'x', 1000);
    char* larger = nullptr;
    char* smaller = nullptr;
    Worker worker;
    worker.run ([&]
    {
        ASSERT_EQ (true, context.resizeInPlace (ptr, 900));
        ASSERT_EQ (true, context.resizeInPlace (ptr, 1000));
        ASSERT_EQ ((std::size_t) 1000, context.getSize (ptr));
        std::memset (ptr, 'x', 1000);
        larger = static_cast<char*> (context.reallocate (ptr, 5000));
        ASSERT_EQ ((std::size_t) 5000, context.getSize (larger));
    });
    ASSERT_EQ ('x', larger[999]);
    smaller = static_cast<char*> (context.reallocate (larger, 10));
    ASSERT_EQ ((std::size_t) 10, context.getSize (smaller));
    ASSERT_EQ ('x', smaller[9]);

    // The old memory stays valid if there is no new memory.
    worker.run ([&]
    {
        ASSERT_EQ ((void*) nullptr, context.reallocate (smaller, ~static_cast<std::size_t> (0) - 100000));
    });
    ASSERT_EQ ('x', smaller[9]);
    ASSERT_EQ ((std::size_t) 1, countAllocations (context));
    context.validate ();
    return 0;
}

/** Errors are detected on the thread that makes them. */
static int
test5 ()
{
    {
        Context context (4);
        Worker worker;
        // Neighbors, so that the memory is not merged with other free memory.
        void* ptrs[5];
        for (void*& ptr : ptrs)
        {
            ptr = context.allocate (40);
        }

        // Freed by this thread, then by another one.
        context.deallocate (ptrs[1]);
        worker.run ([&] { expectError (cookmem::MEM_ERROR_DOUBLE_FREE, [&] { context.deallocate (ptrs[1]); }); });

        // Freed twice by another thread, then by this one.
        worker.run ([&]
        {
            context.deallocate (ptrs[3]);
            expectError (cookmem::MEM_ERROR_DOUBLE_FREE, [&] { context.deallocate (ptrs[3]); });
        });
        expectError (cookmem::MEM_ERROR_DOUBLE_FREE, [&] { context.deallocate (ptrs[3]); });

        // The padding is checked by the thread that frees the memory.
        char* chars = static_cast<char*> (ptrs[2]);
        const char old = chars[40];
        chars[40] = 0;
        worker.run ([&] { expectError (cookmem::MEM_ERROR_PADDING, [&] { context.deallocate (ptrs[2]); }); });
        chars[40] = old;
        worker.run ([&] { context.deallocate (ptrs[2]); });

        context.deallocate (ptrs[0]);
        context.deallocate (ptrs[4]);
        ASSERT_EQ ((std::size_t) 0, countAllocations (context));
        context.validate ();
    }

    // A context reports a wrong padding size.
    expectError (cookmem::MEM_ERROR_GENERAL, [] { Context context (cookmem::MAX_PADDING_SIZE + 1); });

    // A pointer of a context that is not shared.  It stays valid there.
    if (sizeof (std::size_t) == 8)
    {
        cookmem::SimpleMemContext<> other;
        Context context;
        void* ptr = other.allocate (10);
        expectError (cookmem::MEM_ERROR_GENERAL, [&] { context.deallocate (ptr); });
        context.allocate (10);
        expectError (cookmem::MEM_ERROR_GENERAL, [&] { context.deallocate (ptr); });
        expectError (cookmem::MEM_ERROR_GENERAL, [&] { context.reallocate (ptr, 20); });
        expectError (cookmem::MEM_ERROR_GENERAL, [&] { context.resizeInPlace (ptr, 20); });
        other.deallocate (ptr);
        expectError (cookmem::MEM_ERROR_DOUBLE_FREE, [&] { context.deallocate (ptr); });
        context.validate ();
        other.validate ();
    }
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
        // Also with fewer regions than threads.
        Context context (padding, padding == 0 ? 0 : 2);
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
        ASSERT_EQ (true, context.getNumRegions () <= context.getMaxRegions ());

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

/** Memory of threads that exited is released once it is freed. */
static int
test7 ()
{
    Context context;
    std::vector<void*> ptrs;
    void* large = nullptr;
    runThread ([&]
    {
        for (int i = 0; i < 10000; ++i)
        {
            ptrs.push_back (context.allocate (1000));
        }
        large = context.allocate (1000000);
    });
    ASSERT_EQ (true, context.getFootprint () > 11000000);
    context.deallocate (large);
    ASSERT_EQ (true, context.getFootprint () < 11000000);
    for (void* ptr : ptrs)
    {
        context.deallocate (ptr);
    }
    context.releaseEmptySegments ();
    ASSERT_EQ (1u, context.getNumRegions ());
    ASSERT_EQ ((std::size_t) 0, context.getFootprint ());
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
            ptr1 = context1.allocate (10);
            ptr2 = context2.allocate (10);
            context1.deallocate (context1.allocate (20));
        });
        context2.deallocate (context2.allocate (10));
        ASSERT_EQ (true, context1.contains (ptr1, true));
        ASSERT_EQ (false, context1.contains (ptr2));
        ASSERT_EQ (true, context2.contains (ptr2, true));
        context1.deallocate (ptr1);
        ASSERT_EQ (1u, context1.getNumRegions ());
        ASSERT_EQ (1u, context2.getNumRegions ());
    }
    return 0;
}

/** The footprint limit is for all threads together. */
static int
test9 ()
{
    const std::size_t LIMIT = 4 * 1024 * 1024;
    Context context;
    context.setFootprintLimit (LIMIT);
    ASSERT_EQ (LIMIT, context.getFootprintLimit ());
    std::atomic<std::size_t> total (0);
    std::vector<std::thread> threads;
    for (int t = 0; t < 4; ++t)
    {
        threads.emplace_back ([&]
        {
            while (context.allocate (1000) != nullptr)
            {
                total += 1000;
            }
        });
    }
    for (std::thread& thread : threads)
    {
        thread.join ();
    }
    ASSERT_EQ (true, context.getMaxFootprint () <= LIMIT);
    ASSERT_EQ (true, total > LIMIT * 9 / 10);
    ASSERT_EQ ((void*) nullptr, context.allocate (100000));

    // Memory of threads that exited is released if it is needed.
    context.releaseAll ();
    ASSERT_EQ ((std::size_t) 0, context.getFootprint ());
    std::vector<void*> ptrs;
    runThread ([&]
    {
        void* ptr;
        while ((ptr = context.allocate (100)) != nullptr)
        {
            ptrs.push_back (ptr);
        }
    });
    for (std::size_t i = 0; i < ptrs.size (); ++i)
    {
        context.deallocate (ptrs[i]);
    }
    void* ptr = context.allocate (LIMIT - 100000);
    ASSERT_NE (nullptr, ptr);

    // This needs the segment of the old memory.  It can only be resized on some
    // platforms, so only the old memory is checked if it was not.
    void* newPtr = context.reallocate (ptr, LIMIT * 2);
    ASSERT_EQ ((void*) nullptr, newPtr);
    context.deallocate (ptr);
    context.validate ();
    return 0;
}

/** Memory freed by another thread is found when it is needed. */
static int
test10 ()
{
    Context context;
    context.setFootprintLimit (1024 * 1024);
    Worker worker;
    std::vector<void*> ptrs;
    void* ptr;
    while ((ptr = context.allocate (1000)) != nullptr)
    {
        ptrs.push_back (ptr);
    }
    worker.run ([&]
    {
        for (void* p : ptrs)
        {
            context.deallocate (p);
        }
    });
    for (std::size_t i = 0; i < ptrs.size (); ++i)
    {
        ptr = context.allocate (1000);
        ASSERT_NE (nullptr, ptr);
        ptrs[i] = ptr;
    }
    worker.run ([&]
    {
        for (void* p : ptrs)
        {
            context.deallocate (p);
        }
    });

    // The same for reallocate (), with empty segments.
    context.releaseEmptySegments ();
    void* large = context.allocate (300000);
    ptrs.clear ();
    while ((ptr = context.allocate (1000)) != nullptr)
    {
        ptrs.push_back (ptr);
    }
    for (void* p : ptrs)
    {
        context.deallocate (p);
    }
    large = context.reallocate (large, 600000);
    ASSERT_NE (nullptr, large);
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
                    context.allocate (j);
                }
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
        ASSERT_EQ ((std::size_t) 0, countAllocations (context));
    }
    ASSERT_EQ (1u, context.getNumRegions ());
    return 0;
}

/** The context locks an arena that is not thread-safe. */
static int
test12 ()
{
    typedef cookmem::CachedArena<cookmem::MmapArena>    Cache;
    static_assert ((cookmem::ArenaTraits<Cache>::flags & cookmem::ARENA_THREAD_SAFE) == 0,
                   "CachedArena is not thread-safe");

    cookmem::MmapArena mmapArena;
    Cache cache (mmapArena);
    {
        cookmem::SharedMemContext<Cache> context (cache);
        ASSERT_EQ (&cache, &context.getArena ());
        const cookmem::SharedMemContext<Cache>& constContext = context;
        ASSERT_EQ ((const Cache*) &cache, &constContext.getArena ());
        std::vector<std::thread> threads;
        for (int t = 0; t < 4; ++t)
        {
            threads.emplace_back ([&]
            {
                for (int i = 0; i < 200; ++i)
                {
                    void* ptr = context.allocate (300000);
                    ptr = context.reallocate (ptr, 600000);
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
        cookmem::SharedMemContext<Cache> context (cache);
        context.allocate (10);
        context.releaseAllToSystem ();
    }
    ASSERT_EQ ((std::size_t) 0, cache.getCachedSize ());
    return 0;
}

/** Threads that take turns use the same region and its logger. */
static int
test13 ()
{
    cookmem::SimpleSharedMemContext<cookmem::MallocArena, cookmem::StatsLogger, cookmem::PtrAVLTree> context;
    void* ptr = context.allocate (100);
    Worker worker;
    worker.run ([&]
    {
        context.deallocate (ptr);
        context.allocate (200);
    });
    std::size_t numLoggers = 0;
    std::size_t numAllocations = 0;
    std::size_t numDeallocations = 0;
    context.forEachLogger ([&] (cookmem::StatsLogger& logger)
    {
        ++numLoggers;
        numAllocations += logger.getStats ().getNumAllocations ();
        numDeallocations += logger.getStats ().getNumDeallocations ();
    });
    ASSERT_EQ ((std::size_t) 1, numLoggers);
    ASSERT_EQ ((std::size_t) 2, numAllocations);
    ASSERT_EQ ((std::size_t) 1, numDeallocations);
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
            static thread_local LateUser user;
            user.context = &context;
            user.ptr = context.allocate (100);
        });
    }
    ASSERT_EQ ((std::size_t) 10, countAllocations (context));
    ASSERT_EQ (1u, context.getNumRegions ());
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

/** An arena can return a larger segment, or fail to enlarge one. */
static int
test16 ()
{
    std::vector<char> buffer (200000);
    cookmem::FixedArena fixedArena (buffer.data (), buffer.size ());
    {
        cookmem::SharedMemContext<cookmem::FixedArena> context (fixedArena);
        context.setFootprintLimit (100000);
        ASSERT_EQ ((void*) nullptr, context.allocate (1000));
        ASSERT_EQ ((std::size_t) 0, context.getFootprint ());
        context.setFootprintLimit (0);
        ASSERT_NE (nullptr, context.allocate (1000));
        // All threads can use the only segment.
        runThread ([&] { ASSERT_NE (nullptr, context.allocate (1000)); });
    }

    Context context;
    context.setFootprintLimit (400000);
    void* ptr = context.allocate (300000);
    const std::size_t footprint = context.getFootprint ();
    ASSERT_EQ ((void*) nullptr, context.reallocate (ptr, 600000));
    ASSERT_EQ (footprint, context.getFootprint ());
    context.setFootprintLimit (0);
    ptr = context.reallocate (ptr, 600000);
    ASSERT_NE (nullptr, ptr);
    context.deallocate (ptr);
    ASSERT_EQ ((std::size_t) 0, context.getFootprint ());
    return 0;
}

/** Other pools have no owner, and other threads cannot mark their memory. */
static int
test17 ()
{
    cookmem::SimpleMemContext<> context;
    void* ptr = context.allocate (100);
    ASSERT_EQ (0u, context.getPool ().getOwner (ptr));
    expectError (cookmem::MEM_ERROR_DOUBLE_FREE, [&] { context.getPool ().markFreed (ptr); });
    context.deallocate (ptr);
    return 0;
}

/** A visitor function can use another context for the first time. */
static int
test18 ()
{
    Context context;
    Context other;
    context.allocate (10);
    std::size_t total = 0;
    context.forEachAllocation ([&] (void*, std::size_t size)
    {
        total += size;
        other.allocate (size);
    });
    ASSERT_EQ (true, total >= 10);
    ASSERT_EQ ((std::size_t) 1, countAllocations (other));
    return 0;
}

/** The pool can be used without a context. */
static int
test20 ()
{
    cookmem::MmapArena arena;
    cookmem::SharedMemPool<cookmem::MmapArena> pool (arena);
    void* ptr = pool.allocate (100);
    ASSERT_EQ (true, pool.getUserSize (ptr) >= 100);
    runThread ([&] { pool.deallocate (ptr); });
    pool.releaseEmptySegments ();
    ASSERT_EQ ((std::size_t) 0, pool.getFootprint ());

    Context context;
    const Context& constContext = context;
    context.allocate (100);
    ASSERT_EQ (1u, context.getPool ().getNumRegions ());
    ASSERT_EQ (1u, constContext.getPool ().getNumRegions ());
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
test19 ()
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

/** Runs a function once while the region is locked. */
struct HookLogger : public cookmem::NoActionMemLogger
{
    static std::function<void ()>   hook;

    template<class... Args>
    void
    logAllocation (Args...)
    {
        std::function<void ()> function;
        function.swap (hook);
        if (function)
        {
            function ();
        }
    }
};

std::function<void ()> HookLogger::hook;

/** What other threads do while a region is locked. */
static int
test21 ()
{
    typedef cookmem::SimpleSharedMemContext<cookmem::MmapArena, HookLogger>   HookContext;
    HookContext context (4);
    Worker worker;
    void* ptr1 = context.allocate (100);
    void* ptr2 = context.allocate (100);
    char* ptr3 = static_cast<char*> (context.allocate (100));
    void* other = nullptr;
    std::thread second;
    HookLogger::hook = [&]
    {
        worker.run ([&]
        {
            // This neither waits for the region, nor frees the memory yet.
            context.deallocate (ptr1);
            ASSERT_EQ (1u, context.getNumRegions ());
            // This uses a new region.
            other = context.allocate (100);
            ASSERT_NE (nullptr, other);
            ASSERT_EQ (2u, context.getNumRegions ());
        });
        // Errors are reported once the region is not locked anymore.
        second = std::thread ([&]
        {
            expectError (cookmem::MEM_ERROR_DOUBLE_FREE, [&] { context.deallocate (ptr1); });
            const char old = ptr3[100];
            ptr3[100] = static_cast<char> (old + 1);
            expectError (cookmem::MEM_ERROR_PADDING, [&] { context.deallocate (ptr3); });
            ptr3[100] = old;
        });
    };
    void* ptr4 = context.allocate (100);
    second.join ();

    // The memory on the list was freed when the region was unlocked.
    std::size_t count = context.forEachAllocation ([] (void*, std::size_t) { });
    ASSERT_EQ ((std::size_t) 4, count);
    ASSERT_EQ (false, context.contains (ptr1, true));
    ASSERT_EQ (true, context.contains (other, true));

    // A visitor function locks all regions.
    context.forEachAllocation ([&] (void* ptr, std::size_t)
    {
        if (ptr == ptr2)
        {
            worker.run ([&]
            {
                context.deallocate (other);
                context.deallocate (ptr4);
            });
        }
    });
    context.validate ();
    std::size_t numLoggers = 0;
    context.forEachLogger ([&] (HookLogger&) { ++numLoggers; });
    ASSERT_EQ ((std::size_t) 2, numLoggers);
    context.deallocate (ptr2);
    context.deallocate (ptr3);
    context.releaseEmptySegments ();
    ASSERT_EQ ((std::size_t) 0, context.getFootprint ());
    return 0;
}

/** The number of regions can be limited. */
static int
test22 ()
{
    ASSERT_EQ (true, Context ().getMaxRegions () >= Context::Pool::REGIONS_PER_CPU);
    ASSERT_EQ (3u, Context (0, 3).getMaxRegions ());
    ASSERT_EQ (65535u, Context (0, 1000000).getMaxRegions ());

    // With one region, the other threads wait for it.
    Context context (0, 1);
    std::vector<std::thread> threads;
    for (int t = 0; t < 4; ++t)
    {
        threads.emplace_back ([&]
        {
            for (int i = 0; i < 5000; ++i)
            {
                void* ptr = context.allocate (i % 300);
                context.deallocate (ptr);
            }
        });
    }
    for (std::thread& thread : threads)
    {
        thread.join ();
    }
    ASSERT_EQ (1u, context.getNumRegions ());
    ASSERT_EQ ((std::size_t) 0, countAllocations (context));
    return 0;
}

/** Functions that need all regions can be used while threads allocate. */
static int
test23 ()
{
    Context context;
    std::atomic<int> numRunning (4);
    std::vector<std::thread> threads;
    for (int t = 0; t < 4; ++t)
    {
        threads.emplace_back ([&]
        {
            std::vector<void*> ptrs (50);
            for (int i = 0; i < 20000; ++i)
            {
                void*& ptr = ptrs[i * 7 % 50];
                context.deallocate (ptr);
                ptr = context.allocate (i % 1000);
            }
            for (void* ptr : ptrs)
            {
                context.deallocate (ptr);
            }
            --numRunning;
        });
    }
    void* ptr = context.allocate (10);
    while (numRunning != 0)
    {
        context.validate ();
        ASSERT_EQ (true, countAllocations (context) <= 201);
        ASSERT_EQ (true, context.contains (ptr, true));
        context.releaseEmptySegments ();
    }
    for (std::thread& thread : threads)
    {
        thread.join ();
    }
    ASSERT_EQ ((std::size_t) 1, countAllocations (context));
    return 0;
}

/** Growing a segment can need the empty segments of other regions. */
static int
test24 ()
{
    typedef cookmem::SimpleSharedMemContext<cookmem::MmapArena, HookLogger>   HookContext;
    HookContext context;
    Worker worker;
    void* ptr = context.allocate (300000);
    // A second region with an empty segment.
    HookLogger::hook = [&]
    {
        worker.run ([&] { context.deallocate (context.allocate (100)); });
    };
    context.reallocate (nullptr, 1);
    ASSERT_EQ (2u, context.getNumRegions ());

    // There is not enough room without the empty segment.
    context.setFootprintLimit (context.getFootprint () + 20000);
    void* newPtr = context.reallocate (ptr, 350000);
    if ((cookmem::ArenaTraits<cookmem::MmapArena>::flags & cookmem::ARENA_RESIZE) != 0)
    {
        ASSERT_NE (nullptr, newPtr);
    }
    context.validate ();
    return 0;
}

/** No freed memory stays on the list of a region. */
static int
test25 ()
{
    // Freeing a large block releases its segment, so the footprint shows if the
    // memory was freed.  Other functions would free the memory on the list.
    const std::size_t LARGE = 1000000;
    {
        cookmem::SimpleSharedMemContext<cookmem::MmapArena, HookLogger> context;
        Worker worker;
        void* large = context.allocate (LARGE);
        HookLogger::hook = [&]
        {
            worker.run ([&] { context.deallocate (large); });
            ASSERT_EQ (true, context.getFootprint () >= LARGE);
        };
        context.allocate (10);
        ASSERT_EQ (true, context.getFootprint () < LARGE);
    }

    // The memory is freed while another thread locks and unlocks the region.
    Context context (0, 1);
    for (int round = 0; round < 20; ++round)
    {
        std::vector<void*> blocks (50);
        for (void*& block : blocks)
        {
            block = context.allocate (LARGE);
        }
        std::atomic<bool> done (false);
        std::thread thread ([&]
        {
            while (!done)
            {
                context.deallocate (context.allocate (10));
            }
        });
        for (void* block : blocks)
        {
            context.deallocate (block);
        }
        done = true;
        thread.join ();
        ASSERT_EQ (true, context.getFootprint () < LARGE);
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
