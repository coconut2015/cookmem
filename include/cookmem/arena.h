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
#ifndef COOK_MEM_ARENA_H
#define COOK_MEM_ARENA_H

#include <cstddef>
#include <cstdint>
#include <type_traits>
#include <utility>

#include "config.h"
#include "rbtree.h"

namespace cookmem
{

/**
 * An arena is used to retrieve a page of memory.
 *
 * This class here is merely to define the interface needed to implement a MemArena.
 */
class MemArena
{
public:
    virtual ~MemArena() {}

    /**
     * Allocate an arena segment.
     *
     * An arena that can return segments larger than requested may also have
     * a function void* getSegment (std::size_t& size, std::size_t maxSize),
     * which must not return a segment larger than maxSize.  It is optional
     * and is not part of this interface.  A memory pool with a footprint limit uses
     * it if the arena has it.  Otherwise, the pool returns a segment that is
     * too large to the arena, and the allocation fails.
     *
     * @param [in,out]  size
     *          the size of the page.  This value is updated upon successful
     *          request to indicate the actual size obtained.
     * @return  the allocated pointer.  nullptr is allocation failed.
     */
    virtual void*
    getSegment (std::size_t& size) = 0;

    /**
     * Free an arena segment.
     *
     * @param   ptr
     *          the pointer to be freed.
     * @param   size
     *          the size of the pointer.
     * @return  true if there is an error.  false is okay.
     */
    virtual bool
    freeSegment (void* ptr, std::size_t size) = 0;

    /**
     * Release all segments held by this arena.  Segments that a memory pool
     * is still using are not affected.  An arena that keeps no segments
     * does nothing.
     */
    virtual void
    releaseAll () = 0;
};

/// @cond INTERNAL
// Converts only to std::size_t, to find functions with exactly that parameter.
struct ExactSize
{
    template<class T, class = typename std::enable_if<std::is_same<T, std::size_t>::value>::type>
    operator T () const;
};

// Uses the optional void* getSegment (std::size_t& size, std::size_t maxSize)
// of an arena, and no other function that could be called with these arguments.
// The int argument makes this overload preferred when it is valid.
template<class Arena>
auto
getSegmentUpToImpl (Arena& arena, std::size_t& size, std::size_t maxSize, int)
    -> typename std::enable_if<std::is_same<decltype (arena.getSegment (size, std::declval<ExactSize> ())), void*>::value, void*>::type
{
    return arena.getSegment (size, maxSize);
}

template<class Arena>
void*
getSegmentUpToImpl (Arena& arena, std::size_t& size, std::size_t, long)
{
    return arena.getSegment (size);
}

// Get a segment that is not larger than maxSize from any arena, or nullptr.
// The size is only changed if a segment is returned.
template<class Arena>
void*
getSegmentUpTo (Arena& arena, std::size_t& size, std::size_t maxSize)
{
    if (size > maxSize)
    {
        return nullptr;
    }
    std::size_t segmentSize = size;
    void* segment = cookmem::getSegmentUpToImpl (arena, segmentSize, maxSize, 0);
    if (segment == nullptr)
    {
        return nullptr;
    }
    if (segmentSize > maxSize)
    {
        arena.freeSegment (segment, segmentSize);
        return nullptr;
    }
    size = segmentSize;
    return segment;
}
/// @endcond

/**
 * This memory arena simply wraps around a piece of memory which is used for
 * memory allocation.
 *
 * This class implements the interface of MemArena without explicitly
 * inheriting from it.  This is to avoid the overhead of virtual function
 * calls and allows inlining of the functions.
 */
class FixedArena
{
public:
    /**
     * Constructor.
     *
     * @param   ptr
     *          the memory buffer for memory allocation.
     *          If it is not aligned to ALLOCATION_ALIGNMENT, the start
     *          address is advanced to the next aligned address.
     * @param   size
     *          The size of the memory buffer. The usable size is reduced by
     *          any bytes skipped to align the start address, then rounded
     *          down to a multiple of ALLOCATION_ALIGNMENT.
     */
    FixedArena (void* ptr, std::size_t size)
    : m_used (false)
    {
        const std::size_t mask = ALLOCATION_ALIGNMENT - 1;
        std::size_t remain = reinterpret_cast<std::uintptr_t> (ptr) & mask;
        if (remain)
        {
            std::size_t inc = ALLOCATION_ALIGNMENT - remain;
            m_page = static_cast<char*> (ptr) + inc;
            // A buffer smaller than the bytes skipped has no usable space.
            size = (size > inc) ? size - inc : 0;
        }
        else
        {
            m_page = ptr;
        }
        size &= ~mask;
        m_size = size;
    }

    /**
     * Allocate an arena segment.
     *
     * @param [in,out]  size
     *          the size of the page.  This value is updated upon successful
     *          request to indicate the actual size obtained.
     * @return  the allocated pointer.  nullptr if allocation failed.
     */
    void*
    getSegment (std::size_t& size)
    {
        if (m_used || size > m_size)
        {
            return NULL;
        }
        m_used = true;
        size = m_size;
        return m_page;
    }

    /**
     * Free an arena segment.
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
        if (!m_used || ptr != m_page || size != m_size)
        {
            return true;
        }
        m_used = false;
        return false;
    }

    /**
     * Release all segments held by this arena.  The buffer belongs to the
     * caller, so this function does nothing.
     */
    void
    releaseAll ()
    {
    }

private:
    void*       m_page;
    std::size_t m_size;
    bool        m_used;
};

/**
 * CachedArena is used to cache the segments released and see if they can be
 * reused in the future segment request.
 *
 * This class implements the interface of MemArena without explicitly
 * inheriting from it.  This is to avoid the overhead of virtual function
 * calls and allows inlining of the functions.
 *
 * @tparam  Arena
 *          the memory arena that does the actual memory allocation
 * @tparam  TreeType
 *          The type of the tree used to cache the released segments.
 *          The default is PtrRBTree.
 */
template<class Arena, class TreeType = PtrRBTree>
class CachedArena
{
public:
    /** The type of the tree used to cache the released segments. */
    typedef TreeType   PtrTreeType;
public:
    /**
     * Constructor
     *
     * @param   arena
     *          the memory arena that does the actual memory allocation
     */
    CachedArena (Arena& arena)
    : m_arena (arena),
      m_tree ()
    {
    }

    /**
     * Destructor.  The cached segments are returned to the underlying arena.
     */
    ~CachedArena ()
    {
        releaseAll ();
    }

    CachedArena (const CachedArena&) = delete;
    CachedArena& operator= (const CachedArena&) = delete;

    /**
     * Allocate an arena segment.
     *
     * It first checks if there is a cached segment that could satisfy the request.
     * If not, it calls the actual memory arena to allocate the segment.
     *
     * @param [in,out]  size
     *          the size of the page.  This value is updated upon successful
     *          request to indicate the actual size obtained.
     * @return  the allocated pointer.  nullptr is allocation failed.
     */
    void*
    getSegment (std::size_t& size)
    {
        void* seg = m_tree.remove(size);
        if (seg)
        {
            return seg;
        }
        return m_arena.getSegment(size);
    }

    /**
     * Allocate an arena segment that is not larger than a maximum size.
     *
     * Cached segments that are too large stay in the cache.
     *
     * @param [in,out]  size
     *          the size of the page, which is not larger than maxSize.  This
     *          value is updated upon successful request to indicate the
     *          actual size obtained.
     * @param   maxSize
     *          the maximum size of the segment.
     * @return  the allocated pointer.  nullptr if allocation failed.
     */
    void*
    getSegment (std::size_t& size, std::size_t maxSize)
    {
        std::size_t cachedSize = size;
        void* seg = m_tree.remove (cachedSize);
        if (seg)
        {
            if (cachedSize <= maxSize)
            {
                size = cachedSize;
                return seg;
            }
            // The smallest one that is large enough is too large.
            m_tree.add (seg, cachedSize);
        }
        return cookmem::getSegmentUpTo (m_arena, size, maxSize);
    }

    /**
     * Free an arena segment.
     *
     * The segment release is cached for the next get attempt that
     * can be satisfied.
     *
     * @param   ptr
     *          the pointer to be freed.
     * @param   size
     *          the size of the pointer.
     * @return  false.
     */
    bool
    freeSegment (void* ptr, std::size_t size)
    {
        m_tree.add (ptr, size);
        return false;
    }

    /**
     * Return all the cached segments to the underlying arena.  Segments
     * that a memory pool is still using are not affected.
     */
    void
    releaseAll ()
    {
        for (;;)
        {
            std::size_t size = 0;
            void* seg = m_tree.remove (size);
            if (seg == nullptr)
            {
                break;
            }
            m_arena.freeSegment (seg, size);
        }
    }

private:
    Arena&      m_arena;
    PtrTreeType m_tree;
};


}   // namespace cookmem

#endif  // COOK_MEM_ARENA_H
