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
memory from the system or returning it may synchronize.  See "Who CookMem Is
For" below.

CookMem is not intended as a drop-in replacement for `malloc` / `free`, unlike
[nedmalloc](https://www.nedprod.com/programs/portable/nedmalloc/),
[jemalloc](https://jemalloc.net/) and
[mimalloc](https://github.com/microsoft/mimalloc), which replace the
allocator of a whole program.  With CookMem, code allocates from a memory context
explicitly.

CookMem separates the logic for obtaining large memory segments from the
allocation algorithm, so users can easily create a memory context for their
specific needs.

The algorithms and some code used here are based on [dlmalloc](http://gee.cs.oswego.edu/dl/html/malloc.html).
CookMem rewrites the logic of dlmalloc in C++ and keeps some of its key
calculations, because there is no need to reinvent the wheel.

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
  Windows (x64 and Win32).  With C++17, `cookmem::MemResource` also provides
  a `std::pmr::memory_resource` for the `std::pmr` containers.  Building its
  test and example needs C++17 with `<memory_resource>`.
* [CMake](https://cmake.org/) 3.14 or later, to use the `cookmem::cookmem`
  target or to build the tests, examples and documentation.  CMake is not
  needed to use the headers directly.  See
  [Installation](https://coconut2015.github.io/cookmem/install.html) and
  [Build Instructions](https://coconut2015.github.io/cookmem/build.html).

Performance
-----------

Compared with dlmalloc in the tests below, CookMem is:

* About 4 times as fast for large blocks that come straight from the arena
  (perf_cookmem_10) and for interleaved `realloc` growth (perf_cookmem_9).
* About twice as fast for many blocks of the same size that merge when they are
  freed (perf_cookmem_7).
* Faster in the tests that fill a large vector with strings or reuse freed
  chunks, which take about 20% to 40% less time (perf_cookmem_1, 2 and 4).
* Slower for a sliding window of blocks of mixed sizes, which takes about 35%
  to 40% more time (perf_cookmem_11).
* About the same in the other tests.

Neither dlmalloc nor CookMem uses locks in these tests.  CookMem was tested with
both types of tree for its large chunk bins: the red-black tree (RB-tree), which
is the default, and the AVL tree.

An [interactive chart](https://coconut2015.github.io/cookmem/performance.html) of these results is
available with the documentation.

The tests were run on an Intel Core Ultra 9 275HX with Ubuntu 26.04 (WSL2), built by
GCC 15.2 with `-O3`.  Times vary between runs by about 10%, so small
differences are not significant.  Each test was run 15 times. For each column, the best and the worst
times were dropped and the remaining times were averaged. The numbers are
in seconds.

| Test | What it covers | dlmalloc | CookMem (RB-tree) | CookMem (AVL-tree) |
|------|----------------|---------:|------------------:|-------------------:|
| perf_cookmem_1 | Copy a 200-character string into a vector 1M times (small bins, plus large vector growth) | 0.130467 | 0.107600 | 0.101069 |
| perf_cookmem_2 | Same as perf_cookmem_1, then clear and fill again (reuse of freed chunks) | 0.233288 | 0.149921 | 0.136303 |
| perf_cookmem_3 | 10k strings of growing length 1 to 10000 (mostly tree bins) | 0.018883 | 0.018493 | 0.018756 |
| perf_cookmem_4 | Same as perf_cookmem_3, then clear and build again (reuse of freed tree chunks) | 0.031420 | 0.023405 | 0.023957 |
| perf_cookmem_5 | Small same-size churn (`std::list<int>`, small bins) | 0.056635 | 0.058398 | 0.059528 |
| perf_cookmem_6 | Mixed sizes (`std::map<int, std::string>`, values 0-999 chars, erase and re-insert) | 0.087748 | 0.094232 | 0.096046 |
| perf_cookmem_7 | 50k blocks of 1KB: free every other one, then the rest, which merges them with free neighbors | 0.032102 | 0.016215 | 0.017903 |
| perf_cookmem_8 | Fragmentation and best-fit search (sizes 256 B-8 KB, refill the holes) | 0.061988 | 0.056933 | 0.057098 |
| perf_cookmem_9 | Interleaved `realloc` growth up to 32KB | 0.239143 | 0.056632 | 0.058378 |
| perf_cookmem_10 | Large blocks (128KB-4MB) going straight to the arena | 0.013972 | 0.003426 | 0.003380 |
| perf_cookmem_11 | Sliding window (FIFO) of 1024 live blocks, 16-2047 bytes | 0.075247 | 0.102643 | 0.104175 |
| perf_cookmem_12 | 10k vectors grown in interleaved order | 0.020065 | 0.019218 | 0.020237 |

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

Modern system allocators also avoid locks with per-thread caches, so measure
with your own workload; the performance results above compare CookMem
with dlmalloc.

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
* cookmem::StatsLogger gathers allocation statistics.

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
calls `malloc` or `new` directly bypasses it, so this is not process
isolation.  See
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
  * [Performance Chart](https://coconut2015.github.io/cookmem/performance.html)
  * [Documentation of version 1.7.0](https://coconut2015.github.io/cookmem/1.7.0/), the latest release
* Source: https://github.com/coconut2015/cookmem
* Tutorials with slides and examples: https://github.com/coconut2015/cookmem-tutorials
