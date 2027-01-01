CookMem
=======

[![Build Status](https://circleci.com/gh/coconut2015/cookmem.svg?style=shield)](https://app.circleci.com/pipelines/github/coconut2015/cookmem)[![codecov](https://codecov.io/gh/coconut2015/cookmem/branch/master/graph/badge.svg)](https://codecov.io/gh/coconut2015/cookmem)[![Apache License, Version 2.0](https://img.shields.io/badge/license-Apache--2.0-blue.svg)](http://www.apache.org/licenses/LICENSE-2.0)

CookMem is a general-purpose [memory context](https://en.wikipedia.org/wiki/Region-based_memory_management)
and allocator written in C++11.  A memory context can free everything at
once by releasing whole memory segments, instead of freeing each allocation
individually.

**Version 2.0.0 is in progress.**  CookMem has focused on single-threaded use: each
context is used by one thread at a time.  2.0.0 adds a general purpose memory context,
[GeneralMemContext](https://coconut2015.github.io/cookmem/tutorials.html#generalContext),
that several threads can share.  It fills a gap in the available memory contexts: until
now there was none for data that does not belong to one thread, such as global data, or
for memory that one thread allocates and another one frees.  It has thread caches like
those of jemalloc.  It is on the `master` branch, but not in a release yet.

For memory that only one thread uses, a context for each thread is still a good choice,
for example in an MPP process.  Such a context needs no locks; only getting
memory from the system or returning it may synchronize.  It also needs less extra
memory than `GeneralMemContext`, which is faster for small memory.  See "Performance"
and "Who CookMem Is For" below.

`GeneralMemContext` can do the work of `malloc` / `free` for a whole program, since
several threads can allocate from it and free memory of each other.  CookMem does not
replace anything by itself: code calls a context, or the program defines `operator new`
and `operator delete` by adding one source file.  Replacing `malloc` / `free` for all
code of a process is also possible, but takes more work than with
[jemalloc](https://jemalloc.net/) or [mimalloc](https://github.com/microsoft/mimalloc),
which are made for it.  See
[Replacing new and malloc](https://coconut2015.github.io/cookmem/tutorials.html#replaceNew).

CookMem separates the logic for obtaining large memory segments from the
allocation algorithm, so users can easily create a memory context for their
specific needs.

The algorithms and some code of the contexts for one thread are based on
[dlmalloc](http://gee.cs.oswego.edu/dl/html/malloc.html).
CookMem rewrites the logic of dlmalloc in C++ and keeps some of its key
calculations, because there is no need to reinvent the wheel.  `GeneralMemContext` has a
design like that of jemalloc instead.

Quick Start
-----------

CookMem is header-only.  Add the `include` directory to your include path and
include `cookmem.h`, or `cookmem_mt.h` for the context that several threads can
share.

```cpp
#include <cookmem.h>
#include <vector>

int main ()
{
    // A memory context that obtains large memory segments from the system
    // (mmap or VirtualAlloc) and caches released segments for reuse.
    cookmem::CachedMemContext<> memCtx;

    // Allocate and deallocate like malloc and free.
    void* ptr = memCtx.allocate (100);
    memCtx.deallocate (ptr);

    // Memory with a larger alignment, for example for SIMD data.
    void* simd = memCtx.allocateAligned (256, 64);
    memCtx.deallocate (simd);

    // Standard containers can allocate from the same context.
    cookmem::Allocator<int> allocator (memCtx);
    std::vector<int, cookmem::Allocator<int>> numbers (allocator);
    numbers.push_back (42);

    return 0;
}   // Destroying memCtx releases all of its memory at once.
```

See the [tutorials](https://coconut2015.github.io/cookmem/tutorials.html) for more.
[CookMem Tutorials](https://github.com/coconut2015/cookmem-tutorials) has
slides and example programs for each kind of program CookMem helps, from
complex pointer graphs to limiting memory use.

Requirements
------------

* A C++11 compiler.  CookMem is tested with GCC and Clang on Linux (x64,
  i386 and arm64), and with Visual Studio 2022 (MSVC and clang-cl) on
  Windows (x64 and Win32).  From time to time, it is also tested with Clang on
  macOS (arm64) and FreeBSD (x64).  With C++17, `cookmem::MemResource` also
  provides a `std::pmr::memory_resource` for the `std::pmr` containers.
  Building its test and example needs C++17 with `<memory_resource>`.
* [CMake](https://cmake.org/) 3.14 or later, to use the `cookmem::cookmem`
  target or to build the tests, examples and documentation.  CMake is not
  needed to use the headers directly.  See
  [Installation](https://coconut2015.github.io/cookmem/install.html) and
  [Build Instructions](https://coconut2015.github.io/cookmem/build.html).

Performance
-----------

**Several threads.**  `GeneralMemContext` was compared with other allocators in eleven
workloads.  This is their mean speed (geometric mean), relative to the allocator of the
system.  Higher is better.

|  | GeneralMemContext | jemalloc | mimalloc | tcmalloc |
|:---|---:|---:|---:|---:|
| Linux, 1 thread | 2.99 | 1.82 | 2.63 | 3.05 |
| Linux, 8 threads | 3.98 | 2.51 | 2.14 | 1.96 |
| Linux, 24 threads | 3.31 | 2.44 | 1.90 | 0.97 |
| macOS, 1 thread | 2.83 | 1.12 | 2.53 | 1.49 |
| macOS, 12 threads | 5.53 | 2.87 | 3.61 | 2.18 |

With as many threads as hardware threads, it is the fastest of these for mixed sizes,
large blocks, and memory that one thread allocates for another one.  mimalloc is faster
in some workloads with small blocks.

**One thread.**  `MemContext`, for one thread at a time, was compared with dlmalloc.  It
is about 4 times as fast for large blocks and interleaved `realloc` growth, and up to
twice as fast if freed memory is merged or reused.  It is slower for a sliding window of
blocks of mixed sizes, and about the same in the other tests.

See [Performance](https://coconut2015.github.io/cookmem/performance.html) for all
results, with charts, and for how they were measured.

Who CookMem Is For
==================

CookMem helps most in five kinds of programs.

Complex Pointer Graphs
----------------------

Some programs build large structures of objects that point to each other:
trees, directed acyclic graphs and cycles.  Freeing such a structure one
object at a time, in an order that never leaves a dangling pointer, is
error-prone, and every object that is missed leaks.  With CookMem, the
structure is allocated from a memory context and released all at once, with
`releaseAll ()` or by destroying the context.

* Compilers and interpreters: abstract syntax trees, symbol tables, type
  graphs and intermediate representations.
* Lexers and parsers: JSON, XML and HTML document trees, regular expression
  automata, and template engines.
* Database engines: query plans, optimizer search spaces, and the memory of
  a single query or transaction.
* Servers that allocate everything for one request and drop it when the
  request ends.
* Symbolic math and theorem provers (expression and term graphs), CAD
  meshes, document layout trees, and game scenes that are loaded and
  unloaded as a unit.

Releasing everything at once does not call destructors, so there is no C++
[RAII](https://en.wikipedia.org/wiki/Resource_acquisition_is_initialization)
cleanup.  Release objects this way only if they own nothing but memory from the
same context.  Destroy objects that hold files, locks or memory from the global
heap first.

Unlike simple arena (bump) allocators, a memory context can also free
individual objects and reuse their memory, so long-lived structures that
change over time do not keep growing.  See
[Detailed Behavior](https://coconut2015.github.io/cookmem/behavior.html).

Single-Threaded Performance
---------------------------

Unless an algorithm is parallel, it runs in one thread.  So does most of
the work in a multithreaded program: a worker usually handles one request or
one partition at a time.  A memory context that is used by one thread needs no
synchronization.  It also keeps related allocations close
together in memory, frees them in bulk, and grows an allocation in place
when the memory after it is free.

* Thread-per-core servers and MPP database executors, with a context for
  each worker thread.  See
  [Thread-local and Scoped Context STL Allocators](https://coconut2015.github.io/cookmem/tutorials.html#tlsSTLAlloc).
* Batch jobs, simulations and game loops that release a context after each
  batch or frame.
* Latency-sensitive code, such as audio processing or order books, where a
  cookmem::FixedArena over a preallocated buffer avoids system calls.

Allocators with per-thread caches also avoid most locks, and are often faster for small
memory, so measure with your own workload.  See
[Performance](https://coconut2015.github.io/cookmem/performance.html).

Memory Shared by Threads
------------------------

Some memory does not belong to one thread.  From version 2.0.0 on, several threads can
allocate from the same cookmem::GeneralMemContext, and free memory of each other.  It is
still a memory context: it can release everything at once, limit its footprint, and list
what is still allocated.  No other thread may use the context while it releases or lists
everything, or is destroyed.  Containers and other data that threads share still need
their usual synchronization.

* Global data that several threads change, such as caches, indexes and lookup tables.
* Pipelines, where one thread creates a message or task and another one frees it.
* Thread pools, where any thread can continue the work of another one.

It keeps more free memory than a context for one thread.  See
[A General Purpose Context for Several Threads](https://coconut2015.github.io/cookmem/tutorials.html#generalContext).

Debugging Where Valgrind Is Impractical
---------------------------------------

[Valgrind](https://valgrind.org/) typically makes a program 20 to 30 times
slower.  That changes timing, breaks timeouts, and makes long-running
services or production-sized data impractical to check.  Valgrind does not
run on Windows, and AddressSanitizer needs a special build and uses much
more memory.  CookMem's checks are cheap enough to keep on in a normal
build, for each context separately:

* Padding after each allocation detects writes past its end when the
  allocation is freed or resized.
* Freeing an allocation twice throws cookmem::Exception if it is detected.  The
  check is best effort: for example, it cannot detect a double free if the
  memory was reused in between.
* `forEachAllocation ()` lists the allocations that were never freed, for
  example at the end of each request.
* cookmem::StatsLogger gathers allocation statistics.  cookmem::GeneralStatsLogger does
  this for a cookmem::GeneralMemContext without making threads wait for each other.

CookMem is not a Valgrind replacement: it catches fewer kinds of errors, but
it runs where Valgrind cannot.  See
[Memory Corruption Detection](https://coconut2015.github.io/cookmem/tutorials.html#boundcheck),
[Finding Memory Leaks](https://coconut2015.github.io/cookmem/tutorials.html#leaks) and
[Memory Statistics](https://coconut2015.github.io/cookmem/tutorials.html#statistics).

The cookmem-debugging skill teaches AI coding assistants how to debug programs
that use CookMem.  See [Skills for AI Coding Assistants](https://github.com/coconut2015/cookmem#skills-for-ai-coding-assistants).

Limiting Memory Use
-------------------

A footprint limit caps the memory a context can obtain.  When the limit is
reached, allocations fail, with `nullptr` or with `std::bad_alloc` through
the STL adapters, instead of the whole process running out of memory and
crashing.  Prefer cookmem::SimpleMemContext for this: the segments that
cookmem::CachedMemContext caches are not counted toward the limit.

* Third-party libraries that accept custom allocation functions, as many C
  libraries do: Lua (`lua_newstate`), SQLite (`SQLITE_CONFIG_MALLOC`), zlib
  (`zalloc` and `zfree`), FreeType, expat, PCRE2 and libpng.  Each can get
  its own context and limit.
* Parsers and decoders of untrusted input, such as images, documents and
  compressed data, where a malicious file could request huge amounts of
  memory.
* Multi-tenant services with a memory quota for each tenant or request, and
  database operators with a memory budget.

The limit applies only to memory allocated through the context.  Code that
calls `malloc` or `new` directly bypasses it, unless they were replaced, so this is not
process isolation.  See
[Restricting Memory Usage](https://coconut2015.github.io/cookmem/tutorials.html#footprint).

Other Uses
----------

* Embedded systems and game consoles: cookmem::FixedArena over a static
  buffer gives a fixed memory budget without system calls.
* Memory accounting: with a context for each subsystem, `getFootprint ()`
  and cookmem::StatsLogger show which part of a program uses the memory.
* Special memory: a custom arena can supply huge pages, memory local to a
  NUMA node, or memory locked in RAM.
* Fast shutdown: short-lived tools can release everything at exit instead
  of freeing objects one by one.

Skills for AI Coding Assistants
-------------------------------

* [cookmem-choosing-arena](https://github.com/coconut2015/cookmem/tree/master/skills/cookmem-choosing-arena)
  helps to choose the right arena and context for new code, for example with a
  footprint limit or many short-lived contexts.
* [cookmem-debugging](https://github.com/coconut2015/cookmem/tree/master/skills/cookmem-debugging)
  helps to debug programs that use CookMem, starting with pointers into a
  nested context that was already released.

To use them, copy their directories from `skills/` into your project: to
`.claude/skills/` for Claude Code, or `.agents/skills/` for Codex.

Links
=====

* Documentation: https://coconut2015.github.io/cookmem/
  * [Tutorials](https://coconut2015.github.io/cookmem/tutorials.html)
  * [Detailed Behavior](https://coconut2015.github.io/cookmem/behavior.html)
  * [Limitations](https://coconut2015.github.io/cookmem/limitations.html)
  * [Implementation Details](https://coconut2015.github.io/cookmem/implementation.html)
  * [Installation](https://coconut2015.github.io/cookmem/install.html)
  * [Build Instructions](https://coconut2015.github.io/cookmem/build.html)
  * [References](https://coconut2015.github.io/cookmem/references.html)
  * [Performance](https://coconut2015.github.io/cookmem/performance.html)
  * [Documentation of version 1.7.0](https://coconut2015.github.io/cookmem/1.7.0/), the latest release
* Source: https://github.com/coconut2015/cookmem
* Tutorials with slides and examples: https://github.com/coconut2015/cookmem-tutorials
