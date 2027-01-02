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

// Tests fork () with a GeneralMemContext from a shared library with hidden symbols.  Such a
// library and the program each have their own data about the threads.  This file is compiled
// for both, for the library with COOKMEM_TEST_LIBRARY.
#include <cookmem_mt.h>

#if defined (__unix__) || defined (__APPLE__)

#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <thread>
#include <vector>

#include "unittest.h"

typedef cookmem::GeneralMemContext<cookmem::MmapArena>  Context;

#define TEST_EXPORT __attribute__ ((visibility ("default")))

TEST_EXPORT Context*
createContext ();

TEST_EXPORT void
destroyContext (Context* context);

TEST_EXPORT void*
allocateInLibrary (Context& context, std::size_t size);

#ifdef COOKMEM_TEST_LIBRARY

Context*
createContext ()
{
    static cookmem::MmapArena arena;
    return new Context (arena);
}

void
destroyContext (Context* context) { delete context; }

void*
allocateInLibrary (Context& context, std::size_t size) { return context.allocate (size); }

#else   // COOKMEM_TEST_LIBRARY

/** Allocate, check and free blocks. */
static bool
useContext (Context& context, unsigned char value)
{
    std::vector<void*> blocks;
    bool isIntact = true;
    for (int round = 0; round < 300; ++round)
    {
        for (int i = 0; i < 200; ++i)
        {
            blocks.push_back (context.allocate (64));
            std::memset (blocks.back (), value, 64);
        }
        for (void* block : blocks)
        {
            for (int i = 0; i < 64; ++i)
            {
                isIntact = isIntact && static_cast<unsigned char*> (block)[i] == value;
            }
            context.deallocate (block);
        }
        blocks.clear ();
    }
    return isIntact;
}

/** Run a function in a child process.  It returns whether it was successful. */
template<class Function>
static bool
runInChild (Function function)
{
    const pid_t pid = fork ();
    if (pid == 0)
    {
        // Without the data about the context, a thread can wait forever.
        alarm (20);
        bool isGood = false;
        try
        {
            isGood = function ();
        }
        catch (...)
        {
        }
        // Unlike _exit (), this destroys the thread_local objects.
        std::exit (isGood ? 0 : 1);
    }
    int status = 0;
    return pid > 0 &&
           waitpid (pid, &status, 0) == pid &&
           WIFEXITED (status) &&
           WEXITSTATUS (status) == 0;
}

/** In the child process, a new thread does not get a cache that this thread uses. */
static int
test1 (bool isUsedInLibrary)
{
    Context* context = createContext ();
    void* ptr1 = context->allocate (100);
    void* ptr2 = isUsedInLibrary ? allocateInLibrary (*context, 100) : nullptr;
    const bool isGood = runInChild ([&] ()
    {
        bool isThreadGood = false;
        std::thread thread ([&] ()
        {
            try
            {
                isThreadGood = useContext (*context, 1);
            }
            catch (...)
            {
            }
        });
        bool isMainGood = false;
        try
        {
            isMainGood = useContext (*context, 2);
        }
        catch (...)
        {
        }
        thread.join ();
        context->deallocate (ptr1);
        context->deallocate (ptr2);
        // This counts the caches, which are those of this thread and of the other one.
        return isThreadGood && isMainGood &&
               context->getNumThreadCaches () == (isUsedInLibrary ? 3 : 2);
    });
    ASSERT_EQ (true, isGood);
    context->deallocate (ptr1);
    context->deallocate (ptr2);
    destroyContext (context);
    return 0;
}

/** In the child process, a thread can exit after a context that it used was destroyed. */
static int
test2 (bool isUsedInLibrary)
{
    // Otherwise a tool that looks for lost memory finds them.
    static void* s_blocks[320];

    Context* context = createContext ();
    void* ptr1 = context->allocate (100);
    void* ptr2 = isUsedInLibrary ? allocateInLibrary (*context, 100) : nullptr;
    const bool isGood = runInChild ([&] ()
    {
        context->deallocate (ptr1);
        context->deallocate (ptr2);
        destroyContext (context);
        // What the thread knows about the context must still exist.  If not, this is in its
        // memory.
        for (std::size_t i = 0; i < 320; ++i)
        {
            const std::size_t size = (i / 10 + 1) * 16;
            s_blocks[i] = std::malloc (size);
            if (s_blocks[i] != nullptr)
            {
                std::memset (s_blocks[i], 0xff, size);
            }
        }
        return true;
    });
    ASSERT_EQ (true, isGood);
    context->deallocate (ptr1);
    context->deallocate (ptr2);
    destroyContext (context);
    return 0;
}

int
main ()
{
    alarm (300);
    try
    {
        test1 (false);
        test1 (true);
        test2 (false);
        test2 (true);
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

#endif  // COOKMEM_TEST_LIBRARY

#else   // defined (__unix__) || defined (__APPLE__)

int
main ()
{
    return 0;
}

#endif  // defined (__unix__) || defined (__APPLE__)
