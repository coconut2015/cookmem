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
#include <cookmem/allocator.h>
#include <cookmem/mallocarena.h>

#include <cstdint>
#include <list>
#include <limits>
#include <map>
#include <memory>
#include <new>
#include <type_traits>
#include <vector>

#include "unittest.h"

struct StaticAllocatorTestTag;
typedef cookmem::SimpleMemContext<cookmem::MmapArena> ScopedContext;
typedef cookmem::Allocator<
    int,
    cookmem::TLSContextProvider<
        ScopedContext,
        StaticAllocatorTestTag> > StaticIntAllocator;

struct TrackingArena
{
    cookmem::MmapArena arena;
    static std::size_t allocatedSegments;
    static std::size_t freedSegments;

    void*
    getSegment (std::size_t& size)
    {
        void* ptr = arena.getSegment (size);
        if (ptr != nullptr)
        {
            ++allocatedSegments;
        }
        return ptr;
    }

    bool
    freeSegment (void* ptr, std::size_t size)
    {
        const bool error = arena.freeSegment (ptr, size);
        if (!error)
        {
            ++freedSegments;
        }
        return error;
    }
};

std::size_t TrackingArena::allocatedSegments = 0;
std::size_t TrackingArena::freedSegments = 0;

struct ScopedAllocatorTestTag;
typedef cookmem::SimpleMemContext<TrackingArena> TrackedContext;
typedef cookmem::Allocator<
    int,
    cookmem::TLSContextProvider<TrackedContext, ScopedAllocatorTestTag> > ScopedIntAllocator;

struct SharedArenaTestTag;
typedef cookmem::CachedMemContext<TrackingArena> SharedArenaContext;
typedef cookmem::Allocator<
    int,
    cookmem::TLSContextProvider<SharedArenaContext, SharedArenaTestTag> > SharedArenaIntAllocator;

static int
test1 ()
{
    typedef cookmem::Allocator<int> IntAllocator;
    IntAllocator::context_type context;
    IntAllocator allocator (context);

    std::vector<int, IntAllocator> values (allocator);
    values.push_back (42);
    values.push_back (7);

    std::list<int, IntAllocator> linkedValues (allocator);
    linkedValues.push_back (values[0]);
    linkedValues.push_back (values[1]);

    ASSERT_EQ (2UL, values.size ());
    ASSERT_EQ (2UL, linkedValues.size ());
    ASSERT_EQ (42, linkedValues.front ());
    ASSERT_EQ (7, linkedValues.back ());
    return 0;
}

static int
testAllocatorOperations ()
{
    typedef cookmem::Allocator<int> IntAllocator;
    typedef IntAllocator::rebind<char>::other CharAllocator;
    IntAllocator::context_type context;
    IntAllocator allocator (context);
    IntAllocator copiedAllocator (allocator);
    CharAllocator reboundAllocator (allocator);
    IntAllocator::context_type otherContext;
    IntAllocator otherAllocator (otherContext);

    ASSERT_EQ (&context, &copiedAllocator.getContext ());
    ASSERT_EQ (&context, &reboundAllocator.getContext ());
    ASSERT_EQ (true, allocator == copiedAllocator);
    ASSERT_EQ (true, allocator == reboundAllocator);
    ASSERT_EQ (false, allocator == otherAllocator);
    ASSERT_EQ (false, allocator != copiedAllocator);
    ASSERT_EQ (true, allocator != otherAllocator);
    ASSERT_EQ (false, IntAllocator::is_always_equal::value);
    ASSERT_EQ (false, IntAllocator::propagate_on_container_copy_assignment::value);
    ASSERT_EQ (false, IntAllocator::propagate_on_container_move_assignment::value);
    ASSERT_EQ (false, IntAllocator::propagate_on_container_swap::value);

    int value;
    allocator.construct (&value, 42);
    ASSERT_EQ (42, value);
    allocator.destroy (&value);

    char* bytes = reboundAllocator.allocate (4);
    ASSERT_NE (nullptr, bytes);
    reboundAllocator.deallocate (bytes, 4);

    int* copiedValue = copiedAllocator.allocate (1);
    ASSERT_NE (nullptr, copiedValue);
    copiedAllocator.deallocate (copiedValue, 1);
    return 0;
}

/**
 * Containers return all of their memory to the context.
 */
static int
testDeallocate ()
{
    typedef cookmem::SimpleMemContext<cookmem::MmapArena, cookmem::StatsLogger> Context;
    typedef cookmem::Allocator<int, cookmem::MemContextProvider<Context> > IntAllocator;
    Context context;
    const cookmem::MemStatistics& stats = context.getLogger ().getStats ();

    // Keeps a segment in use, since the statistics count everything as
    // deallocated when the last segment is released.
    void* ptr = context.allocate (100);
    ASSERT_NE (nullptr, ptr);
    const std::size_t allocated = stats.getCurrentAllocated ();

    {
        IntAllocator allocator (context);
        std::vector<int, IntAllocator> values (allocator);
        std::list<int, IntAllocator> linkedValues (allocator);
        for (int i = 0; i < 1000; ++i)
        {
            values.push_back (i);
            linkedValues.push_back (i);
        }
        ASSERT_EQ (true, stats.getCurrentAllocated () > allocated);
    }

    ASSERT_EQ (allocated, stats.getCurrentAllocated ());
    ASSERT_EQ (stats.getNumAllocations () - 1, stats.getNumDeallocations ());
    context.validate ();
    context.deallocate (ptr);
    return 0;
}

static int
testStaticProvider ()
{
    typedef StaticIntAllocator::rebind<char>::other CharAllocator;
    StaticIntAllocator allocator;
    CharAllocator reboundAllocator;

    ASSERT_EQ (&allocator.getContext (), &reboundAllocator.getContext ());
    ASSERT_EQ (true, allocator == reboundAllocator);
    ASSERT_EQ (false, StaticIntAllocator::is_always_equal::value);
    ASSERT_EQ (true, StaticIntAllocator::propagate_on_container_copy_assignment::value);
    ASSERT_EQ (true, StaticIntAllocator::propagate_on_container_move_assignment::value);
    ASSERT_EQ (true, StaticIntAllocator::propagate_on_container_swap::value);

    int* value = allocator.allocate (1);
    ASSERT_NE (nullptr, value);
    allocator.deallocate (value, 1);
    return 0;
}

static int
testScopedTLSContext ()
{
    typedef cookmem::TLSContextProvider<TrackedContext, ScopedAllocatorTestTag> Provider;

    TrackingArena::allocatedSegments = 0;
    TrackingArena::freedSegments = 0;
    TrackedContext& threadContext = Provider::getThreadContext ();
    ASSERT_EQ (&threadContext, &Provider::getThreadContext ());
    ASSERT_EQ (&threadContext, &Provider::getActiveContext ());

    {
        cookmem::TLSContextScope<TrackedContext, ScopedAllocatorTestTag> scope;
        std::vector<int, ScopedIntAllocator> values;
        ASSERT_EQ (&scope.getContext (), &Provider::getActiveContext ());
        ASSERT_NE (&threadContext, &Provider::getActiveContext ());
        for (int i = 0; i < 128; ++i)
        {
            values.push_back (i);
        }

        ScopedIntAllocator outerAllocator;
        ASSERT_EQ (&scope.getContext (), &outerAllocator.getContext ());
        ASSERT_EQ (128UL, values.size ());

        {
            cookmem::TLSContextScope<TrackedContext, ScopedAllocatorTestTag> nestedScope;
            ScopedIntAllocator nestedAllocator;
            ASSERT_EQ (&nestedScope.getContext (), &Provider::getActiveContext ());
            ASSERT_NE (&outerAllocator.getContext (), &nestedAllocator.getContext ());
        }

        ASSERT_EQ (&scope.getContext (), &Provider::getActiveContext ());
        ScopedIntAllocator restoredAllocator;
        ASSERT_EQ (&outerAllocator.getContext (), &restoredAllocator.getContext ());
    }

    ASSERT_EQ (&threadContext, &Provider::getActiveContext ());
    ASSERT_EQ (&threadContext, &Provider::getThreadContext ());
    ASSERT_NE (0UL, TrackingArena::allocatedSegments);
    ASSERT_EQ (TrackingArena::allocatedSegments, TrackingArena::freedSegments);
    return 0;
}

static int
testScopedSharedArena ()
{
    TrackingArena::allocatedSegments = 0;

    SharedArenaIntAllocator threadAllocator;
    int* ptr = threadAllocator.allocate (128);
    ASSERT_NE (nullptr, ptr);
    threadAllocator.getContext ().releaseAll ();
    const std::size_t allocatedSegments = TrackingArena::allocatedSegments;

    {
        cookmem::TLSContextScope<SharedArenaContext, SharedArenaTestTag> scope (true);
        SharedArenaIntAllocator scopeAllocator;
        ASSERT_EQ (&scope.getContext (), &scopeAllocator.getContext ());

        ptr = scopeAllocator.allocate (128);
        ASSERT_NE (nullptr, ptr);
        ASSERT_EQ (allocatedSegments, TrackingArena::allocatedSegments);
        scopeAllocator.deallocate (ptr, 128);
    }

    ptr = threadAllocator.allocate (128);
    ASSERT_NE (nullptr, ptr);
    ASSERT_EQ (allocatedSegments, TrackingArena::allocatedSegments);
    threadAllocator.deallocate (ptr, 128);
    threadAllocator.getContext ().releaseAll ();
    return 0;
}

template<class Allocator>
static bool
throwsBadAlloc (Allocator& allocator, typename Allocator::size_type count)
{
    try
    {
        allocator.allocate (count);
    }
    catch (const std::bad_alloc&)
    {
        return true;
    }
    return false;
}

static int
test2 ()
{
    typedef cookmem::Allocator<int> IntAllocator;
    IntAllocator::context_type context;
    IntAllocator allocator (context);

    ASSERT_EQ (nullptr, allocator.allocate (0));
    return 0;
}

static int
test3 ()
{
    typedef cookmem::Allocator<int> IntAllocator;
    IntAllocator::context_type context;
    IntAllocator allocator (context);

    ASSERT_EQ (true, throwsBadAlloc (allocator, allocator.max_size ()));
    ASSERT_EQ (true,
               throwsBadAlloc (allocator,
                               (std::numeric_limits<IntAllocator::size_type>::max) ()));
    // The number of bytes would wrap around to 0, or to a small one.
    ASSERT_EQ (true,
               throwsBadAlloc (allocator,
                               (std::numeric_limits<IntAllocator::size_type>::max) () / sizeof (int) + 1));
    ASSERT_EQ (true,
               throwsBadAlloc (allocator,
                               (std::numeric_limits<IntAllocator::size_type>::max) () / sizeof (int) + 2));
    return 0;
}

/**
 * A type that requires the largest supported alignment.
 */
struct alignas(cookmem::ALLOCATION_ALIGNMENT) MaxAligned
{
    char data[cookmem::ALLOCATION_ALIGNMENT];
};

static bool
isAligned (const void* ptr)
{
    return reinterpret_cast<std::uintptr_t> (ptr) % cookmem::ALLOCATION_ALIGNMENT == 0;
}

/**
 * Every allocation is aligned to ALLOCATION_ALIGNMENT, so types that require
 * that alignment work with Allocator.
 */
/**
 * Raw allocations of many sizes, small and large, are aligned to
 * ALLOCATION_ALIGNMENT.
 */
template<class Context>
static int
checkRawAlignment (Context& context)
{
    for (std::size_t size = 1; size < 3000; size += 7)
    {
        void* ptr = context.allocate (size);
        ASSERT_NE (nullptr, ptr);
        ASSERT_EQ (true, isAligned (ptr));
    }
    for (std::size_t size = 100000; size < 2000000; size += 300000)
    {
        void* ptr = context.allocate (size);
        ASSERT_NE (nullptr, ptr);
        ASSERT_EQ (true, isAligned (ptr));
    }
    return 0;
}

static int
testAlignment ()
{
    cookmem::CachedMemContext<> context;
    ASSERT_EQ (0, checkRawAlignment (context));

    // malloc only guarantees 8-byte alignment on some 32-bit platforms.
    cookmem::SimpleMemContext<cookmem::MallocArena> mallocContext;
    ASSERT_EQ (0, checkRawAlignment (mallocContext));

    // FixedArena aligns the start of a misaligned buffer.
    static char buffer[8 * 1024 * 1024 + 16];
    cookmem::FixedArena fixedArena (buffer + 1, sizeof (buffer) - 1);
    cookmem::NoActionMemLogger logger;
    cookmem::MemContext<cookmem::FixedArena, cookmem::NoActionMemLogger> fixedContext (fixedArena, logger);
    ASSERT_EQ (0, checkRawAlignment (fixedContext));

    // Containers of a type that requires the largest supported alignment.
    typedef cookmem::Allocator<MaxAligned> MaxAlignedAllocator;
    MaxAlignedAllocator allocator (context);
    std::vector<MaxAligned, MaxAlignedAllocator> values (allocator);
    for (int i = 0; i < 1000; ++i)
    {
        values.push_back (MaxAligned ());
        ASSERT_EQ (true, isAligned (values.data ()));
    }

    std::list<MaxAligned, MaxAlignedAllocator> nodes (allocator);
    for (int i = 0; i < 100; ++i)
    {
        nodes.push_back (MaxAligned ());
        ASSERT_EQ (true, isAligned (&nodes.back ()));
    }
    return 0;
}

static int
testContainerSwap ()
{
    typedef cookmem::Allocator<int> IntAllocator;
    IntAllocator::context_type context;
    IntAllocator allocator (context);
    std::vector<int, IntAllocator> first (allocator);
    std::vector<int, IntAllocator> second (allocator);
    first.push_back (1);
    second.push_back (2);

    first.swap (second);

    ASSERT_EQ (2, first.front ());
    ASSERT_EQ (1, second.front ());
    return 0;
}

/**
 * Allocator is default constructible when its provider is, but nullptr does
 * not convert to it.  Such a conversion makes calls ambiguous that work with
 * std::allocator.
 */
static int
testDefaultConstructor ()
{
    typedef cookmem::Allocator<int> ContextAllocator;
    ASSERT_EQ (true, std::is_default_constructible<StaticIntAllocator>::value);
    ASSERT_EQ (false, std::is_default_constructible<ContextAllocator>::value);
    ASSERT_EQ (false, (std::is_constructible<StaticIntAllocator, std::nullptr_t>::value));
    ASSERT_EQ (false, (std::is_convertible<std::nullptr_t, StaticIntAllocator>::value));

    // Either 10 copies of nullptr, or 10 elements with an allocator made
    // from nullptr.
    typedef std::shared_ptr<int> Pointer;
    typedef StaticIntAllocator::rebind<Pointer>::other PointerAllocator;
    std::vector<Pointer, PointerAllocator> pointers (10, nullptr);
    ASSERT_EQ (std::size_t (10), pointers.size ());
    ASSERT_EQ (true, pointers.front () == nullptr);
    return 0;
}

/**
 * A context can have a value type other than void.  Containers rebind the
 * allocator to their nodes, so it has to free other types too.
 */
static int
testTypedContext ()
{
    typedef cookmem::SimpleMemContext<cookmem::MmapArena, cookmem::StatsLogger, cookmem::PtrRBTree, int> IntContext;
    typedef cookmem::MemContextProvider<IntContext> Provider;
    typedef cookmem::Allocator<int, Provider> IntAllocator;
    typedef cookmem::Allocator<std::pair<const int, int>, Provider> PairAllocator;
    struct alignas (64) Aligned
    {
        char data[64];
    };
    typedef cookmem::Allocator<Aligned, Provider> AlignedAllocator;

    IntContext context;
    {
        IntAllocator allocator (context);
        std::vector<int, IntAllocator> values (allocator);
        std::list<int, IntAllocator> list (allocator);
        std::map<int, int, std::less<int>, PairAllocator> map ((PairAllocator (allocator)));
        std::vector<Aligned, AlignedAllocator> aligned (3, Aligned (), AlignedAllocator (allocator));
        for (int i = 0; i < 100; ++i)
        {
            values.push_back (i);
            list.push_back (i);
            map[i] = i;
        }
        list.pop_front ();
        map.erase (0);
        ASSERT_EQ (std::size_t (99), list.size ());
        ASSERT_EQ (std::size_t (99), map.size ());
        ASSERT_EQ (1, list.front ());
        ASSERT_EQ (99, map[99]);
        ASSERT_NE (std::size_t (0), context.getLogger ().getStats ().getCurrentAllocated ());
    }
    ASSERT_EQ (std::size_t (0), context.getLogger ().getStats ().getCurrentAllocated ());
    return 0;
}

int
main ()
{
    try
    {
        ASSERT_EQ (0, test1 ());
        ASSERT_EQ (0, testAllocatorOperations ());
        ASSERT_EQ (0, testDeallocate ());
        ASSERT_EQ (0, testStaticProvider ());
        ASSERT_EQ (0, testScopedTLSContext ());
        ASSERT_EQ (0, testScopedSharedArena ());
        ASSERT_EQ (0, test2 ());
        ASSERT_EQ (0, test3 ());
        ASSERT_EQ (0, testContainerSwap ());
        ASSERT_EQ (0, testAlignment ());
        ASSERT_EQ (0, testDefaultConstructor ());
        ASSERT_EQ (0, testTypedContext ());
    }
    catch (const unittest::UnitTestException& ex)
    {
        std::cout << "Assertion failed at " << ex.getFile () << ":" << ex.getLine () << std::endl;
        return 1;
    }
    return 0;
}
