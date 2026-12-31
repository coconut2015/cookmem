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
//
// Makes all new and delete of a program use one CookMem context.  Add this file to the
// source files of the program, and nothing else is needed.
//
#include <cookmem_mt.h>

#include <cstddef>
#include <new>

typedef cookmem::SimpleGeneralMemContext<> GlobalContext;

// Declare this function where you need the context, for example for getFootprint ().
GlobalContext&
getGlobalContext ();

// The context is created by the first allocation, which can be before main ().  It is
// never destroyed, since static objects and other threads can free memory until the
// program ends.
GlobalContext&
getGlobalContext ()
{
    alignas (GlobalContext) static char buffer[sizeof (GlobalContext)];
    static GlobalContext* context = ::new (static_cast<void*> (buffer)) GlobalContext ();
    return *context;
}

// Some 32-bit platforms need a larger alignment than that of allocate ().  C++17 compilers
// can have an option for an even larger one.
#if defined (__STDCPP_DEFAULT_NEW_ALIGNMENT__)
static const std::size_t DEFAULT_ALIGNMENT =
    alignof (std::max_align_t) > __STDCPP_DEFAULT_NEW_ALIGNMENT__
    ? alignof (std::max_align_t) : __STDCPP_DEFAULT_NEW_ALIGNMENT__;
#else
static const std::size_t DEFAULT_ALIGNMENT = alignof (std::max_align_t);
#endif

static void*
allocateGlobal (std::size_t size, std::size_t alignment)
{
    if (alignment < DEFAULT_ALIGNMENT)
    {
        alignment = DEFAULT_ALIGNMENT;
    }
    for (;;)
    {
        void* ptr = getGlobalContext ().allocateAligned (size, alignment);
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

static void*
allocateGlobalNoThrow (std::size_t size, std::size_t alignment) noexcept
{
    try
    {
        return allocateGlobal (size, alignment);
    }
    catch (const std::bad_alloc&)
    {
        return nullptr;
    }
}

// An error that the context detects, such as a double free, ends the program, since
// delete must not throw.
static void
deallocateGlobal (void* ptr) noexcept
{
    if (ptr != nullptr)
    {
        getGlobalContext ().deallocate (ptr);
    }
}

// -- new ---------------------------------------------------------------------

void*
operator new (std::size_t size)
{
    return allocateGlobal (size, DEFAULT_ALIGNMENT);
}

void*
operator new[] (std::size_t size)
{
    return allocateGlobal (size, DEFAULT_ALIGNMENT);
}

void*
operator new (std::size_t size, const std::nothrow_t&) noexcept
{
    return allocateGlobalNoThrow (size, DEFAULT_ALIGNMENT);
}

void*
operator new[] (std::size_t size, const std::nothrow_t&) noexcept
{
    return allocateGlobalNoThrow (size, DEFAULT_ALIGNMENT);
}

// -- delete ------------------------------------------------------------------

void
operator delete (void* ptr) noexcept
{
    deallocateGlobal (ptr);
}

void
operator delete[] (void* ptr) noexcept
{
    deallocateGlobal (ptr);
}

void
operator delete (void* ptr, const std::nothrow_t&) noexcept
{
    deallocateGlobal (ptr);
}

void
operator delete[] (void* ptr, const std::nothrow_t&) noexcept
{
    deallocateGlobal (ptr);
}

// C++14 calls these if it knows the size.
void
operator delete (void* ptr, std::size_t) noexcept
{
    deallocateGlobal (ptr);
}

void
operator delete[] (void* ptr, std::size_t) noexcept
{
    deallocateGlobal (ptr);
}

// -- new and delete of C++17 for types with a larger alignment ---------------

#ifdef __cpp_aligned_new

void*
operator new (std::size_t size, std::align_val_t alignment)
{
    return allocateGlobal (size, static_cast<std::size_t> (alignment));
}

void*
operator new[] (std::size_t size, std::align_val_t alignment)
{
    return allocateGlobal (size, static_cast<std::size_t> (alignment));
}

void*
operator new (std::size_t size, std::align_val_t alignment, const std::nothrow_t&) noexcept
{
    return allocateGlobalNoThrow (size, static_cast<std::size_t> (alignment));
}

void*
operator new[] (std::size_t size, std::align_val_t alignment, const std::nothrow_t&) noexcept
{
    return allocateGlobalNoThrow (size, static_cast<std::size_t> (alignment));
}

void
operator delete (void* ptr, std::align_val_t) noexcept
{
    deallocateGlobal (ptr);
}

void
operator delete[] (void* ptr, std::align_val_t) noexcept
{
    deallocateGlobal (ptr);
}

void
operator delete (void* ptr, std::align_val_t, const std::nothrow_t&) noexcept
{
    deallocateGlobal (ptr);
}

void
operator delete[] (void* ptr, std::align_val_t, const std::nothrow_t&) noexcept
{
    deallocateGlobal (ptr);
}

void
operator delete (void* ptr, std::size_t, std::align_val_t) noexcept
{
    deallocateGlobal (ptr);
}

void
operator delete[] (void* ptr, std::size_t, std::align_val_t) noexcept
{
    deallocateGlobal (ptr);
}

#endif
