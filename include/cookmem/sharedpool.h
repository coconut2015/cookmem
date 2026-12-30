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
#ifndef COOK_MEM_SHAREDPOOL_H
#define COOK_MEM_SHAREDPOOL_H

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <mutex>
#include <new>
#include <thread>
#include <type_traits>

#include "arena.h"
#include "config.h"
#include "exception.h"
#include "logger.h"
#include "pool.h"
#include "rbtree.h"

// This header is in cookmem_mt.h but not in cookmem.h, so that programs that do not share
// memory between threads do not need the C++ thread library.

namespace cookmem
{

/// @cond INTERNAL
/** Internal use.  The lock for an arena that is thread-safe, which does nothing. */
struct NoMutex
{
    void
    lock () { }

    void
    unlock () { }
};

/**
 * Internal use.  Counts the segments of all regions of a SharedMemPool, and
 * applies the footprint limit to them together.  It has a lock for the arena,
 * unless the arena has the flag ARENA_THREAD_SAFE.
 */
template<class Arena>
class FootprintArena
{
    typedef typename std::conditional<(ArenaTraits<Arena>::flags & ARENA_THREAD_SAFE) != 0,
                                      NoMutex, std::mutex>::type    Mutex;
    typedef std::lock_guard<Mutex>  Lock;

public:
    explicit FootprintArena (Arena& arena)
    : m_arena (arena),
      m_mutex (),
      m_limit (0),
      m_reserved (0),
      m_footprint (0),
      m_maxFootprint (0)
    {
    }

    void*
    getSegment (std::size_t& size)
    {
        // Reserve the size before asking the arena, so that threads that do this
        // at the same time cannot exceed the limit together.
        const std::size_t requestedSize = size;
        if (!reserve (requestedSize))
        {
            return nullptr;
        }
        std::size_t segSize = requestedSize;
        void* ptr;
        {
            Lock lock (m_mutex);
            ptr = m_arena.getSegment (segSize);
        }
        if (ptr == nullptr)
        {
            unreserve (requestedSize);
            return nullptr;
        }
        // The arena can return a larger segment.
        if (segSize > requestedSize &&
            !reserve (segSize - requestedSize))
        {
            {
                Lock lock (m_mutex);
                m_arena.freeSegment (ptr, segSize);
            }
            unreserve (requestedSize);
            return nullptr;
        }
        addFootprint (segSize);
        size = segSize;
        return ptr;
    }

    bool
    freeSegment (void* ptr, std::size_t size)
    {
        m_footprint.fetch_sub (size, std::memory_order_relaxed);
        bool error;
        {
            Lock lock (m_mutex);
            error = m_arena.freeSegment (ptr, size);
        }
        unreserve (size);
        return error;
    }

    void*
    resizeSegment (void* ptr, std::size_t oldSize, std::size_t newSize)
    {
        if (!reserve (newSize - oldSize))
        {
            return nullptr;
        }
        void* newPtr;
        {
            Lock lock (m_mutex);
            newPtr = m_arena.resizeSegment (ptr, oldSize, newSize);
        }
        if (newPtr == nullptr)
        {
            unreserve (newSize - oldSize);
            return nullptr;
        }
        addFootprint (newSize - oldSize);
        return newPtr;
    }

    void
    releaseAll ()
    {
        Lock lock (m_mutex);
        m_arena.releaseAll ();
    }

    void
    setLimit (std::size_t limit) { m_limit.store (limit, std::memory_order_relaxed); }

    std::size_t
    getLimit () const { return m_limit.load (std::memory_order_relaxed); }

    std::size_t
    getFootprint () const { return m_footprint.load (std::memory_order_relaxed); }

    std::size_t
    getMaxFootprint () const
    {
        // Another thread may have only updated the footprint so far.
        const std::size_t footprint = getFootprint ();
        const std::size_t maxFootprint = m_maxFootprint.load (std::memory_order_relaxed);
        return footprint > maxFootprint ? footprint : maxFootprint;
    }

private:
    bool
    reserve (std::size_t size)
    {
        const std::size_t limit = getLimit ();
        std::size_t reserved = m_reserved.load (std::memory_order_relaxed);
        do
        {
            if (limit != 0 &&
                (reserved >= limit || size > limit - reserved))
            {
                return false;
            }
        }
        while (!m_reserved.compare_exchange_weak (reserved, reserved + size, std::memory_order_relaxed));
        return true;
    }

    void
    unreserve (std::size_t size) { m_reserved.fetch_sub (size, std::memory_order_relaxed); }

    void
    addFootprint (std::size_t size)
    {
        const std::size_t footprint = m_footprint.fetch_add (size, std::memory_order_relaxed) + size;
        std::size_t maxFootprint = m_maxFootprint.load (std::memory_order_relaxed);
        while (footprint > maxFootprint &&
               !m_maxFootprint.compare_exchange_weak (maxFootprint, footprint, std::memory_order_relaxed))
        {
        }
    }

    Arena&                      m_arena;
    Mutex                       m_mutex;
    std::atomic<std::size_t>    m_limit;
    // The footprint, and the sizes that threads are asking the arena for.
    std::atomic<std::size_t>    m_reserved;
    std::atomic<std::size_t>    m_footprint;
    std::atomic<std::size_t>    m_maxFootprint;
};

/** Internal use. */
template<class Arena>
struct ArenaTraits<FootprintArena<Arena>>
{
    /** A combination of ArenaFlags. */
    static const unsigned int flags = ArenaTraits<Arena>::flags;
};

/**
 * Internal use.  The size word of a chunk.  A thread that does not have the lock of
 * the region can read it, or mark the chunk as freed, while the thread with the
 * lock looks at the flags of the neighbors of its chunk.
 *
 * The accesses are relaxed, so they cost the same as those of a normal integer.
 * What other threads need to see is ordered by the lock and the list of freed
 * memory.
 */
class SharedSizeField
{
public:
    operator std::size_t () const { return m_value.load (std::memory_order_relaxed); }

    SharedSizeField&
    operator= (std::size_t value)
    {
        m_value.store (value, std::memory_order_relaxed);
        return *this;
    }

    // Only used with the lock of the region, on chunks that nobody else uses.
    SharedSizeField&
    operator|= (std::size_t value) { return *this = (*this | value); }

    SharedSizeField&
    operator&= (std::size_t value) { return *this = (*this & value); }

    /** Set bits and return the value before. */
    std::size_t
    fetchOr (std::size_t value) { return m_value.fetch_or (value, std::memory_order_relaxed); }

private:
    std::atomic<std::size_t>    m_value;
};

// The nodes of the trees for free chunks have a normal integer at this place.  No
// other thread uses the size of a free chunk.
static_assert (sizeof (SharedSizeField) == sizeof (std::size_t) &&
               alignof (SharedSizeField) == alignof (std::size_t),
               "The atomic size must have the layout of a normal one.");

/**
 * Internal use.  The chunk header of a SharedMemPool, which stores the region
 * that a chunk in use belongs to.
 *
 * On 64-bit platforms, no chunk needs the upper 16 bits of its size, so the region
 * is stored there.  This header is not larger than ChunkHeader.
 */
template<bool Is64Bit = (sizeof (std::size_t) >= 8)>
struct SharedChunkHeader
{
    /** Set when a thread freed the chunk without the lock of the region. */
    static const std::size_t    BIT_FREED = 4;
    static const unsigned int   OWNER_SHIFT = sizeof (std::size_t) * 8 - 16;
    static const std::size_t    SIZE_MASK = (static_cast<std::size_t> (1) << OWNER_SHIFT) - 1;
    static const std::size_t    USED_MASK = 1 | BIT_FREED;

    std::size_t     m_prevFootSize;
    SharedSizeField m_size;

    void
    setOwner (unsigned int owner) { m_size |= static_cast<std::size_t> (owner) << OWNER_SHIFT; }

    unsigned int
    getOwner () const { return static_cast<unsigned int> (m_size >> OWNER_SHIFT); }

    /** @return false if the chunk was already freed. */
    bool
    markFreed () { return (m_size.fetchOr (BIT_FREED) & USED_MASK) == 1; }
};

/**
 * Internal use.  On 32-bit platforms, the size has no unused bits, so the header
 * has a field for the region.  It is larger by the allocation alignment.
 */
template<>
struct SharedChunkHeader<false>
{
    static const std::size_t    BIT_FREED = 4;
    static const std::size_t    SIZE_MASK = ~static_cast<std::size_t> (0);
    static const std::size_t    USED_MASK = 1 | BIT_FREED;

    std::size_t     m_prevFootSize;
    SharedSizeField m_size;
    std::size_t     m_owner;
    std::size_t     m_reserved;

    void
    setOwner (unsigned int owner) { m_owner = owner; }

    unsigned int
    getOwner () const { return static_cast<unsigned int> (m_owner); }

    bool
    markFreed () { return (m_size.fetchOr (BIT_FREED) & USED_MASK) == 1; }
};

/**
 * Internal use.  The lock of a region.  Most users only try to lock it.
 *
 * All operations are sequentially consistent, which std::mutex does not promise.
 * Region::unlock () relies on it.
 */
class SharedLock
{
public:
    SharedLock ()
    : m_locked (false)
    {
    }

    SharedLock (const SharedLock&) = delete;
    SharedLock& operator= (const SharedLock&) = delete;

    bool
    tryLock ()
    {
        // Reading it first avoids taking the cache line from the other thread.
        return !m_locked.load (std::memory_order_seq_cst) &&
               !m_locked.exchange (true, std::memory_order_seq_cst);
    }

    void
    lock ()
    {
        for (unsigned int i = 0; !tryLock (); ++i)
        {
            // A region is usually locked for less than a microsecond.  A visitor
            // function can take much longer.
            if (i < 1000)
            {
                std::this_thread::yield ();
            }
            else
            {
                std::this_thread::sleep_for (std::chrono::microseconds (100));
            }
        }
    }

    void
    unlock () { m_locked.store (false, std::memory_order_seq_cst); }

private:
    std::atomic<bool>   m_locked;
};

/// @endcond

/**
 * A memory pool that several threads can use at the same time.
 *
 * No memory belongs to a thread.  Memory allocated by one thread can be used,
 * resized and freed by any other, also after the first one exited.
 *
 * The memory is divided into regions.  Each region is a MemPool with a lock of its
 * own.  An allocation uses the region that the thread used last.  If that is
 * locked, a region is added, up to the limit given to the constructor.  After that,
 * any region that is not locked is used.  So threads rarely wait for each other,
 * and a pool that is used by one thread at a time has only one region.
 *
 * Memory is freed in the region that it came from.  If that is locked, the memory
 * is put on a list of the region without waiting, and the thread that has the lock
 * frees it.
 *
 * All functions can be called by several threads at the same time, except for the
 * constructor, the destructor, releaseAll () and releaseAllToSystem ().  As usual,
 * two threads must not use the same pointer without synchronization.
 *
 * Each region has its own logger, which is default-constructed.  Its functions are
 * called while the region is locked, so they must not use this pool.
 *
 * Most programs use it through a SharedMemContext.  If each thread can have its
 * own pool, use MemPool instead, which needs no locks.
 *
 * @tparam  Arena
 *          the memory arena.  If it does not have the flag ARENA_THREAD_SAFE, the
 *          pool locks it when it gets or frees a segment.  Then nothing else may
 *          use the arena at the same time.
 * @tparam  Logger
 *          the type of the loggers.
 * @tparam  TreeType
 *          the type of the tree for large free chunks.
 */
template<class Arena, class Logger = NoActionMemLogger, class TreeType = PtrRBTree, class T = void>
class SharedMemPool
{
    static_assert (ALLOCATION_ALIGNMENT >= 8,
                   "SharedChunkHeader needs three unused bits in chunk sizes.");

    typedef FootprintArena<Arena>   RegionArena;

public:
    /** The type of the pool of each region. */
    typedef MemPool<RegionArena, Logger, TreeType, T, SharedChunkHeader<>>  RegionPool;

    /** size type */
    typedef typename RegionPool::size_type        size_type;
    /** pointer difference type */
    typedef typename RegionPool::difference_type  difference_type;
    /** value type */
    typedef typename RegionPool::value_type       value_type;
    /** pointer type */
    typedef typename RegionPool::pointer          pointer;
    /** const pointer type */
    typedef typename RegionPool::const_pointer    const_pointer;

    /** The largest number of regions that a pool can be given. */
    static const unsigned int   MAX_REGIONS = 65535;
    /** The default number of regions for each hardware thread. */
    static const unsigned int   REGIONS_PER_CPU = 2;

    /**
     * Constructor.
     *
     * @param   arena
     *          the arena to obtain memory segments from.  It must outlive
     *          this pool.
     * @param   paddingSize
     *          the number of padding bytes (0 to MAX_PADDING_SIZE) added
     *          after each allocation to detect out-of-bounds writes.
     * @param   maxRegions
     *          the largest number of regions, 1 to MAX_REGIONS.  More regions
     *          allow more threads to work at the same time, but can hold more
     *          free memory.  0 chooses REGIONS_PER_CPU for each hardware thread.
     */
    explicit SharedMemPool (Arena& arena,
                            std::uint8_t paddingSize = DEFAULT_PADDING_SIZE,
                            unsigned int maxRegions = 0)
    : m_regionArena (arena),
      m_paddingSize (paddingSize),
      m_checkLogger (),
      m_checkPool (m_regionArena, m_checkLogger, paddingSize),
      m_addLock (),
      m_numRegions (0),
      m_maxRegions (chooseMaxRegions (maxRegions)),
      m_regions (new std::atomic<Region*>[m_maxRegions])
    {
        for (unsigned int i = 0; i < m_maxRegions; ++i)
        {
            m_regions[i].store (nullptr, std::memory_order_relaxed);
        }
    }

    SharedMemPool (const SharedMemPool&) = delete;
    SharedMemPool& operator= (const SharedMemPool&) = delete;

    /**
     * Destructor.  It releases all memory.  No other thread may use the pool
     * anymore.
     */
    ~SharedMemPool ()
    {
        forEachRegion ([] (Region& region) { delete &region; });
    }

    /**
     * Allocate memory from the memory pool.
     *
     * @param   size
     *          memory request size.
     * @return  the memory region that is at least the request size.
     *          nullptr if the request cannot be satisfied.
     */
    T*
    allocate (size_type size) { return allocateAligned (size, ALLOCATION_ALIGNMENT); }

    /**
     * Allocate memory with an alignment larger than ALLOCATION_ALIGNMENT.  See
     * MemPool::allocateAligned ().
     *
     * @param   size
     *          memory request size.
     * @param   alignment
     *          the alignment of the returned pointer, a power of 2.
     * @return  the memory region, or nullptr if the alignment is not a power of
     *          2, or if the request cannot be satisfied.
     */
    T*
    allocateAligned (size_type size, size_type alignment)
    {
        T* ptr;
        {
            RegionLock lock (lockAnyRegion ());
            if (lock.region == nullptr)
            {
                return nullptr;
            }
            ptr = lock.region->pool.allocateAligned (size, alignment);
        }
        if (ptr == nullptr &&
            alignment != 0 && (alignment & (alignment - 1)) == 0)
        {
            ptr = allocateFromAll (size, alignment);
        }
        return ptr;
    }

    /**
     * Allocate n items of certain size.  The memory allocated is zeroed.
     *
     * @param   num
     *          number of elements
     * @param   size
     *          element size
     * @return  memory allocated.  nullptr if num * size overflows, or if the
     *          request cannot be satisfied.
     */
    T*
    callocate (size_type num, size_type size)
    {
        if (num != 0 && size > ~static_cast<size_type> (0) / num)
        {
            return nullptr;
        }
        T* ptr = allocate (num * size);
        if (ptr != nullptr)
        {
            std::memset (ptr, 0, num * size);
        }
        return ptr;
    }

    /**
     * Change the size of allocated memory.  See MemPool::reallocate ().
     *
     * @param   ptr
     *          the current memory pointer.
     * @param   size
     *          the new size
     * @return  the reallocated pointer.  If the new size cannot be
     *          satisfied, a nullptr is returned and the old pointer
     *          remains valid.
     */
    T*
    reallocate (T* ptr, size_type size)
    {
        if (ptr == nullptr)
        {
            return allocate (size);
        }
        size_type oldSize;
        {
            RegionLock lock (lockRegionOf (ptr));
            T* newPtr = lock.region->pool.reallocate (ptr, size);
            if (newPtr != nullptr)
            {
                return newPtr;
            }
            oldSize = lock.region->pool.getUserSize (ptr);
        }
        // The region is full.  Another one may have room.
        T* newPtr = allocate (size);
        if (newPtr != nullptr)
        {
            std::memcpy (newPtr, ptr, oldSize < size ? oldSize : size);
            deallocate (ptr);
            return newPtr;
        }
        // Before it failed, the allocation released the empty segments of all
        // regions.  Growing the segment needs less memory than a copy, so it may be
        // possible now.
        RegionLock lock (lockRegionOf (ptr));
        return lock.region->pool.reallocate (ptr, size);
    }

    /**
     * Resize memory without moving it.  See MemPool::resizeInPlace ().
     *
     * @param   ptr
     *          the current memory pointer.
     * @param   size
     *          the new size
     * @return  true if the memory now has the new size at the same address.
     *          false if it could not be resized in place, or if ptr is nullptr;
     *          the memory is then unchanged.
     */
    bool
    resizeInPlace (T* ptr, size_type size)
    {
        if (ptr == nullptr)
        {
            return false;
        }
        RegionLock lock (lockRegionOf (ptr));
        return lock.region->pool.resizeInPlace (ptr, size);
    }

    /**
     * Free memory allocated by this pool.  It does not wait if another thread
     * uses the region of the memory.
     *
     * Errors are detected as by MemPool::deallocate ().
     *
     * @param   ptr
     *          a piece of memory to be freed.  Nothing is done if it is nullptr.
     * @param   size
     *          not needed.
     */
    void
    deallocate (T* ptr, size_type size = 0)
    {
        (void) size;
        if (ptr == nullptr)
        {
            return;
        }
        Region* region = getRegion (RegionPool::getOwner (ptr));
        if (region == nullptr)
        {
            reportBadPointer (ptr);
        }
        if (region->lock.tryLock ())
        {
            RegionLock lock (region);
            region->pool.deallocate (ptr);
            return;
        }

        try
        {
            m_checkPool.markFreed (ptr);
        }
        catch (const Exception& e)
        {
            reportError (*region, ptr, e);
        }
        region->push (ptr);
    }

    /**
     * Gets the allocated size for a pointer.  See MemPool::getUserSize ().
     *
     * @param   ptr
     *          A pointer.
     * @return  the allocation size.  0 if the pointer is nullptr.
     */
    size_type
    getUserSize (T* ptr) { return m_checkPool.getUserSize (ptr); }

    /**
     * Release all the memory segments.  Every pointer allocated from this pool
     * becomes invalid.
     *
     * No other thread may use the pool during the call, since the memory that it
     * allocates could be released before it gets the pointer.
     */
    void
    releaseAll ()
    {
        AllRegionsLock lock (*this);
        forEachRegion ([] (Region& region)
        {
            region.freedList.store (nullptr, std::memory_order_relaxed);
            region.pool.releaseAll ();
        });
    }

    /**
     * Release all the memory segments, then the segments cached by the arena, so
     * that the memory is returned to the system.
     *
     * No other thread may use the pool during the call.
     */
    void
    releaseAllToSystem ()
    {
        releaseAll ();
        m_regionArena.releaseAll ();
    }

    /** Release the segments that are entirely free. */
    void
    releaseEmptySegments ()
    {
        forEachRegion ([] (Region& region)
        {
            region.lock.lock ();
            RegionLock lock (&region);
            region.collect ();
            region.pool.releaseEmptySegments ();
        });
    }

    /** Validate the internal memory structures of all regions. */
    void
    validate ()
    {
        AllRegionsLock lock (*this);
        forEachRegion ([] (Region& region)
        {
            region.collect ();
            region.pool.validate ();
        });
    }

    /**
     * Check if a pointer is within the address space of segments owned by this
     * pool.  See MemPool::contains ().
     *
     * @param   ptr
     *          memory pointer
     * @param   checkUsed
     *          check the pointer if it is used.
     * @return  whether the memory address is in the space of segments.
     *          If checkUsed is true, the result is true only if the pointer
     *          is also marked as used.
     */
    bool
    contains (T* ptr, bool checkUsed = false)
    {
        bool result = false;
        forEachRegion ([&] (Region& region)
        {
            region.lock.lock ();
            RegionLock lock (&region);
            region.collect ();
            result = result || region.pool.contains (ptr, checkUsed);
        });
        return result;
    }

    /**
     * Call a visitor function for every allocation that has not been freed.  See
     * MemPool::forEachAllocation ().
     *
     * Other threads can use the pool during the call, but only deallocate () does
     * not wait.  Memory that they free then can still be visited.
     *
     * @param   visitor
     *          called as visitor (ptr, size) for each allocation.  It must not
     *          use this pool.  It must not read the memory either, unless no
     *          other thread writes or frees it during the call.
     * @return  the number of allocations visited.
     */
    template<class Visitor>
    size_type
    forEachAllocation (Visitor visitor)
    {
        AllRegionsLock lock (*this);
        size_type count = 0;
        forEachRegion ([&] (Region& region)
        {
            region.collect ();
            count += region.pool.template forEachAllocation<Visitor&> (visitor);
        });
        return count;
    }

    /**
     * Call a visitor function for the logger of each region, for example to add up
     * the statistics of a StatsLogger.
     *
     * Other threads can use the pool during the call, but only deallocate () does
     * not wait.
     *
     * @param   visitor
     *          called as visitor (logger) for each logger.  It must not use
     *          this pool.
     */
    template<class Visitor>
    void
    forEachLogger (Visitor visitor)
    {
        AllRegionsLock lock (*this);
        forEachRegion ([&] (Region& region)
        {
            region.collect ();
            visitor (region.logger);
        });
    }

    /**
     * Set the maximum memory footprint limit of all regions together.
     * Allocations that would need new memory segments beyond this limit fail and
     * return nullptr.
     *
     * @param   footprintLimit
     *          the maximum total size of the memory segments in bytes.
     *          0 means no limit.
     */
    void
    setFootprintLimit (size_type footprintLimit) { m_regionArena.setLimit (footprintLimit); }

    /** Get the memory footprint limit.  0 means no limit. */
    size_type
    getFootprintLimit () const { return m_regionArena.getLimit (); }

    /** Get the total size of the memory segments. */
    size_type
    getFootprint () const { return m_regionArena.getFootprint (); }

    /** Get the largest footprint so far. */
    size_type
    getMaxFootprint () const { return m_regionArena.getMaxFootprint (); }

    /** Get the number of padding bytes checked after each allocation. */
    std::uint8_t
    getPaddingSize () const { return m_paddingSize; }

    /** Get the number of regions so far. */
    unsigned int
    getNumRegions () const { return m_numRegions.load (std::memory_order_acquire); }

    /** Get the largest number of regions that this pool can have. */
    unsigned int
    getMaxRegions () const { return m_maxRegions; }

private:
    /** At least the size of a cache line, or of two that are fetched together. */
    static const size_type  CACHE_LINE = 128;

    /** A part of the memory with its own lock. */
    struct Region
    {
        // Other threads use these while a thread works in the region, so they are
        // in a cache line of their own.
        char                padding1[CACHE_LINE];
        SharedLock          lock;
        /** Freed memory that is not back in the pool yet. */
        std::atomic<void*>  freedList;
        char                padding2[CACHE_LINE];

        Logger              logger;
        RegionPool          pool;

        Region (RegionArena& arena, std::uint8_t paddingSize, unsigned int owner)
        : padding1 (),
          lock (),
          freedList (nullptr),
          padding2 (),
          logger (),
          pool (arena, logger, paddingSize, owner)
        {
        }

        /** Free the memory on the list.  The region must be locked. */
        void
        collect ()
        {
            if (freedList.load (std::memory_order_relaxed) == nullptr)
            {
                return;
            }
            // Sequentially consistent, so that unlock () cannot see this nullptr
            // instead of memory that was added to the list later.
            void* ptr = freedList.exchange (nullptr, std::memory_order_seq_cst);
            while (ptr != nullptr)
            {
                void* next = *static_cast<void**> (ptr);
                pool.deallocateMarked (static_cast<T*> (ptr));
                ptr = next;
            }
        }

        /** Put marked memory on the list.  This does not need the lock. */
        void
        push (T* ptr)
        {
            void* first = freedList.load (std::memory_order_relaxed);
            do
            {
                *static_cast<void**> (static_cast<void*> (ptr)) = first;
            }
            while (!freedList.compare_exchange_weak (first, ptr, std::memory_order_seq_cst, std::memory_order_relaxed));

            // The thread that had the lock may have looked at the list before.
            if (lock.tryLock ())
            {
                unlock ();
            }
        }

        /**
         * Unlock the region.  No memory stays on the list: this looks at the list
         * after unlocking, and push () tries to lock after adding to the list.  So
         * one of the two threads sees what the other did.
         */
        void
        unlock ()
        {
            do
            {
                collect ();
                lock.unlock ();
            }
            while (freedList.load (std::memory_order_seq_cst) != nullptr &&
                   lock.tryLock ());
        }
    };

    /** Unlocks a region, which is already locked, at the end of a scope. */
    struct RegionLock
    {
        Region* region;

        explicit RegionLock (Region* lockedRegion)
        : region (lockedRegion)
        {
        }

        ~RegionLock ()
        {
            if (region != nullptr)
            {
                region->unlock ();
            }
        }

        RegionLock (const RegionLock&) = delete;
        RegionLock& operator= (const RegionLock&) = delete;
    };

    /**
     * Locks all regions, and prevents new ones.  Every other function locks only
     * one region at a time, so this cannot deadlock.
     */
    struct AllRegionsLock
    {
        explicit AllRegionsLock (SharedMemPool& pool)
        : m_pool (pool)
        {
            m_pool.m_addLock.lock ();
            m_pool.forEachRegion ([] (Region& region) { region.lock.lock (); });
        }

        ~AllRegionsLock ()
        {
            m_pool.forEachRegion ([] (Region& region) { region.unlock (); });
            m_pool.m_addLock.unlock ();
        }

        AllRegionsLock (const AllRegionsLock&) = delete;
        AllRegionsLock& operator= (const AllRegionsLock&) = delete;

    private:
        SharedMemPool&  m_pool;
    };

    static unsigned int
    chooseMaxRegions (unsigned int maxRegions)
    {
        if (maxRegions == 0)
        {
            // This is 0 if the number is not known.
            const unsigned int numCpus = std::thread::hardware_concurrency ();
            maxRegions = (numCpus == 0 ? 16 : numCpus) * REGIONS_PER_CPU;
        }
        return maxRegions < MAX_REGIONS ? maxRegions : +MAX_REGIONS;
    }

    /** What a thread remembers for all pools of this type.  It is only a hint. */
    struct ThreadHint
    {
        /** The index of the region that the thread used last. */
        unsigned int    lastRegion;
        /** The state of the random numbers.  0 if it is not initialized. */
        std::uint32_t   random;

        /** Get a random number (xorshift). */
        std::uint32_t
        getRandom ()
        {
            if (random == 0)
            {
                // The address differs between threads.
                random = static_cast<std::uint32_t> (reinterpret_cast<std::uintptr_t> (this) >> 4) | 1;
            }
            random ^= random << 13;
            random ^= random >> 17;
            random ^= random << 5;
            return random;
        }
    };

    static ThreadHint&
    getThreadHint ()
    {
        static thread_local ThreadHint hint = { 0, 0 };
        return hint;
    }

    /**
     * Get the region that is stored in a chunk.  A region is stored as its index
     * plus one, so that 0 is not a region.
     *
     * @param   owner
     *          the number in the chunk, which can be any number.
     * @return  the region, or nullptr if there is none.
     */
    Region*
    getRegion (unsigned int owner) const
    {
        return (owner == 0 || owner > m_maxRegions) ? nullptr : m_regions[owner - 1].load (std::memory_order_acquire);
    }

    template<class Function>
    void
    forEachRegion (Function function)
    {
        const unsigned int count = getNumRegions ();
        for (unsigned int i = 0; i < count; ++i)
        {
            function (*m_regions[i].load (std::memory_order_acquire));
        }
    }

    /**
     * Lock a region for an allocation.
     *
     * If another thread has the lock of the region that this thread used last, both
     * would keep disturbing each other there.  So this thread gets a new region.
     * Moving to an existing one would only disturb the thread that uses that one.
     *
     * @return  the locked region, or nullptr if there is no memory for the first
     *          one.
     */
    Region*
    lockAnyRegion ()
    {
        ThreadHint& hint = getThreadHint ();
        unsigned int& last = hint.lastRegion;
        unsigned int count;
        do
        {
            count = getNumRegions ();
            if (count != 0)
            {
                last %= count;
                Region* region = tryLockRegion (last);
                if (region != nullptr)
                {
                    return region;
                }
            }
            // If a region is added, this is its index.
            last = count;
        }
        while (addRegion (count));

        if (count == 0)
        {
            return nullptr;
        }
        // There are no more regions, so use any that is not locked.  The first one
        // is random, since threads that go to the next one would follow each other.
        last = hint.getRandom () % count;
        for (unsigned int i = 0; i < count; ++i)
        {
            Region* region = tryLockRegion (last);
            if (region != nullptr)
            {
                return region;
            }
            last = (last + 1) % count;
        }
        Region* region = m_regions[last].load (std::memory_order_acquire);
        region->lock.lock ();
        region->collect ();
        return region;
    }

    /** Lock a region if it is not locked.  Otherwise, return nullptr. */
    Region*
    tryLockRegion (unsigned int index)
    {
        Region* region = m_regions[index].load (std::memory_order_acquire);
        if (!region->lock.tryLock ())
        {
            return nullptr;
        }
        region->collect ();
        return region;
    }

    /**
     * Add a region.
     *
     * @param   count
     *          the number of regions that the caller saw.
     * @return  true if there are more regions now, also if another thread added
     *          one.  false if there are too many, or no memory for it.
     */
    bool
    addRegion (unsigned int count)
    {
        if (count >= m_maxRegions)
        {
            return false;
        }
        std::lock_guard<SharedLock> lock (m_addLock);
        if (count == getNumRegions ())
        {
            Region* region = new (std::nothrow) Region (m_regionArena, m_paddingSize, count + 1);
            if (region == nullptr)
            {
                return false;
            }
            m_regions[count].store (region, std::memory_order_release);
            m_numRegions.store (count + 1, std::memory_order_release);
        }
        return true;
    }

    /**
     * Try an allocation that failed again, after releasing the free segments of all
     * regions, and with the free memory of each region.
     */
    T*
    allocateFromAll (size_type size, size_type alignment)
    {
        releaseEmptySegments ();
        T* ptr = nullptr;
        forEachRegion ([&] (Region& region)
        {
            if (ptr == nullptr)
            {
                region.lock.lock ();
                RegionLock lock (&region);
                ptr = region.pool.allocateAligned (size, alignment);
            }
        });
        return ptr;
    }

    /** Wait for the region of memory in use, and lock it. */
    Region*
    lockRegionOf (T* ptr)
    {
        Region* region = getRegion (RegionPool::getOwner (ptr));
        if (region == nullptr)
        {
            reportBadPointer (ptr);
        }
        region->lock.lock ();
        return region;
    }

    /** Report memory without a region.  Freed memory usually has none. */
    void
    reportBadPointer (T* ptr)
    {
        // The size of freed memory is 0.
        const bool isFreed = m_checkPool.getUserSize (ptr) == 0;
        const Exception error (isFreed ? MEM_ERROR_DOUBLE_FREE : MEM_ERROR_GENERAL,
                               isFreed ? "potentially freeing an unused pointer" : "the pointer is from another pool",
                               __FILE__, __LINE__);
        Region* region = getRegion (1);
        if (region == nullptr)
        {
            throw error;
        }
        reportError (*region, ptr, error);
    }

    /** Report an error to the logger of a region, and throw it. */
    static void
    reportError (Region& region, T* ptr, const Exception& error)
    {
        region.lock.lock ();
        RegionLock lock (&region);
        region.pool.reportError (ptr, error.getError (), error.getMessage (), error.getFile (), error.getLine ());
    }

    RegionArena                 m_regionArena;
    const std::uint8_t          m_paddingSize;
    Logger                      m_checkLogger;
    /** Never allocates.  It checks memory without the lock of its region. */
    RegionPool                  m_checkPool;
    /** The lock for adding regions. */
    SharedLock                  m_addLock;
    std::atomic<unsigned int>   m_numRegions;
    const unsigned int          m_maxRegions;
    std::unique_ptr<std::atomic<Region*>[]> m_regions;
};

}   // namespace cookmem

#endif  // COOK_MEM_SHAREDPOOL_H
