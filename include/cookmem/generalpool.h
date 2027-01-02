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
#ifndef COOK_MEM_GENERALPOOL_H
#define COOK_MEM_GENERALPOOL_H

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <new>
#include <thread>
#include <type_traits>

#ifdef _MSC_VER
#include <intrin.h>
#endif  // _MSC_VER

#include "arena.h"
#include "config.h"
#include "exception.h"
#include "footprintarena.h"
#include "forkhandler.h"
#include "logger.h"
#include "sharedlock.h"

// This header is in cookmem_mt.h but not in cookmem.h, so that programs that do not share
// memory between threads do not need the C++ thread library.

namespace cookmem
{

/// @cond INTERNAL
// Keeps rare work out of the functions that every call runs, which then need no stack
// frame.
#ifdef _MSC_VER
#define COOKMEM_NOINLINE __declspec (noinline)
#else   // _MSC_VER
#define COOKMEM_NOINLINE __attribute__ ((noinline))
#endif  // _MSC_VER

/**
 * Internal use.  The size classes of a GeneralMemPool.
 *
 * Up to 8 times the alignment, the classes are multiples of the alignment.  Then
 * there are 4 for each power of 2, so at most a fifth of a block is unused.
 */
class SizeClasses
{
public:
    /** The memory is divided into frames of 16 KB. */
    static const unsigned int   FRAME_SHIFT = 14;
    static const std::size_t    FRAME_SIZE = static_cast<std::size_t> (1) << FRAME_SHIFT;
    /** The largest size that has a class. */
    static const std::size_t    MAX_SIZE = 32768;
    /** The number of classes plus one, since class 0 is not used. */
    static const unsigned int   COUNT = sizeof (std::size_t) >= 8 ? 41 : 45;
    /** The largest number of blocks in a slab. */
    static const std::size_t    MAX_BLOCKS = FRAME_SIZE / ALLOCATION_ALIGNMENT;

    struct Info
    {
        std::uint32_t   size;
        /** The number of frames of a slab. */
        std::uint32_t   numFrames;
        std::uint32_t   numBlocks;
        /** 2^32 / size, rounded up, to divide by the size. */
        std::uint32_t   inverse;
        /** The number of blocks in the cache of a thread, at first and at most. */
        std::uint32_t   cacheCapacity;
        std::uint32_t   maxCacheCapacity;
    };

    SizeClasses ()
    {
        std::memset (m_infos, 0, sizeof (m_infos));
        std::size_t size = 0;
        unsigned int index = 0;
        for (unsigned int c = 1; c < COUNT; ++c)
        {
            size += c <= 8 ? +ALLOCATION_ALIGNMENT : ALLOCATION_ALIGNMENT << (1 + (c - 9) / 4);
            Info& info = m_infos[c];
            info.size = static_cast<std::uint32_t> (size);
            info.inverse = static_cast<std::uint32_t> (((static_cast<std::uint64_t> (1) << 32) + size - 1) / size);
            const std::size_t minBlocks = size <= 8192 ? 8 : 4;
            do
            {
                ++info.numFrames;
                info.numBlocks = static_cast<std::uint32_t> (info.numFrames * FRAME_SIZE / size);
            }
            while (info.numBlocks < minBlocks ||
                   (info.numFrames * FRAME_SIZE - info.numBlocks * size) * 16 > info.numFrames * FRAME_SIZE);
            info.cacheCapacity = static_cast<std::uint32_t> (size <= 512 ? 128 : size >= 8192 ? 8 : 65536 / size);
            info.maxCacheCapacity = static_cast<std::uint32_t> (size <= 128 ? 2048 : size <= 1024 ? 262144 / size :
                                                                size >= 8192 ? 16 : 131072 / size);
            for (; index < sizeof (m_table) && getIndexSize (index) <= size; ++index)
            {
                m_table[index] = static_cast<std::uint8_t> (c);
            }
        }
    }

    /** Get the class for a size of up to MAX_SIZE. */
    unsigned int
    getClass (std::size_t size) const { return m_table[getIndex (size)]; }

    const Info&
    operator[] (unsigned int sizeClass) const { return m_infos[sizeClass]; }

private:
    static std::size_t
    getIndex (std::size_t size) { return size <= 1024 ? (size + 7) >> 3 : 128 + ((size - 1024 + 127) >> 7); }

    /** Get the largest size with this index. */
    static std::size_t
    getIndexSize (std::size_t index) { return index <= 128 ? index << 3 : 1024 + ((index - 128) << 7); }

    std::uint8_t    m_table[128 + ((MAX_SIZE - 1024) >> 7) + 1];
    Info            m_infos[COUNT];
};

/**
 * Internal use.  Stores a value for each frame of the address space, in a tree with
 * two levels.  It can be read without a lock.
 */
class FrameMap
{
public:
    FrameMap ()
    : m_root (allocateNode (ROOT_BITS)),
      m_numLeaves (0)
    {
        if (m_root == nullptr)
        {
            throw std::bad_alloc ();
        }
    }

    ~FrameMap ()
    {
        std::size_t numLeaves = m_numLeaves.load (std::memory_order_relaxed);
        for (std::size_t i = 0; i < (static_cast<std::size_t> (1) << ROOT_BITS); ++i)
        {
            // Reading all of an untouched root would make it resident.
            if (numLeaves == 0)
            {
                break;
            }
            void* leaf = reinterpret_cast<void*> (m_root[i].load (std::memory_order_relaxed));
            if (leaf != nullptr)
            {
                --numLeaves;
                std::free (leaf);
            }
        }
        std::free (m_root);
    }

    FrameMap (const FrameMap&) = delete;
    FrameMap& operator= (const FrameMap&) = delete;

    /** Get the value for the frame of an address.  0 if there is none. */
    std::uintptr_t
    get (const void* ptr) const
    {
        const std::uintptr_t frame = getFrame (ptr);
        const Entry* leaf = reinterpret_cast<const Entry*> (m_root[frame >> LEAF_BITS].load (std::memory_order_acquire));
        return leaf == nullptr ? 0 : leaf[frame & LEAF_MASK].load (std::memory_order_acquire);
    }

    /** Set the value for a frame that was added. */
    void
    set (const void* ptr, std::uintptr_t value)
    {
        const std::uintptr_t frame = getFrame (ptr);
        // Another thread may have just added the leaf, and its zeros must come first.
        reinterpret_cast<Entry*> (m_root[frame >> LEAF_BITS].load (std::memory_order_acquire))[frame & LEAF_MASK]
            .store (value, std::memory_order_release);
    }

    /** Get memory for addFrame ().  nullptr if there is none. */
    static void*
    createLeaf () { return allocateNode (LEAF_BITS); }

    /**
     * Make room for one frame, which cannot fail.
     *
     * @param   leaf
     *          memory from createLeaf (), which is freed if it is not needed.
     */
    void
    addFrame (const void* ptr, void* leaf)
    {
        std::uintptr_t expected = 0;
        if (m_root[getFrame (ptr) >> LEAF_BITS].compare_exchange_strong (expected,
                                                                         reinterpret_cast<std::uintptr_t> (leaf),
                                                                         std::memory_order_acq_rel))
        {
            m_numLeaves.fetch_add (1, std::memory_order_relaxed);
        }
        else
        {
            std::free (leaf);
        }
    }

    /** Check if the addresses of a memory range are not too large. */
    static bool
    canHold (const void* ptr, std::size_t size)
    {
        // The highest byte can be a tag (Arm), but other bits must not be used.
        return sizeof (std::uintptr_t) < 8 ||
               ((reinterpret_cast<std::uintptr_t> (ptr) + size - 1) << 8) >> 8 <= ADDRESS_MASK;
    }

    /**
     * Make room for a memory range.
     *
     * @return  false if there is no memory, or if the addresses are too large.
     */
    bool
    add (const void* ptr, std::size_t size)
    {
        if (!canHold (ptr, size))
        {
            return false;
        }
        const char* pos = static_cast<const char*> (ptr);
        const std::uintptr_t last = getFrame (pos + size - 1) >> LEAF_BITS;
        for (std::uintptr_t i = getFrame (ptr) >> LEAF_BITS; i <= last; ++i)
        {
            if (m_root[i].load (std::memory_order_relaxed) == 0)
            {
                void* leaf = createLeaf ();
                if (leaf == nullptr)
                {
                    return false;
                }
                addFrame (reinterpret_cast<const void*> (i << (LEAF_BITS + SizeClasses::FRAME_SHIFT)), leaf);
            }
        }
        return true;
    }

private:
    typedef std::atomic<std::uintptr_t> Entry;

    static const unsigned int   ADDRESS_BITS = sizeof (std::uintptr_t) >= 8 ? 48 : 32;
    static const std::uintptr_t ADDRESS_MASK = ~static_cast<std::uintptr_t> (0) >> (sizeof (std::uintptr_t) * 8 - ADDRESS_BITS);
    static const unsigned int   LEAF_BITS = sizeof (std::uintptr_t) >= 8 ? 17 : 10;
    static const std::uintptr_t LEAF_MASK = (static_cast<std::uintptr_t> (1) << LEAF_BITS) - 1;
    static const unsigned int   ROOT_BITS = ADDRESS_BITS - SizeClasses::FRAME_SHIFT - LEAF_BITS;

    static std::uintptr_t
    getFrame (const void* ptr) { return (reinterpret_cast<std::uintptr_t> (ptr) & ADDRESS_MASK) >> SizeClasses::FRAME_SHIFT; }

    // Zeroed memory from the system is not resident before it is used, and most of
    // a node never is.
    static Entry*
    allocateNode (unsigned int bits)
    {
        return static_cast<Entry*> (std::calloc (static_cast<std::size_t> (1) << bits, sizeof (Entry)));
    }

    Entry*          m_root;
    std::atomic<std::size_t>    m_numLeaves;
};

/** Internal use.  Get the index of the lowest bit that is set. */
inline unsigned int
getLowestBit (std::uint32_t value)
{
#ifdef _MSC_VER
    unsigned long index;
    _BitScanForward (&index, value);
    return static_cast<unsigned int> (index);
#else   // _MSC_VER
    return static_cast<unsigned int> (__builtin_ctz (value));
#endif  // _MSC_VER
}
/// @endcond

/**
 * A general purpose memory pool for programs with several threads.
 *
 * Its design combines those of the fastest general purpose allocators, mainly
 * jemalloc:
 *
 * - Each thread has a cache of free blocks for each size class.  Most calls only
 *   use this cache, without a lock or an atomic operation.
 * - When a cache is empty or full, half of it is exchanged at once with a transfer
 *   cache for the size class (as in tcmalloc).  So memory that is always allocated
 *   by one thread and freed by another goes back to the first one at little cost.
 * - Blocks of up to 32 KB are in slabs, which have a bitmap of the free blocks.
 * - Larger blocks are runs of 16 KB frames, and those of 4 MB or more have a segment
 *   of their own.
 *
 * Blocks have no headers.  Memory can be used, resized and freed by any thread, also
 * after the one that allocated it exited.
 *
 * When a thread exits, its caches are given back to the pools.  A thread can outlive
 * a pool, and it can use a pool in the destructors of its thread_local objects.
 *
 * These functions need all of the memory, so no other thread may use the pool during
 * the call: the destructor, releaseAll (), releaseAllToSystem (), validate () and
 * forEachAllocation ().  All others can be called by several threads at the same
 * time.  As usual, two threads must not use the same pointer without
 * synchronization.
 *
 * Every call locks the logger.  This is meant for debugging and statistics, since threads
 * then wait for each other.  A logger with the flag LOGGER_THREAD_SAFE is not locked for
 * allocations and deallocations.  One with the flag LOGGER_NO_ACTION, such as
 * NoActionMemLogger, is only used for errors.
 *
 * Most programs use it through a GeneralMemContext.
 *
 * @tparam  Arena
 *          the memory arena.  If it does not have the flag ARENA_THREAD_SAFE, the
 *          pool locks it when it gets or frees a segment.  Then nothing else may
 *          use the arena at the same time.
 * @tparam  Logger
 *          the type of the logger.
 */
template<class Arena, class Logger = NoActionMemLogger, class T = void>
class GeneralMemPool
{
public:
    /** size type */
    typedef std::size_t     size_type;
    /** pointer difference type */
    typedef std::ptrdiff_t  difference_type;
    /** value type */
    typedef T               value_type;
    /** pointer type */
    typedef T*              pointer;
    /** const pointer type */
    typedef const T*        const_pointer;

    /** Larger allocations do not use the caches of the threads. */
    static const size_type  MAX_CACHED_SIZE = SizeClasses::MAX_SIZE;
    /** Allocations of at least this size have a segment of their own. */
    static const size_type  MIN_DIRECT_SIZE = 4 * 1024 * 1024;

    /**
     * Constructor.
     *
     * @param   arena
     *          the arena to obtain memory segments from.  It must outlive
     *          this pool.
     * @param   paddingSize
     *          the number of padding bytes (0 to MAX_PADDING_SIZE) added
     *          after each allocation to detect out-of-bounds writes.
     */
    explicit GeneralMemPool (Arena& arena,
                             std::uint8_t paddingSize = DEFAULT_PADDING_SIZE)
    : m_classes (),
      m_frameMap (),
      m_link (nullptr),
      m_fastLink (this),
      m_cookie (createCookie (this)),
      m_paddingSize (paddingSize),
      m_overhead (paddingSize == 0 ? 0 : paddingSize + sizeof (size_type)),
      m_flushRequests (0),
      m_arena (arena),
      m_logger (),
      m_logMutex (),
      m_numHeaps (1),
      m_maxHeaps (chooseMaxHeaps ()),
      m_heaps (nullptr),
      m_numFrames (0),
      m_numEmptyFrames (0),
      m_caches (nullptr),
      m_parkedCaches (nullptr),
      m_numParkedCaches (0)
    {
        if (paddingSize > MAX_PADDING_SIZE)
        {
            m_logger.logError (nullptr, MEM_ERROR_GENERAL, "invalid padding size.", __FILE__, __LINE__);
            throw Exception (MEM_ERROR_GENERAL, "invalid padding size.", __FILE__, __LINE__);
        }
        for (unsigned int c = 1; c < SizeClasses::COUNT; ++c)
        {
            m_centers[c].capacity = getTransferCapacity (c);
        }
        ForkHandler::initialize ();
        // Not with new, since a program can replace it with one that uses this pool.
        void* link = std::malloc (sizeof (Link));
        m_heaps = static_cast<Heap*> (std::malloc (m_maxHeaps * sizeof (Heap)));
        if (link == nullptr || m_heaps == nullptr)
        {
            std::free (link);
            std::free (m_heaps);
            throw std::bad_alloc ();
        }
        for (unsigned int i = 0; i < m_maxHeaps; ++i)
        {
            ::new (static_cast<void*> (m_heaps + i)) Heap ();
        }
        m_link = ::new (link) Link (this);
        if (!LOGGING && m_overhead == 0)
        {
            m_fastLink = m_link;
        }
        m_link->forkHandler.add ();
    }

    GeneralMemPool (const GeneralMemPool&) = delete;
    GeneralMemPool& operator= (const GeneralMemPool&) = delete;

    /**
     * Destructor.  It releases all memory.  No other thread may use the pool
     * anymore, but threads that used it can still be running.
     */
    ~GeneralMemPool ()
    {
        {
            // A thread that exits now either finishes with its cache first, or
            // does not find the pool anymore.
            std::lock_guard<OwnedLock> lock (m_link->mutex);
            m_link->pool.store (nullptr, std::memory_order_release);
        }
        releaseSegments ();
        // Only now, since fork () waits until the lock above, the logger and the arena are
        // not in use.  Other pools in the child process can need them.
        m_link->forkHandler.remove ();
        while (m_caches != nullptr)
        {
            ThreadCache* cache = m_caches;
            m_caches = cache->next;
            std::free (cache);
        }
        for (unsigned int c = 1; c < SizeClasses::COUNT; ++c)
        {
            std::free (m_centers[c].slots);
        }
        for (unsigned int i = 0; i < m_maxHeaps; ++i)
        {
            while (m_heaps[i].blocks != nullptr)
            {
                MetadataBlock* block = m_heaps[i].blocks;
                m_heaps[i].blocks = block->next;
                std::free (block);
            }
        }
        std::free (m_heaps);
        m_link->release ();
    }

    /**
     * Allocate memory from the memory pool.
     *
     * @param   size
     *          memory request size.
     * @return  the memory region that is at least the request size.
     *          nullptr if the request cannot be satisfied.
     */
    COOKMEM_NOINLINE T*
    allocate (size_type size)
    {
        // This only does what is needed for most calls.  It is not inlined, since that
        // is not faster, but adds much code to the program.
        if (size <= MAX_CACHED_SIZE)
        {
            const ThreadState& state = getThreadState ();
            if (state.link == m_fastLink)
            {
                Bin& bin = state.cache->bins[m_classes.getClass (size)];
                // This is also false if the bin is empty.
                if (bin.count > bin.lowest)
                {
                    void* block = bin.slots[--bin.count];
                    clearMark (block);
                    return toUser (block);
                }
            }
        }
        return allocateAny (size);
    }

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
        if (alignment == 0 || (alignment & (alignment - 1)) != 0)
        {
            return finishAllocation (nullptr, size, MEM_ALLOC_BIG);
        }
        if (alignment <= ALLOCATION_ALIGNMENT)
        {
            return allocate (size);
        }
        const size_type total = size + m_overhead;
        if (total <= MAX_CACHED_SIZE && total >= size && alignment <= SizeClasses::FRAME_SIZE)
        {
            // Slabs start at a frame, so all blocks of a class are aligned if its
            // size is a multiple of the alignment.
            for (unsigned int c = m_classes.getClass (total); c < SizeClasses::COUNT; ++c)
            {
                if ((m_classes[c].size & (alignment - 1)) == 0)
                {
                    return finishAllocation (allocateSmall (c), size, MEM_ALLOC_SMALL);
                }
            }
        }
        return allocateLarge (size, alignment);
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
        if (num != 0 && size > MAX_REQUEST / num)
        {
            return finishAllocation (nullptr, MAX_REQUEST, MEM_ALLOC_BIG);
        }
        T* ptr = allocate (num * size);
        if (ptr != nullptr)
        {
            std::memset (static_cast<void*> (ptr), 0, num * size);
        }
        return ptr;
    }

    /**
     * Change the size of allocated memory.
     *
     * The memory stays in place if the new size fits, unless this would leave more
     * than half of it unused, or if the frames after it are free.  Memory with a
     * segment of its own is resized by the arena if it can do this (see
     * ARENA_RESIZE).  Otherwise, the data is copied to new memory.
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
        if (size > MAX_REQUEST)
        {
            return finishAllocation (nullptr, size, MEM_ALLOC_BIG);
        }
        const std::uintptr_t entry = getUsedEntry (ptr);
        const size_type oldSize = checkSize (ptr, entry);
        // Large memory gives back its unused frames when it is resized in place, but not
        // the first one.
        const size_type capacity = getTag (entry) == TAG_LARGE ? SizeClasses::FRAME_SIZE : getCapacity (ptr, entry);
        const bool isWasteful = capacity > ALLOCATION_ALIGNMENT && size + m_overhead < capacity / 2;
        if (!isWasteful && resizeUsed (ptr, entry, oldSize, size))
        {
            return ptr;
        }
        if (getTag (entry) == TAG_DIRECT && size > oldSize)
        {
            T* newPtr = resizeDirect (m_arena, getSpan (entry), size, CanResize ());
            if (newPtr != nullptr)
            {
                return newPtr;
            }
        }

        T* newPtr = nullptr;
        if (size > oldSize && size - oldSize < size / 8 && size > MAX_CACHED_SIZE)
        {
            // Memory that grows by small steps would be copied each time.
            newPtr = allocateLarge (size, ALLOCATION_ALIGNMENT, size / 8);
        }
        if (newPtr == nullptr)
        {
            newPtr = allocate (size);
        }
        if (newPtr == nullptr && getTag (entry) == TAG_DIRECT && size > oldSize)
        {
            // Before it failed, the allocation released the empty segments.  Resizing
            // the segment needs less memory than a copy, so it may be possible now.
            newPtr = resizeDirect (m_arena, getSpan (entry), size, CanResize ());
            if (newPtr != nullptr)
            {
                return newPtr;
            }
        }
        if (newPtr == nullptr)
        {
            // Shrinking does not need new memory.
            return isWasteful && resizeUsed (ptr, entry, oldSize, size) ? ptr : nullptr;
        }
        std::memcpy (static_cast<void*> (newPtr), static_cast<void*> (ptr), oldSize < size ? oldSize : size);
        deallocate (ptr);
        return newPtr;
    }

    /**
     * Resize memory without moving it.
     *
     * Shrinking always succeeds.  Growing succeeds if the block has enough unused
     * space, or if it is large and the frames after it are free.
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
        if (ptr == nullptr || size > MAX_REQUEST)
        {
            return false;
        }
        const std::uintptr_t entry = getUsedEntry (ptr);
        return resizeUsed (ptr, entry, checkSize (ptr, entry), size);
    }

    /**
     * Free memory allocated by this pool.
     *
     * A double free is reported if the memory was not reused or written in between.
     * It can also be found later, by a call that empties the cache of a thread.
     *
     * @param   ptr
     *          a piece of memory to be freed.  Nothing is done if it is nullptr.
     * @param   size
     *          not needed.  It is only passed to the logger if ptr is nullptr.
     */
    COOKMEM_NOINLINE void
    deallocate (T* ptr, size_type size = 0)
    {
        if (ptr == nullptr)
        {
            logDeallocation (ptr, size);
            return;
        }
        const std::uintptr_t entry = m_frameMap.get (ptr);
        const unsigned int tag = getTag (entry);
        const ThreadState& state = getThreadState ();
        if (tag - 1 < SizeClasses::COUNT - 1 &&
            state.link == m_fastLink)
        {
            Bin& bin = state.cache->bins[tag];
            if (bin.count != bin.capacity &&
                !isMarkedFree (ptr))
            {
                COOKMEM_ASSERT (isBlock (ptr, entry));
                markFree (ptr);
                bin.slots[bin.count++] = ptr;
                return;
            }
        }
        deallocateAny (ptr, entry);
    }

    /**
     * Gets the allocated size for a pointer.
     *
     * With padding, this is the exact size.  Otherwise, it is the usable size, which
     * can be larger than the requested size.
     *
     * @param   ptr
     *          A pointer.
     * @return  the allocation size.  0 if the pointer is nullptr, or if the memory
     *          was freed and not reused.
     */
    size_type
    getUserSize (T* ptr)
    {
        if (ptr == nullptr)
        {
            return 0;
        }
        const std::uintptr_t entry = m_frameMap.get (ptr);
        const unsigned int tag = getTag (entry);
        if (tag == 0 || tag == TAG_FREE ||
            (tag < SizeClasses::COUNT && isMarkedFree (ptr)))
        {
            return 0;
        }
        const size_type size = readSize (ptr, entry);
        if (size == BAD_SIZE)
        {
            throw Exception (MEM_ERROR_PADDING, "Invalid padding byte value", __FILE__, __LINE__);
        }
        return size;
    }

    /**
     * Release all the memory segments.  Every pointer allocated from this pool
     * becomes invalid.
     *
     * No other thread may use the pool during the call.
     */
    void
    releaseAll ()
    {
        // A thread that does not use the pool can still exit.
        std::lock_guard<OwnedLock> lock (m_link->mutex);
        for (ThreadCache* cache = m_caches; cache != nullptr; cache = cache->next)
        {
            for (unsigned int c = 1; c < SizeClasses::COUNT; ++c)
            {
                cache->bins[c].count = 0;
                cache->bins[c].lowest = 0;
            }
        }
        for (unsigned int c = 1; c < SizeClasses::COUNT; ++c)
        {
            m_centers[c].count = 0;
            m_centers[c].lowest = 0;
            m_centers[c].slabs = SpanList ();
        }
        releaseSegments ();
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
        m_arena.releaseAll ();
    }

    /**
     * Release the segments that are entirely free.
     *
     * This first empties the cache of the calling thread, those that exited threads
     * left, and the transfer caches.  Other threads empty their caches the next time
     * one is empty or full, so the segments that need these blocks stay until then.
     */
    void
    releaseEmptySegments ()
    {
        m_flushRequests.fetch_add (1, std::memory_order_relaxed);
        ThreadCache* cache = getCache ();
        if (cache != nullptr)
        {
            flushCache (*cache);
        }
        {
            std::lock_guard<OwnedLock> lock (m_link->mutex);
            for (cache = m_parkedCaches; cache != nullptr; cache = cache->nextParked)
            {
                flushCache (*cache);
            }
        }
        for (unsigned int c = 1; c < SizeClasses::COUNT; ++c)
        {
            void* blocks[MAX_BATCH];
            std::uint32_t count;
            while ((count = popTransfer (c, blocks, MAX_BATCH)) != 0)
            {
                giveBlocks (c, blocks, count);
            }
            freeEmptySlabs (c);
        }
        logTrim ();
        for (unsigned int i = 0; i < getNumHeaps (); ++i)
        {
            Segment* released = nullptr;
            {
                HeapLock lock (m_heaps[i].lock);
                unlinkEmptySegments (m_heaps[i], 0, released);
            }
            freeSegments (released);
        }
    }

    /**
     * Validate the internal memory structures.
     *
     * No other thread may use the pool during the call.
     */
    void
    validate ()
    {
        std::lock_guard<OwnedLock> lock (m_link->mutex);
        flushAllCaches ();
        size_type numUsableSlabs = 0;
        size_type numAllFrames = 0;
        size_type numAllEmptyFrames = 0;
        for (unsigned int h = 0; h < getNumHeaps (); ++h)
        {
            Heap& heap = m_heaps[h];
            size_type numFrames = 0;
            size_type numEmptyFrames = 0;
            size_type numFreeFrames = 0;
            size_type numFreeSpans = 0;
            for (Segment* segment = heap.segments; segment != nullptr; segment = segment->next)
            {
                COOKMEM_ASSERT (segment->heap == &heap);
                COOKMEM_ASSERT (segment->next == nullptr || segment->next->prev == segment);
                numFrames += segment->numFrames;
                numEmptyFrames += isEmpty (segment) ? segment->numFrames : 0;
                bool isPrevFree = false;
                size_type pos = 0;
                while (pos < segment->numFrames)
                {
                    const char* base = segment->base + (pos << SizeClasses::FRAME_SHIFT);
                    const std::uintptr_t entry = m_frameMap.get (base);
                    const unsigned int tag = getTag (entry);
                    Span* span = getSpan (entry);
                    COOKMEM_ASSERT (tag != 0 && tag != TAG_DIRECT);
                    COOKMEM_ASSERT (span->base == base && span->segment == segment && span->numFrames != 0);
                    if (tag == TAG_FREE)
                    {
                        // Free spans are always coalesced.
                        COOKMEM_ASSERT (!isPrevFree);
                        COOKMEM_ASSERT (m_frameMap.get (base + (span->numFrames - 1) * SizeClasses::FRAME_SIZE) == entry);
                        ++numFreeSpans;
                        numFreeFrames += span->numFrames;
                    }
                    else if (tag != TAG_LARGE)
                    {
                        std::uint32_t numFree = 0;
                        for (std::uint32_t i = 0; i < m_classes[tag].numBlocks; ++i)
                        {
                            numFree += span->isFree (i) ? 1 : 0;
                        }
                        COOKMEM_ASSERT (numFree == span->numFree);
                        (void) numFree;
                        numUsableSlabs += span->numFree != 0 ? 1 : 0;
                    }
                    // Only used by the assertions, which release builds omit.
                    (void) isPrevFree;
                    isPrevFree = tag == TAG_FREE;
                    pos += span->numFrames;
                }
                COOKMEM_ASSERT (pos == segment->numFrames);
            }
            COOKMEM_ASSERT (numFrames == heap.numFrames);
            COOKMEM_ASSERT (numEmptyFrames == heap.numEmptyFrames);
            COOKMEM_ASSERT (numFreeFrames == heap.numFreeFrames.load ());
            (void) numFreeFrames;
            for (unsigned int i = 0; i < NUM_FREE_BINS; ++i)
            {
                COOKMEM_ASSERT ((heap.freeBins[i].first != nullptr) == ((heap.freeBinMap[i / 32] >> (i % 32) & 1) != 0));
                for (Span* span = heap.freeBins[i].first; span != nullptr; span = span->next)
                {
                    COOKMEM_ASSERT (getFreeBin (span->numFrames) == i);
                    --numFreeSpans;
                }
            }
            (void) numFreeSpans;
            COOKMEM_ASSERT (numFreeSpans == 0);
            numAllFrames += numFrames;
            numAllEmptyFrames += numEmptyFrames;
        }
        // Only used by the assertions, which release builds omit.
        (void) numAllFrames;
        (void) numAllEmptyFrames;
        COOKMEM_ASSERT (numAllFrames == m_numFrames.load ());
        COOKMEM_ASSERT (numAllEmptyFrames == m_numEmptyFrames.load ());
        for (unsigned int c = 1; c < SizeClasses::COUNT; ++c)
        {
            for (Span* span = m_centers[c].slabs.first; span != nullptr; span = span->next)
            {
                COOKMEM_ASSERT (span->numFree != 0);
                --numUsableSlabs;
            }
        }
        COOKMEM_ASSERT (numUsableSlabs == 0);
    }

    /**
     * Check if a pointer is within the address space of segments owned by this
     * pool.
     *
     * @param   ptr
     *          memory pointer
     * @param   checkUsed
     *          check the pointer if it is used.  Then no other thread may allocate,
     *          free or write this memory during the call.
     * @return  whether the memory address is in the space of segments.
     *          If checkUsed is true, the result is true only if the pointer
     *          is that of an allocation that was not freed.
     */
    bool
    contains (T* ptr, bool checkUsed = false)
    {
        if (!checkUsed)
        {
            return containsAddress (ptr);
        }
        const std::uintptr_t entry = m_frameMap.get (ptr);
        const unsigned int tag = getTag (entry);
        if (tag == 0 || tag == TAG_FREE)
        {
            return false;
        }
        if (tag == TAG_LARGE)
        {
            return getSpan (entry)->base == toChar (ptr);
        }
        if (tag == TAG_DIRECT)
        {
            // It may only be in the same frame as memory that is freed now.
            HeapLock lock (m_heaps[0].lock);
            return m_frameMap.get (ptr) == entry &&
                   getSpan (entry)->base == toChar (ptr);
        }
        // With the lock, the slab cannot be freed.
        SlabLock lock (m_centers[tag].slabLock);
        return m_frameMap.get (ptr) == entry &&
               isBlock (ptr, entry) &&
               !getSpan (entry)->isFree (getBlockIndex (ptr, entry)) &&
               !isMarkedFree (ptr);
    }

    /**
     * Call a visitor function for every allocation that has not been freed.
     *
     * No other thread may use the pool during the call.
     *
     * @param   visitor
     *          called as visitor (ptr, size) for each allocation, with the size
     *          that getUserSize () returns.  It must not use this pool, or wait
     *          for a thread that used it to exit.
     * @return  the number of allocations visited.
     */
    template<class Visitor>
    size_type
    forEachAllocation (Visitor visitor)
    {
        std::lock_guard<OwnedLock> lock (m_link->mutex);
        // What is left in the slabs as used is in use then.
        flushAllCaches ();
        size_type count = 0;
        const auto visit = [&] (char* base, std::uintptr_t entry)
        {
            const size_type size = readSize (base, entry);
            if (size == BAD_SIZE)
            {
                throw Exception (MEM_ERROR_PADDING, "Invalid padding byte value", __FILE__, __LINE__);
            }
            visitor (toUser (base), size);
            ++count;
        };
        for (unsigned int h = 0; h < getNumHeaps (); ++h)
        {
            for (Segment* segment = m_heaps[h].segments; segment != nullptr; segment = segment->next)
            {
                for (size_type pos = 0; pos < segment->numFrames; )
                {
                    const std::uintptr_t entry = m_frameMap.get (segment->base + (pos << SizeClasses::FRAME_SHIFT));
                    const unsigned int tag = getTag (entry);
                    Span* span = getSpan (entry);
                    if (tag == TAG_LARGE)
                    {
                        visit (span->base, entry);
                    }
                    else if (tag != TAG_FREE)
                    {
                        for (std::uint32_t i = 0; i < m_classes[tag].numBlocks; ++i)
                        {
                            if (!span->isFree (i))
                            {
                                visit (span->base + static_cast<size_type> (i) * m_classes[tag].size, entry);
                            }
                        }
                    }
                    pos += span->numFrames;
                }
            }
        }
        for (Span* span = m_heaps[0].directSpans.first; span != nullptr; span = span->next)
        {
            visit (span->base, toEntry (span, TAG_DIRECT));
        }
        return count;
    }

    /**
     * Call a visitor function for the logger, while no other thread uses it.  If the
     * logger has the flag LOGGER_THREAD_SAFE, other threads can still log allocations
     * and deallocations.
     *
     * @param   visitor
     *          called as visitor (logger).  It must not use this pool.
     */
    template<class Visitor>
    void
    forEachLogger (Visitor visitor)
    {
        std::lock_guard<OwnedLock> lock (m_logMutex);
        visitor (m_logger);
    }

    /**
     * Set the maximum memory footprint limit.  Allocations that would need new
     * memory segments beyond this limit fail and return nullptr.
     *
     * An allocation can fail although threads have enough free blocks in their
     * caches.
     *
     * @param   footprintLimit
     *          the maximum total size of the memory segments in bytes.
     *          0 means no limit.
     */
    void
    setFootprintLimit (size_type footprintLimit) { m_arena.setLimit (footprintLimit); }

    /** Get the memory footprint limit.  0 means no limit. */
    size_type
    getFootprintLimit () const { return m_arena.getLimit (); }

    /** Get the total size of the memory segments. */
    size_type
    getFootprint () const { return m_arena.getFootprint (); }

    /** Get the largest footprint so far. */
    size_type
    getMaxFootprint () const { return m_arena.getMaxFootprint (); }

    /** Get the number of padding bytes checked after each allocation. */
    std::uint8_t
    getPaddingSize () const { return m_paddingSize; }

    /**
     * Get the number of thread caches, including those that exited threads left for
     * new ones.
     */
    unsigned int
    getNumThreadCaches () const
    {
        std::lock_guard<OwnedLock> lock (m_link->mutex);
        unsigned int count = 0;
        for (ThreadCache* cache = m_caches; cache != nullptr; cache = cache->next)
        {
            ++count;
        }
        return count;
    }

private:
    typedef FootprintArena<Arena>       PoolArena;
    typedef std::chrono::steady_clock   Clock;
    typedef std::integral_constant<bool, (ArenaTraits<Arena>::flags & ARENA_RESIZE) != 0> CanResize;

    /** Whether the logger does something other than handling errors. */
    static const bool           LOGGING = (LoggerTraits<Logger>::flags & LOGGER_NO_ACTION) == 0;
    /** At least the size of a cache line, or of two that are fetched together. */
    static const size_type      CACHE_LINE = 128;
    /** The largest request, which leaves room to round it up. */
    static const size_type      MAX_REQUEST = ~static_cast<size_type> (0) / 4;
    static const size_type      BAD_SIZE = ~static_cast<size_type> (0);
    static const bool           NEEDS_TWO_MARKS = sizeof (size_type) < 8;

    // An entry of the frame map is the address of a Span plus one of these tags, or
    // the size class of a slab.  All frames of a slab have an entry, but only the
    // first one of other memory in use, and the first and last one of a free span.
    static const std::uintptr_t TAG_MASK = 63;
    static const unsigned int   TAG_FREE = 61;
    static const unsigned int   TAG_LARGE = 62;
    static const unsigned int   TAG_DIRECT = 63;

    /** Free spans have bins for up to 32 frames, then 4 for each power of 2. */
    static const unsigned int   NUM_FREE_BINS = 33 + 4 * (sizeof (size_type) * 8 - SizeClasses::FRAME_SHIFT - 5);

    /** The sizes of new segments. */
    static const size_type      MIN_SEGMENT_SIZE = 1024 * 1024;
    static const size_type      MAX_SEGMENT_SIZE = 32 * 1024 * 1024;
    /** The frames in empty segments that can be kept in any case: 32 MB. */
    static const size_type      MIN_KEPT_FRAMES = 2048;
    /** The largest number of heaps. */
    static const unsigned int   MAX_HEAPS = 256;
    /** The caches of exited threads that keep their blocks for new threads. */
    static const unsigned int   MAX_PARKED_CACHES = 8;

    /** The largest number of blocks that are moved between caches at once. */
    static const std::uint32_t  MAX_BATCH = 128;

    struct Heap;
    struct ThreadState;

    struct Segment
    {
        Heap*       heap;
        /** The first frame, which is aligned. */
        char*       base;
        size_type   numFrames;
        void*       raw;
        size_type   rawSize;
        Segment*    next;
        Segment*    prev;
    };

    /** A slab, a large allocation, or free frames. */
    struct Span
    {
        static const unsigned int   NUM_WORDS = SizeClasses::MAX_BLOCKS / 32;

        char*           base;
        size_type       numFrames;
        /** nullptr if the memory has a segment of its own. */
        Segment*        segment;
        Span*           next;
        Span*           prev;
        /** The segment of a direct allocation. */
        void*           raw;
        size_type       rawSize;
        std::uint32_t   numFree;
        /** The words before this one have no free blocks. */
        std::uint32_t   firstWord;
        /** The free blocks of a slab. */
        std::uint32_t   freeBits[NUM_WORDS];

        bool
        isFree (std::uint32_t index) const { return (freeBits[index / 32] >> (index % 32) & 1) != 0; }
    };

    struct SpanList
    {
        Span*   first;

        SpanList ()
        : first (nullptr)
        {
        }

        void
        add (Span* span)
        {
            span->prev = nullptr;
            span->next = first;
            if (first != nullptr)
            {
                first->prev = span;
            }
            first = span;
        }

        void
        remove (Span* span)
        {
            (span->prev != nullptr ? span->prev->next : first) = span->next;
            if (span->next != nullptr)
            {
                span->next->prev = span->prev;
            }
        }
    };

    /** Memory for Segments and Spans, which is only freed with the pool. */
    struct MetadataBlock
    {
        static const size_type  SIZE = 65536;

        MetadataBlock*  next;
    };

    /** What all threads share for a size class. */
    struct Center
    {
        char            padding1[CACHE_LINE];
        /** The transfer cache: blocks that caches gave back. */
        SharedLock      transferLock;
        std::uint32_t   count;
        std::uint32_t   capacity;
        /** The smallest count since the last trimming. */
        std::uint32_t   lowest;
        std::uint32_t   numUses;
        void**          slots;
        char            padding2[CACHE_LINE];
        SharedLock      slabLock;
        /** The slabs that have free blocks. */
        SpanList        slabs;

        Center ()
        : padding1 (),
          transferLock (),
          count (0),
          capacity (0),
          lowest (0),
          numUses (0),
          slots (nullptr),
          padding2 (),
          slabLock (),
          slabs ()
        {
        }
    };

    typedef std::lock_guard<SharedLock> TransferLock;
    typedef std::lock_guard<SharedLock> SlabLock;
    typedef std::lock_guard<SharedLock> HeapLock;

    static const unsigned int   NUM_BIN_WORDS = (NUM_FREE_BINS + 31) / 32;

    /**
     * Segments with their frames.  There are several, so that threads rarely wait for
     * each other.  Free spans are only merged within a segment.
     */
    struct Heap
    {
        char            padding1[CACHE_LINE];
        /** Protects everything about the frames and segments of the heap. */
        SharedLock      lock;
        /** The thread that locked it last to allocate.  It is only compared, and may have exited. */
        std::atomic<const ThreadState*> user;
        Segment*        segments;
        /** Only used in the first heap. */
        SpanList        directSpans;
        /** The memory for Spans that are not used. */
        Span*           unusedSpans;
        MetadataBlock*  blocks;
        /** The number of frames in segments, and in those that are empty. */
        size_type       numFrames;
        size_type       numEmptyFrames;
        /** The smallest numEmptyFrames since the last trimming. */
        size_type       lowestEmptyFrames;
        /** The number of frames in free spans.  Only changed with the lock. */
        std::atomic<size_type>  numFreeFrames;
        size_type       numCalls;
        Clock::time_point   lastTrim;
        SpanList        freeBins[NUM_FREE_BINS];
        std::uint32_t   freeBinMap[NUM_BIN_WORDS];

        Heap ()
        : padding1 (),
          lock (),
          user (nullptr),
          segments (nullptr),
          directSpans (),
          unusedSpans (nullptr),
          blocks (nullptr),
          numFrames (0),
          numEmptyFrames (0),
          lowestEmptyFrames (0),
          numFreeFrames (0),
          numCalls (0),
          lastTrim (Clock::now ()),
          freeBins (),
          freeBinMap ()
        {
        }

        /** Check if a second has passed since the last trimming. */
        bool
        isTrimDue ()
        {
            const Clock::time_point now = Clock::now ();
            if (now - lastTrim < std::chrono::seconds (1))
            {
                return false;
            }
            lastTrim = now;
            return true;
        }
    };

    /** The free blocks of a size class in the cache of a thread. */
    struct Bin
    {
        void**          slots;
        std::uint32_t   count;
        std::uint32_t   capacity;
        /** At most the smallest count since the last trimming. */
        std::uint32_t   lowest;
        /** The number of blocks to get when it is empty. */
        std::uint32_t   numFill;
        /** A size of 32 bytes makes it faster to find a bin. */
        char            padding[16 - sizeof (void**)];
    };

    struct ThreadCache
    {
        Bin             bins[SizeClasses::COUNT];
        ThreadCache*    next;
        ThreadCache*    nextParked;
        std::uint32_t   numSlowCalls;
        std::uint32_t   numFlushRequests;
        /** The thread that uses it, unless it is parked. */
        std::thread::id owner;
        bool            isParked;
        // The slots of all bins follow.
    };

    /**
     * Connects the threads with the pool.  It exists until the pool is destroyed and
     * no thread refers to it, so its address is not reused before.
     */
    struct Link
    {
        std::atomic<size_type>  numUsers;
        /** Protects the lists of caches in the pool, and changes of the pointer to it. */
        OwnedLock               mutex;
        /** nullptr once the destructor of the pool has started. */
        std::atomic<GeneralMemPool*>    pool;
        /**
         * It is not in the pool, since that can be on the stack of a thread that a child
         * process does not have.  The memory can be used again there, but the list of
         * pools still has it.
         */
        ForkHandler             forkHandler;

        explicit Link (GeneralMemPool* p)
        : numUsers (1),
          mutex (),
          pool (p),
          forkHandler (p, lockForFork, unlockAfterFork)
        {
        }

        void
        release ()
        {
            if (numUsers.fetch_sub (1, std::memory_order_acq_rel) == 1)
            {
                this->~Link ();
                std::free (this);
            }
        }
    };

    /** A pool that a thread has a cache of. */
    struct ThreadEntry
    {
        Link*           link;
        ThreadCache*    cache;
        ThreadEntry*    next;
    };

    /**
     * What a thread knows about all pools of this type.  It has no destructor, so
     * that it can still be used while the thread exits.
     */
    struct ThreadState
    {
        /** The pool that the thread used last, and its cache. */
        Link*           link;
        ThreadCache*    cache;
        ThreadEntry*    entries;
        /** The index of the heap that the thread used last, as a hint. */
        unsigned int    heap;
        bool            isExiting;
    };

    /** Gives the caches back when the thread exits. */
    struct ThreadExit
    {
        // The state is passed, since thread_local variables cannot be looked up
        // safely by all compilers during the exit.
        ThreadState*    state;

        ~ThreadExit ()
        {
            state->isExiting = true;
            state->link = nullptr;
            state->cache = nullptr;
            while (state->entries != nullptr)
            {
                ThreadEntry* entry = state->entries;
                state->entries = entry->next;
                releaseEntry (entry);
            }
        }
    };

    static ThreadState&
    getThreadState ()
    {
        static thread_local ThreadState state = { nullptr, nullptr, nullptr, 0, false };
        return state;
    }

    static size_type
    createCookie (const void* address)
    {
        // It only has to be unlikely in the data of a program.
        const std::uint64_t now = static_cast<std::uint64_t> (Clock::now ().time_since_epoch ().count ());
        const std::uint64_t value = (now ^ reinterpret_cast<std::uintptr_t> (address)) * 0x9E3779B97F4A7C15u;
        return static_cast<size_type> (value >> (64 - sizeof (size_type) * 8)) | 1;
    }

    static char*
    toChar (T* ptr) { return static_cast<char*> (static_cast<void*> (ptr)); }

    static T*
    toUser (void* ptr) { return static_cast<T*> (ptr); }

    static unsigned int
    getTag (std::uintptr_t entry) { return static_cast<unsigned int> (entry & TAG_MASK); }

    static Span*
    getSpan (std::uintptr_t entry) { return reinterpret_cast<Span*> (entry & ~TAG_MASK); }

    static std::uintptr_t
    toEntry (Span* span, unsigned int tag) { return reinterpret_cast<std::uintptr_t> (span) | tag; }

    // -- marks to detect a double free ---------------------------------------

    // A free block has a word that depends on its address.  On 32-bit platforms, one
    // word could be data of the program by chance, so there are two.  With 64 bits, that
    // is too unlikely to matter.
    //
    // These accesses are volatile.  Compilers can assume that nobody reads an object
    // after its destructor, or before its constructor, and omit the writes before.
    // The program can have objects of any type there.  Only GCC and Clang make use of
    // the types.
#ifdef __GNUC__
    typedef size_type __attribute__ ((__may_alias__))   MarkWord;
#else
    typedef size_type                                   MarkWord;
#endif

    void
    markFree (void* ptr) const
    {
        volatile MarkWord* words = static_cast<volatile MarkWord*> (ptr);
        const size_type mark = m_cookie ^ reinterpret_cast<std::uintptr_t> (ptr);
        words[1] = mark;
        if (NEEDS_TWO_MARKS)
        {
            words[0] = ~mark;
        }
    }

    static void
    clearMark (void* ptr) { static_cast<volatile MarkWord*> (ptr)[1] = 0; }

    bool
    isMarkedFree (const void* ptr) const
    {
#ifdef __GNUC__
        // GCC warns that a destroyed object is not initialized.  This hides that it
        // is the same memory.
        __asm__ ("" : "+r" (ptr));
#endif
        const volatile MarkWord* words = static_cast<const volatile MarkWord*> (ptr);
        const size_type mark = m_cookie ^ reinterpret_cast<std::uintptr_t> (ptr);
        return words[1] == mark &&
               (!NEEDS_TWO_MARKS || words[0] == ~mark);
    }

    // -- sizes and padding ---------------------------------------------------

    /** Get the size of the memory of an allocation, with the padding. */
    size_type
    getCapacity (const void* ptr, std::uintptr_t entry) const
    {
        const unsigned int tag = getTag (entry);
        if (tag < SizeClasses::COUNT)
        {
            return m_classes[tag].size;
        }
        const Span* span = getSpan (entry);
        if (tag == TAG_LARGE)
        {
            return span->numFrames << SizeClasses::FRAME_SHIFT;
        }
        return static_cast<size_type> (static_cast<const char*> (span->raw) + span->rawSize - static_cast<const char*> (ptr)) &
               ~(ALLOCATION_ALIGNMENT - 1);
    }

    /**
     * Get the user size.  With padding, the exact size is stored at the end of the
     * memory.  BAD_SIZE if it was overwritten.
     */
    size_type
    readSize (const void* ptr, std::uintptr_t entry) const
    {
        const size_type capacity = getCapacity (ptr, entry);
        if (m_overhead == 0)
        {
            return capacity;
        }
        size_type size;
        std::memcpy (&size, static_cast<const char*> (ptr) + capacity - sizeof (size), sizeof (size));
        size ^= m_cookie;
        return size <= capacity - m_overhead ? size : BAD_SIZE;
    }

    /** Store the exact size and the padding, if there is any. */
    void
    writeSize (void* ptr, std::uintptr_t entry, size_type size)
    {
        if (m_overhead == 0)
        {
            return;
        }
        char* mem = static_cast<char*> (ptr);
        const size_type value = size ^ m_cookie;
        std::memset (mem + size, static_cast<unsigned char> (DEFAULT_PADDING_BYTE), m_paddingSize);
        std::memcpy (mem + getCapacity (ptr, entry) - sizeof (value), &value, sizeof (value));
    }

    /** Get the user size of memory in use, and report overwritten padding. */
    COOKMEM_NOINLINE size_type
    checkSize (T* ptr, std::uintptr_t entry)
    {
        const size_type size = readSize (ptr, entry);
        bool isIntact = size != BAD_SIZE;
        for (std::uint8_t i = 0; i < m_paddingSize && isIntact; ++i)
        {
            isIntact = toChar (ptr)[size + i] == DEFAULT_PADDING_BYTE;
        }
        if (!isIntact)
        {
            reportError (ptr, MEM_ERROR_PADDING, "padding byte got modified.", __FILE__, __LINE__);
        }
        return size;
    }

    // -- logging -------------------------------------------------------------

    /** Locks the logger to log an allocation, unless it has the flag LOGGER_THREAD_SAFE. */
    class AllocationLogLock
    {
    public:
        explicit AllocationLogLock (OwnedLock& mutex)
        : m_mutex (mutex)
        {
            if (!IS_THREAD_SAFE)
            {
                m_mutex.lock ();
            }
        }

        ~AllocationLogLock ()
        {
            if (!IS_THREAD_SAFE)
            {
                m_mutex.unlock ();
            }
        }

        AllocationLogLock (const AllocationLogLock&) = delete;
        AllocationLogLock& operator= (const AllocationLogLock&) = delete;

    private:
        static const bool   IS_THREAD_SAFE = (LoggerTraits<Logger>::flags & LOGGER_THREAD_SAFE) != 0;

        OwnedLock&          m_mutex;
    };

    T*
    finishAllocation (void* ptr, size_type size, MemAllocType_et type)
    {
        if (LOGGING || m_overhead != 0)
        {
            if (ptr != nullptr)
            {
                const std::uintptr_t entry = m_frameMap.get (ptr);
                writeSize (ptr, entry, size);
                size = readSize (ptr, entry);
            }
            logAllocation (ptr, size, type);
        }
        return toUser (ptr);
    }

    void
    logAllocation (void* ptr, size_type size, MemAllocType_et type)
    {
        if (LOGGING)
        {
            AllocationLogLock lock (m_logMutex);
            m_logger.logAllocation (ptr, size, ptr == nullptr ? MEM_ALLOC_BIG : type);
        }
    }

    void
    logDeallocation (void* ptr, size_type size)
    {
        if (LOGGING)
        {
            AllocationLogLock lock (m_logMutex);
            m_logger.logDeallocation (ptr, size);
        }
    }

    void
    logReallocation (void* ptr, size_type oldSize, size_type newSize)
    {
        if (LOGGING)
        {
            AllocationLogLock lock (m_logMutex);
            m_logger.logReallocation (ptr, oldSize, newSize);
        }
    }

    void
    logTrim ()
    {
        if (LOGGING)
        {
            std::lock_guard<OwnedLock> lock (m_logMutex);
            m_logger.logTrimEmptySegments ();
        }
    }

    void
    logGetSegment (void* ptr, size_type size)
    {
        if (LOGGING)
        {
            std::lock_guard<OwnedLock> lock (m_logMutex);
            m_logger.logGetSegment (ptr, size);
        }
    }

    void
    logFreeSegment (void* ptr, size_type size)
    {
        if (LOGGING)
        {
            std::lock_guard<OwnedLock> lock (m_logMutex);
            m_logger.logFreeSegment (ptr, size);
        }
    }

    /** Report an error to the logger, and throw it. */
    void
    reportError (void* ptr, MemError_et error, const char* message, const char* file, int line)
    {
        std::lock_guard<OwnedLock> lock (m_logMutex);
        m_logger.logError (ptr, error, message, file, line);
        throw Exception (error, message, file, line);
    }

    /** Report a pointer that is not in use. */
    COOKMEM_NOINLINE void
    reportBadPointer (T* ptr)
    {
        if (containsAddress (ptr))
        {
            reportError (ptr, MEM_ERROR_DOUBLE_FREE, "potentially freeing an unused pointer", __FILE__, __LINE__);
        }
        reportError (ptr, MEM_ERROR_GENERAL, "the pointer is not from this pool, or its segment was released", __FILE__, __LINE__);
    }

    /** Get the frame map entry of memory in use.  Other memory is reported. */
    std::uintptr_t
    getUsedEntry (T* ptr)
    {
        const std::uintptr_t entry = m_frameMap.get (ptr);
        const unsigned int tag = getTag (entry);
        if (tag == 0 || tag == TAG_FREE ||
            (tag < SizeClasses::COUNT ? isMarkedFree (ptr) : getSpan (entry)->base != toChar (ptr)))
        {
            reportBadPointer (ptr);
        }
        return entry;
    }

    // -- fork ().  See ForkHandler. -------------------------------------------

    /** Get a lock for data that is only used for a short time, in the order of use. */
    SharedLock&
    getSharedLock (unsigned int index)
    {
        const unsigned int numCenters = SizeClasses::COUNT - 1;
        return index < numCenters ? m_centers[index + 1].transferLock :
               index < 2 * numCenters ? m_centers[index - numCenters + 1].slabLock :
               m_heaps[index - 2 * numCenters].lock;
    }

    // Other threads can start to use more heaps, so this has the locks of all.
    unsigned int
    getNumSharedLocks () const { return 2 * (SizeClasses::COUNT - 1) + m_maxHeaps; }

    static bool
    lockForFork (void* ptr)
    {
        GeneralMemPool& pool = *static_cast<GeneralMemPool*> (ptr);
        if (!pool.m_link->mutex.lockForFork ())
        {
            return false;
        }
        unsigned int count = 0;
        while (count < pool.getNumSharedLocks () &&
               pool.getSharedLock (count).lockForFork ())
        {
            ++count;
        }
        if (count == pool.getNumSharedLocks () &&
            pool.m_arena.lockForFork ())
        {
            if (pool.m_logMutex.lockForFork ())
            {
                return true;
            }
            pool.m_arena.unlockAfterFork (false);
        }
        while (count != 0)
        {
            pool.getSharedLock (--count).unlockAfterFork (false);
        }
        pool.m_link->mutex.unlockAfterFork (false);
        return false;
    }

    static void
    unlockAfterFork (void* ptr, bool isChild)
    {
        GeneralMemPool& pool = *static_cast<GeneralMemPool*> (ptr);
        if (isChild)
        {
            pool.parkLostCaches ();
        }
        pool.m_logMutex.unlockAfterFork (isChild);
        pool.m_arena.unlockAfterFork (isChild);
        for (unsigned int i = pool.getNumSharedLocks (); i != 0; --i)
        {
            pool.getSharedLock (i - 1).unlockAfterFork (isChild);
        }
        pool.m_link->mutex.unlockAfterFork (isChild);
    }

    /**
     * Keep the caches of threads that do not exist in a child process for new threads.
     *
     * Their threads can have been changing them, so the blocks in them are not used
     * again.
     *
     * The ThreadState cannot tell which caches this thread uses.  A shared library with
     * hidden symbols has its own, so a thread can have several caches of a pool.
     */
    void
    parkLostCaches ()
    {
        // The pool, and each cache that this thread uses.
        size_type numUsers = 1;
        for (ThreadCache* cache = m_caches; cache != nullptr; cache = cache->next)
        {
            if (cache->isParked)
            {
                continue;
            }
            if (cache->owner == std::this_thread::get_id ())
            {
                ++numUsers;
                continue;
            }
            for (unsigned int c = 1; c < SizeClasses::COUNT; ++c)
            {
                cache->bins[c].count = 0;
                cache->bins[c].lowest = 0;
            }
            addParkedCache (cache);
        }
        // The other threads can never release the link.
        m_link->numUsers.store (numUsers, std::memory_order_relaxed);
    }

    // -- thread caches -------------------------------------------------------

    /** Get the cache of this thread.  nullptr if it exits, or without memory. */
    ThreadCache*
    getCache ()
    {
        ThreadState& state = getThreadState ();
        return state.link == m_link ? state.cache : findCache (state);
    }

    /** Find the cache of this thread, or add one. */
    ThreadCache*
    findCache (ThreadState& state)
    {
        if (state.isExiting)
        {
            return nullptr;
        }
        ThreadEntry** place = &state.entries;
        while (*place != nullptr && (*place)->link != m_link)
        {
            place = &(*place)->next;
        }
        ThreadEntry* entry = *place;
        if (entry != nullptr)
        {
            *place = entry->next;
        }
        else
        {
            removeUnusedEntries (state);
            entry = addEntry (state);
            if (entry == nullptr)
            {
                return nullptr;
            }
        }
        // The pools that were used last are found first.
        entry->next = state.entries;
        state.entries = entry;
        state.link = m_link;
        state.cache = entry->cache;
        return entry->cache;
    }

    ThreadEntry*
    addEntry (ThreadState& state)
    {
        ThreadEntry* entry = static_cast<ThreadEntry*> (std::malloc (sizeof (ThreadEntry)));
        if (entry == nullptr)
        {
            return nullptr;
        }
        static thread_local ThreadExit threadExit = { &state };
        (void) threadExit;

        std::lock_guard<OwnedLock> lock (m_link->mutex);
        entry->cache = m_parkedCaches;
        if (entry->cache != nullptr)
        {
            m_parkedCaches = entry->cache->nextParked;
            entry->cache->isParked = false;
            --m_numParkedCaches;
        }
        else
        {
            entry->cache = createCache ();
            if (entry->cache == nullptr)
            {
                std::free (entry);
                return nullptr;
            }
            entry->cache->next = m_caches;
            m_caches = entry->cache;
        }
        entry->cache->owner = std::this_thread::get_id ();
        m_link->numUsers.fetch_add (1, std::memory_order_relaxed);
        entry->link = m_link;
        return entry;
    }

    /** Remove the entries of pools that were destroyed. */
    static void
    removeUnusedEntries (ThreadState& state)
    {
        ThreadEntry** place = &state.entries;
        while (*place != nullptr)
        {
            ThreadEntry* entry = *place;
            // This must not lock the mutex.  The thread already has it if a visitor of
            // forEachAllocation () uses another pool.
            if (entry->link->pool.load (std::memory_order_acquire) == nullptr)
            {
                if (state.link == entry->link)
                {
                    state.link = nullptr;
                }
                *place = entry->next;
                entry->link->release ();
                std::free (entry);
            }
            else
            {
                place = &entry->next;
            }
        }
    }

    /** Give a cache back to its pool, if that still exists. */
    static void
    releaseEntry (ThreadEntry* entry)
    {
        // The lock of a pool that was destroyed is not needed, and after fork () it can
        // stay locked.
        if (entry->link->pool.load (std::memory_order_acquire) != nullptr)
        {
            std::lock_guard<OwnedLock> lock (entry->link->mutex);
            GeneralMemPool* pool = entry->link->pool.load (std::memory_order_relaxed);
            if (pool != nullptr)
            {
                pool->parkCache (entry->cache);
            }
        }
        entry->link->release ();
        std::free (entry);
    }

    /** Keep the cache of an exiting thread for the next new one. */
    void
    parkCache (ThreadCache* cache)
    {
        if (m_numParkedCaches >= MAX_PARKED_CACHES)
        {
            try
            {
                flushCache (*cache);
            }
            catch (...)
            {
                // A double free.  An exiting thread cannot report it.
            }
        }
        addParkedCache (cache);
    }

    void
    addParkedCache (ThreadCache* cache)
    {
        cache->isParked = true;
        cache->nextParked = m_parkedCaches;
        m_parkedCaches = cache;
        ++m_numParkedCaches;
    }

    ThreadCache*
    createCache ()
    {
        size_type numSlots = 0;
        for (unsigned int c = 1; c < SizeClasses::COUNT; ++c)
        {
            numSlots += m_classes[c].maxCacheCapacity;
        }
        void* memory = std::calloc (1, sizeof (ThreadCache) + numSlots * sizeof (void*));
        if (memory == nullptr)
        {
            return nullptr;
        }
        ThreadCache* cache = ::new (memory) ThreadCache ();
        void** slots = static_cast<void**> (static_cast<void*> (cache + 1));
        for (unsigned int c = 1; c < SizeClasses::COUNT; ++c)
        {
            Bin& bin = cache->bins[c];
            bin.slots = slots;
            bin.capacity = m_classes[c].cacheCapacity;
            bin.numFill = bin.capacity < 32 ? 1 : 4;
            slots += m_classes[c].maxCacheCapacity;
        }
        cache->numFlushRequests = m_flushRequests.load (std::memory_order_relaxed);
        return cache;
    }

    /** Allocate memory of any size, if allocate () could not just take a block. */
    COOKMEM_NOINLINE T*
    allocateAny (size_type size)
    {
        const size_type total = size + m_overhead;
        if (total > MAX_CACHED_SIZE || total < size)
        {
            return allocateLarge (size, ALLOCATION_ALIGNMENT);
        }
        return finishAllocation (allocateSmall (m_classes.getClass (total)), size, MEM_ALLOC_SMALL);
    }

    /** Free memory of any size, if deallocate () could not just put it in a bin. */
    COOKMEM_NOINLINE void
    deallocateAny (T* ptr, std::uintptr_t entry)
    {
        const unsigned int tag = getTag (entry);
        if (tag - 1 >= SizeClasses::COUNT - 1)
        {
            deallocateLarge (ptr);
            return;
        }
        if (isMarkedFree (ptr))
        {
            reportBadPointer (ptr);
            return;
        }
        COOKMEM_ASSERT (isBlock (ptr, entry));
        if (LOGGING || m_overhead != 0)
        {
            logDeallocation (ptr, checkSize (ptr, entry));
        }
        markFree (ptr);
        deallocateSmall (ptr, tag);
    }

    static void*
    takeFromBin (Bin& bin)
    {
        void* block = bin.slots[--bin.count];
        if (bin.count < bin.lowest)
        {
            // This is a bit too low, so that not each call lowers it again.
            bin.lowest = bin.count - bin.count / 4;
        }
        clearMark (block);
        return block;
    }

    void*
    allocateSmall (unsigned int sizeClass)
    {
        ThreadCache* cache = getCache ();
        if (cache != nullptr)
        {
            Bin& bin = cache->bins[sizeClass];
            if (bin.count != 0 || fillBin (*cache, sizeClass))
            {
                return takeFromBin (bin);
            }
        }
        else
        {
            void* block;
            if (popTransfer (sizeClass, &block, 1) != 0 ||
                takeBlocks (sizeClass, &block, 1) != 0)
            {
                clearMark (block);
                return block;
            }
        }
        // There may be some free frames, but not enough for a slab.
        return tryAllocateLarge (m_classes[sizeClass].size, ALLOCATION_ALIGNMENT, false);
    }

    /** Free a marked block. */
    void
    deallocateSmall (void* block, unsigned int sizeClass)
    {
        ThreadCache* cache = getCache ();
        if (cache == nullptr)
        {
            giveBlocks (sizeClass, &block, 1);
            return;
        }
        Bin& bin = cache->bins[sizeClass];
        if (bin.count == bin.capacity)
        {
            makeRoom (*cache, sizeClass);
        }
        bin.slots[bin.count++] = block;
    }

    /** Get blocks for an empty bin. */
    bool
    fillBin (ThreadCache& cache, unsigned int sizeClass)
    {
        countSlowCall (cache);
        Bin& bin = cache.bins[sizeClass];
        const std::uint32_t numFill = bin.numFill;
        bin.numFill = (std::min) (numFill * 2, (std::min) (bin.capacity / 2, +MAX_BATCH));
        bin.lowest = 0;
        bin.count = popTransfer (sizeClass, bin.slots, numFill);
        if (bin.count == 0)
        {
            bin.count = takeBlocks (sizeClass, bin.slots, numFill);
        }
        if (bin.count == 0)
        {
            // There is no memory for a slab.  Blocks of other caches may help.
            releaseEmptySegments ();
            bin.count = takeBlocks (sizeClass, bin.slots, 1);
        }
        return bin.count != 0;
    }

    /** Move half of a full bin away. */
    void
    makeRoom (ThreadCache& cache, unsigned int sizeClass)
    {
        countSlowCall (cache);
        Bin& bin = cache.bins[sizeClass];
        if (bin.count != bin.capacity)
        {
            return;
        }
        if (bin.lowest == 0 && bin.capacity < m_classes[sizeClass].maxCacheCapacity)
        {
            // It was also empty not long ago, so a larger cache helps.
            bin.capacity = (std::min) (bin.capacity * 2, m_classes[sizeClass].maxCacheCapacity);
            return;
        }
        moveBlocks (bin, sizeClass, (std::min) (bin.capacity / 2, +MAX_BATCH));
    }

    /**
     * Move the oldest blocks of a bin to the transfer cache, and what does not fit
     * there to the slabs.
     */
    void
    moveBlocks (Bin& bin, unsigned int sizeClass, std::uint32_t count)
    {
        void* blocks[MAX_BATCH];
        std::memcpy (blocks, bin.slots, count * sizeof (void*));
        bin.count -= count;
        std::memmove (bin.slots, bin.slots + count, bin.count * sizeof (void*));
        bin.lowest = (std::min) (bin.lowest, bin.count);
        const std::uint32_t numMoved = pushTransfer (sizeClass, blocks, count);
        if (numMoved < count)
        {
            giveBlocks (sizeClass, blocks + numMoved, count - numMoved);
        }
    }

    /**
     * Do what does not have to be done for each call: from time to time, give back
     * blocks that the thread did not need since the last time.
     */
    void
    countSlowCall (ThreadCache& cache)
    {
        if (cache.numFlushRequests != m_flushRequests.load (std::memory_order_relaxed))
        {
            flushCache (cache);
        }
        if (++cache.numSlowCalls % 128 != 0)
        {
            return;
        }
        for (unsigned int c = 1; c < SizeClasses::COUNT; ++c)
        {
            Bin& bin = cache.bins[c];
            if (bin.lowest != 0)
            {
                bin.numFill = (std::max) (bin.numFill / 2, static_cast<std::uint32_t> (1));
                moveBlocks (bin, c, (std::min) (bin.lowest - bin.lowest / 4, +MAX_BATCH));
                bin.capacity = (std::max) (bin.capacity / 2, (std::max) (bin.count, m_classes[c].cacheCapacity));
            }
            bin.lowest = bin.count;
        }
    }

    /** Give all blocks of a cache back to the slabs. */
    void
    flushCache (ThreadCache& cache)
    {
        cache.numFlushRequests = m_flushRequests.load (std::memory_order_relaxed);
        for (unsigned int c = 1; c < SizeClasses::COUNT; ++c)
        {
            Bin& bin = cache.bins[c];
            const std::uint32_t count = bin.count;
            bin.count = 0;
            bin.lowest = 0;
            if (count != 0)
            {
                giveBlocks (c, bin.slots, count);
            }
        }
    }

    /** Empty all caches.  No other thread may use the pool. */
    void
    flushAllCaches ()
    {
        for (ThreadCache* cache = m_caches; cache != nullptr; cache = cache->next)
        {
            flushCache (*cache);
        }
        for (unsigned int c = 1; c < SizeClasses::COUNT; ++c)
        {
            Center& center = m_centers[c];
            const std::uint32_t count = center.count;
            center.count = 0;
            center.lowest = 0;
            if (count != 0)
            {
                giveBlocks (c, center.slots, count);
            }
        }
    }

    // -- transfer caches -----------------------------------------------------

    /** Get the number of blocks in a transfer cache: up to 1 MB. */
    std::uint32_t
    getTransferCapacity (unsigned int sizeClass) const
    {
        const std::uint32_t capacity = static_cast<std::uint32_t> (1024 * 1024) / m_classes[sizeClass].size;
        return (std::min) (capacity, m_classes[sizeClass].cacheCapacity * 64);
    }

    std::uint32_t
    popTransfer (unsigned int sizeClass, void** blocks, std::uint32_t count)
    {
        Center& center = m_centers[sizeClass];
        TransferLock lock (center.transferLock);
        count = (std::min) (count, center.count);
        center.count -= count;
        center.lowest = (std::min) (center.lowest, center.count);
        if (count != 0)
        {
            std::memcpy (blocks, center.slots + center.count, count * sizeof (void*));
        }
        return count;
    }

    /** @return the number of blocks that were moved, the first ones. */
    std::uint32_t
    pushTransfer (unsigned int sizeClass, void* const* blocks, std::uint32_t count)
    {
        Center& center = m_centers[sizeClass];
        void* unused[MAX_BATCH];
        std::uint32_t numUnused = 0;
        {
            TransferLock lock (center.transferLock);
            if (center.slots == nullptr)
            {
                center.slots = static_cast<void**> (std::calloc (center.capacity, sizeof (void*)));
                if (center.slots == nullptr)
                {
                    return 0;
                }
            }
            count = (std::min) (count, center.capacity - center.count);
            std::memcpy (center.slots + center.count, blocks, count * sizeof (void*));
            center.count += count;
            if (++center.numUses % 64 == 0)
            {
                // These blocks were not needed for some time.
                numUnused = (std::min) (center.lowest / 2, +MAX_BATCH);
                center.count -= numUnused;
                std::memcpy (unused, center.slots + center.count, numUnused * sizeof (void*));
                center.lowest = center.count;
            }
        }
        if (numUnused != 0)
        {
            giveBlocks (sizeClass, unused, numUnused);
        }
        return count;
    }

    // -- slabs ---------------------------------------------------------------

    std::uint32_t
    getBlockIndex (const void* ptr, std::uintptr_t entry) const
    {
        const std::uint64_t offset = static_cast<std::uint64_t> (static_cast<const char*> (ptr) - getSpan (entry)->base);
        return static_cast<std::uint32_t> ((offset * m_classes[getTag (entry)].inverse) >> 32);
    }

    /** Check if a pointer to a slab is the start of a block. */
    bool
    isBlock (const void* ptr, std::uintptr_t entry) const
    {
        const typename SizeClasses::Info& info = m_classes[getTag (entry)];
        const std::uint32_t index = getBlockIndex (ptr, entry);
        return index < info.numBlocks &&
               getSpan (entry)->base + static_cast<size_type> (index) * info.size == ptr;
    }

    /** Take blocks from the slabs, and add slabs if necessary. */
    std::uint32_t
    takeBlocks (unsigned int sizeClass, void** blocks, std::uint32_t count)
    {
        const size_type size = m_classes[sizeClass].size;
        Center& center = m_centers[sizeClass];
        SlabLock lock (center.slabLock);
        std::uint32_t numTaken = 0;
        while (numTaken < count)
        {
            Span* span = center.slabs.first;
            if (span == nullptr)
            {
                span = allocateSlab (sizeClass);
                if (span == nullptr)
                {
                    break;
                }
                center.slabs.add (span);
            }
            const std::uint32_t numWanted = (std::min) (count - numTaken, span->numFree);
            const std::uint32_t end = numTaken + numWanted;
            std::uint32_t word = span->firstWord;
            while (numTaken < end)
            {
                std::uint32_t& bits = span->freeBits[word];
                while (bits != 0 && numTaken < end)
                {
                    blocks[numTaken++] = span->base + (word * 32 + getLowestBit (bits)) * size;
                    bits &= bits - 1;
                }
                word += bits == 0 ? 1 : 0;
            }
            span->firstWord = word;
            span->numFree -= numWanted;
            if (span->numFree == 0)
            {
                center.slabs.remove (span);
            }
        }
        // The last block is used first, so start with the lowest address.
        std::reverse (blocks, blocks + numTaken);
        return numTaken;
    }

    /**
     * Give blocks back to their slabs.  Blocks that are already there were freed
     * twice, which is reported at the end.
     */
    void
    giveBlocks (unsigned int sizeClass, void* const* blocks, std::uint32_t count)
    {
        const std::uint32_t numBlocks = m_classes[sizeClass].numBlocks;
        Center& center = m_centers[sizeClass];
        void* badBlock = nullptr;
        {
            SlabLock lock (center.slabLock);
            for (std::uint32_t i = 0; i < count; ++i)
            {
                const std::uintptr_t entry = m_frameMap.get (blocks[i]);
                if (getTag (entry) != sizeClass || !isBlock (blocks[i], entry))
                {
                    badBlock = blocks[i];
                    continue;
                }
                Span* span = getSpan (entry);
                const std::uint32_t index = getBlockIndex (blocks[i], entry);
                if (span->isFree (index))
                {
                    badBlock = blocks[i];
                    continue;
                }
                span->freeBits[index / 32] |= static_cast<std::uint32_t> (1) << (index % 32);
                span->firstWord = (std::min) (span->firstWord, index / 32);
                if (span->numFree++ == 0)
                {
                    // It is nearly full, so using it first lets others get empty.
                    center.slabs.add (span);
                }
                // Keep one empty slab, so that a single block does not move a slab
                // back and forth.
                if (span->numFree == numBlocks &&
                    (span->next != nullptr || span->prev != nullptr))
                {
                    center.slabs.remove (span);
                    freeSlab (span);
                }
            }
        }
        if (badBlock != nullptr)
        {
            reportError (badBlock, MEM_ERROR_DOUBLE_FREE, "an unused pointer was freed before", __FILE__, __LINE__);
        }
    }

    void
    freeEmptySlabs (unsigned int sizeClass)
    {
        Center& center = m_centers[sizeClass];
        SlabLock lock (center.slabLock);
        for (Span* span = center.slabs.first; span != nullptr; )
        {
            Span* next = span->next;
            if (span->numFree == m_classes[sizeClass].numBlocks)
            {
                center.slabs.remove (span);
                freeSlab (span);
            }
            span = next;
        }
    }

    Span*
    allocateSlab (unsigned int sizeClass)
    {
        const typename SizeClasses::Info& info = m_classes[sizeClass];
        Heap* heap;
        Span* span = allocateFrames (info.numFrames, heap);
        if (span == nullptr)
        {
            return nullptr;
        }
        HeapLock lock (heap->lock, std::adopt_lock);
        span->numFree = info.numBlocks;
        span->firstWord = 0;
        std::memset (span->freeBits, 0, sizeof (span->freeBits));
        std::memset (span->freeBits, 0xff, info.numBlocks / 32 * sizeof (std::uint32_t));
        if (info.numBlocks % 32 != 0)
        {
            span->freeBits[info.numBlocks / 32] = (static_cast<std::uint32_t> (1) << (info.numBlocks % 32)) - 1;
        }
        for (size_type i = 0; i < info.numFrames; ++i)
        {
            m_frameMap.set (span->base + i * SizeClasses::FRAME_SIZE, toEntry (span, sizeClass));
        }
        return span;
    }

    // -- large allocations ---------------------------------------------------

    /**
     * @param   extraSize
     *          room for the memory to grow in place.
     */
    COOKMEM_NOINLINE T*
    allocateLarge (size_type size, size_type alignment, size_type extraSize = 0)
    {
        if (size > MAX_REQUEST || alignment > MAX_REQUEST)
        {
            return finishAllocation (nullptr, size, MEM_ALLOC_BIG);
        }
        // At least one byte, also for a size of 0 with a large alignment.
        const size_type total = (std::max) (size + m_overhead + extraSize, static_cast<size_type> (1));
        const bool isDirect = total >= MIN_DIRECT_SIZE || alignment >= MIN_DIRECT_SIZE;
        void* ptr = tryAllocateLarge (total, alignment, isDirect);
        if (ptr == nullptr && extraSize != 0)
        {
            // The caller tries it again without the extra size.
            return nullptr;
        }
        if (ptr == nullptr)
        {
            releaseEmptySegments ();
            ptr = tryAllocateLarge (total, alignment, isDirect);
        }
        return finishAllocation (ptr, size, isDirect ? MEM_ALLOC_ARENA : MEM_ALLOC_TREE);
    }

    void*
    tryAllocateLarge (size_type total, size_type alignment, bool isDirect)
    {
        if (isDirect)
        {
            return allocateDirect (total, alignment);
        }
        const size_type numFrames = toFrames (total);
        // Frames are aligned to their size.
        const size_type numExtra = alignment <= SizeClasses::FRAME_SIZE ? 0 : (alignment >> SizeClasses::FRAME_SHIFT) - 1;
        Segment* released = nullptr;
        char* base = nullptr;
        Heap* heap;
        Span* span = allocateFrames (numFrames + numExtra, heap);
        if (span == nullptr)
        {
            return nullptr;
        }
        {
            HeapLock lock (heap->lock, std::adopt_lock);
            if (numExtra != 0)
            {
                const size_type numLead = (static_cast<size_type> (0) - reinterpret_cast<std::uintptr_t> (span->base)) %
                                          alignment >> SizeClasses::FRAME_SHIFT;
                if (numLead != 0)
                {
                    Span* lead = span;
                    span = splitSpan (lead, numLead);
                    // Without memory for the Span, all of the frames are freed.
                    addFreeSpan (lead, released);
                }
                if (span != nullptr)
                {
                    freeTail (span, numFrames, released);
                }
            }
            if (span != nullptr)
            {
                m_frameMap.set (span->base, toEntry (span, TAG_LARGE));
                base = span->base;
            }
        }
        freeSegments (released);
        return base;
    }

    static size_type
    toFrames (size_type size) { return (size + SizeClasses::FRAME_SIZE - 1) >> SizeClasses::FRAME_SHIFT; }

    COOKMEM_NOINLINE void
    deallocateLarge (T* ptr)
    {
        const std::uintptr_t entry = getUsedEntry (ptr);
        logDeallocation (ptr, checkSize (ptr, entry));
        Span* span = getSpan (entry);
        if (getTag (entry) == TAG_LARGE)
        {
            Segment* released = nullptr;
            {
                HeapLock lock (span->segment->heap->lock);
                addFreeSpan (span, released);
            }
            freeSegments (released);
            return;
        }
        void* raw = span->raw;
        const size_type rawSize = span->rawSize;
        {
            HeapLock lock (m_heaps[0].lock);
            m_frameMap.set (ptr, 0);
            m_heaps[0].directSpans.remove (span);
            recycleSpan (m_heaps[0], span);
        }
        logFreeSegment (raw, rawSize);
        m_arena.freeSegment (raw, rawSize);
    }

    /** Allocate memory with a segment of its own. */
    void*
    allocateDirect (size_type total, size_type alignment)
    {
        // With at least a frame, no other memory of the pool starts in the same frame,
        // so the frame map can tell them apart.
        total = (std::max) (total, +SizeClasses::FRAME_SIZE);
        size_type rawSize = (total + (alignment <= ALLOCATION_ALIGNMENT ? 0 : alignment) + 4095) & ~static_cast<size_type> (4095);
        void* raw = m_arena.getSegment (rawSize);
        logGetSegment (raw, rawSize);
        if (raw == nullptr)
        {
            return nullptr;
        }
        char* base = alignUp (raw, alignment);
        {
            HeapLock lock (m_heaps[0].lock);
            // Only the first frame is used, but resizing checks all of the segment.
            Span* span = FrameMap::canHold (raw, rawSize) &&
                         m_frameMap.add (base, 1) ? createSpan (m_heaps[0]) : nullptr;
            if (span != nullptr)
            {
                span->base = base;
                span->numFrames = 0;
                span->segment = nullptr;
                span->raw = raw;
                span->rawSize = rawSize;
                addDirect (span);
                return base;
            }
        }
        logFreeSegment (raw, rawSize);
        m_arena.freeSegment (raw, rawSize);
        return nullptr;
    }

    void
    addDirect (Span* span)
    {
        // Other segments only use frames that are entirely in them.
        m_frameMap.set (span->base, toEntry (span, TAG_DIRECT));
        m_heaps[0].directSpans.add (span);
    }

    static char*
    alignUp (void* ptr, size_type alignment)
    {
        const std::uintptr_t address = reinterpret_cast<std::uintptr_t> (ptr);
        return static_cast<char*> (ptr) + ((static_cast<std::uintptr_t> (0) - address) & (alignment - 1));
    }

    /** Resize the segment of a direct allocation, if the arena can do this. */
    T*
    resizeDirect (PoolArena&, Span*, size_type, std::false_type)
    {
        return nullptr;
    }

    // This is a template, since explicit instantiation must not need resizeSegment ()
    // of an arena that does not have it.
    template<class A>
    T*
    resizeDirect (A& arena, Span* span, size_type size, std::true_type)
    {
        char* oldBase = span->base;
        const std::uintptr_t oldEntry = toEntry (span, TAG_DIRECT);
        const size_type oldSize = readSize (oldBase, oldEntry);
        void* oldRaw = span->raw;
        const size_type oldRawSize = span->rawSize;
        const size_type offset = static_cast<size_type> (oldBase - static_cast<char*> (oldRaw));
        const size_type newRawSize = (offset + size + m_overhead + 4095) & ~static_cast<size_type> (4095);
        if (newRawSize <= oldRawSize)
        {
            return nullptr;
        }
        // After the memory moved, it is too late for an error.
        void* leaf = FrameMap::createLeaf ();
        if (leaf == nullptr)
        {
            return nullptr;
        }
        {
            HeapLock lock (m_heaps[0].lock);
            // Take it out of the map first.  Once it moved, another thread can get
            // a segment at the old address.
            m_frameMap.set (oldBase, 0);
            m_heaps[0].directSpans.remove (span);
        }
        // It is also logged before this, as if the memory was freed.
        logDeallocation (oldBase, oldSize);
        logFreeSegment (oldRaw, oldRawSize);
        void* newRaw = arena.resizeSegment (oldRaw, oldRawSize, newRawSize);
        bool isUsable;
        {
            HeapLock lock (m_heaps[0].lock);
            if (newRaw != nullptr)
            {
                span->raw = newRaw;
                span->rawSize = newRawSize;
                span->base = static_cast<char*> (newRaw) + offset;
            }
            m_frameMap.addFrame (span->base, leaf);
            isUsable = FrameMap::canHold (span->raw, span->rawSize);
            if (isUsable)
            {
                addDirect (span);
            }
            else
            {
                // The pool still frees the segment at the end.
                m_heaps[0].directSpans.add (span);
            }
        }
        logGetSegment (span->raw, span->rawSize);
        if (!isUsable)
        {
            reportError (oldBase, MEM_ERROR_GENERAL, "the arena moved a segment to an address above 48 bits", __FILE__, __LINE__);
        }
        if (newRaw == nullptr)
        {
            // The memory did not change.
            logAllocation (oldBase, oldSize, MEM_ALLOC_ARENA);
            return nullptr;
        }
        return finishAllocation (span->base, size, MEM_ALLOC_ARENA);
    }

    /** Resize memory in use in place, if possible. */
    bool
    resizeUsed (T* ptr, std::uintptr_t entry, size_type oldSize, size_type size)
    {
        if (getTag (entry) == TAG_LARGE)
        {
            Segment* released = nullptr;
            bool isResized;
            {
                HeapLock lock (getSpan (entry)->segment->heap->lock);
                isResized = resizeFrames (getSpan (entry),
                                          (std::max) (toFrames (size + m_overhead), static_cast<size_type> (1)),
                                          released);
                if (isResized)
                {
                    // Before another thread can get frames that are no longer used.
                    finishResize (ptr, entry, oldSize, size);
                }
            }
            freeSegments (released);
            return isResized;
        }
        if (size + m_overhead > getCapacity (ptr, entry))
        {
            return false;
        }
        finishResize (ptr, entry, oldSize, size);
        return true;
    }

    void
    finishResize (T* ptr, std::uintptr_t entry, size_type oldSize, size_type size)
    {
        writeSize (ptr, entry, size);
        if (LOGGING)
        {
            logReallocation (ptr, oldSize, readSize (ptr, entry));
        }
    }

    // -- frames.  These functions need the lock of the heap, unless noted. ----

    bool
    resizeFrames (Span* span, size_type numFrames, Segment*& released)
    {
        if (numFrames <= span->numFrames)
        {
            freeTail (span, numFrames, released);
            return true;
        }
        Span* next = getNextFree (span);
        if (next == nullptr || span->numFrames + next->numFrames < numFrames)
        {
            return false;
        }
        removeFreeSpan (next);
        const size_type numAll = span->numFrames + next->numFrames;
        const size_type numRest = numAll - numFrames;
        span->numFrames = numFrames;
        if (numRest != 0)
        {
            next->base = getEnd (span);
            next->numFrames = numRest;
            linkFreeSpan (next);
        }
        else
        {
            recycleSpan (*span->segment->heap, next);
        }
        return true;
    }

    /**
     * Free the frames of memory in use after the first ones.
     *
     * @param [in,out]  released
     *          a list of segments that the caller must free after unlocking.
     */
    void
    freeTail (Span* span, size_type numFrames, Segment*& released)
    {
        if (numFrames == span->numFrames)
        {
            return;
        }
        Span* tail = splitSpan (span, numFrames);
        if (tail != nullptr)
        {
            addFreeSpan (tail, released);
        }
    }

    /**
     * Split a span that is not in a bin.
     *
     * @return  the second part, or nullptr if there is no memory for its Span.
     */
    Span*
    splitSpan (Span* span, size_type numFrames)
    {
        Span* rest = createSpan (*span->segment->heap);
        if (rest != nullptr)
        {
            rest->segment = span->segment;
            rest->base = span->base + (numFrames << SizeClasses::FRAME_SHIFT);
            rest->numFrames = span->numFrames - numFrames;
            span->numFrames = numFrames;
        }
        return rest;
    }

    static char*
    getEnd (const Span* span) { return span->base + (span->numFrames << SizeClasses::FRAME_SHIFT); }

    static bool
    isInSegment (const Segment* segment, const char* ptr)
    {
        return ptr >= segment->base && ptr < segment->base + (segment->numFrames << SizeClasses::FRAME_SHIFT);
    }

    Span*
    getNextFree (Span* span)
    {
        const char* end = getEnd (span);
        if (!isInSegment (span->segment, end))
        {
            return nullptr;
        }
        const std::uintptr_t entry = m_frameMap.get (end);
        return getTag (entry) == TAG_FREE ? getSpan (entry) : nullptr;
    }

    Span*
    getPrevFree (Span* span)
    {
        if (span->base == span->segment->base)
        {
            return nullptr;
        }
        const std::uintptr_t entry = m_frameMap.get (span->base - 1);
        return getTag (entry) == TAG_FREE ? getSpan (entry) : nullptr;
    }

    bool
    isEmpty (const Segment* segment) const
    {
        const std::uintptr_t entry = m_frameMap.get (segment->base);
        return getTag (entry) == TAG_FREE && getSpan (entry)->numFrames == segment->numFrames;
    }

    static unsigned int
    getFreeBin (size_type numFrames)
    {
        if (numFrames <= 32)
        {
            return static_cast<unsigned int> (numFrames);
        }
        unsigned int shift = 3;
        while (numFrames >> shift >= 8)
        {
            ++shift;
        }
        // The highest 3 bits are 4 to 7.
        return 33 + (shift - 3) * 4 + static_cast<unsigned int> (numFrames >> shift) - 4;
    }

    /** Put a free span in its bin and in the frame map. */
    void
    linkFreeSpan (Span* span)
    {
        const std::uintptr_t entry = toEntry (span, TAG_FREE);
        m_frameMap.set (span->base, entry);
        m_frameMap.set (getEnd (span) - 1, entry);
        Heap& heap = *span->segment->heap;
        const unsigned int bin = getFreeBin (span->numFrames);
        heap.freeBins[bin].add (span);
        heap.freeBinMap[bin / 32] |= static_cast<std::uint32_t> (1) << (bin % 32);
        heap.numFreeFrames.store (heap.numFreeFrames.load (std::memory_order_relaxed) + span->numFrames, std::memory_order_relaxed);
        if (span->numFrames == span->segment->numFrames)
        {
            heap.numEmptyFrames += span->numFrames;
            m_numEmptyFrames.fetch_add (span->numFrames, std::memory_order_relaxed);
        }
    }

    /** The reverse of linkFreeSpan (). */
    void
    removeFreeSpan (Span* span)
    {
        m_frameMap.set (span->base, 0);
        m_frameMap.set (getEnd (span) - 1, 0);
        Heap& heap = *span->segment->heap;
        const unsigned int bin = getFreeBin (span->numFrames);
        heap.freeBins[bin].remove (span);
        if (heap.freeBins[bin].first == nullptr)
        {
            heap.freeBinMap[bin / 32] &= ~(static_cast<std::uint32_t> (1) << (bin % 32));
        }
        heap.numFreeFrames.store (heap.numFreeFrames.load (std::memory_order_relaxed) - span->numFrames, std::memory_order_relaxed);
        if (span->numFrames == span->segment->numFrames)
        {
            heap.numEmptyFrames -= span->numFrames;
            heap.lowestEmptyFrames = (std::min) (heap.lowestEmptyFrames, heap.numEmptyFrames);
            m_numEmptyFrames.fetch_sub (span->numFrames, std::memory_order_relaxed);
        }
    }

    /**
     * Free a span that was in use, and merge it with free ones next to it.
     *
     * @param [in,out]  released
     *          a list of segments that the caller must free after unlocking.
     */
    void
    addFreeSpan (Span* span, Segment*& released)
    {
        Heap& heap = *span->segment->heap;
        m_frameMap.set (span->base, 0);
        Span* next = getNextFree (span);
        if (next != nullptr)
        {
            removeFreeSpan (next);
            span->numFrames += next->numFrames;
            recycleSpan (heap, next);
        }
        Span* prev = getPrevFree (span);
        if (prev != nullptr)
        {
            removeFreeSpan (prev);
            prev->numFrames += span->numFrames;
            recycleSpan (heap, span);
            span = prev;
        }
        linkFreeSpan (span);

        // Getting memory from the system again is slow, since each page has to be
        // cleared.  So keep empty segments, up to a limit, as long as they are used
        // from time to time.
        if (++heap.numCalls % 256 == 0 && heap.isTrimDue ())
        {
            unlinkEmptySegments (heap, heap.numEmptyFrames - heap.lowestEmptyFrames / 2, released);
            heap.lowestEmptyFrames = heap.numEmptyFrames;
        }
        const size_type maxEmpty = (std::max) (m_numFrames.load (std::memory_order_relaxed) / 2, +MIN_KEPT_FRAMES);
        const size_type numEmpty = m_numEmptyFrames.load (std::memory_order_relaxed);
        if (numEmpty > maxEmpty && heap.numEmptyFrames != 0)
        {
            const size_type excess = numEmpty - maxEmpty;
            unlinkEmptySegments (heap, heap.numEmptyFrames > excess ? heap.numEmptyFrames - excess : 0, released);
        }
    }

    /** Free a slab. */
    void
    freeSlab (Span* span)
    {
        Segment* released = nullptr;
        {
            HeapLock lock (span->segment->heap->lock);
            for (size_type i = 0; i < span->numFrames; ++i)
            {
                m_frameMap.set (span->base + i * SizeClasses::FRAME_SIZE, 0);
            }
            addFreeSpan (span, released);
        }
        freeSegments (released);
    }

    /**
     * Find free frames, or get a segment.  This locks the heap.
     *
     * @param [out] heap
     *          the heap of the frames, which stays locked if there is a result.
     * @return  a Span without entries in the frame map, or nullptr.
     */
    Span*
    allocateFrames (size_type numFrames, Heap*& heap)
    {
        heap = &lockAnyHeap ();
        Span* span = findFreeSpan (*heap, numFrames);
        if (span == nullptr && hasManyFreeFrames ())
        {
            span = findInOtherHeaps (numFrames, heap);
        }
        if (span == nullptr && addSegment (*heap, numFrames))
        {
            span = findFreeSpan (*heap, numFrames);
        }
        if (span == nullptr)
        {
            heap->lock.unlock ();
            // The other heaps may have free frames.
            for (unsigned int i = 0; i < getNumHeaps () && span == nullptr; ++i)
            {
                heap = &m_heaps[i];
                heap->lock.lock ();
                span = findFreeSpan (*heap, numFrames);
                if (span == nullptr)
                {
                    heap->lock.unlock ();
                }
            }
            if (span == nullptr)
            {
                return nullptr;
            }
        }
        removeFreeSpan (span);
        if (span->numFrames != numFrames)
        {
            Span* rest = splitSpan (span, numFrames);
            // Without memory for another Span, all of the frames are used.
            if (rest != nullptr)
            {
                linkFreeSpan (rest);
            }
        }
        return span;
    }

    /**
     * Check if more than two thirds of the frames are free, and more than what is kept
     * anyway.  Then it is better to use them than to get another segment, although this
     * can disturb other threads.  With a lower limit, large blocks are slower if there are
     * more threads than processors.
     */
    bool
    hasManyFreeFrames () const
    {
        // Other threads can change the numbers meanwhile, so this is an estimate.
        const size_type numFrames = m_numFrames.load (std::memory_order_relaxed);
        if (numFrames <= MIN_KEPT_FRAMES)
        {
            return false;
        }
        size_type numFree = 0;
        for (unsigned int i = 0; i < getNumHeaps (); ++i)
        {
            numFree += m_heaps[i].numFreeFrames.load (std::memory_order_relaxed);
        }
        return numFree > MIN_KEPT_FRAMES &&
               numFree > numFrames / 3 * 2;
    }

    /**
     * Find free frames in the heaps that are not locked.  The thread does not become the
     * user of the heap, since it stays with its own.
     *
     * @param [in,out]  heap
     *          the locked heap.  If there is a result, this heap is unlocked and replaced
     *          with the one of the result, which is locked.
     */
    Span*
    findInOtherHeaps (size_type numFrames, Heap*& heap)
    {
        for (unsigned int i = 0; i < getNumHeaps (); ++i)
        {
            Heap& other = m_heaps[i];
            // Waiting for a lock here could be a deadlock, since this thread has one already.
            if (&other == heap ||
                other.numFreeFrames.load (std::memory_order_relaxed) < numFrames ||
                !other.lock.tryLock ())
            {
                continue;
            }
            Span* span = findFreeSpan (other, numFrames);
            if (span != nullptr)
            {
                heap->lock.unlock ();
                heap = &other;
                return span;
            }
            other.lock.unlock ();
        }
        return nullptr;
    }

    unsigned int
    getNumHeaps () const { return m_numHeaps.load (std::memory_order_acquire); }

    static unsigned int
    chooseMaxHeaps ()
    {
        // This is 0 if the number is not known.
        const unsigned int numCpus = std::thread::hardware_concurrency ();
        // With only one heap for each hardware thread, a program with more threads than
        // that would often wait for a lock.  Many more heaps make large blocks slower.
        return numCpus == 0 ? 24 : (std::min) (numCpus + (numCpus + 1) / 2, +MAX_HEAPS);
    }

    /**
     * Lock the heap that the thread used last.  If another thread allocates from it too,
     * both would keep disturbing each other, so this thread uses another heap from now on.
     *
     * If no other thread allocated from it, the lock is mostly taken for a short time to
     * free memory.  Then this waits, but not longer than about 10 ms.  Otherwise the
     * thread would leave the free memory of each heap behind, and get more segments for
     * the next one.
     */
    Heap&
    lockAnyHeap ()
    {
        ThreadState& state = getThreadState ();
        unsigned int& index = state.heap;
        unsigned int count = getNumHeaps ();
        index %= count;
        if (m_heaps[index].user.load (std::memory_order_relaxed) == &state)
        {
            // There must be a limit.  The thread can have the lock itself, if it is in a
            // function of the arena or the logger, and others can take it again and again.
            SharedLock& lock = m_heaps[index].lock;
            if (tryLockForShortTime ([&lock] { return lock.tryLock (); }))
            {
                // Another thread can have used the heap meanwhile.
                m_heaps[index].user.store (&state, std::memory_order_relaxed);
                return m_heaps[index];
            }
        }
        for (unsigned int i = 0; i <= count; ++i)
        {
            if (m_heaps[index].lock.tryLock ())
            {
                m_heaps[index].user.store (&state, std::memory_order_relaxed);
                return m_heaps[index];
            }
            if (count < m_maxHeaps &&
                m_numHeaps.compare_exchange_strong (count, count + 1, std::memory_order_acq_rel))
            {
                index = count++;
            }
            else
            {
                index = (index + 1) % count;
            }
        }
        m_heaps[index].lock.lock ();
        m_heaps[index].user.store (&state, std::memory_order_relaxed);
        return m_heaps[index];
    }

    Span*
    findFreeSpan (const Heap& heap, size_type numFrames) const
    {
        const unsigned int bin = getFreeBin (numFrames);
        Span* best = nullptr;
        if (bin > 32)
        {
            // Not all spans in this bin are large enough.
            for (Span* span = heap.freeBins[bin].first; span != nullptr; span = span->next)
            {
                if (span->numFrames >= numFrames &&
                    (best == nullptr || span->numFrames < best->numFrames))
                {
                    best = span;
                }
            }
        }
        else
        {
            best = heap.freeBins[bin].first;
        }
        if (best != nullptr)
        {
            return best;
        }
        unsigned int next = bin + 1;
        for (unsigned int word = next / 32; word < NUM_BIN_WORDS; ++word)
        {
            const std::uint32_t bits = heap.freeBinMap[word] & (word == next / 32 ? ~static_cast<std::uint32_t> (0) << (next % 32)
                                                                               : ~static_cast<std::uint32_t> (0));
            if (bits != 0)
            {
                return heap.freeBins[word * 32 + getLowestBit (bits)].first;
            }
        }
        return nullptr;
    }

    bool
    addSegment (Heap& heap, size_type numFrames)
    {
        // The segment may not start at a frame.
        const size_type minSize = (numFrames + 1) << SizeClasses::FRAME_SHIFT;
        // Large segments are rarely empty, so their memory is used again sooner.
        const size_type growth = heap.numFrames << SizeClasses::FRAME_SHIFT;
        const size_type goodSize = (std::max) (minSize, (std::min) ((std::max) (growth, +MIN_SEGMENT_SIZE), +MAX_SEGMENT_SIZE));

        size_type rawSize = goodSize;
        void* raw = m_arena.getSegment (rawSize);
        logGetSegment (raw, rawSize);
        if (raw == nullptr && minSize < goodSize)
        {
            rawSize = minSize;
            raw = m_arena.getSegment (rawSize);
            logGetSegment (raw, rawSize);
        }
        if (raw == nullptr)
        {
            return false;
        }
        Segment* segment = nullptr;
        Span* span = nullptr;
        if (m_frameMap.add (raw, rawSize))
        {
            segment = createSegment (heap);
            span = segment == nullptr ? nullptr : createSpan (heap);
        }
        if (span == nullptr)
        {
            if (segment != nullptr)
            {
                recycleSegment (heap, segment);
            }
            logFreeSegment (raw, rawSize);
            m_arena.freeSegment (raw, rawSize);
            return false;
        }
        segment->heap = &heap;
        segment->raw = raw;
        segment->rawSize = rawSize;
        segment->base = alignUp (raw, SizeClasses::FRAME_SIZE);
        segment->numFrames = static_cast<size_type> (static_cast<char*> (raw) + rawSize - segment->base) >> SizeClasses::FRAME_SHIFT;
        segment->prev = nullptr;
        segment->next = heap.segments;
        if (heap.segments != nullptr)
        {
            heap.segments->prev = segment;
        }
        heap.segments = segment;
        heap.numFrames += segment->numFrames;
        m_numFrames.fetch_add (segment->numFrames, std::memory_order_relaxed);

        span->segment = segment;
        span->base = segment->base;
        span->numFrames = segment->numFrames;
        linkFreeSpan (span);
        return true;
    }

    /**
     * Remove empty segments from a heap.
     *
     * @param   maxFrames
     *          the number of frames in empty segments that can stay.
     * @param [in,out]  released
     *          a list of segments that the caller must free after unlocking.
     */
    void
    unlinkEmptySegments (Heap& heap, size_type maxFrames, Segment*& released)
    {
        for (Segment* segment = heap.segments; segment != nullptr && heap.numEmptyFrames > maxFrames; )
        {
            Segment* next = segment->next;
            if (isEmpty (segment))
            {
                Span* span = getSpan (m_frameMap.get (segment->base));
                removeFreeSpan (span);
                recycleSpan (heap, span);
                heap.numFrames -= segment->numFrames;
                m_numFrames.fetch_sub (segment->numFrames, std::memory_order_relaxed);
                (segment->prev != nullptr ? segment->prev->next : heap.segments) = next;
                if (next != nullptr)
                {
                    next->prev = segment->prev;
                }
                segment->next = released;
                released = segment;
            }
            segment = next;
        }
    }

    /** Free a list of segments that were unlinked.  This needs no lock. */
    void
    freeSegments (Segment* segment)
    {
        while (segment != nullptr)
        {
            Segment* next = segment->next;
            logFreeSegment (segment->raw, segment->rawSize);
            m_arena.freeSegment (segment->raw, segment->rawSize);
            Heap& heap = *segment->heap;
            HeapLock lock (heap.lock);
            recycleSegment (heap, segment);
            segment = next;
        }
    }

    /** Free all segments, also those in use.  No other thread may use the pool. */
    void
    releaseSegments ()
    {
        for (unsigned int h = 0; h < getNumHeaps (); ++h)
        {
            Heap& heap = m_heaps[h];
            while (heap.segments != nullptr)
            {
                Segment* segment = heap.segments;
                heap.segments = segment->next;
                for (size_type pos = 0; pos < segment->numFrames; )
                {
                    const char* base = segment->base + (pos << SizeClasses::FRAME_SHIFT);
                    Span* span = getSpan (m_frameMap.get (base));
                    pos += span->numFrames;
                    for (size_type i = 0; i < span->numFrames; ++i)
                    {
                        m_frameMap.set (base + i * SizeClasses::FRAME_SIZE, 0);
                    }
                    recycleSpan (heap, span);
                }
                logFreeSegment (segment->raw, segment->rawSize);
                m_arena.freeSegment (segment->raw, segment->rawSize);
                recycleSegment (heap, segment);
            }
            while (heap.directSpans.first != nullptr)
            {
                Span* span = heap.directSpans.first;
                heap.directSpans.remove (span);
                // After an error in resizeDirect (), the entry can be that of other memory.
                if (m_frameMap.get (span->base) == toEntry (span, TAG_DIRECT))
                {
                    m_frameMap.set (span->base, 0);
                }
                logFreeSegment (span->raw, span->rawSize);
                m_arena.freeSegment (span->raw, span->rawSize);
                recycleSpan (heap, span);
            }
            for (unsigned int i = 0; i < NUM_FREE_BINS; ++i)
            {
                heap.freeBins[i] = SpanList ();
            }
            std::memset (heap.freeBinMap, 0, sizeof (heap.freeBinMap));
            heap.numFrames = 0;
            heap.numEmptyFrames = 0;
            heap.lowestEmptyFrames = 0;
            heap.numFreeFrames.store (0, std::memory_order_relaxed);
        }
        m_numFrames.store (0, std::memory_order_relaxed);
        m_numEmptyFrames.store (0, std::memory_order_relaxed);
    }

    /** Check if an address is in any segment.  This locks each heap. */
    bool
    containsAddress (T* ptr)
    {
        const char* address = toChar (ptr);
        for (unsigned int h = 0; h < getNumHeaps (); ++h)
        {
            Heap& heap = m_heaps[h];
            HeapLock lock (heap.lock);
            for (const Segment* segment = heap.segments; segment != nullptr; segment = segment->next)
            {
                if (address >= static_cast<const char*> (segment->raw) &&
                    address < static_cast<const char*> (segment->raw) + segment->rawSize)
                {
                    return true;
                }
            }
            for (const Span* span = heap.directSpans.first; span != nullptr; span = span->next)
            {
                if (address >= static_cast<const char*> (span->raw) &&
                    address < static_cast<const char*> (span->raw) + span->rawSize)
                {
                    return true;
                }
            }
        }
        return false;
    }

    // A Segment uses the memory of a Span, so that there is one list of both.  They
    // are aligned to 64 bytes for the tags in the frame map.
    static const size_type  SPAN_SIZE = (sizeof (Span) + TAG_MASK) & ~static_cast<size_type> (TAG_MASK);

    Span*
    createSpan (Heap& heap)
    {
        if (heap.unusedSpans == nullptr)
        {
            MetadataBlock* block = static_cast<MetadataBlock*> (std::malloc (+MetadataBlock::SIZE));
            if (block == nullptr)
            {
                return nullptr;
            }
            block->next = heap.blocks;
            heap.blocks = block;
            char* end = static_cast<char*> (static_cast<void*> (block)) + MetadataBlock::SIZE;
            for (char* pos = alignUp (block + 1, TAG_MASK + 1); pos + SPAN_SIZE <= end; pos += SPAN_SIZE)
            {
                recycleSpan (heap, static_cast<Span*> (static_cast<void*> (pos)));
            }
        }
        Span* span = heap.unusedSpans;
        heap.unusedSpans = span->next;
        return span;
    }

    void
    recycleSpan (Heap& heap, Span* span)
    {
        span->next = heap.unusedSpans;
        heap.unusedSpans = span;
    }

    Segment*
    createSegment (Heap& heap) { return static_cast<Segment*> (static_cast<void*> (createSpan (heap))); }

    void
    recycleSegment (Heap& heap, Segment* segment) { recycleSpan (heap, static_cast<Span*> (static_cast<void*> (segment))); }

    static_assert (sizeof (Segment) <= sizeof (Span), "A Segment uses the memory of a Span.");
    static_assert (SizeClasses::COUNT <= TAG_FREE, "The size classes must not be tags.");

    // Read by all threads for each call, and not changed.
    const SizeClasses           m_classes;
    FrameMap                    m_frameMap;
    Link*                       m_link;
    /** The same as m_link, but the address of no Link if each call has more to do. */
    const void*                 m_fastLink;
    const size_type             m_cookie;
    const std::uint8_t          m_paddingSize;
    /** The padding and the exact size, or 0 without padding. */
    const size_type             m_overhead;
    /** Changed to ask all threads to empty their caches. */
    std::atomic<std::uint32_t>  m_flushRequests;

    Center                      m_centers[SizeClasses::COUNT];
    char                        m_padding[CACHE_LINE];

    PoolArena                   m_arena;
    Logger                      m_logger;
    mutable OwnedLock           m_logMutex;

    std::atomic<unsigned int>   m_numHeaps;
    const unsigned int          m_maxHeaps;
    Heap*                       m_heaps;
    /** The number of frames of all heaps, and of those in empty segments. */
    std::atomic<size_type>      m_numFrames;
    std::atomic<size_type>      m_numEmptyFrames;

    // Protected by the mutex of m_link.
    ThreadCache*                m_caches;
    ThreadCache*                m_parkedCaches;
    unsigned int                m_numParkedCaches;
};

#undef COOKMEM_NOINLINE

}   // namespace cookmem

#endif  // COOK_MEM_GENERALPOOL_H
