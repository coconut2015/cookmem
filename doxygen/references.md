References {#references}
==========

### Core Backend Components

#### Memory Arenas

Memory arena classes are used to obtain large memory segments. A memory arena
can be shared by multiple memory contexts, except that cookmem::FixedArena has
only one segment, so only one context can have memory from it at a time.

These classes implement the cookmem::MemArena interface without explicitly
inheriting from it. This avoids the overhead of virtual function calls and
allows the functions to be inlined.

* cookmem::FixedArena - Uses a pre-allocated memory buffer as its only segment.
* cookmem::MallocArena - Uses `malloc` / `free` to get a large segment.
* cookmem::MmapArena - Uses `mmap` / `munmap` on Unix and `VirtualAlloc` / `VirtualFree` on Windows to get a large segment.
* cookmem::CachedArena - Caches released segments for later use rather than discarding them immediately.

#### Memory Logger

Memory logger classes are used to log memory context activities.

These classes implement the cookmem::MemLogger interface without explicitly
inheriting from it. This avoids the overhead of virtual function calls and
allows the functions to be inlined.

* cookmem::NoActionMemLogger - Does nothing, except that it throws cookmem::Exception for memory errors.
* cookmem::StatsLogger - Gathers statistics on memory allocations, mostly for debugging.

#### Memory Pool

The memory pool allocates and deallocates smaller chunks of memory within the
segments obtained from memory arenas.

* cookmem::MemPool - For one thread at a time.
* cookmem::SharedMemPool - Can be used by several threads at the same time.  It has several regions: a cookmem::MemPool with a lock each.  It is in `cookmem_mt.h`, not in `cookmem.h`.
* cookmem::GeneralMemPool - Can be used by several threads at the same time.  It has a cache for each thread, and slabs for each size class.  It is in `cookmem_mt.h`, not in `cookmem.h`.

### Memory Contexts

Memory context classes contain the API that users call to allocate and
deallocate memory. They use the backend cookmem::MemArena,
cookmem::MemLogger and cookmem::MemPool to do the actual work.

The backend components can be mixed and matched to create a suitable memory
context.

With a shared cookmem::CachedArena, when one memory context is done, another
context can reuse the segments allocated by the previous context. This avoids
expensive calls to allocate large segments.

* cookmem::SimpleMemContext - Default uses cookmem::MmapArena + cookmem::NoActionMemLogger
* cookmem::CachedMemContext - Default uses cookmem::CachedArena<cookmem::MmapArena> + cookmem::NoActionMemLogger
* cookmem::SharedMemContext - Uses cookmem::SharedMemPool, so it can be used by several threads at the same time.  It is in `cookmem_mt.h`, not in `cookmem.h`.
* cookmem::SimpleSharedMemContext - The same with its own arena.  Default uses cookmem::MmapArena + cookmem::NoActionMemLogger
* cookmem::GeneralMemContext - Uses cookmem::GeneralMemPool.  It is the fastest one for several threads, but needs more memory.  It is in `cookmem_mt.h`, not in `cookmem.h`.
* cookmem::SimpleGeneralMemContext - The same with its own arena.  Default uses cookmem::MmapArena + cookmem::NoActionMemLogger

### STL Allocator

There is one STL allocator implementation, cookmem::Allocator. It depends
on a memory context provider to provide the cookmem::MemContext instance.

* cookmem::Allocator

There are two memory context providers.

* cookmem::MemContextProvider - caller owned memory context
* cookmem::TLSContextProvider - thread-local storage memory context

The scoped context helper temporarily overrides the context used by
default-constructed allocators with the matching cookmem::TLSContextProvider.
Declare it before containers that use the scoped context so the containers
are destroyed before the scope ends.

* cookmem::TLSContextScope - scopes a context to a lexical block

### Polymorphic Memory Resource

With C++17, a memory context can also be used through
`std::pmr::memory_resource`, so that the `std::pmr` containers can allocate
from it.

* cookmem::MemResource - a `std::pmr::memory_resource` that allocates from a caller owned memory context
