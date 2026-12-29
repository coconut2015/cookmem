/*
 * Copyright (c) 2018-2026 Heng Yuan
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
#ifndef COOK_MMAP_MEM_ARENA_H
#define COOK_MMAP_MEM_ARENA_H

#include <cstddef>
#include <cstdint>

#ifdef _WIN32
#ifdef WINAPI_FAMILY
// Many Windows headers, such as strsafe.h, define WINAPI_FAMILY for desktop
// programs too.  winapifamily.h defines the values to compare it with, and
// nothing but macros for the API families.
#include <winapifamily.h>
#endif  // WINAPI_FAMILY
#if defined(WINAPI_FAMILY) && WINAPI_FAMILY != WINAPI_FAMILY_DESKTOP_APP
// In Windows Store (UWP) apps, windows.h defines VirtualAlloc differently.
#include <windows.h>
#else   // WINAPI_FAMILY
/// @cond INTERNAL
// windows.h defines macros such as min and max, and conflicts with a later
// winsock2.h.  So that this does not affect programs that include CookMem,
// declare the two functions needed here.
//
// On Windows, unsigned long is always 32-bit, on 64-bit platforms too, and
// DWORD is defined as unsigned long.  std::uint32_t has the same size, but is
// a different type, so using it here would conflict with windows.h.
extern "C"
{
#ifdef _WIN64
__declspec (dllimport) void* __stdcall VirtualAlloc (void*, unsigned long long, unsigned long, unsigned long);
__declspec (dllimport) int __stdcall VirtualFree (void*, unsigned long long, unsigned long);
#else   // _WIN64
__declspec (dllimport) void* __stdcall VirtualAlloc (void*, unsigned long, unsigned long, unsigned long);
__declspec (dllimport) int __stdcall VirtualFree (void*, unsigned long, unsigned long);
#endif  // _WIN64
}
/// @endcond
#endif  // WINAPI_FAMILY
#else   // _WIN32
#include <sys/mman.h>
#endif  // _WIN32

#include "config.h"
#include "arena.h"

namespace cookmem
{

#ifdef _WIN32
/**
 * An mmap/munmap based memory arena adapted for Windows.
 * Instead of using mmap/munmap, it uses VirtualAlloc/VirtualFree.
 *
 * This class implements the interface of MemArena without explicitly
 * inheriting from it.  This is to avoid the overhead of virtual function
 * calls and allows inlining of the functions.
 */
class MmapArena
{
public:
    /**
     * Constructor.
     *
     * To pass flags by name, such as PAGE_READWRITE, include windows.h in your
     * program.  The CookMem headers do not include it for desktop programs.
     *
     * @param   minSize
     *          minimum segment size.  It should be noted that this value
     *          needs to be a multiple of 16.
     * @param   prot
     *          protection flag, passed to VirtualAlloc() as a 32-bit DWORD.
     *          The default is PAGE_READWRITE.
     * @param   type
     *          allocation type, passed to VirtualAlloc() as a 32-bit DWORD.
     *          The default is MEM_RESERVE | MEM_COMMIT.
     */
    MmapArena (std::size_t minSize = DEFAULT_MIN_SEGMENT_SIZE, std::uint32_t prot = 0x04, std::uint32_t type = 0x3000)
      : m_minSize (minSize),
        m_prot (prot),
        m_type (type)
    {
    }

    /**
     * Allocate an arena segment using VirtualAlloc().
     *
     * @param   size
     *          the size of the segment.  This value is updated upon successful
     *          request to indicate the actual size obtained.
     * @return  the allocated pointer.  nullptr if allocation failed.
     */
    void*
    getSegment(std::size_t& size)
    {
        if (size < m_minSize)
        {
            size = m_minSize;
        }
        return VirtualAlloc (nullptr, size, m_type, m_prot);
    }

    /**
     * Free an arena segment using VirtualFree().
     *
     * @param   ptr
     *          the pointer to be freed.
     * @return  true if there is an error.  false is okay.
     */
    bool
    freeSegment (void* ptr, std::size_t)
    {
        const std::uint32_t memRelease = 0x8000;    // MEM_RELEASE
        return VirtualFree (ptr, 0, memRelease) == 0;
    }

    /**
     * Release all segments held by this arena.  This arena does not keep
     * any segments, so this function does nothing.
     */
    void
    releaseAll ()
    {
    }

private:
    std::size_t     m_minSize;
    std::uint32_t   m_prot;
    std::uint32_t   m_type;
};
#else   // _WIN32
/**
 * An mmap/munmap based memory arena.
 *
 * This class implements the interface of MemArena without explicitly
 * inheriting from it.  This is to avoid the overhead of virtual function
 * calls and allows inlining of the functions.
 */
class MmapArena
{
public:
    /**
     * Constructor.
     *
     * @param   minSize
     *          minimum segment size.  It should be noted that this value
     *          needs to be a multiple of 16.
     * @param   prot
     *          mmap protection flag
     * @param   flag
     *          mmap flag
     */
    MmapArena(std::size_t minSize = DEFAULT_MIN_SEGMENT_SIZE, int prot = ( PROT_READ | PROT_WRITE ), int flag = ( MAP_PRIVATE | MAP_ANONYMOUS ))
      : m_minSize (minSize),
        m_prot (prot),
        m_flag (flag)
    {
    }

    /**
     * Allocate an arena segment using mmap().
     *
     * @param   size
     *          the size of the segment.  This value is updated upon successful
     *          request to indicate the actual size obtained.
     * @return  the allocated pointer.  nullptr if allocation failed.
     */
    void*
    getSegment (std::size_t& size)
    {
        if (size < m_minSize)
        {
            size = m_minSize;
        }
        void* ptr = mmap(nullptr, size, m_prot, m_flag, -1, 0);
        if (ptr == MAP_FAILED)
        {
            return nullptr;
        }
        return ptr;
    }

    /**
     * Free an arena segment using munamp().
     *
     * @param   ptr
     *          the pointer to be freed.
     * @param   size
     *          the size of the pointer.
     * @return  true if there is an error.  false is okay.
     */
    bool
    freeSegment (void* ptr, std::size_t size)
    {
        return munmap (ptr, size) != 0;
    }

    /**
     * Release all segments held by this arena.  This arena does not keep
     * any segments, so this function does nothing.
     */
    void
    releaseAll ()
    {
    }

#if defined(__linux__) && defined(MREMAP_MAYMOVE)
    /**
     * Enlarge a segment using mremap (), which moves the pages instead of
     * copying the data.  This is only available on Linux.
     *
     * @param   ptr
     *          the segment.
     * @param   oldSize
     *          the current size of the segment.
     * @param   newSize
     *          the new size of the segment, which must be larger.
     * @return  the segment, which can have a different address.  nullptr if it
     *          could not be resized, or if the arena uses other mmap flags than
     *          the default ones; the segment is then unchanged.
     */
    void*
    resizeSegment (void* ptr, std::size_t oldSize, std::size_t newSize)
    {
        // mremap () does not keep the effect of all flags.  For example, the
        // new part of a MAP_SHARED segment could not be used, and a MAP_32BIT
        // segment could move to a higher address.
        if (m_flag != (MAP_PRIVATE | MAP_ANONYMOUS))
        {
            return nullptr;
        }
        void* newPtr = mremap (ptr, oldSize, newSize, MREMAP_MAYMOVE);
        if (newPtr == MAP_FAILED)
        {
            return nullptr;
        }
        return newPtr;
    }
#endif  // __linux__

private:
    std::size_t m_minSize;
    int         m_prot;
    int         m_flag;
};

#endif  // _WIN32

/**
 * Several threads can use a MmapArena at the same time.  On Linux, it can also
 * resize segments.
 */
template<>
struct ArenaTraits<MmapArena>
{
    /** A combination of ArenaFlags. */
#if defined(__linux__) && defined(MREMAP_MAYMOVE)
    static const unsigned int flags = ARENA_THREAD_SAFE | ARENA_RESIZE;
#else
    static const unsigned int flags = ARENA_THREAD_SAFE;
#endif
};

}   // namespace cookmem

#endif  // COOK_MMAP_MEM_ARENA_H
