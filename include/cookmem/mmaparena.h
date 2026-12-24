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

#ifdef _WIN32
#include <windows.h>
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
     * @param   minSize
     *          minimum segment size.  It should be noted that this value
     *          needs to be a multiple of 16.
     * @param   prot
     *          protection flag
     * @param   type
     *          allocation type
     */
    MmapArena (std::size_t minSize = DEFAULT_MIN_SEGMENT_SIZE, DWORD prot = PAGE_READWRITE, DWORD type = ( MEM_RESERVE | MEM_COMMIT ))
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
     * @return  the allocated pointer.  nullptr is allocation failed.
     */
    void*
    getSegment(std::size_t& size)
    {
        return getSegmentOfSize (size, m_minSize);
    }

    /**
     * Allocate an arena segment that is not larger than a maximum size.  The
     * minimum segment size is reduced to the maximum size if necessary.
     *
     * @param [in,out]  size
     *          the size of the segment, which is not larger than maxSize.
     *          This value is updated upon successful request to indicate the
     *          actual size obtained.
     * @param   maxSize
     *          the maximum size of the segment.  It is rounded down to a
     *          multiple of ALLOCATION_ALIGNMENT.
     * @return  the allocated pointer.  nullptr if allocation failed.
     */
    void*
    getSegment (std::size_t& size, std::size_t maxSize)
    {
        // Segment sizes must be aligned.
        maxSize &= ~(ALLOCATION_ALIGNMENT - 1);
        if (size > maxSize)
        {
            return nullptr;
        }
        std::size_t minSize = (m_minSize < maxSize) ? m_minSize : maxSize;
        return getSegmentOfSize (size, minSize);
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
        return VirtualFree (ptr, 0, MEM_RELEASE) == 0;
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
    void*
    getSegmentOfSize (std::size_t& size, std::size_t minSize)
    {
        std::size_t segmentSize = (size < minSize) ? minSize : size;
        void* ptr = VirtualAlloc (nullptr, segmentSize, m_type, m_prot);
        if (ptr != nullptr)
        {
            size = segmentSize;
        }
        return ptr;
    }

    std::size_t m_minSize;
    DWORD       m_prot;
    DWORD       m_type;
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
     * @return  the allocated pointer.  nullptr is allocation failed.
     */
    void*
    getSegment (std::size_t& size)
    {
        return getSegmentOfSize (size, m_minSize);
    }

    /**
     * Allocate an arena segment that is not larger than a maximum size.  The
     * minimum segment size is reduced to the maximum size if necessary.
     *
     * @param [in,out]  size
     *          the size of the segment, which is not larger than maxSize.
     *          This value is updated upon successful request to indicate the
     *          actual size obtained.
     * @param   maxSize
     *          the maximum size of the segment.  It is rounded down to a
     *          multiple of ALLOCATION_ALIGNMENT.
     * @return  the allocated pointer.  nullptr if allocation failed.
     */
    void*
    getSegment (std::size_t& size, std::size_t maxSize)
    {
        // Segment sizes must be aligned.
        maxSize &= ~(ALLOCATION_ALIGNMENT - 1);
        if (size > maxSize)
        {
            return nullptr;
        }
        std::size_t minSize = (m_minSize < maxSize) ? m_minSize : maxSize;
        return getSegmentOfSize (size, minSize);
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

private:
    void*
    getSegmentOfSize (std::size_t& size, std::size_t minSize)
    {
        std::size_t segmentSize = (size < minSize) ? minSize : size;
        void* ptr = mmap(nullptr, segmentSize, m_prot, m_flag, -1, 0);
        if (ptr == MAP_FAILED)
        {
            return nullptr;
        }
        size = segmentSize;
        return ptr;
    }

    std::size_t m_minSize;
    int         m_prot;
    int         m_flag;
};
#endif  // _WIN32

}   // namespace cookmem

#endif  // COOK_MMAP_MEM_ARENA_H
