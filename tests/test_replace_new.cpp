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
// Tests examples/replace_new.cpp, which is linked into this program.
#include <cookmem_mt.h>

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <new>
#include <string>
#include <thread>
#include <vector>

#include "unittest.h"

cookmem::SimpleGeneralMemContext<>&
getGlobalContext ();

// The alignment that new without an alignment must have.
#if defined (__STDCPP_DEFAULT_NEW_ALIGNMENT__)
static const std::size_t DEFAULT_ALIGNMENT =
    alignof (std::max_align_t) > __STDCPP_DEFAULT_NEW_ALIGNMENT__
    ? alignof (std::max_align_t) : __STDCPP_DEFAULT_NEW_ALIGNMENT__;
#else
static const std::size_t DEFAULT_ALIGNMENT = alignof (std::max_align_t);
#endif

// This is freed after main ().
static std::vector<std::string> s_names;

// The functions are called directly, since compilers can remove a new expression.
// Each call checks that the memory is from the context, and that delete frees it there.
template<class New, class Delete>
static void
check (std::size_t alignment, New allocate, Delete deallocate)
{
    for (std::size_t size = 0; size < 3000; size += 37)
    {
        void* ptrs[4];
        for (void*& ptr : ptrs)
        {
            ptr = allocate (size);
            ASSERT_NE (nullptr, ptr);
            ASSERT_EQ (0u, reinterpret_cast<std::uintptr_t> (ptr) % alignment);
            ASSERT_EQ (true, getGlobalContext ().contains (ptr, true));
            std::memset (ptr, 0x5a, size);
        }
        for (void* ptr : ptrs)
        {
            // volatile, so that compilers do not warn about the use of a freed pointer.
            volatile std::uintptr_t address = reinterpret_cast<std::uintptr_t> (ptr);
            deallocate (ptr, size);
            ASSERT_EQ (false, getGlobalContext ().contains (reinterpret_cast<char*> (address), true));
        }
    }
    deallocate (nullptr, 0);
}

// The functions of C++11.
int
test1 ()
{
    check (DEFAULT_ALIGNMENT,
           [] (std::size_t size) { return ::operator new (size); },
           [] (void* ptr, std::size_t) { ::operator delete (ptr); });
    check (DEFAULT_ALIGNMENT,
           [] (std::size_t size) { return ::operator new[] (size); },
           [] (void* ptr, std::size_t) { ::operator delete[] (ptr); });
    check (DEFAULT_ALIGNMENT,
           [] (std::size_t size) { return ::operator new (size, std::nothrow); },
           [] (void* ptr, std::size_t) { ::operator delete (ptr, std::nothrow); });
    check (DEFAULT_ALIGNMENT,
           [] (std::size_t size) { return ::operator new[] (size, std::nothrow); },
           [] (void* ptr, std::size_t) { ::operator delete[] (ptr, std::nothrow); });
    return 0;
}

// The functions of C++14 with a size.
int
test2 ()
{
#ifdef __cpp_sized_deallocation
    check (DEFAULT_ALIGNMENT,
           [] (std::size_t size) { return ::operator new (size); },
           [] (void* ptr, std::size_t size) { ::operator delete (ptr, size); });
    check (DEFAULT_ALIGNMENT,
           [] (std::size_t size) { return ::operator new[] (size); },
           [] (void* ptr, std::size_t size) { ::operator delete[] (ptr, size); });
#endif
    return 0;
}

// The functions of C++17 with an alignment.
int
test3 ()
{
#ifdef __cpp_aligned_new
    for (std::size_t alignment = 1; alignment <= 65536; alignment *= 2)
    {
        const std::align_val_t align = static_cast<std::align_val_t> (alignment);

        check (alignment,
               [align] (std::size_t size) { return ::operator new (size, align); },
               [align] (void* ptr, std::size_t) { ::operator delete (ptr, align); });
        check (alignment,
               [align] (std::size_t size) { return ::operator new[] (size, align); },
               [align] (void* ptr, std::size_t) { ::operator delete[] (ptr, align); });
        check (alignment,
               [align] (std::size_t size) { return ::operator new (size, align, std::nothrow); },
               [align] (void* ptr, std::size_t) { ::operator delete (ptr, align, std::nothrow); });
        check (alignment,
               [align] (std::size_t size) { return ::operator new[] (size, align, std::nothrow); },
               [align] (void* ptr, std::size_t) { ::operator delete[] (ptr, align, std::nothrow); });
#ifdef __cpp_sized_deallocation
        check (alignment,
               [align] (std::size_t size) { return ::operator new (size, align); },
               [align] (void* ptr, std::size_t size) { ::operator delete (ptr, size, align); });
        check (alignment,
               [align] (std::size_t size) { return ::operator new[] (size, align); },
               [align] (void* ptr, std::size_t size) { ::operator delete[] (ptr, size, align); });
#endif
    }
#endif
    return 0;
}

static int s_handlerCalls = 0;

static void
handleNoMemory ()
{
    ++s_handlerCalls;
    std::set_new_handler (nullptr);
}

// Allocations that fail call the new handler until there is none.
int
test4 ()
{
    // volatile, so that compilers do not warn about the size.
    volatile std::size_t tooLarge = ~static_cast<std::size_t> (0) / 2;

    std::set_new_handler (handleNoMemory);
    bool isThrown = false;
    try
    {
        ::operator delete (::operator new (tooLarge));
    }
    catch (const std::bad_alloc&)
    {
        isThrown = true;
    }
    ASSERT_EQ (true, isThrown);
    ASSERT_EQ (1, s_handlerCalls);

    std::set_new_handler (handleNoMemory);
    void* ptr = ::operator new[] (tooLarge, std::nothrow);
    ASSERT_EQ (nullptr, ptr);
    ASSERT_EQ (2, s_handlerCalls);
    return 0;
}

// Memory from another thread, and memory that is freed after main ().
int
test5 ()
{
    void* ptr = nullptr;
    std::thread worker ([&ptr] { ptr = ::operator new (100); });
    worker.join ();
    ASSERT_EQ (true, getGlobalContext ().contains (ptr, true));
    ::operator delete (ptr);

    s_names.push_back ("a string that is too long to be stored inside the object");
    ASSERT_EQ (true, getGlobalContext ().contains (&s_names[0]));
    ASSERT_EQ (true, getGlobalContext ().contains (&s_names[0][0]));
    return 0;
}

int
main ()
{
    try
    {
        test1 ();
        test2 ();
        test3 ();
        test4 ();
        test5 ();
    }
    catch (const unittest::UnitTestException& ex)
    {
        std::cout << "Failed at " << ex.getFile () << ":" << ex.getLine () << std::endl;
        return 1;
    }
    catch (const cookmem::Exception& ex)
    {
        std::cout << ex.getMessage () << " " << ex.getFile () << ":" << ex.getLine () << std::endl;
        return 1;
    }
    catch (const std::exception& ex)
    {
        std::cout << "Failed: " << ex.what () << std::endl;
        return 1;
    }
    return 0;
}
