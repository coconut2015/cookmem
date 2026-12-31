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
#include <cookmem_mt.h>

#include <cstddef>
#include <iostream>
#include <new>
#include <string>
#include <thread>
#include <vector>

typedef cookmem::SimpleGeneralMemContext<> GlobalContext;

// The context is created by the first allocation, which can be before main ().  It is
// never destroyed, since static objects and other threads can free memory until the
// program ends.
static GlobalContext&
getGlobalContext ()
{
    alignas (GlobalContext) static char buffer[sizeof (GlobalContext)];
    static GlobalContext* context = ::new (static_cast<void*> (buffer)) GlobalContext ();
    return *context;
}

// new [], the nothrow versions and delete [] of the standard library call these
// functions.  With C++17, types with a larger alignment have functions of their own,
// which stay those of the standard library here.
void*
operator new (std::size_t size)
{
    for (;;)
    {
        // Some 32-bit platforms need a larger alignment than that of allocate ().
        void* ptr = getGlobalContext ().allocateAligned (size, alignof (std::max_align_t));
        if (ptr != nullptr)
        {
            return ptr;
        }
        std::new_handler handler = std::get_new_handler ();
        if (handler == nullptr)
        {
            throw std::bad_alloc ();
        }
        handler ();
    }
}

// An error that the context detects, such as a double free, ends the program, since
// this function must not throw.
void
operator delete (void* ptr) noexcept
{
    getGlobalContext ().deallocate (ptr);
}

// C++14 calls this version if it knows the size.
void
operator delete (void* ptr, std::size_t) noexcept
{
    getGlobalContext ().deallocate (ptr);
}

// This is freed after main ().
static std::vector<std::string> s_names;

int
main ()
{
    s_names.push_back ("a string that is too long to be stored inside the object");

    // Compilers can remove a new expression, but not this call.
    void* ptr = nullptr;
    std::thread worker ([&ptr]
    {
        ptr = ::operator new (100);
    });
    worker.join ();

    const bool isReplaced = getGlobalContext ().contains (ptr);
    ::operator delete (ptr);
    std::cout << "new uses the context: " << (isReplaced ? "yes" : "no") << std::endl;
    return isReplaced ? 0 : 1;
}
