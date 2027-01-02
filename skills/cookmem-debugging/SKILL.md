---
name: cookmem-debugging
description: Use when debugging or reviewing C++ code that uses CookMem (cookmem.h, cookmem_mt.h, MemContext, CachedMemContext, SimpleMemContext, GeneralMemContext, cookmem::Allocator, MemResource, TLSContextScope), such as crashes, garbage or changed data, use after free, cookmem::Exception, double free, leaks, growing memory or allocations that return nullptr. Always checks for pointers into a nested context that was released before their data was copied to the parent context.
---

# Debugging code that uses CookMem

CookMem gives out memory from *contexts*.  `releaseAll ()`, or destroying the
context, frees everything in it at once.  CookMem does not know which
pointers are still in use, and does not know that one context is nested in
another.

## Check this first: pointers into a released context

A common pattern is to do some work in a short-lived context, copy the result
to a longer-lived parent context, and release the short-lived one.  **If any
pointer in the result is missed, it still points into the released memory.**
Check this before anything else, even if the symptom looks unrelated and even
if the code has a "copy to parent" step.  That step is often incomplete.

The symptom is misleading:

- With a `CachedMemContext`, or any arena that is a `CachedArena`, the
  released memory usually stays mapped.  A stale read does not crash, **even
  with AddressSanitizer or Valgrind**.  It returns the old data, garbage, or
  the data of another object after a context reuses the memory.
- A stale write or `deallocate ()` damages an unrelated object of another
  context.  The error then shows up later, for example as a double free
  exception for a pointer that was freed only once.  It can also crash right
  away inside of `pool.h`.  AddressSanitizer then reports only a `SEGV`,
  without saying where the memory was released.
- With `MmapArena` directly, as in the default `SimpleMemContext`, the memory
  is unmapped, so a stale access usually crashes.  With the default arena, the
  same happens after `releaseAllToSystem ()`, or after the end of the context
  that owns the cache.

So "it works with a small input" or "ASan is clean" does not rule it out.

### 1. Map the contexts

Write down for each context: where it is created, what its parent is, which
code allocates from it, and every place where its memory goes away:

- `releaseAll ()` and `releaseAllToSystem ()`
- the end of the scope of a context object, also through `return`,
  `break` or an exception
- the end of a `TLSContextScope`, or of the thread for its thread context

Include nested calls.  A function that is recursive, or is called from a
callback, may create its own context for each call.  Its return value must
then be in the context of the caller.  It may also use the *same* context as
its caller, such as the thread context of a `TLSContextProvider`.  A
`releaseAll ()` in the inner call then also frees the data of the outer call.

### 2. List everything that outlives each release

For each release, list what can still be reached afterwards: return values,
output parameters, members, globals, caches, and everything that was added to
a container or object of an outer context.  Then follow **every pointer
inside of it, at every level**, and find the line that copied it.  The easy
ones to miss:

- a struct that was copied with `=` or `memcpy`: only the pointers are copied,
  not what they point to
- names, error messages and other strings, and `string_view`s or iterators
- parent, sibling, next/previous and "owner" links, and entries in symbol
  tables, hash maps and caches
- a field that is only set in some cases, or was added after the copy function
  was written: compare the copy function with the struct field by field
- objects that were already in the parent but were changed to point to
  something new in the child
- an exception that was thrown out of the scope and points to text in it
- containers and strings, see below

### 3. Containers keep the allocator of the source

With `cookmem::Allocator<T>` and its default provider, a vector in the parent
context can hold strings whose text is still in the child context:

```cpp
typedef std::basic_string<char, std::char_traits<char>, cookmem::Allocator<char>> String;
std::vector<String, cookmem::Allocator<String>> results ((cookmem::Allocator<String> (parent)));

String name (text, cookmem::Allocator<char> (child));
results.push_back (name);                                               // Wrong: still in child
results.assign (names.begin (), names.end ());                          // Wrong too: new elements are in child
results.push_back (String (name, cookmem::Allocator<char> (parent)));   // Right
```

- A new string or container that is copied or moved from another one uses the
  allocator of the source.  Pass the allocator of the parent to each element
  that has an allocator.  Assigning to an existing one keeps its own allocator.
- Short strings are stored inside the string object, so tests with short
  strings often pass.  Test with strings of 40 characters or more.
- With a `TLSContextProvider`, assigning or swapping also takes the allocator
  of the source.  An inner `TLSContextScope` with the same context type and tag
  replaces the outer one until it ends.  An allocator without arguments uses
  the scope that is active when the *allocator* is created.
- A new `std::pmr` container that is moved from another one keeps the resource
  of the source.  The `MemResource` must also outlive its containers, even
  empty ones.
- A container that is destroyed after its context uses the context after its
  end.  Declare the context first.

### 4. Prove it

Confirm what you found by reading with at least one of these.  A clean result
from one tool does not rule it out: each of them misses some cases.

**Search the outer context just before the release.**  Copy
[find_escapes.h](find_escapes.h) into the project for debugging.  It lists the
words in the allocations of one context that point into another:

```cpp
#include "find_escapes.h"

findEscapes (parent, child, [] (void* holder, std::size_t offset, void* target)
{
    std::fprintf (stderr, "%p + %zu -> %p\n", holder, offset, target);
});
child.releaseAll ();
```

- Print to `stderr`: output to `stdout` can be lost when the program crashes.
- If the child is released at the end of its scope, call it there, and before
  each `return` out of the scope.  Evaluate the return value into a
  variable first, since the expression can still change objects in the parent.
  The variable itself is not searched: check the pointers in it with
  `child.contains (ptr)`, and which allocator its containers use.
- To find the field, print the address of the objects in the parent and compare
  the offset with `offsetof (Struct, field)`.  In a vector, the offset counts
  from the first element.
- In a loop, fix the first hit first.  An old stale pointer is reported again
  when a later child reuses the same memory.
- It does not see globals, the stack, the global heap, other contexts, or
  pointers that are not aligned (packed structs).  It also does not follow
  pointers, for example to a `MemResource` on the stack.  Call it for every
  context that outlives the child, and check the other places by hand.
- A hit can be a false alarm from unused memory, such as the spare capacity of
  a vector.  Look at what is stored there.
- A target inside of the `child` object itself is mostly an allocator that is
  bound to the child.  This is a bug if the child is destroyed.  After only
  `releaseAll ()`, the allocator can still be used.

**Check single pointers** with `child.contains (ptr)`, also just before the
release.  A pointer to const needs a `const_cast`.  After the release it is
useless: the child contains nothing, and the parent can say `true` for a stale
pointer because it reused the memory.

**Use a debug arena with AddressSanitizer.**  A released context is then really
freed.  This also finds most uses after free inside of a live context, since
almost every allocation gets its own `malloc` block, which is freed right away:

```cpp
struct DebugArena : cookmem::MallocArena
{
    DebugArena () : cookmem::MallocArena (0) { }
};
typedef cookmem::SimpleMemContext<DebugArena> MyContext;    // instead of CachedMemContext<>

MyContext context;
context.setImmediateReleaseThreshold (1);                   // for each context
```

Build with `-fsanitize=address -g` (GCC, Clang) or `/fsanitize=address /Zi`
(MSVC).  The report shows the stale access and the release that freed the
memory.  Valgrind works with this arena too.  It misses writes just past the
end of an allocation, so use padding for those, and it can miss errors with
`allocateAligned ()`.  It is slow, and only for debugging.
In a `GeneralMemContext`, this arena mostly finds uses after `releaseAll ()` or the end
of the context, since freed blocks below 4 MB usually stay in caches and segments.  If the
code can run on one thread, use `MyContext` there for the test.

`cookmem::Allocator<T>` uses `CachedMemContext<>` by default, so allocators
then need `cookmem::Allocator<T, cookmem::MemContextProvider<MyContext>>`.

**Keep the child alive.**  As a quick test, do not release the child, for
example with `Context& child = *new Context (parent, true);`.  If the symptom
goes away, something probably still used its memory.  This is only a hint,
since it also changes where everything is placed.  It is not a fix.

### 5. Fix the copy, not the symptom

- Copy the missing data into the context that lives long enough, at the place
  where the rest of the result is copied.  Copy everything that it points to
  as well.
- Or allocate the result in the parent context from the start, and use the
  child only for temporary data.
- If two pointers in the result refer to the same object, they must still do
  so after the copy.  Graphs with cycles need a map from old to new pointers.
- Do not just move or remove the `releaseAll ()`, or add a `contains ()` check
  that skips the bad pointer.  That hides the bug or leaks memory.
- Add a test that fails without the fix: run `findEscapes ()` before the
  release and expect no hit in the objects of the result, or read the whole
  result after the release with the debug arena and AddressSanitizer.  Reading
  it in a normal build can pass by luck.

## Other symptoms

| Symptom | Look for |
|---|---|
| `MEM_ERROR_DOUBLE_FREE` | A pointer that is freed twice, or a stale pointer into a released context (above).  The exception is thrown where the error is noticed, not where it was made.  Detection is best effort. |
| `MEM_ERROR_PADDING` | A write past the end of that allocation.  It is checked when the memory is freed or resized, and partly when its size is read. |
| Crash in `deallocate ()` or `allocate ()` | A stale pointer into a released context (above), an overflow that damaged the pool, or a pointer that came from another context, `malloc` or `new`.  Freeing it with the wrong context is not detected, or not always by a `GeneralMemContext`. |
| `std::terminate` while a container is destroyed | A memory error was detected in a destructor.  Set a breakpoint on the throw of `cookmem::Exception`. |
| Crash when dereferencing a new pointer | `allocate ()` returns `nullptr` when it fails.  Only `create ()` and the STL adapters throw `std::bad_alloc`. |
| Allocation fails under `setFootprintLimit ()` | Segments are at least 64 KB by default, and `reallocate ()` can need the old and the new block at once, unless the arena can resize the segment (large memory with `MmapArena` on Linux).  `CachedArena` can return a cached segment that is over the limit although a new one would fit: use `SimpleMemContext`. |
| Files, locks or heap memory leak | `releaseAll ()` and destroying a context do not call destructors. |
| Memory grows | `forEachAllocation ()` lists what is still allocated.  Call it before the release.  Free segments are kept for a while, so a high `getFootprint ()` alone is not a leak. |
| Random failures with threads | A context is not thread-safe, not even for freeing, unless it is a `GeneralMemContext`.  Contexts that share a `CachedArena` must be on the same thread too.  With a `GeneralMemContext`, check that no other thread uses it during `releaseAll ()`, `releaseAllToSystem ()`, `validate ()`, `forEachAllocation ()` or its destructor, or old memory after a release.  If `fork ()` hangs, look for a visitor of a context that does not end, or for a signal handler, logger or arena that calls `fork ()`.  If an allocation hangs, look for a logger or arena that uses the context itself, also through `std::string` or a container if the program replaces `new`.  Build with `-fsanitize=thread` to find the place. |
| Crash or wrong data only in optimized builds | A stale pointer, an overflow or uninitialized memory first: these often show up only then.  If the checks for them find nothing, compare with `-fno-strict-aliasing` (below). |
| "an unused pointer was freed before" from a `GeneralMemContext` | An earlier double free of a block that was written after the first free, or an earlier free of a pointer into the middle of a small block (debug builds report that one right away).  The call that throws usually only emptied a cache, and is not the cause.  If the code can run on one thread, test it with a `SimpleMemContext`, which usually detects it right away. |
| Errors after a caught `cookmem::Exception` | The context is in a bad state after a memory error.  Do not use it again. |

## Tools

- `MyContext context (8)` adds 8 padding bytes after each allocation, to
  detect writes past the end.
- `context.validate ()` checks the pool, but only if `COOKMEM_DEBUG` is defined
  to 1.  Define it for the whole program, not in one file.  Call it at several
  places to find the first one where it throws.  It does not check padding.
- `cookmem::StatsLogger` counts allocations.  After `releaseAll ()` it counts
  everything as freed, so it does not show leaks or stale pointers then.  Give
  each context its own logger.
- `setStoringExactSize (true)`, before the first allocation, makes
  `forEachAllocation ()` report the sizes that were requested.  A `GeneralMemContext`
  does not have it: use padding there.
- The type sanitizer of Clang (`-fsanitize=type`) can give thousands of reports
  for memory from CookMem.  The pool accesses its own data as different types,
  and memory that was freed is used again for another type, so a report can also
  name a type of the program without an error.  A report alone does not prove a
  bug: check what the memory was used for at that time.  For stale pointers and
  overflows, build with AddressSanitizer instead, as above.
- `-fno-strict-aliasing` (GCC, Clang) turns off the optimizations that assume that
  there are no such accesses.  To compare, rebuild the whole program with it, at
  the optimization level that shows the bug.  If the bug goes away, that does not
  prove that CookMem is the cause: the option also changes the code of the
  program, and can hide a stale pointer or an overflow.

## Report

Give the context that was released and where, the pointer that outlived it and
where it was stored, the missing copy, and the output that proves it.  If the
nested contexts are not the cause, say how you ruled them out.

Documentation: https://coconut2015.github.io/cookmem/behavior.html
