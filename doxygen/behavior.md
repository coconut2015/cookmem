Detailed Behavior {#behavior}
=================

This page describes how CookMem behaves in situations that are easy to
overlook.  See \ref limitations "Limitations" for what CookMem does not
support.

### Allocation Failures

`allocate`, `allocateAligned` and `reallocate` of a memory context return
`nullptr` when a request cannot be satisfied, for example when it is too
large, when the arena cannot provide a segment, or when the footprint limit
is reached.  `allocateAligned` also returns `nullptr` when the alignment is
not a power of 2.  When `reallocate` fails, the original pointer remains
valid.

cookmem::Allocator throws `std::bad_alloc` instead, as the standard library
expects, and so does `create ()` of a memory context.

### Errors and Exceptions

* `deallocate` throws cookmem::Exception when it detects a double free
  (cookmem::MEM_ERROR_DOUBLE_FREE) or overwritten padding bytes
  (cookmem::MEM_ERROR_PADDING).  `reallocate` and `resizeInPlace` also check the
  padding bytes when they resize or move memory.  These checks are done in
  release builds too.
* The pool reports these errors, and an invalid padding size when it is
  created, to `logError (ptr, error, message, file, line)` of its logger.
  The loggers of CookMem throw cookmem::Exception there.  A custom logger
  can record the error first, or throw its own exception; if `logError`
  returns, the pool throws cookmem::Exception itself, since it is not safe
  to go on.
* The other functions of a custom logger must not throw, and neither must
  `getSegment ()`, `freeSegment ()` and `resizeSegment ()` of a custom arena.
  The pool does not handle exceptions from them, so an exception can leak
  memory or damage the pool.  For example, if a logger adds each event to a
  `std::vector`, it must catch the exceptions of doing so.
* Destructors are `noexcept` by default, so such an error detected while a
  container is being destroyed ends the program with `std::terminate`.
* Assertions (cookmem::MEM_ERROR_ASSERT) are checked only when `COOKMEM_DEBUG`
  is defined to a non-zero value.  CookMem's own Debug builds of its tests
  and examples define it; your code needs to define it to enable the checks.
* Once one of these errors is reported, the memory context is in a bad state.
  Do not use it again.  These exceptions do not affect the context:
  `std::bad_alloc` because there is not enough memory, and exceptions that the
  constructor or the destructor of an object throws in `create ()` or
  `destroy ()`.

### Growing Memory

`reallocate ()` grows memory in place if there is enough free space in or after
it.  If there is not, the data is usually copied to new memory.

On Linux, large memory can grow without a copy.  It is resized with `mremap`, as
in glibc, so it can move, but the data is not copied.  This is tried if both are
true:

* The memory has 256 KB or more, and is the only allocation in its segment and at
  the start of it, as large memory usually is.
* The arena is cookmem::MmapArena with its default flags, directly or in a
  cookmem::CachedArena.  A class derived from cookmem::MmapArena does not use
  `mremap` unless it specializes cookmem::ArenaTraits.

If it fails, for example because of a footprint limit, the pool tries to copy the
data to new memory instead.

Memory that grows to 64 KB or more by a small step, less than about 1/8 of the
new size, and needs a new segment gets about 1/8 of its size as free space
after it when possible.  The next steps can then happen in place, so growing a
large buffer a few bytes at a time does not copy it at every step.  The free
space is part of the footprint, and other allocations can use it.

cookmem::GeneralMemContext differs in two points.  It uses `mremap` only for memory
with a segment of its own, which is usually memory of 4 MB or more.  If memory above
32 KB grows by a small step and has to be copied, the new memory gets the extra space
when possible.  With a segment of its own, it keeps this space.  Otherwise, the next step
can give back what it does not need, and other allocations can then use it.

For large buffers it is still best to grow by a factor, such as 1.5 or 2, as
`std::vector` does.

### Pointer Ownership

A pointer must be deallocated by the memory context that allocated it.  Use
`contains ()` to check whether a pointer is in the memory segments of a
context, for example before copying data out of a context that is about to
be destroyed.

### Nested Contexts

A short-lived context can be used inside the lifetime of another one, for
example for temporary data, and nested calls can each have their own.  CookMem
does not record which context is the parent, and it does not know which
pointers are still in use.  Before the inner context is released, copy
everything that is still needed to the outer context, including the data that
the copied objects point to.

A pointer that was missed is easy to overlook.  With cookmem::CachedArena, the
released memory usually stays mapped and is reused, so reading it does not
crash: it gives the old data, garbage or the data of something else.  After the
release, `contains ()` of the outer context can even return `true` for such a
pointer, because the outer context reused the memory.  Check before the
release.

cookmem::TLSContextScope can be nested as well.  Of the scopes with the same
context type and tag, the innermost one is active, and the previous one becomes
active again when it ends.  Passing `true` shares the arena of the thread
context, not that of the enclosing scope.

The [debugging skill](https://github.com/coconut2015/cookmem/tree/master/skills/cookmem-debugging)
describes how to find such pointers.  It is written for AI coding assistants,
and includes a helper that lists the pointers from one context into another.

### Releasing Memory

The trimming passes and the settings below are those of the contexts for one thread.
cookmem::GeneralMemContext keeps free memory in the caches of the threads, and about
32 MB of empty segments, or more if it uses much memory.  It releases memory over time
while it is used, but memory with a segment of its own, which is usually memory of 4 MB or
more, right away when it is freed.
`releaseEmptySegments ()` releases empty segments at once, except for those with blocks in
the caches of other running threads.  See \ref impl_general
"Thread Caches and Slabs".  `releaseAll ()` and `releaseAllToSystem ()` work as described
below, but no other thread may use the context during the call.

When memory is deallocated, the memory pool usually does not release memory
segments to the arena right away, even when a segment becomes entirely free.
Free segments are kept for later allocations.  After every
cookmem::DEFAULT_TRIM_EMPTY_SEGMENTS_INTERVAL (4095) deallocations, the pool
runs a trimming pass that releases the segments that are entirely free to the
arena, which reduces the footprint.

A trimming pass also runs in these cases:

* Before the pool obtains a new segment, if the footprint is at least
  cookmem::DEFAULT_TRIM_FOOTPRINT (1 MB) and has doubled from its lowest value
  since the last pass.
* When a footprint limit is set and the pool cannot get the memory it needs, for
  example because it would go over the limit.  If the pass released any segments,
  the pool tries once more.

The count of deallocations starts again after each pass.

This has some effects to be aware of:

* The footprint can stay higher than the memory in use until the next
  trimming pass.
* With cookmem::CachedArena, the released segments are cached by the arena
  and reused for later requests, including requests from other memory
  contexts that share the arena.  To limit the cache, the arena can return some
  of them to the underlying arena when none is large enough for a request.
  `setMaxCachedSize ()` of the arena sets a fixed limit instead.

`setTrimEmptySegmentsInterval ()` changes the number of deallocations between
trimming passes.  The default suits most programs.  A smaller interval keeps the
footprint smaller, but releases and obtains segments more often.
cookmem::StatsLogger counts the trimming passes (`getNumTrimEmptySegments ()`).

Large allocations do not wait for a trimming pass.  When an allocation of at
least cookmem::DEFAULT_IMMEDIATE_RELEASE_THRESHOLD (256 KB) is freed and its
segment becomes entirely free, which is usual since a large allocation gets
a segment of its own, the segment is released right away.
`setImmediateReleaseThreshold ()` changes the size, and 0 turns this off.
With cookmem::CachedArena, the released segment is cached for reuse, so a
large buffer that is freed and allocated again does not go back to the
system each time, unless its segment is larger than a limit set with
`setMaxCachedSize ()`.

`releaseAll ()` releases all memory segments of a context at once.  Every
pointer allocated from the context becomes invalid.

The segments go to the arena of the context.  cookmem::CachedArena keeps them
for reuse, so the memory is not returned to the system yet.  This makes
`releaseAll ()` a cheap way to reset a context that is used again.
`releaseAllToSystem ()` also calls `releaseAll ()` on the arena, which
returns the cached segments to the underlying arena, for example before a
thread exits or when the program no longer needs the memory.  It empties the
cache even when other contexts share the arena.  Destroying a
cookmem::CachedArena also returns its cached segments.  Other arenas keep no
segments, so their `releaseAll ()` does nothing.

Destroying a memory context releases all of its memory segments at once,
without deallocating each allocation.  Destructors of objects still in that
memory are not called, so destroy any objects that own other resources (such
as files or memory from other allocators) before the context ends.

cookmem::FixedArena has a fixed capacity.  When it is used up, allocations
fail and return `nullptr`.

### Thread-Local Allocators

Containers that use cookmem::TLSContextProvider must stay on the thread where
their allocator was created.  They must also be destroyed before their
context ends: when the thread exits, or when the cookmem::TLSContextScope
ends.

Assigning or swapping such containers can change their context.  A container
that is copy-assigned or move-assigned takes the allocator of the source, and
`swap ()` exchanges the allocators.  To keep a result after a
cookmem::TLSContextScope ends, copy the elements instead of assigning the
container:

    std::vector<int, MyAllocator> result;
    {
        cookmem::TLSContextScope<MyContext, MyTag> scope;
        std::vector<int, MyAllocator> values (1000, 42);

        // Wrong: result would use the context of the scope, and its memory
        // would be gone when the scope ends.
        // result = values;

        // Right: result keeps its own context.
        result.assign (values.begin (), values.end ());
    }

This is not enough if the elements have such an allocator themselves, such as
strings in a vector: copying an element can also give the copy the context of
the scope.  Create each element with the allocator of the result instead:

    typedef cookmem::TLSContextProvider<MyContext, MyTag> MyContextProvider;
    typedef cookmem::Allocator<char, MyContextProvider> CharAllocator;
    typedef std::basic_string<char, std::char_traits<char>, CharAllocator> String;
    typedef cookmem::Allocator<String, MyContextProvider> StringAllocator;

    std::vector<String, StringAllocator> result;
    {
        cookmem::TLSContextScope<MyContext, MyTag> scope;
        std::vector<String, StringAllocator> names;
        names.push_back ("a string that is too long to be stored inside the object");

        for (const String& name : names)
        {
            result.push_back (String (name.data (), name.size (),
                                      CharAllocator (result.get_allocator ())));
        }
    }

When a thread exits normally, the thread-local context is destroyed and its
memory is returned to the system.  If a thread could end without running
thread-local destructors, release the memory before that point:

    MyContextProvider::getThreadContext ().releaseAllToSystem ();

A `thread_local` object whose constructor finished before the thread-local
context was created is destroyed after the context, so its destructor must not
use the context.  To avoid this, call `MyContextProvider::getThreadContext ()` in
the constructor of that object, which creates the context first.  Destructors of
global objects, and of other objects with static storage duration, must not use
the thread-local context either.
