Limitations {#limitations}
===========

### Thread Safety

A memory context is not thread-safe, except for cookmem::GeneralMemContext.  Use each
other context from one thread at a time, for example one context per thread.

cookmem::GeneralMemContext has these limits:

* No other thread may use the context during `releaseAll ()`,
  `releaseAllToSystem ()`, `validate ()`, `forEachAllocation ()` and the
  destructor.  Threads that used it before can still be running, or exit.  The
  visitor of `forEachAllocation ()` must not wait for one of them to exit.
* Threads keep free blocks in their caches, which other threads cannot use.  So with
  a footprint limit, an allocation can fail although there is enough free memory.
* Each size class has its own slabs, so free memory of one size is only used for
  another once a whole slab is free.
* The first segment has at least 1 MB, unless the arena or the footprint limit only allows a
  smaller one.
* A double free of a small block may not be detected right away if the start of the block
  was written after the first one, or if the block was reused.  Padding does not change
  this.  It can then be reported later, by a call that empties a cache, or not at all.
* A pointer into the middle of a small block is only reported in debug builds.
* If a thread ends without running thread-local destructors, its cache stays in use
  until the context is destroyed, or `releaseAll ()` is called.
* A logger is locked for every call, so threads then wait for each other.  A logger with
  the flag `LOGGER_NO_ACTION`, such as cookmem::NoActionMemLogger, is only locked for
  errors.  One with the flag `LOGGER_THREAD_SAFE`, such as cookmem::GeneralStatsLogger, is
  not locked for allocations and deallocations.
* Its own tables come from `malloc ()`, not from the arena, and do not count for the
  footprint.
* On Linux and macOS, a child process can use the context after `fork ()`.  POSIX does not
  promise this for a process with several threads, since the context calls `malloc ()`.
  Free memory in the caches of the other threads stays unused in the child process until
  `releaseAll ()`, and memory that they were just allocating or freeing can stay unused
  for good.  `forEachAllocation ()` counts this memory as allocated, and with padding it
  can throw an exception for it.
* `fork ()` waits until visitors of a context in other threads end.  A visitor can only call
  `fork ()` itself if no other thread uses a context.  Signal handlers, and functions of
  the arena and the logger, must not call it.
* Create the first context before other threads can call `fork ()`.  A function that was
  registered with `pthread_atfork ()` before that must not use a context.
* A function registered with `pthread_atfork ()` can get a lock before `fork ()`.  If
  threads hold this lock while they create, use or destroy a context, register the
  function after creating the first context.  If the arena or the logger uses the lock,
  register it before that.  Otherwise `fork ()` can hang.
* A child process does not have the other threads, but the contexts on their stacks still
  count as existing.  If it uses such a stack for other data, for example for a new
  thread, it must not call `fork ()` again.  Contexts elsewhere do not have this problem.
* An arena with locks of its own must handle `fork ()` itself, and so must a logger that
  uses a lock in its constructor or destructor, or that has locks of its own because it
  is thread-safe.
* After `fork ()`, the numbers of a cookmem::GeneralStatsLogger in the child process can be
  slightly wrong, since other threads can have been counting an allocation just then.
* With an arena whose memory stays shared after `fork ()`, such as an `MmapArena` with
  `MAP_SHARED`, only one of the processes can use the context after that.
* On 64-bit platforms, a custom arena must return segments with addresses of at most 48
  bits, without counting the tag in the highest byte.  Others are not used.

### Your Own Arena or Logger

The functions of an arena or a logger must not use the context that calls them, for
example to allocate or free memory.  A cookmem::GeneralMemContext can then wait forever for
a lock that the thread already has.  During `releaseAll ()`, every context can give out
memory of a segment that it has already released.  Only `logError ()` can call
`getSize ()`, and `forEachAllocation ()` of a context for one thread.

This can happen by accident if the program replaces `new` and `delete` with the context (see
\ref replaceNew "Replacing new and malloc"): then a `std::string` or a container in the
arena or the logger uses it too.  Instead, use memory that exists already, functions such
as `std::malloc ()` if they are not replaced too, or another context that does not use this
one.

### Alignment

Every pointer returned by `allocate ()` of a memory context is aligned to
cookmem::ALLOCATION_ALIGNMENT, which is twice the size of `std::size_t`:
16 bytes on 64-bit platforms and 8 bytes on 32-bit platforms.

For a larger alignment, use `allocateAligned (size, alignment)`.  The
alignment must be a power of 2.  The memory is freed with `deallocate ()`.
`reallocate ()` keeps the memory in place when it shrinks, but if it has to
move the memory, the new memory has only the normal alignment.  With
cookmem::GeneralMemContext, it can also move the memory when it shrinks.

To find an aligned address, the pool takes a chunk that is larger than the
request by the alignment plus the minimum chunk size (32 bytes on 64-bit
platforms and 16 bytes on 32-bit platforms), then returns the unused memory
before and after the result to the pool.  A large alignment therefore needs that
much free space, and may fail under a footprint limit that a normal allocation
of the same size would fit in.  cookmem::GeneralMemContext needs no extra space to find
the address if the alignment is at most 16 KB, but it rounds the size up, at least to a
multiple of the alignment.

cookmem::Allocator uses `allocateAligned ()` automatically for types that
require a larger alignment, such as types declared with `alignas(64)`, and
so does cookmem::MemResource for requests with a larger alignment.

### Polymorphic Types without RTTI

`destroy ()` accepts a pointer to a base class, so for a polymorphic type it
has to find the start of the object.  With the Microsoft ABI, which MSVC and
clang-cl use, this needs RTTI, which is on by default.  If it is turned off
with `/GR-`, calling `destroy ()` for a polymorphic type is a compile error.
Call the destructor and then `deallocate ()` with the pointer that `create ()`
returned instead.  Unlike `destroy ()`, this does not free the memory if the
destructor throws, unless your code handles that.  GCC and Clang on Linux and
macOS do not need RTTI for `destroy ()`.

### Strict Aliasing

The pool keeps its own data in the memory that it manages.  It writes some of
this data as one type and reads it as another, unrelated type, such as a chunk
and a tree node.  The strict aliasing rule of C++ does not allow this, and GCC
and Clang can optimize based on that rule.  No wrong code is known to result from
it, and the tests pass with both compilers at high optimization levels.

You can turn off these optimizations with `-fno-strict-aliasing`.  Since CookMem
is header-only, use the option for every source file that includes it.  MSVC does
not have these optimizations.

The type sanitizer of Clang (`-fsanitize=type`) can report many of these
accesses.  It can also report memory that was freed and is used again for another
type, which is not an error.

### Best-Effort Error Detection

The checks for memory errors are designed to be cheap, so they cannot catch
everything.

* Double free detection is best effort.  If the memory has already been
  reused by another allocation, the second free cannot be detected.
* Padding bytes only detect writes just past the end of an allocation, and
  only when the allocation is deallocated or resized explicitly.
* Passing a pointer that was not allocated by the memory context to
  `deallocate` is undefined behavior.  Only cookmem::GeneralMemContext usually reports
  it, if the pointer is not in one of its segments.
