/*
 * Copyright (c) 2018-2026 Heng Yuan
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *     http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */
#include <cstdint>
#include <cstring>
#include <iostream>

#include <cookmem.h>
#include "unittest.h"

static int
test1 ()
{
    char buffer[64000];
    cookmem::FixedArena arena (buffer, sizeof(buffer));
	cookmem::NoActionMemLogger logger;
	cookmem::MemContext< cookmem::FixedArena, cookmem::NoActionMemLogger> memCtx (arena, logger);

    void* ptr;

    ptr = memCtx.allocate (30);
    ASSERT_NE (nullptr, ptr);
    memCtx.deallocate (ptr);

    ptr = memCtx.allocate (300);
    ASSERT_EQ (true, memCtx.contains (ptr));
    ASSERT_EQ (true, memCtx.contains (ptr, true));
    ASSERT_NE (nullptr, ptr);
    ptr = memCtx.allocate (3000);
    ASSERT_NE (nullptr, ptr);
    ptr = memCtx.allocate (30000);
    ASSERT_NE (nullptr, ptr);
    ptr = memCtx.allocate (30000);
    ASSERT_NE (nullptr, ptr);
    ptr = memCtx.allocate (30000);
    ASSERT_EQ (nullptr, ptr);

    ASSERT_EQ (false, memCtx.contains ((void*)&arena));

    return 0;
}

static int
test2 ()
{
    struct
    {
        char dummy;
        char buffer[64000];
    }   s;
    cookmem::FixedArena arena (s.buffer, sizeof(s.buffer));
    cookmem::NoActionMemLogger logger;
    cookmem::MemContext< cookmem::FixedArena, cookmem::NoActionMemLogger> memCtx(arena, logger);

    void* ptr;

    ptr = memCtx.allocate (30);
    ASSERT_NE (nullptr, ptr);
    memCtx.deallocate (ptr);

    ptr = memCtx.allocate (300);
    ASSERT_EQ (true, memCtx.contains (ptr));
    ASSERT_EQ (true, memCtx.contains (ptr, true));
    ASSERT_NE (nullptr, ptr);
    ptr = memCtx.allocate (3000);
    ASSERT_NE (nullptr, ptr);
    ptr = memCtx.allocate (30000);
    ASSERT_NE (nullptr, ptr);
    ptr = memCtx.allocate (30000);
    ASSERT_NE (nullptr, ptr);
    ptr = memCtx.allocate (30000);
    ASSERT_EQ (nullptr, ptr);

    ASSERT_EQ (false, memCtx.contains ((void*)&arena));

    return 0;
}

static int
test3 ()
{
    // Aligned, so that FixedArena uses the whole buffer.
    alignas (cookmem::ALLOCATION_ALIGNMENT) char buffer[64000];
    cookmem::FixedArena arena (buffer, sizeof(buffer));

    std::size_t size = 3000;
    void* ptr = arena.getSegment (size);
    ASSERT_EQ (ptr, buffer);
    ASSERT_EQ (size, sizeof(buffer));
    ASSERT_EQ (nullptr, arena.getSegment (size));
    ASSERT_EQ (false, arena.freeSegment (ptr, size));
    ASSERT_EQ (true, arena.freeSegment (ptr, size));

    return 0;
}

/**
 * FixedArena::releaseAll () does nothing, and releaseAll () and
 * releaseAllToSystem () of the context return the buffer to the arena.
 */
static int
test4 ()
{
    char buffer[64000];
    cookmem::FixedArena arena (buffer, sizeof(buffer));

    // The segment in use is not affected.
    std::size_t size = 3000;
    void* ptr = arena.getSegment (size);
    ASSERT_NE (nullptr, ptr);
    arena.releaseAll ();
    ASSERT_EQ (nullptr, arena.getSegment (size));
    ASSERT_EQ (false, arena.freeSegment (ptr, size));

    cookmem::NoActionMemLogger logger;
    cookmem::MemContext<cookmem::FixedArena, cookmem::NoActionMemLogger> memCtx (arena, logger);

    ptr = memCtx.allocate (30000);
    ASSERT_NE (nullptr, ptr);
    memCtx.releaseAll ();
    ASSERT_EQ (false, memCtx.contains (ptr));
    ASSERT_EQ (0u, memCtx.getFootprint ());

    // The whole buffer is available again.
    ptr = memCtx.allocate (30000);
    ASSERT_NE (nullptr, ptr);
    ASSERT_NE (nullptr, memCtx.allocate (30000));
    memCtx.releaseAllToSystem ();
    ASSERT_EQ (false, memCtx.contains (ptr));
    ASSERT_EQ (0u, memCtx.getFootprint ());

    ptr = memCtx.allocate (30000);
    ASSERT_NE (nullptr, ptr);
    ASSERT_EQ (true, memCtx.contains (ptr));

    return 0;
}

/**
 * A buffer that is not aligned is advanced to the next ALLOCATION_ALIGNMENT
 * boundary, and its size is rounded down to a multiple of it.
 */
static int
test5 ()
{
    const std::size_t align = cookmem::ALLOCATION_ALIGNMENT;
    alignas (cookmem::ALLOCATION_ALIGNMENT) char buffer[1000];

    for (std::size_t skip = 1; skip < align; ++skip)
    {
        cookmem::FixedArena arena (buffer + skip, 500);

        std::size_t size = 100;
        char* ptr = static_cast<char*> (arena.getSegment (size));
        ASSERT_EQ (buffer + align, ptr);
        ASSERT_EQ (0u, reinterpret_cast<std::uintptr_t> (ptr) % align);
        ASSERT_EQ (0u, size % align);
        ASSERT_EQ ((500 - (align - skip)) & ~(align - 1), size);
    }

    // A buffer smaller than the bytes skipped to align it has no usable space.
    cookmem::FixedArena tiny (buffer + 1, align - 2);
    std::size_t size = 1;
    ASSERT_EQ (nullptr, tiny.getSegment (size));

    return 0;
}

/** contains () at both ends of a segment. */
static int
testContainsBounds ()
{
    // The segment is in the middle of the memory.  If the memory around it is
    // read as a chunk, it looks like one that is in use.
    const std::size_t segSize = 4096;
    alignas (cookmem::ALLOCATION_ALIGNMENT) char memory[256 + segSize + 256];
    memset (memory, 0xff, sizeof (memory));
    char* start = memory + 256;
    char* end = start + segSize;

    cookmem::FixedArena arena (start, segSize);
    cookmem::NoActionMemLogger logger;
    cookmem::MemContext<cookmem::FixedArena, cookmem::NoActionMemLogger> memCtx (arena, logger);
    void* first = memCtx.allocate (100);
    ASSERT_NE (nullptr, first);
    ASSERT_EQ (segSize, memCtx.getFootprint ());

    ASSERT_EQ (false, memCtx.contains (start - 1));
    ASSERT_EQ (true, memCtx.contains (start));
    ASSERT_EQ (true, memCtx.contains (end - 1));
    ASSERT_EQ (false, memCtx.contains (end));

    // Only allocations are in use, not the start of the segment.
    ASSERT_EQ (false, memCtx.contains (start, true));
    ASSERT_EQ (true, memCtx.contains (first, true));
    ASSERT_EQ (false, memCtx.contains (end, true));

    // The last allocation in the segment.
    std::size_t size = segSize;
    void* last = nullptr;
    while (last == nullptr)
    {
        size -= cookmem::ALLOCATION_ALIGNMENT;
        last = memCtx.allocate (size);
    }
    ASSERT_EQ (true, memCtx.contains (last, true));

    // The fence is right after it, and is not an allocation, whatever the
    // user writes to the memory in front of the fence.
    memset (last, 0xff, size);
    ASSERT_EQ (true, memCtx.contains (static_cast<char*> (last) + size));
    ASSERT_EQ (false, memCtx.contains (static_cast<char*> (last) + size, true));
    return 0;
}

int
main (int argc, const char* argv[])
{
    try
    {
        ASSERT_EQ (0, test1 ());
        ASSERT_EQ (0, test2 ());
        ASSERT_EQ (0, test3 ());
        ASSERT_EQ (0, test4 ());
        ASSERT_EQ (0, test5 ());
        ASSERT_EQ (0, testContainsBounds ());
    }
    catch (const unittest::UnitTestException& ex)
    {
        std::cout << "Assertion failed at " << ex.getFile () << ":" << ex.getLine () << std::endl;
        return 1;
    }

    return 0;
}
