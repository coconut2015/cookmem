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

#include "config.h"
#include "rbtree.h"

namespace cookmem
{

/**
 * An arena is used to obtain memory segments.
 *
 * This class here is merely to define the interface needed to implement a MemArena.
 *
 * getSegment (), freeSegment () and resizeSegment () (see ARENA_RESIZE) must not
 * throw exceptions.  The memory pool does not handle exceptions from them, so an
 * exception can leak memory or damage the pool.  If getSegment () or
 * resizeSegment () fails, it returns nullptr instead.
 *
 * The functions, including releaseAll (), must not use the memory context that calls them,
 * also not indirectly.  This includes new, delete, malloc () and free () if the program
 * replaces them with this context.
 */
class MemArena
{
public:
    virtual ~MemArena() {}

    /**
     * Allocate an arena segment.
     *
     * @param [in,out]  size
     *          the size of the segment.  This value is updated upon successful
     *          request to indicate the actual size obtained.
     * @return  the allocated pointer.  nullptr if allocation failed.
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

/**
 * Features of an arena beyond the functions of MemArena.  They are bit flags
 * for ArenaTraits::flags.
 */
enum ArenaFlags
{
    /** Only the functions of MemArena. */
    ARENA_DEFAULT = 0,
    /**
     * The arena can enlarge a segment without copying it.  It has the function
     *
     *     void* resizeSegment (void* ptr, std::size_t oldSize, std::size_t newSize);
     *
     * ptr and oldSize are a segment in use and its size, and newSize is larger.
     * The function returns the address of the segment with the new size, which
     * can be a different one.  The content is kept, and the old address is no
     * longer valid if it is different.  If the arena cannot do this, the
     * function returns nullptr, and the segment is unchanged.  The segment is
     * later freed with exactly the new size.
     */
    ARENA_RESIZE = 1,
    /**
     * Several threads can call getSegment (), freeSegment () and
     * resizeSegment () at the same time.  Without this, a GeneralMemContext
     * locks the arena.
     */
    ARENA_THREAD_SAFE = 2
};

/**
 * The features of an arena type.  Without a specialization, an arena only
 * needs the functions of MemArena.
 *
 * The flags are not inherited: a class that is derived from an arena starts
 * without any, since it may replace functions of its base class.  If it does
 * not change how segments are obtained and freed, it can use the same flags.
 * With those of MmapArena or MallocArena, it must also be thread-safe:
 *
 *     template<>
 *     struct cookmem::ArenaTraits<MyArena> : cookmem::ArenaTraits<cookmem::MmapArena>
 *     {
 *     };
 *
 * The specialization must come before the first memory context that uses the
 * arena.
 *
 * @tparam  Arena
 *          the memory arena.
 */
template<class Arena>
struct ArenaTraits
{
    /** A combination of ArenaFlags. */
    static const unsigned int flags = ARENA_DEFAULT;
};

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
     *          the size of the segment.  This value is updated upon successful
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
 * When no cached segment is large enough for a request, it returns the
 * smallest cached segments to the underlying arena as needed, so that the
 * segments in use and in the cache are together at most about twice as large as
 * the segments that were in use at any one time.  setMaxCachedSize () sets a
 * fixed limit for the cached segments instead.
 *
 * Cached segments do not count toward the footprint limit of a memory context,
 * and a cached segment that is too large can make an allocation fail.  For a
 * context with a footprint limit, prefer an arena without a cache, such as
 * MmapArena.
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
      m_tree (),
      m_cachedSize (0),
      m_usedSize (0),
      m_peakUsedSize (0),
      m_maxCachedSize (0)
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
     * Set the maximum total size of the cached segments.  Segments in use do
     * not count.
     *
     * The limit replaces the automatic one, which depends on the size in use.
     * If the cache is larger, the smallest cached segments are returned to the
     * underlying arena, now and each time a segment is freed.  With a very
     * large limit, the cache can keep growing if the requested sizes do.
     *
     * Memory contexts that share this arena also share the limit.
     *
     * @param   maxCachedSize
     *          the maximum total size in bytes.  0, the default, uses the
     *          automatic limit.
     */
    void
    setMaxCachedSize (std::size_t maxCachedSize)
    {
        m_maxCachedSize = maxCachedSize;
        if (maxCachedSize != 0)
        {
            releaseExcess ();
        }
    }

    /**
     * Get the maximum total size of the cached segments.
     *
     * @return  the maximum total size in bytes.  0 if the limit is automatic.
     */
    std::size_t
    getMaxCachedSize () const
    {
        return m_maxCachedSize;
    }

    /**
     * Get the total size of the segments that are in the cache now.  Segments
     * in use do not count.
     *
     * @return  the total size in bytes.
     */
    std::size_t
    getCachedSize () const
    {
        return m_cachedSize;
    }

    /**
     * Allocate an arena segment.
     *
     * It first checks if there is a cached segment that could satisfy the request.
     * If not, it calls the actual memory arena to allocate the segment.  It
     * can return cached segments to that arena first, to limit the cache.  If
     * that arena cannot provide the segment, the cached segments are returned
     * to it, smallest first, until it can.
     *
     * @param [in,out]  size
     *          the size of the segment.  This value is updated upon successful
     *          request to indicate the actual size obtained.
     * @return  the allocated pointer.  nullptr if allocation failed.
     */
    void*
    getSegment (std::size_t& size)
    {
        void* seg = m_tree.remove(size);
        if (seg)
        {
            m_cachedSize -= size;
        }
        else
        {
            limitCache (size);
            const std::size_t requestSize = size;
            seg = m_arena.getSegment(size);
            // The cached segments may take up the memory that is needed.
            while (seg == nullptr &&
                   releaseSmallest ())
            {
                // An arena can change the size even if it fails.
                size = requestSize;
                seg = m_arena.getSegment(size);
            }
            if (seg == nullptr)
            {
                return nullptr;
            }
        }
        m_usedSize += size;
        if (m_usedSize > m_peakUsedSize)
        {
            m_peakUsedSize = m_usedSize;
        }
        return seg;
    }

    /**
     * Free an arena segment.
     *
     * The segment release is cached for the next get attempt that
     * can be satisfied.  If a limit is set with setMaxCachedSize (), segments
     * over the limit are returned to the underlying arena.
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
        m_usedSize -= size;
        if (m_maxCachedSize != 0 && size > m_maxCachedSize)
        {
            // Caching it would only push out all of the other segments.
            m_arena.freeSegment (ptr, size);
            return false;
        }
        m_tree.add (ptr, size);
        m_cachedSize += size;
        if (m_maxCachedSize != 0)
        {
            releaseExcess ();
        }
        return false;
    }

    /**
     * Enlarge a segment in use without copying it, if the underlying arena can
     * (see ARENA_RESIZE).  If that arena fails to do so, the cached segments
     * are returned to it, smallest first, until it succeeds or the cache is
     * empty, as in getSegment ().
     *
     * @param   ptr
     *          the segment.
     * @param   oldSize
     *          the current size of the segment.
     * @param   newSize
     *          the new size of the segment, which must be larger.
     * @return  the segment, which can have a different address.  nullptr if it
     *          could not be resized; it is then unchanged.
     */
    void*
    resizeSegment (void* ptr, std::size_t oldSize, std::size_t newSize)
    {
        return resizeSegment (m_arena, ptr, oldSize, newSize, CanResize ());
    }

    /**
     * Return all the cached segments to the underlying arena.  Segments
     * that a memory pool is still using are not affected.
     */
    void
    releaseAll ()
    {
        while (releaseSmallest ())
        {
        }
    }

private:
    typedef std::integral_constant<bool, (ArenaTraits<Arena>::flags & ARENA_RESIZE) != 0> CanResize;

    void*
    resizeSegment (Arena&, void*, std::size_t, std::size_t, std::false_type)
    {
        return nullptr;
    }

    // A template, so that an explicit instantiation of the class does not need
    // resizeSegment () of an arena without it.
    template<class A>
    void*
    resizeSegment (A& arena, void* ptr, std::size_t oldSize, std::size_t newSize, std::true_type)
    {
        limitCache (newSize - oldSize);
        void* seg = arena.resizeSegment (ptr, oldSize, newSize);
        // The cached segments may take up the memory that is needed.
        while (seg == nullptr &&
               releaseSmallest ())
        {
            seg = arena.resizeSegment (ptr, oldSize, newSize);
        }
        if (seg != nullptr)
        {
            m_usedSize = m_usedSize - oldSize + newSize;
            if (m_usedSize > m_peakUsedSize)
            {
                m_peakUsedSize = m_usedSize;
            }
        }
        return seg;
    }

    /**
     * Return the smallest cached segment to the underlying arena.
     *
     * @return  false if there are no cached segments.
     */
    bool
    releaseSmallest ()
    {
        std::size_t size = 0;
        void* seg = m_tree.remove (size);
        if (seg == nullptr)
        {
            return false;
        }
        m_cachedSize -= size;
        m_arena.freeSegment (seg, size);
        return true;
    }

    /**
     * Return the smallest cached segments until the cache is within the
     * maximum size that was set.
     */
    void
    releaseExcess ()
    {
        while (m_cachedSize > m_maxCachedSize && releaseSmallest ())
        {
        }
    }

    /**
     * Make room for a new segment, unless a maximum cached size was set, which
     * the cache never exceeds.  Without a limit, requests that grow
     * slowly would never fit in a cached segment, and the cache would keep
     * all of the segments.
     *
     * @param   size
     *          the size of the new segment.
     */
    void
    limitCache (std::size_t size)
    {
        if (m_maxCachedSize != 0)
        {
            return;
        }
        const std::size_t usedSize = m_usedSize + size;
        if (usedSize < size)
        {
            // No arena can provide this much.
            return;
        }
        const std::size_t peakSize = (usedSize > m_peakUsedSize) ? usedSize : m_peakUsedSize;

        // The same as m_cachedSize + usedSize > 2 * peakSize, which can
        // overflow on 32-bit platforms.
        while (m_cachedSize > peakSize &&
               m_cachedSize - peakSize > peakSize - usedSize &&
               releaseSmallest ())
        {
        }
    }

    Arena&      m_arena;
    PtrTreeType m_tree;
    /** The total size of the cached segments. */
    std::size_t m_cachedSize;
    /** The total size of the segments in use. */
    std::size_t m_usedSize;
    /** The largest value of m_usedSize so far. */
    std::size_t m_peakUsedSize;
    /** The largest m_cachedSize that is allowed.  0 for the automatic limit. */
    std::size_t m_maxCachedSize;
};

/**
 * CachedArena can resize segments if the underlying arena can.
 */
template<class Arena, class TreeType>
struct ArenaTraits<CachedArena<Arena, TreeType> >
{
    /** A combination of ArenaFlags. */
    static const unsigned int flags = ArenaTraits<Arena>::flags & ARENA_RESIZE;
};

}   // namespace cookmem

#endif  // COOK_MEM_ARENA_H
