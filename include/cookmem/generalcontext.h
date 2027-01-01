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
#ifndef COOK_MEM_GENERALCONTEXT_H
#define COOK_MEM_GENERALCONTEXT_H

#include <cstddef>
#include <cstdint>
#include <new>
#include <utility>

#include "config.h"
#include "context.h"
#include "generalpool.h"
#include "logger.h"
#include "mmaparena.h"

// This header is in cookmem_mt.h but not in cookmem.h, so that programs that do not share
// memory between threads do not need the C++ thread library.

namespace cookmem
{

/**
 * A general purpose memory context, which several threads can use at the same time.
 *
 * It is a replacement for malloc () and free () with the functions of a memory
 * context.  Each thread has a cache of free blocks, so most calls need no lock.
 * Memory allocated by one thread can be used, resized and freed by any other, also
 * after the first one exited.  See GeneralMemPool for how it works.
 *
 * It keeps more free memory than a MemContext: in the caches of the threads, and in
 * slabs for each size.  A MemContext for each thread needs less memory, but each can
 * then only be used by its thread.
 *
 * No other thread may use the context during a call of the destructor,
 * releaseAll (), releaseAllToSystem (), validate () or forEachAllocation ().
 * Threads that used it before can still be running, or exit.  All other functions
 * can be called by several threads at the same time.  As usual, two threads must not
 * use the same pointer without synchronization.
 *
 * Every call locks the logger, so threads then wait for each other.  There are two
 * exceptions (see LoggerFlags).  A logger with the flag LOGGER_THREAD_SAFE, such as
 * GeneralStatsLogger, is not locked for allocations and deallocations.  One with the flag
 * LOGGER_NO_ACTION, such as the default NoActionMemLogger, is only used for errors.
 *
 * @tparam  Arena
 *          the memory arena.  If it does not have the flag ARENA_THREAD_SAFE, the
 *          context locks it when it gets or frees a segment.  Then nothing else
 *          may use the arena at the same time.
 * @tparam  Logger
 *          the type of the logger, which is default-constructed.  Its functions must
 *          not use this context.
 */
template<class Arena, class Logger = NoActionMemLogger, class T = void>
class GeneralMemContext
{
public:
    /** The type of the memory pool that does the actual work. */
    typedef GeneralMemPool<Arena, Logger, T>  Pool;

    /** size type */
    typedef typename Pool::size_type        size_type;
    /** pointer difference type */
    typedef typename Pool::difference_type  difference_type;
    /** value type */
    typedef typename Pool::value_type       value_type;
    /** pointer type */
    typedef typename Pool::pointer          pointer;
    /** const pointer type */
    typedef typename Pool::const_pointer    const_pointer;

    /**
     * Constructor.
     *
     * @param   arena
     *          the arena to obtain memory segments from.  It must outlive
     *          this context.
     * @param   paddingSize
     *          the number of padding bytes (0 to MAX_PADDING_SIZE) added
     *          after each allocation to detect out-of-bounds writes.
     */
    explicit GeneralMemContext (Arena& arena,
                                std::uint8_t paddingSize = DEFAULT_PADDING_SIZE)
    : m_arena (arena),
      m_pool (arena, paddingSize)
    {
    }

    GeneralMemContext (const GeneralMemContext&) = delete;
    GeneralMemContext& operator= (const GeneralMemContext&) = delete;

    /**
     * Destructor.  It releases the memory of all threads.  No other thread may
     * use the context anymore, but threads that used it can still be running.
     */
    virtual ~GeneralMemContext ()
    {
    }

    /**
     * Allocate memory from the memory context.
     *
     * @param   size
     *          memory request size.
     * @return  the memory region that is at least the request size.
     *          nullptr if the request cannot be satisfied.
     */
    T*
    allocate (size_type size) { return m_pool.allocate (size); }

    /**
     * Allocate memory with an alignment larger than ALLOCATION_ALIGNMENT.  See
     * MemContext::allocateAligned ().
     *
     * @param   size
     *          memory request size.
     * @param   alignment
     *          the alignment of the returned pointer, a power of 2.
     * @return  the memory region, or nullptr if the alignment is not a power of
     *          2, or if the request cannot be satisfied.
     */
    T*
    allocateAligned (size_type size, size_type alignment) { return m_pool.allocateAligned (size, alignment); }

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
    callocate (size_type num, size_type size) { return m_pool.callocate (num, size); }

    /**
     * Change the size of allocated memory.  See MemContext::reallocate ().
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
    reallocate (T* ptr, size_type size) { return m_pool.reallocate (ptr, size); }

    /**
     * Resize memory without moving it.  See MemContext::resizeInPlace ().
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
    resizeInPlace (T* ptr, size_type size) { return m_pool.resizeInPlace (ptr, size); }

    /**
     * Free memory allocated by this context.
     *
     * A double free is reported if the memory was not reused or written in between.
     * It can also be found later, by a call that empties the cache of a thread.
     *
     * @param   ptr
     *          a piece of memory to be freed.  Nothing is done if it is nullptr.
     * @param   size
     *          not needed.
     */
    void
    deallocate (T* ptr, size_type size = 0) { m_pool.deallocate (ptr, size); }

    /**
     * Allocate memory for an object of type U and construct it, like new.  See
     * MemContext::create ().
     *
     * @param   args
     *          the arguments passed to the constructor of U.
     * @return  the new object.
     * @throws  std::bad_alloc
     *          if the memory cannot be allocated.
     */
    template<class U, class... Args>
    U*
    create (Args&&... args)
    {
        void* mem = allocateAligned (sizeof (U), alignof (U));
        if (mem == nullptr)
        {
            throw std::bad_alloc ();
        }
        try
        {
            return ::new (mem) U (std::forward<Args> (args)...);
        }
        catch (...)
        {
            deallocate (static_cast<T*> (mem));
            throw;
        }
    }

    /**
     * Destroy an object created by create (), like delete, on any thread.  See
     * MemContext::destroy ().
     *
     * @param   ptr
     *          the object to destroy.  Nothing is done if it is nullptr.
     */
    template<class U>
    void
    destroy (U* ptr)
    {
        if (ptr == nullptr)
        {
            return;
        }
        // The destructor runs before the memory is freed, also if it throws.
        DeallocateGuard guard (*this, static_cast<T*> (ObjectStart::get (ptr)));
        ptr->~U ();
    }

    /**
     * Gets the allocated size for a pointer.  See MemContext::getSize ().
     *
     * @param   ptr
     *          A pointer.
     * @return  the allocation size.  0 if the pointer is nullptr.
     */
    size_type
    getSize (T* ptr) { return m_pool.getUserSize (ptr); }

    /**
     * Release all the memory segments.  Every pointer allocated from this context
     * becomes invalid.
     *
     * No other thread may use the context during the call, since the memory that it
     * allocates could be released before it gets the pointer.
     */
    void
    releaseAll () { m_pool.releaseAll (); }

    /**
     * Release all the memory segments, then the segments cached by the arena, so
     * that the memory is returned to the system.
     *
     * No other thread may use the context during the call.
     */
    void
    releaseAllToSystem ()
    {
        m_pool.releaseAllToSystem ();
    }

    /**
     * Release the segments that are entirely free, after emptying the caches.  Other
     * threads empty theirs a bit later.  See GeneralMemPool::releaseEmptySegments ().
     */
    void
    releaseEmptySegments () { m_pool.releaseEmptySegments (); }

    /**
     * Validate the internal memory structures.  No other thread may use the context
     * during the call.
     */
    void
    validate () { m_pool.validate (); }

    /**
     * Check if a pointer is within the address space of segments owned by this
     * pool.  See MemContext::contains ().
     *
     * @param   ptr
     *          memory pointer
     * @param   checkUsed
     *          check the pointer if it is used.  Then no other thread may free or
     *          write the memory during the call.
     * @return  whether the memory address is in the space of segments.
     *          If checkUsed is true, the result is true only if the pointer
     *          is also marked as used.
     */
    bool
    contains (T* ptr, bool checkUsed = false) { return m_pool.contains (ptr, checkUsed); }

    /**
     * Call a visitor function for every allocation that has not been freed.  See
     * MemContext::forEachAllocation ().
     *
     * No other thread may use the context during the call.
     *
     * @param   visitor
     *          called as visitor (ptr, size) for each allocation.  It must not
     *          use this context, or wait for a thread that used it to exit.
     * @return  the number of allocations visited.
     */
    template<class Visitor>
    size_type
    forEachAllocation (Visitor visitor) { return m_pool.template forEachAllocation<Visitor&> (visitor); }

    /**
     * Call a visitor function for the logger, while no other thread uses it.  There
     * is only one.  If it has the flag LOGGER_THREAD_SAFE, other threads can still log
     * allocations and deallocations.
     *
     * @param   visitor
     *          called as visitor (logger).  It must not use this context.
     */
    template<class Visitor>
    void
    forEachLogger (Visitor visitor) { m_pool.template forEachLogger<Visitor&> (visitor); }

    /**
     * Set the maximum memory footprint limit.  Allocations that would need new
     * memory segments beyond this limit fail and return nullptr.  This can happen
     * although other threads have enough free blocks in their caches.
     *
     * @param   footprintLimit
     *          the maximum total size of the memory segments in bytes.
     *          0 means no limit.
     */
    void
    setFootprintLimit (size_type footprintLimit) { m_pool.setFootprintLimit (footprintLimit); }

    /** Get the memory footprint limit.  0 means no limit. */
    size_type
    getFootprintLimit () const { return m_pool.getFootprintLimit (); }

    /** Get the total size of the memory segments. */
    size_type
    getFootprint () const { return m_pool.getFootprint (); }

    /** Get the largest footprint so far. */
    size_type
    getMaxFootprint () const { return m_pool.getMaxFootprint (); }

    /** Get the number of padding bytes checked after each allocation. */
    std::uint8_t
    getPaddingSize () const { return m_pool.getPaddingSize (); }

    /**
     * Get the number of thread caches, including those that exited threads left for
     * new ones.
     */
    unsigned int
    getNumThreadCaches () const { return m_pool.getNumThreadCaches (); }

    /** Get the underlying memory arena. */
    Arena&
    getArena () { return m_arena; }

    /** Get the underlying memory arena. */
    const Arena&
    getArena () const { return m_arena; }

    /** Get the underlying memory pool. */
    Pool&
    getPool () { return m_pool; }

    /** Get the underlying memory pool. */
    const Pool&
    getPool () const { return m_pool; }

private:
    /** Deallocates memory at the end of a scope, also after an exception. */
    class DeallocateGuard
    {
    public:
        DeallocateGuard (GeneralMemContext& context, T* ptr)
        : m_context (context),
          m_ptr (ptr)
        {
        }

        // deallocate () throws if it detects an error.
        ~DeallocateGuard () noexcept (false)
        {
            m_context.deallocate (m_ptr);
        }

        DeallocateGuard (const DeallocateGuard&) = delete;
        DeallocateGuard& operator= (const DeallocateGuard&) = delete;

    private:
        GeneralMemContext&   m_context;
        T*                  m_ptr;
    };

    Arena&  m_arena;
    Pool    m_pool;
};

/**
 * Internal use.
 */
template<class Arena>
struct GeneralMemContainer
{
    /** the arena owned by the memory context */
    Arena   arena;

    GeneralMemContainer ()
    : arena ()
    {
    }
};

/**
 * A GeneralMemContext with an arena of its own, for arenas that have a default
 * constructor.
 */
template<class Arena = MmapArena, class Logger = NoActionMemLogger, class T = void>
class SimpleGeneralMemContext : private GeneralMemContainer<Arena>, public GeneralMemContext<Arena, Logger, T>
{
public:
    /** The type that holds the arena. */
    typedef GeneralMemContainer<Arena>                       Container;
    /** The type of the base memory context. */
    typedef GeneralMemContext<Arena, Logger, T>    MemCtx;

    /**
     * Constructor.
     *
     * @param   paddingSize
     *          the number of padding bytes (0 to MAX_PADDING_SIZE) added
     *          after each allocation to detect out-of-bounds writes.
     */
    explicit SimpleGeneralMemContext (std::uint8_t paddingSize = DEFAULT_PADDING_SIZE)
    : Container (),
      MemCtx (Container::arena, paddingSize)
    {
    }
};

}   // namespace cookmem

#endif  // COOK_MEM_GENERALCONTEXT_H
