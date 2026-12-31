Performance {#performance}
===========

CookMem has two kinds of memory contexts, and each has its own comparison:

| Context | Compared with | Results |
|---|---|---|
| cookmem::GeneralMemContext, for several threads | jemalloc, mimalloc, tcmalloc and others, on Linux and macOS | \ref performanceThreads "summary", [chart](performance_threads.html) |
| cookmem::MemContext, for one thread at a time | dlmalloc, whose algorithms it uses, on Linux | \ref performanceDlmalloc "summary", [chart](performance_dlmalloc.html) |

Results depend on the computer and on the sizes and lifetimes of the memory, so measure
with your own program too.

## Several Threads {#performanceThreads}

cookmem::GeneralMemContext was compared with allocators that replace `malloc`.  Each
of eleven workloads runs with 1 to 48 threads on Linux and 1 to 24 on macOS.  These are
the mean speeds over all of them (geometric mean), relative to the allocator of the
system.  Higher is better.  One workload needs at least two threads, so the rows for 1
thread do not have it.

**Linux**, with 24 hardware threads:

| Threads | GeneralMemContext | jemalloc | mimalloc | tcmalloc | nedmalloc | glibc |
|:---|---:|---:|---:|---:|---:|---:|
| 1 | 2.99 | 1.82 | 2.63 | 3.05 | 1.06 | 1.00 |
| 2 | 3.69 | 2.34 | 2.35 | 2.76 | 1.16 | 1.00 |
| 4 | 3.82 | 2.50 | 2.26 | 2.37 | 0.92 | 1.00 |
| 8 | 3.98 | 2.51 | 2.14 | 1.96 | 0.57 | 1.00 |
| 16 | 3.57 | 2.49 | 2.02 | 1.35 | 0.38 | 1.00 |
| 24 | 3.31 | 2.44 | 1.90 | 0.97 | 0.31 | 1.00 |
| 48 | 2.56 | 2.06 | 1.53 | 0.54 | 0.26 | 1.00 |

**macOS**, with 12 hardware threads:

| Threads | GeneralMemContext | jemalloc | mimalloc | tcmalloc | nedmalloc | macOS |
|:---|---:|---:|---:|---:|---:|---:|
| 1 | 2.83 | 1.12 | 2.53 | 1.49 | 1.26 | 1.00 |
| 2 | 4.40 | 1.95 | 2.85 | 2.05 | 1.73 | 1.00 |
| 4 | 4.49 | 2.12 | 3.13 | 2.16 | 1.59 | 1.00 |
| 6 | 5.09 | 2.35 | 3.50 | 2.15 | 1.33 | 1.00 |
| 12 | 5.53 | 2.87 | 3.61 | 2.18 | 1.12 | 1.00 |
| 24 | 4.90 | 2.97 | 3.65 | 2.04 | 1.33 | 1.00 |

The [chart](performance_threads.html) shows every workload and number of threads, and the
time of single calls.

### Workloads

An operation is one allocation and its deallocation.  In "realloc" it is one
allocation or reallocation, and in "table" one access to the table.

| Workload | What each thread does |
|---|---|
| small | Keeps 1000 blocks of 8 to 512 bytes, and replaces them at random |
| mixed | The same with 16 bytes to 32 KB |
| large | Keeps 16 blocks of 64 KB to 2 MB, and replaces them at random |
| lifo64 | Allocates 100 blocks of 64 bytes and frees them in reverse |
| fifo | Keeps 1024 blocks of 16 bytes to 2 KB, and frees the oldest first |
| realloc | Grows 16 blocks in turn from 32 bytes to 46 KB, by half each time |
| discard | Allocates 10,000 blocks of 8 to 512 bytes, then drops them all |
| exchange | Puts new blocks into random places of a list that all threads share, and frees the old ones |
| prodcons | In pairs: one thread allocates, the other one frees |
| table | Looks up, inserts and removes in one hash table for all threads |
| handover | Is short-lived, and takes over the blocks of the thread before it |

The threads write only one byte to most blocks.  A program that
fills its blocks spends less of its time in the allocator, most of all for large ones.

Speed relative to glibc on Linux, with 24 threads:

| Workload | GeneralMemContext | jemalloc | mimalloc | tcmalloc | nedmalloc |
|:---|---:|---:|---:|---:|---:|
| small | 1.24 | 1.12 | 1.18 | 1.10 | 0.27 |
| mixed | 5.34 | 1.72 | 2.17 | 0.67 | 0.08 |
| large | 4.82 | 3.54 | 0.52 | 0.06 | 0.007 |
| lifo64 | 5.85 | 5.66 | 7.82 | 2.68 | 1.21 |
| fifo | 2.48 | 2.33 | 1.94 | 2.24 | 0.70 |
| realloc | 6.72 | 5.16 | 4.30 | 1.93 | 0.73 |
| discard | 5.20 | 2.13 | 5.88 | 1.83 | 0.05 |
| exchange | 2.09 | 2.14 | 0.80 | 2.41 | 1.43 |
| prodcons | 8.86 | 6.16 | 6.07 | 0.34 | 0.29 |
| table | 1.48 | 1.48 | 1.11 | 1.57 | 1.28 |
| handover | 1.17 | 0.93 | 0.43 | 0.57 | 1.05 |

Speed relative to the allocator of macOS, with 12 threads:

| Workload | GeneralMemContext | jemalloc | mimalloc | tcmalloc | nedmalloc |
|:---|---:|---:|---:|---:|---:|
| small | 6.91 | 3.11 | 10.1 | 3.04 | 3.31 |
| mixed | 11.6 | 5.55 | 6.03 | 4.76 | 0.49 |
| large | 115 | 32.9 | 9.85 | 20.5 | 1.83 |
| lifo64 | 1.66 | 0.57 | 2.58 | 0.61 | 0.87 |
| fifo | 9.96 | 3.15 | 9.98 | 4.36 | 5.44 |
| realloc | 2.90 | 2.82 | 2.50 | 2.36 | 0.86 |
| discard | 4.13 | 1.30 | 7.09 | 1.80 | 0.14 |
| exchange | 1.97 | 1.67 | 1.01 | 1.78 | 1.91 |
| prodcons | 2.13 | 1.78 | 1.09 | 0.18 | 0.13 |
| table | 1.69 | 1.63 | 1.10 | 1.62 | 1.66 |
| handover | 11.6 | 5.89 | 4.11 | 2.97 | 5.35 |

With as many threads as hardware threads:

* **Fast:** cookmem::GeneralMemContext is the fastest one in these tables for sizes from
  16 bytes to 32 KB (mixed), for large blocks, and if one thread allocates what another
  one frees (prodcons).
* **Slower:** mimalloc is faster if the last blocks are freed first (lifo64) and for
  many blocks that are dropped together (discard), and on macOS for small blocks.
  tcmalloc is faster on Linux if all threads exchange blocks (exchange).

In other cases:

* **One thread:** tcmalloc is about as fast on Linux, and faster for large blocks.
* **More threads than hardware threads:** jemalloc and glibc are faster on Linux with 48
  threads that end soon (handover), and jemalloc is slightly faster on macOS with 24
  threads in "prodcons".

### Memory

Each thread keeps 10,000 blocks of 16 bytes to 32 KB, and has replaced them 1,000,000
times.  This is how much more memory the process uses (the resident memory on
Linux, the footprint on macOS) than it requested:

|  | Linux, 1 thread | Linux, 16 threads | macOS, 1 thread | macOS, 12 threads |
|:---|---:|---:|---:|---:|
| GeneralMemContext | 35% | 21% | 36% | 23% |
| jemalloc | 46% | 49% | 41% | 42% |
| mimalloc | 44% | 38% | 72% | 37% |
| tcmalloc | 34% | 20% | 36% | 24% |
| nedmalloc | 23% | 22% | 22% | 23% |
| glibc / macOS | 12% | 14% | 40% | 27% |
| SimpleMemContext per thread | 12% | 12% | 12% | 12% |
| CachedMemContext per thread | 14% | 15% | 14% | 15% |

The numbers include a little memory of the test itself.  Right after the blocks were
freed, while the threads were still running, the allocators that are fast with several
threads and the contexts for each thread still had nearly all of this memory.
cookmem::GeneralMemContext::releaseEmptySegments () returns segments that are entirely
free, and `releaseAll ()` drops all allocations and returns everything.

### A Context for Each Thread {#performanceOwn}

A thread can also have a context of its own, if no other thread uses its memory.  This is
the speed of such contexts relative to cookmem::GeneralMemContext.

The first number is for cookmem::SimpleMemContext, the second one for
cookmem::CachedMemContext.

| Workload | Linux, 1 thread | Linux, 24 threads | macOS, 1 thread | macOS, 12 threads |
|:---|---:|---:|---:|---:|
| small | 0.19 / 0.17 | 0.19 / 0.17 | 0.23 / 0.22 | 0.28 / 0.26 |
| mixed | 0.10 / 0.11 | 0.05 / 0.14 | 0.09 / 0.09 | 0.13 / 0.16 |
| large | 0.02 / 0.94 | 0.003 / 1.85 | 0.04 / 0.95 | 0.007 / 1.08 |
| lifo64 | 0.55 / 0.47 | 0.48 / 0.52 | 0.62 / 0.61 | 0.61 / 0.58 |
| fifo | 0.11 / 0.10 | 0.13 / 0.13 | 0.12 / 0.12 | 0.14 / 0.16 |
| realloc | 0.85 / 1.92 | 0.14 / 2.26 | 0.98 / 1.05 | 1.33 / 1.52 |
| discard | 0.11 / 0.62 | 0.006 / 0.64 | 0.39 / 0.77 | 0.18 / 0.95 |

* **Small and mixed sizes:** cookmem::GeneralMemContext is faster, since it takes most
  blocks from a cache.  A context for one thread searches for a fitting chunk, and merges
  free ones.
* **Large blocks and "realloc":** a cookmem::CachedMemContext for each thread is about as
  fast with one thread, or faster, and usually faster with several.  It keeps segments for
  reuse, while cookmem::SimpleMemContext returns them to the system.
* **Memory:** a context for each thread needs less extra memory, as the table above shows.
  A thread can release all of it while others keep using theirs.

One cookmem::SimpleMemContext behind a mutex is no alternative for several threads: in
"small" on Linux, all threads together have 26 million operations per second with 1
thread, but 0.9 with 24.

### How It Was Measured {#performanceRun}

* Linux: Intel Core Ultra 9 275HX, Ubuntu 26.04 (WSL2), GCC 15.2.0 with `-O2`.  glibc
  2.43, jemalloc 5.3.0, mimalloc 3.7.3, tcmalloc from gperftools 2.18.1, and nedmalloc
  from its repository (last changed in 2014).
* macOS: Apple M6, macOS 27.3, Apple Clang 21.0.0 with `-O2`.  jemalloc 5.4.0, tcmalloc
  from gperftools 2.19.3, and the same mimalloc and nedmalloc.
* Each number is the median of nine rounds.  In a round, every combination runs once in
  a process of its own for 0.4 seconds, in random order.  Four rounds on Linux in which
  all allocators together were more than 10% slower than usual were run again.
  CachedMemContext was measured right after the others, together with GeneralMemContext.
  Most results vary by about 10% between rounds, so small differences are not
  significant.  The chart marks those that vary by more than 20%.
* CookMem is compiled into the program, with the default settings: no padding and no
  logger.  The others are shared libraries.

`performances/allocators/compare.py` builds and runs the comparison, on Linux and macOS:

```bash
python3 performances/allocators/compare.py --build <build directory>
python3 performances/allocators/compare.py <build directory> <result directory>
```

A full run takes about an hour.  It finds jemalloc and tcmalloc in the usual directories.
Put `libmimalloc.so` and `libnedmalloc.so` (or `.dylib` on macOS) into the build directory
to include them.  `report.md` in the result directory has all results.

## One Thread {#performanceDlmalloc}

cookmem::MemContext uses the algorithms of
[dlmalloc](http://gee.cs.oswego.edu/dl/html/malloc.html).  Compared with it in the tests
below, CookMem is:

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

The [chart](performance_dlmalloc.html) shows these results too.

The tests were run for version 1.7.0 on an Intel Core Ultra 9 275HX with Ubuntu 26.04
(WSL2), built by GCC 15.2 with `-O3`.  Times vary between runs by about 10%, so small
differences are not significant.  Each test was run 15 times.  For each column, the best
and the worst times were dropped and the remaining times were averaged.  The numbers are
in seconds.  See \ref build "Build Instructions" for how to run the tests.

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
