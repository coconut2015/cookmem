Tutorials {#tutorials}
=========

This page shows the parts of CookMem with short examples.  For slides and
example programs organized by use case, see
[CookMem Tutorials](https://github.com/coconut2015/cookmem-tutorials):

1. Getting Started
2. Complex Pointer Graphs
3. Single-Threaded Performance
4. Debugging Without Valgrind
5. Limiting Memory Use
6. Replacing malloc and new

Each tutorial has its slides as PowerPoint and as PDF.

CookMem divides the job of a memory context into three parts.

1. The memory arena provides the API for allocating and deallocating large
   memory segments.
2. The memory pool manages memory chunks within memory segments. This
   component is typically managed and hidden by the memory context.
3. The logger monitors allocation and deallocation activity. Its primary use
   is to gather memory statistics.

Separating the memory arena from the memory pool makes it easy to build a
custom memory context for your needs. See \ref references "References" for
the available arenas and loggers. CookMem also provides ready-to-use
memory contexts, including cookmem::SimpleMemContext and
cookmem::CachedMemContext for one thread at a time, and
cookmem::SimpleGeneralMemContext for several threads. This flexibility was a primary
motivation for the project.

\section FixedArena FixedArena

cookmem::FixedArena makes all allocations within one memory buffer that you
provide, such as an array on the stack or memory that was allocated before.

\include example_FixedArena.cpp

\section MmapArena MmapArena

[mmap](https://en.wikipedia.org/wiki/Mmap) is one way to obtain large
segments of memory on Unix.  cookmem::MmapArena calls `mmap` and `munmap` to obtain and release segments.
On Windows, it uses `VirtualAlloc` and `VirtualFree` instead.

The constructor also takes the flags for `mmap` or `VirtualAlloc`.  To pass them
by name on Windows, such as `PAGE_READWRITE`, include `windows.h` in your
program.  The CookMem headers do not include it for desktop programs.

It should be noted that this arena does not track the memory segments
since the memory pool already does the tracking.

\include example_SimpleMemContext.cpp

\section CachedArena CachedArena

cookmem::CachedArena caches released memory segments in a
[red-black tree](https://en.wikipedia.org/wiki/Red%E2%80%93black_tree) and reuses them for
later requests.  This is useful when it is expensive to request and
release memory segments.

Note that the memory pool usually does not release a segment to the arena as soon
as the segment becomes free.  It keeps free segments for later allocations, and
releases them from time to time (see \ref behavior "Detailed Behavior").

When no cached segment is large enough for a request, the arena returns the
smallest cached segments to the underlying arena as needed.  The segments in use
and in the cache are together at most about twice as large as the segments that
were in use at any one time.

`setMaxCachedSize ()` sets a fixed limit for the cached segments instead:

```cpp
cookmem::CachedMemContext<> memCtx;
// Keep at most 64 MB in the cache.
memCtx.getArena ().setMaxCachedSize (64 * 1024 * 1024);
```

A small limit saves memory.  A large one can avoid requests to the system in a
program that uses many large blocks, but if it is very large, the cache can keep
growing when the requested sizes do.  Segments in use do not count.  A segment
larger than the limit is not cached at all.  Contexts that share the arena share
the limit, and 0 returns to the automatic limit.  `getCachedSize ()` returns the
current total size of the cached segments, which helps to choose a limit.

If the underlying arena cannot provide a new segment, or enlarge one, cached
segments are returned to it, smallest first, until it can.  A request that is too
large in any case therefore empties the cache.

Otherwise, the arena keeps cached segments until it is destroyed or its
`releaseAll ()` is called, which returns them to the underlying arena.  A
context's `releaseAllToSystem ()` releases its segments and then calls the
arena's `releaseAll ()`.

To limit the memory of a context with `setFootprintLimit ()`, prefer an arena
without a cache, such as cookmem::MmapArena.  Cached segments do not count
toward that limit, and a cached segment that is too large can make an
allocation fail.  See \ref footprint "Restricting Memory Usage".

\include example_CachedArena.cpp

\section create Creating Objects

`create<T> (args...)` allocates memory for an object from a memory context
and constructs it, like `new`.  The memory is aligned to `alignof (T)`.
Unlike `allocate ()`, it throws `std::bad_alloc` when the memory cannot be
allocated.  `destroy (ptr)` calls the destructor and frees the memory, like
`delete`, and works through a base class pointer when the destructor is
virtual.  If the destructor throws, the memory is still freed.  If freeing it
then also reports an error, the program ends with `std::terminate`.

Objects that own nothing but memory from the context do not need to be
destroyed one by one: `releaseAll ()`, or destroying the context, frees them
all at once without calling their destructors.

\include example_create.cpp

\section copying Copying Data Between Memory Pools

CookMem can determine whether a memory pointer is in the address space of a
memory pool. The check iterates through all memory segments owned by the pool.

This is useful for copying data that is still needed out of a memory pool that is
about to be destroyed.

\include example_child.cpp

\section querying Querying Pointer Information

CookMem can report the allocated size of a pointer. By default, CookMem does
not keep track of the exact allocated size, and reports the usable size. It can
be larger than the requested size, because of the alignment, the minimum chunk
size, or a remainder of the memory chunk that was too small to split off.
However, an option can be enabled to save the exact size. This option does not
use extra memory, but it does require additional bookkeeping time.
cookmem::GeneralMemContext does not have this option.  It reports the exact size only
with padding.

`contains (ptr, true)` checks whether a pointer returned by the context is still
allocated: whether it is in a segment of the context, and its memory is marked as
used. It cannot tell whether the memory was freed and then reused for another
allocation.

\include example_getSize.cpp

\section leaks Finding Memory Leaks

`forEachAllocation ()` calls a visitor function, such as a lambda, for every
allocation that has not been freed, with its pointer and size, and returns
the number of allocations.  Calling it before a context is destroyed shows
the memory that was never freed.  With padding, or with
`setStoringExactSize (true)`, the sizes are the sizes that were requested.
Call `setStoringExactSize (true)` before the first allocation, since the
allocations that already exist only change when they are resized.
cookmem::GeneralMemContext has no `setStoringExactSize ()`, so use padding there.  No
other thread may use it during the call.  The visitor must not call any function of the
context, or wait for a thread that used it to exit.

The visitor function must not allocate, free or resize memory of the context
that is being walked, since that changes the allocations while they are
visited.  It can use other contexts or the global heap, for example to
print or to collect the results.  If the context is the global heap (see
\ref replaceNew "Replacing new and malloc"), collect them in another context, and print
them after the walk.

\include example_leaks.cpp

\section footprint Restricting Memory Usage

A memory context can limit the total size of the memory segments it obtains,
which is its footprint.  An allocation that would need memory beyond the
limit fails and returns `nullptr`, while the context remains usable.  This
protects long-running programs from accidentally requesting a very large
amount of memory.

* `setFootprintLimit ()` sets the limit in bytes.  0, the default, means no
  limit.
* `getFootprint ()` returns the current footprint, and `getMaxFootprint ()`
  returns the largest footprint so far.

With a footprint limit, prefer cookmem::SimpleMemContext, which does not cache
segments.  With cookmem::CachedMemContext, which is also the default context
of cookmem::Allocator, an allocation can fail although a new segment would fit,
and the cached segments are not counted toward the limit.  If you need the
cache, limit it with `setMaxCachedSize ()` of the arena.

The footprint includes the overhead of the segments, so slightly less memory
than the limit is available for allocations.  It also includes segments that
became empty and have not been released yet; before an allocation fails on
the limit, the pool releases them and tries again.

The limit applies to the size of the segments the arena returns, which can be
larger than requested.  The pool gives a segment that is too large back to the
arena, and the allocation fails if releasing empty segments does not make
enough room:

* cookmem::MmapArena and cookmem::MallocArena return segments of at least their
  minimum size, which is 64 KB by default.  With a smaller limit, the pool
  cannot get any new segment, and up to the minimum size can remain unused
  near the limit.  Pass a smaller minimum size to the constructor of the arena
  to avoid this.
* cookmem::CachedArena can return a cached segment that is too large, even if a
  new segment would fit.  Its `releaseAll ()` empties the cache.
* The footprint does not include segments in the cache of a
  cookmem::CachedArena.  Use its `setMaxCachedSize ()` to limit those.
* cookmem::FixedArena always provides its whole aligned buffer, so the limit
  must not be smaller than that.

`reallocate ()` that has to copy the memory needs the old and the new memory
at the same time, so a buffer that grows this way can reach about half of the
limit.  On Linux, large memory can usually grow without a copy, up to almost the
whole limit (see \ref behavior "Detailed Behavior").

\include example_footprintLimit.cpp

\section statistics Memory Statistics

cookmem::StatsLogger gathers statistics on allocations and memory segments:
counts, current and peak sizes, and how the allocations were satisfied.  Use
it as the logger of a memory context and read the statistics with
`getLogger ().getStats ()`.  With cookmem::GeneralMemContext, use `forEachLogger ()`,
which locks the logger, so its visitor must not use the context.  If several threads
allocate memory often, use cookmem::GeneralStatsLogger there:

    cookmem::SimpleGeneralMemContext<cookmem::MmapArena, cookmem::GeneralStatsLogger> memCtx;
    ...
    memCtx.forEachLogger ([] (const cookmem::GeneralStatsLogger& logger)
    {
        logger.getStats ().printStats ();
    });

It has counters for each thread, so threads do not wait for each other.  Only the peak
number of allocated bytes is not exact: it can be off by up to 16 KB for each thread.
Your own logger can avoid most locks too, if it is thread-safe or only handles errors (see
cookmem::LoggerFlags).

The default logger,
cookmem::NoActionMemLogger, does nothing, so the statistics cost nothing unless you ask
for them.

Byte counts use the sizes that `getSize ()` reports: the requested sizes
when the exact size is stored (see \ref querying "Querying Pointer
Information"), and otherwise the usable sizes, which can be larger.

`releaseAll ()` and destroying the context free all remaining allocations, and
cookmem::StatsLogger counts them as freed.  Use a separate
cookmem::StatsLogger for each context: if contexts share one, these
allocations still count as allocated until none of the contexts has any
memory segments.

To measure a part of a program, copy the statistics before it, and compare them
with those after it.  The peak numbers are always those since the start.  Do not
reset the statistics with `getStats () = MemStatistics ()` while a context that
uses the logger has memory segments: freeing memory or releasing segments from
before the reset can make the current numbers wrap around to very large ones.

\include example_StatsLogger.cpp

\section boundcheck Memory Corruption Detection

In addition to various assertions, CookMem can add padding bytes (between 1
and 8) after the end of the user-allocated memory. When a pointer is explicitly
deallocated or resized, a check determines whether the padding bytes were
overwritten.

This feature can reduce allocation and deallocation performance. In some cases,
it can also increase memory usage. However, it is a valuable debugging tool.

Once such an error is reported, the memory context is in a bad state. Do not use
it again.

\include example_boundcheck.cpp

\section callerSTLAlloc Caller-owned STL Allocator

Standard library containers accept custom allocators, allowing their storage
to come from a CookMem memory context. cookmem::Allocator<T> adapts a context
to the C++ allocator interface. For example, `std::vector`, `std::list`, and
`std::basic_string` can allocate from the same context as the rest of the
application.

With the default provider, the application creates and owns the context, then
passes an allocator bound to it to each container. Containers using allocators
bound to the same context can share its memory pool. This makes context
ownership explicit and avoids global state, at the cost of passing allocator
instances when constructing containers.

\include example_Allocator.cpp

\section pmrResource Polymorphic Memory Resource (C++17)

With C++17, cookmem::MemResource adapts a context to
`std::pmr::memory_resource`, so that the `std::pmr` containers, such as
`std::pmr::vector` and `std::pmr::string`, can allocate from it.  Unlike
cookmem::Allocator, the container type does not depend on the context type,
and nested `std::pmr` containers, such as the strings in a
`std::pmr::map<int, std::pmr::string>`, use the same resource automatically.
A resource can also be the upstream of a standard resource such as
`std::pmr::monotonic_buffer_resource`.

The application owns the context and the resource, and both must outlive
the containers that use them.  Requests for a larger alignment use
`allocateAligned ()`, and a request the context cannot satisfy throws
`std::bad_alloc`, as `std::pmr::memory_resource` requires.  Two resources
compare equal if they use the same context; without RTTI, a resource is only
equal to itself.

cookmem::MemResource is in `cookmem.h`, but it is only defined when the code
is compiled as C++17 or later with a standard library that provides
`<memory_resource>`.  `COOKMEM_HAS_PMR` is then 1.  The rest of CookMem
still needs only C++11.

\include example_MemResource.cpp

\section tlsSTLAlloc Thread-local and Scoped Context STL Allocators

cookmem::TLSContextProvider provides one context per thread for each context
type and tag type. Use a unique tag to keep allocator groups separate. By
default, this context lasts for the lifetime of the thread. To limit it to a
lexical scope instead, declare a cookmem::TLSContextScope before the
containers. Default-constructed allocators created inside that scope use its
context, which is destroyed when the scope exits.

Use `TLSContextProvider<Context, Tag>::getActiveContext()` to query the context
currently used for allocations. When no matching scope is active, it returns
the persistent thread-local context.
`TLSContextProvider<Context, Tag>::getThreadContext()` returns the persistent
thread-local context whether or not a scope is active. The provider instance's
`get()` still returns the context to which that instance was bound.

The example below shows three ways to use the provider:

* `runWithThreadLocalContext ()` has no scope, so the provider uses the context
  of the thread, which is destroyed when the thread exits.
* `runWithSharedArena ()` passes `true` to TLSContextScope. The context of the
  scope then shares the arena of the thread-local context. With
  CachedMemContext, segments that one of them releases can be reused by the
  other.
* `runWithSeparateArena ()` passes `false`, which gives the scope its own arena.

The context of a scope is destroyed when the scope ends, which is right after the
containers in these functions. In all cases, containers must be destroyed before
their context ends and remain on the thread where their allocator was created. No
allocator instances need to be passed to the containers.

To release a thread's memory before the thread exits, destroy its containers
and call `releaseAll ()` or `releaseAllToSystem ()` on the thread-local
context, which `getThreadContext ()` returns.  `releaseAll ()` keeps the
segments in the cached arena, ready for later allocations on the thread.
`releaseAllToSystem ()` also empties the cache, so the memory goes back to
the system.  `runWorkerThread ()` in the example uses `releaseAllToSystem ()`,
which matters when a thread could end without running thread-local
destructors.  Either way, every pointer allocated from the context becomes
invalid, including those of containers that still use it.

\include example_AllocatorThreadLocal.cpp

\section generalContext A General Purpose Context for Several Threads

cookmem::GeneralMemContext is a memory context for several threads.  Use it for data
that does not belong to one thread, such as global data, or if threads free memory of
each other.  It is the counterpart of allocators such as jemalloc: each thread has a
cache of free blocks, so most calls need no lock.  Memory allocated by one thread can be
freed by any other, and `releaseAll ()` or the destructor frees everything at once.

Include `cookmem_mt.h` to use it.  `cookmem.h` does not have it, since it needs the
C++ thread library.  On Linux with an older glibc, the
program must be linked with `-pthread`.

\include example_GeneralMemContext.cpp

It works with cookmem::MemContextProvider and cookmem::MemResource, so STL
containers of several threads can use one context.  The containers
themselves still need the usual synchronization.

It also works with arenas that are not thread-safe, such as cookmem::CachedArena,
since it locks them.  Then nothing else may use the arena at the same time.

If each thread only uses its own memory, a context for each thread also works:

| | Context for each thread | cookmem::GeneralMemContext |
|---|---|---|
| Memory can be freed by any thread | no | yes |
| Speed (see \ref performanceOwn "Performance") | high for large memory, with cookmem::CachedMemContext | higher for small memory |
| Free memory that is kept | little | more, in caches and slabs |
| What belongs to a thread | the context | a cache, until the thread exits |
| Double free after the memory was written | detected | often detected later |

When a thread exits, its cache goes back to the context, and the next new thread uses
it.  `thread_local` objects can still use the context in their destructors, if it still
exists then.  The context can be destroyed while threads that used it are running, as
long as they do not use it anymore.

`releaseEmptySegments ()` gives back what is free, for example after a phase of the
program that needed much memory.  It cannot empty the caches of other threads that are
running.  They do this themselves the next time that one of their caches is empty or
full.  Without this call, free memory is given back over time, as long as the context is
used.

See \ref impl_general "Thread Caches and Slabs" for how it works, and
\ref limitations "Limitations".

\section replaceNew Replacing new and malloc

CookMem does not replace `new` or `malloc` by itself.  A program can do this with a
cookmem::GeneralMemContext.  Other contexts are not suitable, since any thread can call
these functions.

Often, less is enough: containers can use cookmem::Allocator or cookmem::MemResource,
and many C libraries accept functions for allocating and freeing memory.

**Replacing `new` and `delete`** is part of standard C++.  Add this file,
`examples/replace_new.cpp`, to the source files of the program.  It has all versions of
the functions up to C++17, and also works with C++11:

\include replace_new.cpp

* Compile the file with the same C++ version as the rest of the program, or a newer one.
  With C++14 or older, it does not have the versions for C++17.  On Linux, link the
  program with `-pthread`.
* Do not destroy the context, and do not call its `releaseAll ()`.
* If you give the context an arena or a logger of your own, its functions must not use these
  `new` and `delete`, also not through `std::string` or a container.  The program can hang
  otherwise.
* On Linux and macOS, shared libraries usually use the functions of the program too.  On
  Windows, each DLL has its own, unless it is replaced there as well.  Memory must then be
  freed by the module that allocated it.
* Leave them out of builds with a sanitizer, which replaces these functions itself.
* On Linux and macOS, a child process can use `new` and `delete` after `fork ()`, also if
  the program has several threads.  See \ref limitations "Limitations" for the details.

**Replacing `malloc` and `free`** affects all code of the process, including the C
library.  How to do it depends on the system:

| System | How |
|---|---|
| Linux | Define the functions in the program, or in a shared library that is loaded with `LD_PRELOAD`.  The [glibc manual](https://sourceware.org/glibc/manual/latest/html_node/Replacing-malloc.html) lists them |
| macOS | Defining them in the program does not affect the libraries of the system.  Register a malloc zone as the default one, as jemalloc does, or interpose the functions with a library in `DYLD_INSERT_LIBRARIES` |
| Windows | The C runtime does not support it.  mimalloc redirects the functions with a DLL when the program starts |

If you only need a faster `malloc`, use jemalloc or mimalloc, which do all of this.  To do
it with CookMem, these points matter.  They were tried on Linux with glibc:

* **The context calls `malloc` itself**, for its tables, and so does the C++ library when a
  thread uses the context for the first time.  Set a `thread_local` flag during each call
  of the context, also while it is created.  Check the flag before anything else.  If it is
  set, call the functions of the system, such as `__libc_malloc ()` and `__libc_free ()` of
  glibc.  Compile a shared library with `-ftls-model=initial-exec`, since access to
  `thread_local` data can call `malloc` too.
* **`free ()`, `realloc ()` and `malloc_usable_size ()` get pointers from both.**
  `contains (ptr)` tells whether the context has the memory.  If not, pass the pointer to
  the function of the system.
* **Replace all of the functions:** `malloc`, `free`, `calloc`, `realloc`,
  `aligned_alloc`, `posix_memalign`, `memalign`, `valloc`, `pvalloc` and
  `malloc_usable_size`.  If one is missing, its memory can get to the wrong `free ()`.
* **Follow the C rules:** align memory to `alignof (std::max_align_t)`, as in the file
  above.  On 32-bit Linux, `reallocate ()` can lose this alignment when it moves memory, so
  allocate, copy and free there instead.  `realloc ()` allocates if the pointer is null.
  In glibc, it frees the memory if the size is 0, but `reallocate ()` does not.  Set
  `errno` to `ENOMEM` if an allocation fails, and keep `errno` in `free ()`.  An exception
  must not leave these functions, so declare them `noexcept`.  Creating the context can
  throw `std::bad_alloc`: catch it, and treat it as a failed allocation.
* **Use cookmem::MmapArena**, since cookmem::MallocArena calls `malloc`.
