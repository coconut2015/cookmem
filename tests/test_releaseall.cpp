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
// Tests for using a memory context again after releaseAll ().
#include <cstddef>
#include <cstring>
#include <iostream>
#include <vector>

#include <cookmem.h>
#include <cookmem/avltree.h>
#include "unittest.h"

/**
 * releaseAll () also forgets the free chunks of the context: the ones in the
 * small bins and in the tree bins, and the designated victim.  They are in
 * segments that no longer belong to the context, so later allocations must
 * not use them.
 */
template<class Context>
static int
testReuse ()
{
    static const std::size_t sizes[] = { 8, 24, 40, 100, 300, 900, 2000, 5000, 20000 };
    const std::size_t numSizes = sizeof (sizes) / sizeof (sizes[0]);

    Context memCtx;
    for (int round = 0; round < 3; ++round)
    {
        std::vector<void*> ptrs;
        for (std::size_t i = 0; i < 3 * numSizes; ++i)
        {
            void* ptr = memCtx.allocate (sizes[i % numSizes]);
            ASSERT_NE (nullptr, ptr);
            ASSERT_EQ (true, memCtx.contains (ptr, true));
            std::memset (ptr, 0xff, sizes[i % numSizes]);
            ptrs.push_back (ptr);
        }
        // Free every second allocation, which leaves free chunks of every
        // size between the ones in use.
        for (std::size_t i = 0; i < ptrs.size (); i += 2)
        {
            memCtx.deallocate (ptrs[i]);
        }
        memCtx.validate ();

        memCtx.releaseAll ();
        ASSERT_EQ (0u, memCtx.getFootprint ());
        memCtx.validate ();
    }
    return 0;
}

int
main (int argc, const char* argv[])
{
    try
    {
        ASSERT_EQ (0, testReuse<cookmem::SimpleMemContext<>> ());
        ASSERT_EQ (0, testReuse<cookmem::CachedMemContext<>> ());
        typedef cookmem::SimpleMemContext<cookmem::MmapArena, cookmem::NoActionMemLogger, cookmem::PtrAVLTree> AVLContext;
        ASSERT_EQ (0, testReuse<AVLContext> ());
    }
    catch (const unittest::UnitTestException& ex)
    {
        std::cout << "Assertion failed at " << ex.getFile () << ":" << ex.getLine () << std::endl;
        return 1;
    }
    return 0;
}
