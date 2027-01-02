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

// Tests fork () in a process with several threads that use a GeneralMemContext.
#include <cookmem.h>

#if defined (__unix__) || defined (__APPLE__)

#include <pthread.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <mutex>
#include <new>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

#include "unittest.h"

/** The number of blocks that the pools have from malloc () and calloc (). */
static std::atomic<int> s_numBlocks (0);

namespace std
{
static void*
testMalloc (size_t size)
{
    void* ptr = malloc (size);
    s_numBlocks += ptr != nullptr;
    return ptr;
}

static void*
testCalloc (size_t num, size_t size)
{
    void* ptr = calloc (num, size);
    s_numBlocks += ptr != nullptr;
    return ptr;
}

static void
testFree (void* ptr)
{
    s_numBlocks -= ptr != nullptr;
    free (ptr);
}
}

// Everything else was included before, so this only changes the general pool.
#define malloc testMalloc
#define calloc testCalloc
#define free testFree
#include <cookmem_mt.h>
#undef malloc
#undef calloc
#undef free

#ifdef COOKMEM_TEST_COVERAGE
extern "C" void
__gcov_dump (void);
#endif

static pid_t
forkProcess ()
{
    // With coverage, GCC replaces a direct call with a function that forgets what the
    // child process has counted so far.
    pid_t (*volatile function) (void) = &fork;
    return function ();
}

/** End a child process. */
static void
exitChild (int result)
{
#ifdef COOKMEM_TEST_COVERAGE
    // _exit () does not write what was counted.
    __gcov_dump ();
#endif
    _exit (result);
}

typedef cookmem::GeneralMemContext<cookmem::MmapArena> Context;
typedef cookmem::CachedArena<cookmem::MmapArena> SharedCachedArena;

/** Threads that run a function again and again until the object is destroyed. */
class Workers
{
public:
    template<class Function>
    Workers (unsigned int count, Function function)
    : m_stop (false)
    {
        for (unsigned int i = 0; i < count; ++i)
        {
            m_threads.push_back (std::thread ([this, function, i] ()
            {
                for (unsigned int round = i; !m_stop.load (); ++round)
                {
                    function (round);
                }
            }));
        }
    }

    ~Workers ()
    {
        m_stop = true;
        for (std::thread& thread : m_threads)
        {
            thread.join ();
        }
    }

private:
    std::atomic<bool>           m_stop;
    std::vector<std::thread>    m_threads;
};

/** Allocate and free memory of many sizes, and check that it does not overlap. */
template<class C>
static void
useMemory (C& context, unsigned int seed)
{
    const std::size_t numPtrs = 200;
    unsigned char* ptrs[numPtrs];
    std::size_t sizes[numPtrs];
    for (std::size_t i = 0; i < numPtrs; ++i)
    {
        const std::size_t number = (i + seed) * 7919;
        sizes[i] = i % 50 == 0 ? 40000 + number % 500000 : number % (i % 2 == 0 ? 200 : 33000) + 1;
        ptrs[i] = static_cast<unsigned char*> (context.allocate (sizes[i]));
        ASSERT_NE (nullptr, ptrs[i]);
        ptrs[i][0] = static_cast<unsigned char> (i);
        ptrs[i][sizes[i] - 1] = static_cast<unsigned char> (i);
    }
    for (std::size_t i = 0; i < numPtrs; ++i)
    {
        ASSERT_EQ (true, ptrs[i][sizes[i] - 1] == static_cast<unsigned char> (i));
        ASSERT_EQ (true, sizes[i] == 1 || ptrs[i][0] == static_cast<unsigned char> (i));
        context.deallocate (ptrs[i]);
    }
}

/** Run a function in a child process.  A child process that hangs is ended. */
template<class Function>
static void
runChild (Function function)
{
    const pid_t pid = forkProcess ();
    ASSERT_NE (static_cast<pid_t> (-1), pid);
    if (pid == 0)
    {
        alarm (20);
        int result = 1;
        try
        {
            function ();
            result = 0;
        }
        catch (const unittest::UnitTestException& e)
        {
            std::cout << "Child: failed at " << e.getFile () << ":" << e.getLine () << std::endl;
        }
        catch (const cookmem::Exception& e)
        {
            std::cout << "Child: " << e.getMessage () << " " << e.getFile () << ":" << e.getLine () << std::endl;
        }
        exitChild (result);
    }
    int status = -1;
    ASSERT_EQ (pid, waitpid (pid, &status, 0));
    ASSERT_EQ (0, status);
}

/** Fork while other threads use a context. */
template<class C>
static void
testContext (C& context, int numForks)
{
    char* kept = static_cast<char*> (context.allocate (1000));
    std::memset (kept, 'k', 1000);
    Workers workers (6, [&context] (unsigned int round)
    {
        useMemory (context, round);
        if (round % 16 == 0)
        {
            context.releaseEmptySegments ();
            // Memory with a segment of its own.
            context.deallocate (context.allocate (5000000));
        }
    });
    for (int i = 0; i < numForks; ++i)
    {
        runChild ([&context, kept, i] ()
        {
            for (unsigned int round = 0; round < 3; ++round)
            {
                useMemory (context, i + round);
            }
            for (int k = 0; k < 1000; ++k)
            {
                ASSERT_EQ ('k', kept[k]);
            }
            context.deallocate (kept);
            context.deallocate (context.allocate (5000000));
            context.releaseEmptySegments ();
            context.validate ();
            context.releaseAll ();
            useMemory (context, i);
            context.validate ();
        });
        // The parent process can still use it too.
        useMemory (context, i);
    }
    context.deallocate (kept);
}

int
test1 ()
{
    cookmem::MmapArena arena;
    Context context (arena);
    testContext (context, 100);
    return 0;
}

// With a lock for the arena and for the logger, and with padding.
int
test2 ()
{
    cookmem::MmapArena mmapArena;
    SharedCachedArena arena (mmapArena);
    {
        cookmem::GeneralMemContext<SharedCachedArena, cookmem::StatsLogger> context (arena, 8);
        testContext (context, 50);
    }
    // This logger is not locked for allocations.
    cookmem::GeneralMemContext<SharedCachedArena, cookmem::GeneralStatsLogger> context (arena);
    testContext (context, 50);
    return 0;
}

// The visitors can fork, although the thread has a lock of the context then.
int
test3 ()
{
    cookmem::MmapArena arena;
    cookmem::GeneralMemContext<cookmem::MmapArena, cookmem::StatsLogger> context (arena);
    void* ptr = context.allocate (100);

    int numVisits = 0;
    context.forEachAllocation ([&] (void*, std::size_t)
    {
        ++numVisits;
        runChild ([] () { });
    });
    ASSERT_EQ (1, numVisits);
    context.forEachLogger ([&] (cookmem::StatsLogger&)
    {
        ++numVisits;
        runChild ([] () { });
    });
    ASSERT_EQ (2, numVisits);

    // The child process can use the context after the visitor.
    pid_t pid = -1;
    context.forEachAllocation ([&] (void*, std::size_t) { pid = forkProcess (); });
    if (pid == 0)
    {
        alarm (20);
        useMemory (context, 1);
        context.forEachLogger ([] (cookmem::StatsLogger&) { });
        context.validate ();
        exitChild (0);
    }
    int status = -1;
    ASSERT_EQ (pid, waitpid (pid, &status, 0));
    ASSERT_EQ (0, status);

    // The locks are free again.
    std::thread ([&context] () { useMemory (context, 2); }).join ();
    context.deallocate (ptr);
    return 0;
}

// A visitor that has the lock of one context uses another one.  fork () needs the locks
// of both, whichever was created first.
int
test4 ()
{
    cookmem::MmapArena arena;
    Context context1 (arena);
    Context context2 (arena);
    context1.allocate (100);
    context2.allocate (100);
    Workers workers1 (1, [&] (unsigned int round)
    {
        context1.forEachAllocation ([&] (void*, std::size_t)
        {
            // A new thread has no cache yet, so it needs the lock with the list of them.
            std::thread ([&context2, round] () { useMemory (context2, round); }).join ();
        });
    });
    Workers workers2 (1, [&] (unsigned int)
    {
        // This is not allowed while others use the context, so it has one of its own.
        Context context3 (arena);
        context3.allocate (100);
        context3.forEachAllocation ([&] (void*, std::size_t)
        {
            // Contexts can be created and destroyed in between.
            Context context4 (arena);
            useMemory (context4, 1);
        });
    });
    for (int i = 0; i < 100; ++i)
    {
        runChild ([&] ()
        {
            useMemory (context1, i);
            useMemory (context2, i);
            Context context5 (arena);
            useMemory (context5, i);
        });
    }
    return 0;
}

// Threads that the child process starts can use the context, and grandchildren too.
int
test5 ()
{
    cookmem::MmapArena arena;
    Context context (arena);
    Workers workers (4, [&context] (unsigned int round) { useMemory (context, round); });
    for (int i = 0; i < 20; ++i)
    {
        runChild ([&context] ()
        {
            Workers childWorkers (4, [&context] (unsigned int round) { useMemory (context, round); });
            for (int k = 0; k < 3; ++k)
            {
                runChild ([&context, k] () { useMemory (context, k); });
            }
        });
    }
    return 0;
}

/** An arena that waits in getSegment () when it is told to. */
class WaitingArena
{
public:
    WaitingArena ()
    : m_wait (false),
      m_waiting (false)
    {
    }

    void*
    getSegment (std::size_t& size)
    {
        if (m_wait.load () && size >= 4 * 1024 * 1024)
        {
            m_waiting = true;
            while (m_wait.load ())
            {
                std::this_thread::yield ();
            }
        }
        return m_arena.getSegment (size);
    }

    bool
    freeSegment (void* ptr, std::size_t size) { return m_arena.freeSegment (ptr, size); }

    void
    releaseAll () { }

    std::atomic<bool>   m_wait;
    std::atomic<bool>   m_waiting;

private:
    cookmem::MmapArena  m_arena;
};

namespace cookmem
{
template<>
struct ArenaTraits<WaitingArena>
{
    static const unsigned int flags = ARENA_THREAD_SAFE;
};
}

// Memory that another thread was asking the arena for does not count for the limit of
// the child process.
int
test6 ()
{
    WaitingArena arena;
    cookmem::GeneralMemContext<WaitingArena> context (arena);
    context.setFootprintLimit (12 * 1024 * 1024);
    arena.m_wait = true;
    std::thread thread ([&context] () { context.deallocate (context.allocate (8 * 1024 * 1024)); });
    while (!arena.m_waiting.load ())
    {
        std::this_thread::yield ();
    }
    ASSERT_EQ (nullptr, context.allocate (6 * 1024 * 1024));
    runChild ([&] ()
    {
        arena.m_wait = false;
        ASSERT_NE (nullptr, context.allocate (6 * 1024 * 1024));
    });
    arena.m_wait = false;
    thread.join ();
    return 0;
}

// A thread that used a context can exit in the child process, although another thread was
// destroying the context during fork ().
int
test7 ()
{
    cookmem::MmapArena arena;
    for (int i = 0; i < 100; ++i)
    {
        Context* context = new Context (arena);
        std::atomic<bool> isUsed (false);
        std::thread thread ([&] ()
        {
            context->deallocate (context->allocate (100));
            isUsed = true;
            // The thread exits in the child process too, which ends it.
            const pid_t pid = forkProcess ();
            if (pid == 0)
            {
                alarm (20);
                pthread_exit (nullptr);
            }
            int status = -1;
            waitpid (pid, &status, 0);
            if (status != 0)
            {
                std::cout << "Child: status " << status << std::endl;
                _exit (1);
            }
        });
        while (!isUsed.load ())
        {
            std::this_thread::yield ();
        }
        delete context;
        thread.join ();
    }
    return 0;
}

/** An arena that is slow, and that needs the lock of the context. */
class SlowArena
{
public:
    void*
    getSegment (std::size_t& size)
    {
        std::this_thread::sleep_for (std::chrono::milliseconds (30));
        return m_arena.getSegment (size);
    }

    bool
    freeSegment (void* ptr, std::size_t size) { return m_arena.freeSegment (ptr, size); }

    void
    releaseAll () { }

private:
    cookmem::MmapArena  m_arena;
};

// Locks that stay locked for longer than one try to get them.
int
test8 ()
{
    SlowArena arena;
    cookmem::GeneralMemContext<SlowArena, cookmem::StatsLogger> context (arena);
    useMemory (context, 1);
    for (int type = 0; type < 3; ++type)
    {
        Workers workers (1, [&context, type] (unsigned int)
        {
            if (type == 0)
            {
                context.forEachLogger ([] (cookmem::StatsLogger&)
                {
                    std::this_thread::sleep_for (std::chrono::milliseconds (30));
                });
            }
            else
            {
                // A segment for a heap, or one for this memory.
                context.deallocate (context.allocate (type == 1 ? 3000000 : 5000000));
                context.releaseEmptySegments ();
            }
        });
        for (int i = 0; i < 5; ++i)
        {
            std::this_thread::sleep_for (std::chrono::milliseconds (5));
            runChild ([&context, i] () { context.deallocate (context.allocate (100 + i)); });
        }
    }
    return 0;
}

/** Unlock a mutex after fork () in the parent process, also when the test fails. */
class ParentUnlock
{
public:
    ParentUnlock (cookmem::OwnedLock& lock, bool isVisitor)
    : m_lock (lock),
      m_isVisitor (isVisitor)
    {
    }

    ~ParentUnlock ()
    {
        m_lock.unlockAfterFork (false);
        if (m_isVisitor)
        {
            m_lock.unlock ();
        }
    }

private:
    cookmem::OwnedLock& m_lock;
    const bool          m_isVisitor;
};

// Threads that wait for a mutex during fork ().  On macOS, unlocking a mutex with the policy
// "fairshare" gives it to one of them, which the child process does not have.
int
test9 ()
{
    cookmem::OwnedLock lock;
    Workers workers (4, [&lock] (unsigned int)
    {
        lock.lock ();
        lock.unlock ();
    });
    for (int i = 0; i < 20; ++i)
    {
        // In a visitor, the thread that calls fork () already has the mutex.
        const bool isVisitor = i % 2 != 0;
        if (isVisitor)
        {
            lock.lock ();
        }
        while (!lock.lockForFork ())
        {
        }
        ParentUnlock unlock (lock, isVisitor);
        // Time for the other threads to wait for it.
        std::this_thread::sleep_for (std::chrono::milliseconds (2));
        runChild ([&lock, isVisitor] ()
        {
            lock.unlockAfterFork (true);
            if (isVisitor)
            {
                bool isLocked = false;
                std::thread ([&lock, &isLocked] () { isLocked = !lock.lockForFork (); }).join ();
                ASSERT_EQ (true, isLocked);
                lock.unlock ();
            }
            lock.lock ();
            lock.unlock ();
        });
    }
    return 0;
}

/** A logger that shares a mutex with all others, and that is slow for freed segments. */
class SharedLogger : public cookmem::NoActionMemLogger
{
public:
    void
    logGetSegment (void*, std::size_t) { std::lock_guard<std::mutex> lock (getMutex ()); }

    void
    logFreeSegment (void*, std::size_t)
    {
        std::lock_guard<std::mutex> lock (getMutex ());
        std::this_thread::sleep_for (std::chrono::milliseconds (5));
    }

private:
    static std::mutex&
    getMutex ()
    {
        static std::mutex mutex;
        return mutex;
    }
};

// Another thread destroys a context, whose logger uses the same mutex as that of this one.
int
test10 ()
{
    typedef cookmem::GeneralMemContext<cookmem::MmapArena, SharedLogger> LoggerContext;
    cookmem::MmapArena arena;
    LoggerContext context (arena);
    Workers workers (1, [&arena] (unsigned int)
    {
        LoggerContext other (arena);
        ASSERT_NE (nullptr, other.allocate (100));
        ASSERT_NE (nullptr, other.allocate (5000000));
    });
    for (int i = 0; i < 20; ++i)
    {
        std::this_thread::sleep_for (std::chrono::milliseconds (3));
        runChild ([&context] () { context.deallocate (context.allocate (5000000)); });
    }
    return 0;
}

// Trying to get a lock takes about 10 ms, also if each try takes long.  That happens if
// other threads use all processors.
int
test11 ()
{
    int numTries = 0;
    const auto start = std::chrono::steady_clock::now ();
    ASSERT_EQ (false, cookmem::tryLockForShortTime ([&numTries] ()
    {
        ++numTries;
        std::this_thread::sleep_for (std::chrono::milliseconds (2));
        return false;
    }));
    ASSERT_EQ (true, std::chrono::steady_clock::now () - start >= std::chrono::milliseconds (10));
    // At most one every 2 ms, and the first one.
    ASSERT_EQ (true, numTries <= 7);
    return 0;
}

/** What the thread of test12 () uses. */
struct StackUser
{
    cookmem::MmapArena  arena;
    std::atomic<bool>   isReady;
    std::atomic<bool>   isDone;

    StackUser ()
    : arena (),
      isReady (false),
      isDone (false)
    {
    }

    static void*
    run (void* ptr)
    {
        StackUser& user = *static_cast<StackUser*> (ptr);
        Context context (user.arena);
        context.deallocate (context.allocate (100));
        user.isReady = true;
        while (!user.isDone.load ())
        {
            std::this_thread::sleep_for (std::chrono::milliseconds (1));
        }
        return nullptr;
    }
};

/** Ends the thread of test12 (), also when the test fails. */
class StackThread
{
public:
    StackThread (StackUser& user, pthread_t thread)
    : m_user (user),
      m_thread (thread)
    {
    }

    ~StackThread ()
    {
        m_user.isDone = true;
        pthread_join (m_thread, nullptr);
    }

private:
    StackUser&      m_user;
    const pthread_t m_thread;
};

// The child process uses the stack of a thread that it does not have for other data, and
// there was a context on it.  Creating and destroying other contexts must not change it.
int
test12 ()
{
    const std::size_t size = 1024 * 1024;
    StackUser user;
    std::size_t stackSize = size;
    unsigned char* stack = static_cast<unsigned char*> (user.arena.getSegment (stackSize));
    ASSERT_NE (nullptr, stack);
    pthread_attr_t attributes;
    ASSERT_EQ (0, pthread_attr_init (&attributes));
    ASSERT_EQ (0, pthread_attr_setstack (&attributes, stack, size));
    pthread_t thread;
    ASSERT_EQ (0, pthread_create (&thread, &attributes, StackUser::run, &user));
    pthread_attr_destroy (&attributes);
    {
        StackThread stackThread (user, thread);
        while (!user.isReady.load ())
        {
            std::this_thread::yield ();
        }
        runChild ([&] ()
        {
            std::memset (stack, 'x', size);
            {
                Context context (user.arena);
                useMemory (context, 1);
            }
            std::size_t numChanged = 0;
            for (std::size_t i = 0; i < size; ++i)
            {
                numChanged += stack[i] != 'x';
            }
            ASSERT_EQ (std::size_t (0), numChanged);
        });
    }
    user.arena.freeSegment (stack, stackSize);
    return 0;
}

/**
 * Use a new context.  The thread then forgets those that were destroyed, and only keeps
 * what belongs to this one.
 */
static void
useOtherContext (cookmem::MmapArena& arena)
{
    Context context (arena);
    context.deallocate (context.allocate (100));
}

// Destroying a context in the child process frees all that belongs to it, although a
// thread that the child process does not have used it.
int
test13 ()
{
    cookmem::MmapArena arena;
    for (bool isUsedHere : { false, true })
    {
        useOtherContext (arena);
        const int numBefore = s_numBlocks.load ();
        Context* context = new Context (arena);
        {
            std::atomic<bool> isReady (false);
            Workers workers (1, [context, &isReady] (unsigned int)
            {
                if (!isReady.load ())
                {
                    context->deallocate (context->allocate (100));
                    isReady = true;
                }
                std::this_thread::sleep_for (std::chrono::milliseconds (1));
            });
            while (!isReady.load ())
            {
                std::this_thread::yield ();
            }
            if (isUsedHere)
            {
                context->deallocate (context->allocate (100));
            }
            runChild ([&arena, context, numBefore] ()
            {
                delete context;
                useOtherContext (arena);
                // Only the entry of the lost thread is left, which nothing can find.
                ASSERT_EQ (numBefore + 1, s_numBlocks.load ());
            });
        }
        delete context;
    }
    return 0;
}

/** In the child process, a new thread gets the cache of a thread that is lost. */
static int
test14 ()
{
    cookmem::MmapArena arena;
    Context context (arena);
    context.deallocate (context.allocate (100));
    std::atomic<bool> isReady (false);
    Workers workers (1, [&context, &isReady] (unsigned int)
    {
        context.deallocate (context.allocate (100));
        isReady = true;
    });
    while (!isReady)
    {
        std::this_thread::yield ();
    }
    runChild ([&context] ()
    {
        std::thread thread ([&context] () { context.deallocate (context.allocate (100)); });
        thread.join ();
        ASSERT_EQ (2u, context.getNumThreadCaches ());
    });
    return 0;
}

int
main ()
{
    // fork () itself could hang too.  Child processes do not inherit this.
    alarm (300);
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
    }
    catch (const unittest::UnitTestException& e)
    {
        std::cout << "Assertion failed at " << e.getFile () << ":" << e.getLine () << std::endl;
        // Threads can still be running.
        std::cout.flush ();
        _exit (1);
    }
    catch (const cookmem::Exception& e)
    {
        std::cout << e.getMessage () << " " << e.getFile () << ":" << e.getLine () << std::endl;
        std::cout.flush ();
        _exit (1);
    }
    return 0;
}

#else   // defined (__unix__) || defined (__APPLE__)

int
main ()
{
    return 0;
}

#endif  // defined (__unix__) || defined (__APPLE__)
