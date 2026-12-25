/*
 * Copyright (c) 2026 Heng Yuan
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

// cookmem.h must not break the code that is included or written after it.  On
// Windows, windows.h would define macros such as min and max, and conflict
// with winsock2.h.  So cookmem.h is the first header here.
#include <cookmem.h>

#include <algorithm>

static int
getSmaller (int a, int b)
{
    return std::min (a, b);
}

static int
getLarger (int a, int b)
{
    return std::max (a, b);
}

#ifdef _WIN32
// This also includes windows.h, whose declarations must match the ones in
// mmaparena.h.
#include <winsock2.h>
#include <windows.h>
#endif  // _WIN32

#include "unittest.h"

static int
test1 ()
{
    ASSERT_EQ (1, getSmaller (1, 2));
    ASSERT_EQ (2, getLarger (1, 2));
    return 0;
}

#ifdef _WIN32
/** By default, MmapArena returns memory that can be read and written. */
static int
test2 ()
{
    cookmem::MmapArena arena;
    std::size_t size = 1;
    void* ptr = arena.getSegment (size);
    ASSERT_NE (nullptr, ptr);
    MEMORY_BASIC_INFORMATION info;
    ASSERT_NE (SIZE_T (0), VirtualQuery (ptr, &info, sizeof (info)));
    ASSERT_EQ (DWORD (PAGE_READWRITE), info.Protect);
    ASSERT_EQ (DWORD (MEM_COMMIT), info.State);
    ASSERT_EQ (false, arena.freeSegment (ptr, size));
    ASSERT_NE (SIZE_T (0), VirtualQuery (ptr, &info, sizeof (info)));
    ASSERT_EQ (DWORD (MEM_FREE), info.State);

    // The constants of windows.h can be used too.
    cookmem::MmapArena arena2 (0, PAGE_READWRITE, MEM_RESERVE | MEM_COMMIT);
    ptr = arena2.getSegment (size);
    ASSERT_NE (nullptr, ptr);
    ASSERT_EQ (false, arena2.freeSegment (ptr, size));
    return 0;
}
#endif  // _WIN32

int
main (int argc, const char* argv[])
{
    try
    {
        ASSERT_EQ (0, test1 ());
#ifdef _WIN32
        ASSERT_EQ (0, test2 ());
#endif  // _WIN32
    }
    catch (const unittest::UnitTestException& ex)
    {
        std::cout << "Assertion failed at " << ex.getFile () << ":" << ex.getLine () << std::endl;
        return 1;
    }
    return 0;
}
