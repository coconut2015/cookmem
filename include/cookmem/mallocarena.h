/*
 * Copyright (c) 2021-2026 Heng Yuan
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
#ifndef COOK_MALLOC_MEM_ARENA_H
#define COOK_MALLOC_MEM_ARENA_H

#include <cstdlib>

#include "arena.h"
#include "config.h"

namespace cookmem
{

/**
 * An malloc/free based memory arena.
 *
 * This class implements the interface of MemArena without explicitly
 * inheriting from it.  This is to avoid the overhead of virtual function
 * calls and allows inlining of the functions.
 */
class MallocArena
{
public:
    /**
     * Constructor.
     *
     * @param   minSize
     *          minimum segment size.  It should be noted that this value
     *          needs to be a multiple of 16.
     */
    MallocArena (std::size_t minSize = DEFAULT_MIN_SEGMENT_SIZE)
    : m_minSize (minSize)
    {
    }

    /**
     * Allocate an arena segment using malloc.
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
     * Free an arena segment using free.
     *
     * @param   ptr
     *          the pointer to be freed.
     * @return  true if there is an error.  false is okay.
     */
    bool
    freeSegment (void* ptr, std::size_t)
    {
        free (ptr);
        return false;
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
        void* ptr = malloc (segmentSize);
        if (ptr != nullptr)
        {
            size = segmentSize;
        }
        return ptr;
    }

    std::size_t m_minSize;
};

}   // namespace cookmem

#endif  // COOK_MALLOC_MEM_ARENA_H
