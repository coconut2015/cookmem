---
name: cookmem-choosing-arena
description: Use when writing or changing C++ code that creates a CookMem memory context (cookmem.h, MemContext, SimpleMemContext, CachedMemContext, SharedMemContext, GeneralMemContext, MmapArena, MallocArena, FixedArena, CachedArena, cookmem::Allocator, TLSContextProvider), to choose the right arena and context. Covers memory limits with setFootprintLimit, many short-lived or nested contexts, fixed buffers, threads and STL containers. Always checks that a context with a footprint limit does not use CachedArena without a reason.
---

# Choosing a CookMem arena and context

A *context* gives out memory.  It gets large segments from an *arena*.  The
arena decides where the segments come from, and what happens to them when the
context no longer needs them.

## Choose by what the program needs

Where the memory must come from decides first.  Otherwise, use the first row
that applies:

| Need | Use |
|---|---|
| All memory from one buffer, such as static memory on an embedded system | `FixedArena` with `MemContext` |
| Segments from `malloc` | `SimpleMemContext<cookmem::MallocArena>` |
| Huge pages, NUMA or locked memory | Your own arena, see below |
| A limit on memory, with `setFootprintLimit ()` | `SimpleMemContext<>` |
| Many contexts that are created and released one after another, such as one per request or function call | `CachedMemContext<>`, with a shared arena |
| One context that gets and releases large blocks again and again | `CachedMemContext<>` |
| Released memory should go back to the system | `SimpleMemContext<>` |
| Anything else | `CachedMemContext<>` |

If two rows apply, such as a limit for each of many short-lived contexts,
start with the first one.  Change it only if measurements show that getting
segments from the system is too slow.

## With a footprint limit, do not use CachedArena by default

`CachedMemContext` uses `CachedArena`, and it is also the default context of
`cookmem::Allocator`.  With `setFootprintLimit ()` it has two problems:

- **An allocation can fail too early.**  `CachedArena` can return a cached
  segment that is larger than needed.  If that is over the limit, the
  allocation fails, although a new segment would fit.
- **The process can use more than the limit.**  The limit covers only the
  segments that the context has, not those in the cache.

```cpp
cookmem::SimpleMemContext<> context;            // not CachedMemContext<>
context.setFootprintLimit (16 * 1024 * 1024);
```

Also check these when there is a limit:

- The limit applies to new segments.  `allocate ()` returns `nullptr` if it
  needs one that does not fit.  `create ()` and the STL adapters throw
  `std::bad_alloc`.  Handle it.
- Set the limit before the first allocation.  A lower limit does not release
  segments that the context already has.
- The limit is for one context.  Contexts that share an arena do not share a
  limit, and a child does not inherit it.  Set it for each one.
- `MmapArena` and `MallocArena` give segments of at least 64 KB by default, so
  up to that much can stay unused near the limit.  With a limit below 64 KB,
  a new context cannot allocate anything.  For a small limit, use a smaller minimum:

  ```cpp
  struct SmallArena : cookmem::MmapArena
  {
      SmallArena () : cookmem::MmapArena (4096) { }
  };
  cookmem::SimpleMemContext<SmallArena> context;
  context.setFootprintLimit (32 * 1024);
  ```

- `reallocate ()` can need the old and the new block at the same time, so a
  growing buffer may reach only about half of the limit.  With the default
  `MmapArena` on Linux, memory that already has 256 KB or more and a segment of
  its own can usually grow without a copy.  Then only the size added to the
  segment must fit.

If the program needs both the cache and a limit, also limit the cache.  The
total is then about the limits of all contexts that share the arena, plus
the limit of the cache:

```cpp
cookmem::CachedMemContext<> context;
context.setFootprintLimit (16 * 1024 * 1024);
context.getArena ().setMaxCachedSize (4 * 1024 * 1024);
```

0 is not "no cache": it is the default, an automatic limit.  An allocation can
still fail too early.  If that matters, empty the cache with
`context.getArena ().releaseAll ()` and try once more.

## Many short-lived contexts

Share the arena, so that each context reuses the segments of the one before:

```cpp
cookmem::CachedMemContext<> parent;
for (const Request& request : requests)
{
    cookmem::CachedMemContext<> child (parent, true);   // true shares the arena
    handle (request, child);
}   // The segments of child go to the cache of parent.
```

- With `false`, each child starts with its own empty cache, and cannot reuse
  the segments of the children before it.
- Sharing only helps with `CachedArena`.  `MmapArena` and `MallocArena` keep
  no segments.
- The parent must outlive the children.
- Data that is needed after the child ends must be copied to the parent, with
  everything in the child that it points to.
- The end of a context does not call destructors.  Destroy objects that own
  files, locks or other memory first.
- To give the memory back after a peak, call `releaseAll ()` of the arena once
  the children have ended, or set a limit with `setMaxCachedSize ()`.

## A fixed buffer

`SimpleMemContext<FixedArena>` does not compile, since the arena needs the
buffer.  Create the parts yourself, in this order:

```cpp
alignas (16) static char buffer[256 * 1024];

cookmem::FixedArena arena (buffer, sizeof (buffer));
cookmem::NoActionMemLogger logger;
cookmem::MemContext<cookmem::FixedArena, cookmem::NoActionMemLogger> context (arena, logger);
```

The whole buffer is a single segment.  Only one context can use it at a time,
and it cannot grow, so a footprint limit is not needed.

## Threads

A context, and a `CachedArena`, can be used by only one thread at a time, also
for freeing, except for `SharedMemContext` and `GeneralMemContext`.  The simplest
way is to give each thread its own context and its own arena.  For containers, `TLSContextProvider`
creates one context per thread.  Such containers must stay on the thread that created them,
and must end before their context: the one of the thread, or of the
`TLSContextScope` that was active when they were created.

For data that does not belong to one thread, such as global data, use a context
that threads share (since CookMem 2.0):

```cpp
#include <cookmem_mt.h>     // cookmem.h does not have this context

cookmem::SimpleSharedMemContext<> context;      // used by all threads
```

- All functions can be used by several threads at the same time, except for the
  constructor, the destructor, `releaseAll ()` and `releaseAllToSystem ()`.  For
  these, make sure that no other thread uses the context, for example with
  `join ()`.
- Any arena works.  If it is not thread-safe, such as `CachedArena`, the context
  locks it.  Then do not use the same arena for anything else.
- The context has several regions, with at least one segment each (64 KB by
  default).  The default limit is two regions per hardware thread.  To save
  memory, or with a low footprint limit, pass a lower number as the last
  parameter of the constructor.
- If all threads only use their own memory, a context for each is faster.

If several threads allocate a lot and free memory of each other, use a
`GeneralMemContext` (since CookMem 2.0).  It has a cache for each thread, like
jemalloc, so it is much faster than a `SharedMemContext`, but keeps more free memory:

```cpp
#include <cookmem_mt.h>     // cookmem.h does not have this context

cookmem::SimpleGeneralMemContext<> context;     // used by all threads
```

- No other thread may use it during `releaseAll ()`, `releaseAllToSystem ()`,
  `validate ()`, `forEachAllocation ()` or the destructor.
- With a low footprint limit (less than about 1 MB for each thread), use a
  `SharedMemContext` instead.  Free blocks in the cache of a thread do not
  help the others, and segments usually have at least 1 MB.
- Do not give it a logger for normal use, since every call then locks it.
- Do not use it for one thread only.  `CachedMemContext` needs less memory.

## STL containers

`cookmem::Allocator<T>` uses `CachedMemContext<>` by default.  Name the
context type to use another one, for example with a footprint limit:

```cpp
typedef cookmem::SimpleMemContext<> Context;
template<class T>
using Alloc = cookmem::Allocator<T, cookmem::MemContextProvider<Context>>;

Context context;
context.setFootprintLimit (16 * 1024 * 1024);
std::vector<int, Alloc<int>> numbers ((Alloc<int> (context)));
```

With C++17, `cookmem::MemResource` makes these contexts usable by `std::pmr`
containers.  The context, and the resource, must outlive the containers.

## Your own arena

An arena is a class with these functions.  It needs no base class:

- `void* getSegment (std::size_t& size)` returns a segment of at least `size`
  bytes, aligned to `cookmem::ALLOCATION_ALIGNMENT`, and sets `size` to its
  actual size.  It returns `nullptr` if it fails.
- `bool freeSegment (void* ptr, std::size_t size)` frees a segment.  It returns
  **`true` if there is an error**.
- `void releaseAll ()` releases segments that the arena keeps but no context
  uses.  Leave it empty if there are none.

`getSegment ()`, `freeSegment ()` and `resizeSegment ()` (below) must not throw,
since an exception can leak memory or damage the pool.  Catch exceptions inside
them, for example if `getSegment ()` uses `new` or adds to a container.

Use it as `SimpleMemContext<MyArena>`, or as `CachedMemContext<MyArena>` if
its segments are expensive to get.  With both, `MyArena` needs a default
constructor.

If the arena can enlarge a segment without copying it, for example with
`mremap`, `reallocate ()` can use this for memory that already has 256 KB or
more and a segment of its own.  Add this function, and say so with a flag:

```cpp
// In MyArena.  Returns the segment, which may move, with its content.  If it
// cannot be enlarged, returns nullptr and leaves it unchanged.
void* resizeSegment (void* ptr, std::size_t oldSize, std::size_t newSize);

// At namespace scope, before the first context that uses the arena.
namespace cookmem
{
template<>
struct ArenaTraits<MyArena>
{
    static const unsigned int flags = ARENA_RESIZE;
};
}
```

Use `ARENA_RESIZE | ARENA_THREAD_SAFE`, or only the second flag, if several
threads can call these functions at the same time.  The flags of `MmapArena`
include it.

`freeSegment ()` later gets exactly `newSize`.  Without the flag, memory that
cannot grow in place is copied, which is always correct.

The flag is **not inherited**.  A class derived from `MmapArena` therefore
does not use `mremap`.  If it does not replace `getSegment ()` or `freeSegment ()`, let it use
the flags of `MmapArena`, which also works on systems without `mremap`:

```cpp
namespace cookmem
{
template<>
struct ArenaTraits<MyMmapArena> : ArenaTraits<MmapArena> { };
}
```

If it does replace them, for example to count memory, check that
`resizeSegment ()` still fits before setting the flag.  A class that counts
memory must also count the resized segments.

## Before you finish

- Search for `setFootprintLimit`.  Each context that has a limit should not use
  `CachedArena`, or a comment should say why it does, and
  `setMaxCachedSize ()` should be set.
- Test that the program handles an allocation that fails at the limit.
- Say which arena you chose and why.

Documentation: https://coconut2015.github.io/cookmem/tutorials.html
