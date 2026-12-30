Implementation Details {#implementation}
======================

This page describes how CookMem manages memory internally, and how it
compares with [dlmalloc](https://gee.cs.oswego.edu/dl/html/malloc.html),
which it is based on.  It is meant for readers who want to understand,
debug or modify the allocator.  You do not need it to use CookMem.

Sizes below are given for 64-bit platforms, with 32-bit values in
parentheses where they differ.

### Overview

CookMem is split into layers that are combined through templates:

* An **arena** provides large memory segments: cookmem::MmapArena (mmap or
  VirtualAlloc), cookmem::MallocArena (malloc), cookmem::FixedArena (one
  caller-provided buffer) and cookmem::CachedArena (caches freed segments of
  another arena).
* A **memory pool** (cookmem::MemPool) carves segments into chunks and
  implements the dlmalloc algorithms.  It is internal and is used through a
  memory context.
* A **memory context** (cookmem::MemContext, cookmem::SimpleMemContext,
  cookmem::CachedMemContext) owns or references an arena and a logger, and
  exposes the pool to users.
* A **logger** (cookmem::NoActionMemLogger, cookmem::StatsLogger) receives
  every allocation, deallocation, segment and error event.
* cookmem::Allocator adapts a context to the STL allocator interface, and
  cookmem::MemResource to `std::pmr::memory_resource` (C++17).

Arenas and loggers are template parameters, not virtual interfaces, so calls
to them can be inlined.  With cookmem::NoActionMemLogger, logging costs
nothing.

### Chunks

Every allocation is a **chunk**.  A chunk starts with a header of two words
(16 bytes, or 8 bytes on 32-bit platforms):

| Field            | Meaning                                                  |
|------------------|----------------------------------------------------------|
| `m_prevFootSize` | Size of the previous chunk, with its used bit.           |
| `m_size`         | Size of this chunk, with its used bit and other flags.   |

The user pointer is just after the header.  Chunk sizes are multiples of
cookmem::ALLOCATION_ALIGNMENT (16, or 8), so the low bits of both fields are
free for flags:

* `BIT_USED` (1): the chunk is in use.
* `BIT_NOTEXACTSIZE` (2): the last byte of the chunk holds the number of bytes
  after the user data, which gives the exact user size (see \ref impl_user_size "User Size").

A request of `n` bytes, including any padding and its size byte, needs a chunk of
`round_up (n + header size, ALLOCATION_ALIGNMENT)` bytes, but at least the
smallest chunk size.  That is 32 bytes (16 bytes), which is enough to hold the
header and the two links of a free list.  The chunk can be larger than needed if
the rest of it was too small to split off.

**Boundary tags.**  Like dlmalloc, CookMem keeps the size of each chunk both
at its start and at the start of the next chunk, so that a chunk can find
both of its neighbors in constant time.  Unlike dlmalloc, the footer is
written for used chunks as well as free ones, and it carries the used bit of
the previous chunk:

* In dlmalloc, `prev_foot` is only valid when the previous chunk is free.
  When it is in use, its user data overlaps `prev_foot`, and a `PINUSE` bit
  in the head of the next chunk says so.  The overhead of a used chunk is one
  word.
* In CookMem, `m_prevFootSize` is always valid and never overlaps user data.
  The overhead of a used chunk is two words (16 bytes, or 8 bytes).

The extra word buys simpler code and stronger checking: the double free
check, the debug consistency checks and validate () all rely on the footer
always matching the header.

### Segments

The pool obtains memory from the arena in **segments**, and keeps them in a
doubly linked list.  A segment looks like this:

    +--------+--------+--------+------------+-------+------------+-------------+
    | m_size | m_next | m_prev | m_reserved | m_pad | chunks ... | fence chunk |
    +--------+--------+--------+------------+-------+------------+-------------+
                                            ^ first chunk header

* `m_reserved` is not used.  It keeps the first user pointer aligned.
* `m_pad` is the `m_prevFootSize` of the first chunk.  It is set to "used,
  size 0", so the first chunk never tries to merge with memory before it.
* The fence chunk at the end has `m_size` set to "used", so the last chunk
  never tries to merge with memory after it.

A new segment is requested when no free chunk can satisfy a request.  The
pool asks for the chunk size plus the segment overhead, and sometimes extra room
when memory grows (see Reallocation below).  The arena may round that up, for
example to its minimum segment size (cookmem::DEFAULT_MIN_SEGMENT_SIZE, 64 KB).
The requested chunk is split off the start of the segment, and the rest becomes
a free chunk.

Segments must be aligned to cookmem::ALLOCATION_ALIGNMENT.  The header before
the first user pointer is six words, so an aligned segment gives aligned
user pointers, and chunk sizes keep every later pointer aligned.  mmap and
VirtualAlloc return page-aligned memory, `malloc` returns memory aligned to
at least two words, and cookmem::FixedArena advances a misaligned buffer to
the next aligned address.

Adjacent segments are never merged, even if the arena happens to return
contiguous memory.

### Bins

Free chunks are kept in bins, as in dlmalloc:

* **Small bins.**  32 bins, 8 bytes apart, hold free chunks smaller than
  256 bytes.  Each bin is a circular doubly linked list of chunks of exactly
  one size, and a 32-bit map (`m_smallMap`) records which bins are not empty.
  Since chunk sizes are multiples of 16 on 64-bit platforms, only every other
  small bin is used there.  On 32-bit platforms all of them are used.
* **Tree bins.**  32 bins hold free chunks of 256 bytes or more.  Bin `2k`
  holds sizes from `2^(k+8)` up to `1.5 * 2^(k+8)`, and bin `2k+1` holds sizes
  from `1.5 * 2^(k+8)` up to `2^(k+9)`.  The last bin also holds everything
  larger, so it starts at 12 MB.  The bin index is computed from the two most
  significant bits of the size, as in dlmalloc.  It uses the compiler's
  bit-scan builtin with GCC and Clang (on every architecture, where dlmalloc
  uses it only on x86) and the bit-scan intrinsic with MSVC, and portable
  shifts otherwise.  A 32-bit map (`m_treeMap`) records
  which bins are not empty.

Within a tree bin, dlmalloc uses a bitwise trie.  CookMem uses a balanced
binary search tree keyed by size instead: a red-black tree
(cookmem::PtrRBTree, the default) or an AVL tree (cookmem::PtrAVLTree),
chosen with the `TreeType` template parameter.  Free chunks of the same size
share one tree node, and the others are kept in a doubly linked list
attached to it, as in dlmalloc.  Taking a chunk from that list does not
rebalance the tree.

The tree nodes, like the list links of small chunks, are stored inside the
free chunks themselves, so the bins need no memory of their own.  The second
word of a node is the size field of the chunk, so a node takes up to
7 words, which fits in the smallest large chunk.

### The Designated Victim

dlmalloc keeps one free chunk aside as the **designated victim** (dv): the
chunk used for small requests that have no exact fit, so that consecutive
small allocations are carved from one place.  CookMem keeps a dv too, with
some differences:

* When a large free chunk is added to the bins and there is no dv, the chunk
  becomes the dv instead of going into a tree.  This applies both to freed
  chunks and to remainders left after a split.
* When the dv is split and the remainder is still a large chunk, the
  remainder stays the dv.  If the remainder is small, it goes into a small
  bin and there is no dv until a large chunk is freed or split off again.  In
  dlmalloc, a small remainder can stay the dv.
* When a chunk right after the dv is freed, the dv grows in place.

### Allocation

`allocate (size)` adds the padding, if any, rounds the request to a chunk
size, and looks for a chunk in this order:

For a small request (chunk smaller than 256 bytes):

1. **Exact fit.**  If the small bin for the size, or the next one, has a
   chunk, it is used whole.  A chunk from the next bin is only 8 bytes
   larger, which is too little to split off.
2. **Larger small bin.**  If the dv is too small for the request but a larger
   small bin is not empty, the smallest such chunk is taken, found with the
   bit map, and split.  The remainder goes to a bin.
3. **Designated victim.**  If the dv is large enough, it is split.
4. **Tree bins**, as for a large request below.
5. **New segment** from the arena.

For a large request:

1. **Tree bins.**  The best fit: starting with the bin for the size, the
   smallest chunk that is large enough is taken from the first bin that has
   one, and split.  The search skips the empty bins using the tree map.  As in dlmalloc, if the dv is also large enough, the tree
   chunk is only taken if it is smaller than the dv.  The search stops at the
   first bin whose chunks are all at least the size of the dv, and the tree
   search leaves a chunk in place if it is not smaller.
2. **Designated victim**, if it is large enough.
3. **New segment** from the arena.

A split leaves a remainder only if it is at least the minimum chunk size;
otherwise the whole chunk is used.  Requests too large to represent
(`MAX_REQUEST`, as in dlmalloc) fail immediately.

A limit set with `setFootprintLimit ()`, like `malloc_set_footprint_limit` in
dlmalloc, applies to the size of the segments the arena returns, which can be
larger than requested.  If the size needed is more than what is left of the
limit, the pool does not ask the arena, and if the segment is too large, the
pool returns it to the arena.  If it did not get a segment, the pool releases
the segments that have become entirely free, since they count toward the
footprint until the next trimming pass, and tries once more if there were any.
Otherwise the request fails.

When an allocation fails, the logger is told and `nullptr` is returned.

### Aligned Allocation

`allocateAligned (size, alignment)` uses the same approach as dlmalloc's
`memalign`:

1. Allocate a chunk large enough for the request plus the alignment plus one
   minimum chunk.
2. Find the first address in it, after the header, that is aligned to the
   alignment and leaves at least a minimum chunk in front of it.  If the user
   pointer is already aligned, nothing is skipped.
3. Free the chunk in front of the aligned address.  It does not need to be
   merged with its previous neighbor, since free chunks are never adjacent,
   so that neighbor is in use.
4. Free the memory after the requested size, merged with the next chunk if
   that one is free.

The result is an ordinary chunk, so `deallocate ()`, `getSize ()`, exact
sizes and padding all work as usual.  cookmem::Allocator and
cookmem::MemResource call `allocateAligned ()` for alignments larger than
cookmem::ALLOCATION_ALIGNMENT, and `create<T> ()` of a context always calls
it with `alignof (T)`; an alignment up to cookmem::ALLOCATION_ALIGNMENT is
the same as `allocate ()`.

### Deallocation and Coalescing

`deallocate ()` merges the freed chunk with its free neighbors immediately,
using the boundary tags, so no two free chunks are ever next to each other.
The merged chunk goes back to a bin.

There is one fast path: when the previous chunk is free and the next one is
in use, the previous chunk may be able to absorb the freed chunk without
leaving its bin.  This is always possible for the dv.  For a chunk in a tree,
it is possible when the new size stays in the same bin and the same place in
the tree.  This is common when memory is freed in the order it was
allocated.

### Reallocation

* **Shrinking**, or growing within the same chunk, happens in place.  The
  new size, including the padding, is compared with the actual chunk size.
  If the unused tail is at least a minimum chunk, it is split off, merged
  with the next chunk if that one is free, and returned to a bin.  The
  padding bytes are checked first, since they and the exact size are written
  again for the new size.
* **Growing** beyond the chunk happens in place if the next chunk is free
  and the two chunks together are large enough, as in dlmalloc.  The next
  chunk is taken out of its bin or is the dv, and the unused tail, if it is
  at least a minimum chunk, goes back to a bin.  The chunk after the next one
  is in use, so the tail does not need merging.
* Memory of at least cookmem::MIN_RESIZE_SEGMENT_SIZE (256 KB) that is at the
  start of its segment, without other allocations in it, grows by resizing the
  segment, if the arena can do this (see \ref impl_arena_traits "Arena Features").  The memory can move, but
  is not copied.  With a footprint limit, only the added size must fit.  If the
  arena cannot provide the new size, the memory is copied as below.
* Otherwise, growing allocates new memory, copies the data and frees the old
  memory.  If there is no new memory, resizing the segment is tried once more,
  since the failed allocation can have released empty or cached segments.
* Memory of 64 KB or more usually fills its segment, so it has no room to grow.
  If memory grows to such a size by less than about 1/8 of the new size and
  needs a new segment, the pool asks the arena for 1/8 more, which stays free
  after the memory.  The next small steps can then happen in place, instead of
  copying the memory each time.
  If the arena or the footprint limit does not allow the larger segment, the
  pool asks for the size needed.
* A new size too large to represent fails, and the old memory is unchanged.

`resizeInPlace (ptr, size)` does only the in-place part, like dlmalloc's
`realloc_in_place`: it returns `true` if the memory now has the new size at
the same address, and `false`, with the memory unchanged, if it would have to
move.  `reallocate ()` calls it first, and allocates and copies only if it
fails.

`callocate (num, size)` fails if `num * size` overflows, as `calloc` does in
dlmalloc.

### Arena Features {#impl_arena_traits}

An arena needs only the functions of cookmem::MemArena.  What else it can do is
described by cookmem::ArenaTraits, with the bit flags of cookmem::ArenaFlags.
The pool checks them at compile time, so an arena without a flag does not need
the function for it.

| Flag           | Meaning                                                    |
|----------------|------------------------------------------------------------|
| `ARENA_RESIZE` | `resizeSegment ()` enlarges a segment without copying it.  |
| `ARENA_THREAD_SAFE` | Several threads can use the arena at the same time.  |

cookmem::MmapArena has `ARENA_RESIZE` on Linux, where it uses `mremap`.
cookmem::CachedArena has it if the arena below it does.  Windows and other Unix
systems have no equivalent of `mremap` that works with the memory of
cookmem::MmapArena.

cookmem::MmapArena and cookmem::MallocArena have `ARENA_THREAD_SAFE`.
cookmem::SharedMemPool puts a lock around arenas that do not have it.

The default is no flags, and they are set by specializing the template for one
arena type.  They are not members of the arena, since a derived class would
inherit those.  If it replaces `getSegment ()` and `freeSegment ()`, for example
to count the memory, the pool would still resize segments with the function of
the base class, and the count would be wrong.

The logger sees a resized segment as if the memory was freed, its segment was
released, a new segment was obtained, and memory was allocated in it.  It is told
afterwards, when the memory may have moved, so it must not read the old addresses.

### Walking the Allocations

`forEachAllocation (visitor)` walks the chunks of every segment in address
order, using the chunk sizes, and calls `visitor (ptr, size)` for each chunk
in use, with the pointer returned to the user and the size from
`getSize ()`.  It returns the number of allocations.  It is like dlmalloc's
`malloc_inspect_all`, except that it skips the free chunks.  The visitor
function must not allocate, free or resize memory of the context being
walked, since that changes the chunks while they are walked.

### Returning Memory to the Arena

* Every cookmem::DEFAULT_TRIM_EMPTY_SEGMENTS_INTERVAL (4095) deallocations,
  the pool releases every segment that has become entirely free.  This is
  the same idea as dlmalloc's `release_unused_segments`, which runs on a
  countdown of 4095 frees (`MAX_RELEASE_CHECK_RATE`).  The interval can be changed with
  `setTrimEmptySegmentsInterval ()`.
* dlmalloc walks the list of segments in such a pass.  CookMem puts new segments, and
  those that become entirely free, at the front of the list of segments, and
  remembers where the other ones start.  A pass visits only those added at the
  front since the last pass, not all of the memory in use.  This matters most at
  a footprint limit, since there is a pass each time a new segment does not fit.
* The pool also does this before it asks the arena for a new segment, if the
  footprint is at least cookmem::DEFAULT_TRIM_FOOTPRINT (1 MB) and has doubled
  from its lowest value since the last pass.  When the sizes of allocations grow
  slowly, each freed segment is too small for the next allocation, and thousands
  of them could pile up before enough deallocations.
* When an allocation of at least
  cookmem::DEFAULT_IMMEDIATE_RELEASE_THRESHOLD (256 KB) is freed and its
  segment becomes entirely free, the segment is released right away instead
  of at the next trimming pass.  A large allocation usually gets a segment of
  its own, so this is similar to how dlmalloc unmaps requests above its mmap
  threshold.  The threshold can be changed, or set to 0 to disable this, with
  `setImmediateReleaseThreshold ()`.  The segment is found from its first
  chunk, and is unlinked without walking the segment list.
* `releaseAll ()` returns every segment of the context to its arena at once,
  and `releaseAllToSystem ()` also tells the arena to release segments it has
  cached (see \ref behavior "Detailed Behavior").
* cookmem::CachedArena keeps freed segments in a size tree and hands out the
  smallest one that is large enough, whole.  It never splits or merges
  segments.  If none is large enough, it first returns the smallest cached
  segments to the underlying arena, until the total size of the segments in the
  cache, the segments in use and the requested one is at most twice the peak size
  in use.  The requested segment counts toward that peak.  Without this limit, requests
  that grow slowly would never fit a cached segment, and every segment would
  stay in the cache.  A limit set with `setMaxCachedSize ()` replaces this one:
  it only counts cached segments, and is applied each time a segment is freed.  If the underlying arena cannot provide a new segment, or
  fails to resize one, the smallest cached segments are returned to it until it
  can.

Memory is not returned within a segment: a segment that is partly in use
keeps all of its memory.

### User Size {#impl_user_size}

By default, a chunk records only its chunk size, and `getSize ()` returns the
usable size: the chunk size minus the header.  This can be larger than the
size that was requested.

When exact sizes are stored (`setStoringExactSize (true)`, or whenever
padding is on), `allocate ()` also records the requested size:

* If the request fills the chunk exactly, nothing more is stored.
* Otherwise `BIT_NOTEXACTSIZE` is set, and the last byte of the chunk holds
  the number of unused bytes at the end of the chunk.  `getSize ()` subtracts
  it from the usable size.

The unused space is always less than an alignment unit plus a minimum chunk
plus the padding, so it fits in one byte.  The functions that use the size of
an existing allocation check the byte first.  If it is smaller than the
padding plus the byte itself, or larger than the unused space can be, it has
been overwritten, and they fail with cookmem::MEM_ERROR_PADDING.  `print ()`
shows such a size as invalid and continues.

dlmalloc does not store the requested size; `malloc_usable_size` returns the
usable size.

### Double Free Check

`deallocate ()` checks the used bit in the header of the chunk.  If it is not
set, the chunk is not in use, and `deallocate ()` throws cookmem::Exception
with cookmem::MEM_ERROR_DOUBLE_FREE.  Debug builds (`COOKMEM_DEBUG`) also
check that the header matches the footer kept by the next chunk.

`deallocate ()` clears the used bit before merging the chunk with its
neighbors.  If the chunk is merged into the free chunk before it, its header
is left inside the merged chunk, and the cleared bit still makes a second
free fail.

Unless the merged chunk is or becomes the designated victim, or grows in place,
it is then added to a bin, which writes list links or a tree node into it (see
Bins above).  These must not set the used bit again.  The list links of a small
chunk are in words 2 and 3, and a tree node takes up to 7 words.  For example, if
the free chunk in front had the smallest size, the old header is in words 4 and
5 of the merged chunk, inside the node:

| Word | Red-black tree node   | AVL tree node       | Old header at word 4    |
|-----:|-----------------------|---------------------|-------------------------|
| 0    | reserved              | reserved            |                         |
| 1    | size                  | size                |                         |
| 2    | left child, or prev   | left child, or prev |                         |
| 3    | right child           | right child         |                         |
| 4    | parent                | next                | `m_prevFootSize`        |
| 5    | next                  | padding, height     | `m_size`, with used bit |
| 6    | red flag, list flag   |                     |                         |

Chunks of the same size are in a list, where word 2 is the previous node and
the height of an AVL tree node is -1.

Words 0 and 1 are the header of the merged chunk itself, so the tree leaves
word 0 alone.  Chunk sizes are multiples of two words, so the size field of an
old header is always in an odd word.  After the size of the merged chunk, these
are word 5 and, if later splits moved the start of the free chunk, word 3.  Their
lowest bit must stay 0:

* Only pointers are written to word 3: the right child, or the second list link
  of a small chunk.  They are `nullptr` or the address of an aligned chunk, so
  the lowest bit is 0.  An AVL tree node in a list leaves the word as it was, so
  a cleared used bit stays cleared.
* In the red-black tree node, word 5 is a pointer too.
* In the AVL tree node, word 5 has the height, which can be odd.  An 8-bit
  padding field that is always 0 comes before it.  On little-endian platforms
  the used bit is in that field.  On big-endian platforms it is in the last
  byte of the word, which the node does not write, so it stays cleared.  The
  height also has 8 bits, which is enough because the tree is balanced.

Words 4 and 6 can have any value.  They can only overlap the `m_prevFootSize`
of an old header, and `deallocate ()` checks the used bit before it reads that
field.  When changing the fields of a node, keep the lowest bit of words 3
and 5 at 0.

The check is cheap, so it cannot catch every double free:

* If the memory has been reused by a new allocation, the second free looks
  valid and frees the new allocation.
* A pointer that never came from the context is not detected.  Use
  `contains ()` to check whether a pointer is inside the segments of a
  context.

dlmalloc makes similar checks (`ok_inuse`, `ok_address`) and calls
`CORRUPTION_ERROR_ACTION` or `USAGE_ERROR_ACTION`, which abort by default.
CookMem reports the error to `logError ()` of its logger instead.  The
loggers of CookMem throw cookmem::Exception there, and if a custom logger
returns, the pool throws cookmem::Exception itself.  The padding check below
works the same way, and so does the exact-size check when memory is freed or
resized.  `getSize ()` and `forEachAllocation ()` throw directly instead, so
that `logError ()` can call them.

### Out-of-Bounds Padding Check

A context created with a padding size (1 to cookmem::MAX_PADDING_SIZE, which
is 8) reserves extra bytes after every allocation:

    | header | user data (n bytes) | padding bytes | ... | size byte |
                                   ^ filled with the padding byte

* The request grows by the padding size plus one byte, so there is always
  room for the padding and for the exact-size byte at the end of the chunk.
* `allocate ()` fills the padding with the padding byte (0xcd by default; see
  `setPaddingByte ()`).
* `deallocate ()` checks that every padding byte is unchanged, and throws
  cookmem::Exception with cookmem::MEM_ERROR_PADDING if one was changed.
  `reallocate ()` and `resizeInPlace ()` check them too when they move or
  resize the memory.

Padding turns on exact sizes, and they cannot be turned off while padding is
on.  The check only finds writes that land in the padding, and only when the
memory is freed or resized.  dlmalloc has no equivalent.

### Debugging Aids

* `validate ()` walks every segment from its last chunk to its first through
  the footers, and checks that the sizes add up, that every free chunk is in
  the right bin or is the dv, that free chunks are never adjacent, and that
  the tree bin map matches the trees.  Each bin is walked once, so the time
  depends only on the number of chunks.  The checks use `COOKMEM_ASSERT`, so they
  only run in debug builds (`COOKMEM_DEBUG`).
* `getPool ().print ()` prints every segment and chunk to stdout.
* cookmem::StatsLogger counts allocations by how they were satisfied (small
  bin, tree, dv or new segment), along with deallocations and segments.  It
  does not count failed allocations or errors.

### Sharing a Context between Threads {#impl_shared}

With one lock around a pool, threads mostly wait for each other.  Other allocators
avoid this in several ways:

* glibc and jemalloc have several arenas with locks.  nedmalloc uses several
  dlmalloc mspaces, and looks for one that is not locked.
* tcmalloc, jemalloc and glibc also keep freed memory in a cache for each thread or
  CPU, and only use locks when a cache is empty or full.
* mimalloc, rpmalloc and snmalloc give each thread its own heap.  Memory freed
  by another thread goes back to the heap that it came from, through an atomic
  list.

cookmem::SharedMemPool, which cookmem::SharedMemContext wraps, is for data that
does not belong to a thread, so it has nothing that belongs to a thread either.
It divides its memory into regions.  Each region is an ordinary cookmem::MemPool
with a lock and an atomic list of freed memory.

**Allocation.**  Each thread remembers which region it used last, as a hint.

1. If that region is not locked, the thread uses it.
2. Otherwise another thread uses the same region, and both would keep disturbing
   each other.  So the thread adds a region and uses that one from now on.
3. If the limit for the number of regions is reached, the thread uses any region
   that is not locked, starting at a random one.  It only waits if all are locked.

So there is one region if threads never use the pool at the same time, and
otherwise threads soon use different regions.  The default limit is two for each
hardware thread.  If an allocation fails, the empty segments of all regions are
released, and every region is tried.

**Deallocation.**  Memory must go back to the region it came from, since only that
one can merge it with its neighbors.  The chunk header has the number of the
region.  On 64-bit platforms it is in the upper 16 bits of the size, which no
chunk needs, so chunks are not larger than in other contexts.  On 32-bit
platforms, the header is 8 bytes larger.

* If the region is not locked, the thread locks it and frees the chunk.
* Otherwise, it does not wait.  It checks the chunk for errors, sets a third flag
  in the size with an atomic operation, and pushes the chunk onto the list of the
  region with a compare-and-swap.  The link is in the user memory, so this needs
  no extra memory.  The flag detects a second free.

**The list.**  A thread that has the lock takes the whole list with one atomic
exchange and frees its chunks, before it allocates and before it unlocks the region.
Since chunks are only pushed one by one and taken all at once, the list does not
have the ABA problem.

No memory stays on the list.  After unlocking, a thread looks at the list again,
and after pushing, a thread tries to lock the region.  These operations are
sequentially consistent, so at least one of the two threads sees what the other
did, and frees the chunk.

A thread reads the size of a chunk to find out if its neighbor can be merged,
while another thread could set the flag there without the lock.  So the size is an
atomic with relaxed order in these pools, which costs the same as a normal
integer.

**All regions.**  `releaseAll ()`, `validate ()`, `forEachAllocation ()` and
`forEachLogger ()` lock all regions, and prevent new ones.  All other functions lock
only one region at a time, so there is no deadlock.

**Segments.**  Each region gets its own segments from the arena.  If the arena is not
thread-safe, such as cookmem::CachedArena, there is a lock around it.  It is only
needed for whole segments.  The footprint and its limit are atomic counters for all
regions.

### Thread Caches and Slabs {#impl_general}

cookmem::GeneralMemPool, which cookmem::GeneralMemContext wraps, does not use the
dlmalloc algorithms.  Its design is mostly that of jemalloc, with the transfer caches of
tcmalloc.  No code of them is used.

**Size classes.**  A request of up to 32 KB is rounded up to one of 40 sizes (44 on
32-bit platforms): multiples of the alignment first, then four for each power of 2.

**Thread caches.**  Each thread has an array of free blocks for each size class.  An
allocation takes the last one, and a deallocation adds one, without a lock or an atomic
operation.  A cache that is often both empty and full gets larger: up to 2048 blocks,
or 256 KB for sizes above 128 bytes, 128 KB above 1 KB, and 16 blocks from 8 KB.  Blocks
that were not needed for some time are given back.  Without padding and a logger,
`allocate ()` and `deallocate ()` have a short path for this, and call another function
for all else.

**Transfer caches.**  When an array is empty or full, up to 128 blocks are exchanged at
once with an array that all threads share, one for each size class with a lock.  If
one thread allocates and another one frees, the blocks go back to the first one this
way, and nothing else is touched.

**Slabs.**  If the transfer cache cannot help, blocks come from slabs: runs of 16 KB
frames that are divided into blocks of one size.  A bitmap outside of the slab has
the free blocks.  The slab that became usable last is used first, so that others can
get entirely empty.  An empty slab is freed, unless it is the only one with free blocks.

**Heaps.**  Slabs and larger allocations are runs of frames in segments of 1 MB to 32 MB,
or smaller ones if the arena or the footprint limit does not allow this.
Free runs are merged with their neighbors, and have bins by size.  There are
several heaps with a lock each.  As with the regions above, a thread uses the heap
that it used last, and moves to a new one if that is locked.  There are at most 1.5
for each hardware thread, rounded up, so that programs with more threads than that
rarely have to wait either.  The limit is 256, or 24 if the number of hardware threads
is not known.
jemalloc calls its heaps "arenas".  They are not CookMem arenas, which only provide
segments.  All heaps of a pool get their segments from the same CookMem arena.

**The frame map.**  Blocks have no headers.  A tree with two levels has an entry for
each frame, with the size class and the address of the bookkeeping data.  It is read
without a lock.  Only the parts for addresses in use are resident.

**Very large memory**, of 4 MB or more, has a segment of its own, which is released
when it is freed.  If the arena has `ARENA_RESIZE`, `reallocate ()` can move
it without copying.

**Releasing memory.**  Empty segments of up to 32 MB in total, or half of the footprint if
that is more, are kept.  From time to time, but at most once per second, a heap that is
used releases half of what was always empty since the last time.

**Thread exit.**  The first use of a pool by a thread adds the cache to a list of the
thread.  A `thread_local` object goes through this list when the thread exits, and gives
each cache back to its pool.  The pool keeps the blocks of up to 8 such caches for new
threads.  The list refers to a small object that outlives the pool, so it
does not matter which one ends first.  After that, the thread can still use the pool, but
without a cache.

**Errors.**  A free block has a word computed from its address and a random number, or two
on 32-bit platforms.  `deallocate ()` reports a double free if it finds this.  If it was
overwritten, the bitmap shows the error when the block goes back to its slab.  With
padding, the exact size is stored at the end of the block.

### dlmalloc Features That Are Not Implemented

* **The top chunk and `sbrk`.**  dlmalloc grows a contiguous "top" chunk with
  `MORECORE` (usually `sbrk`) and trims it when it gets too large
  (`malloc_trim`, `M_TRIM_THRESHOLD`).  CookMem only uses separate segments
  from the arena, and has no top chunk.
* **Direct mmap for large requests.**  dlmalloc maps requests above
  `M_MMAP_THRESHOLD` (256 KB by default) individually, with their own chunk
  format.  CookMem puts a large request in an ordinary segment of its own,
  and releases the segment when the allocation is freed (see above).
* **Merging contiguous segments**, which dlmalloc does when new memory is
  adjacent to an existing segment.
* **Shrinking with `mremap`.**  On Linux, dlmalloc grows or shrinks a directly
  mapped chunk with `mremap` (`HAVE_MREMAP`).  CookMem uses it only to grow
  large memory (see Reallocation above).  Shrinking leaves the rest of the
  segment as free memory.
* **A configurable alignment.**  dlmalloc's `MALLOC_ALIGNMENT` can be
  raised at compile time.  cookmem::ALLOCATION_ALIGNMENT is fixed at two
  words; use `allocateAligned ()` for larger alignments.
* **An explicit trim call.**  dlmalloc's `malloc_trim` releases unused
  memory on request.  CookMem releases empty segments on its own schedule
  (see above); `releaseAll ()` releases everything.
* **Locks.**  dlmalloc can lock each mspace (`USE_LOCKS`).  Use
  cookmem::SharedMemContext or cookmem::GeneralMemContext to share a context
  between threads (see above).
* **`FOOTERS` mode**, where each chunk records which mspace it belongs to,
  so that freeing into the wrong mspace is detected.
* **`independent_calloc`, `independent_comalloc` and `bulk_free`.**
* **`valloc` and `pvalloc`.**  `allocateAligned ()` covers `memalign` and
  `posix_memalign`.
* **`mallinfo` and `malloc_stats`.**  Use cookmem::StatsLogger,
  `getFootprint ()` and `getMaxFootprint ()` instead.
* **`mallopt` tuning.**  The settings that apply have CookMem equivalents:
  the minimum segment size of the arena, the trimming interval and the
  immediate release threshold.
