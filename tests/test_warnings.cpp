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
// Compiled with every warning enabled and warnings treated as errors (see
// CMakeLists.txt), so that the CookMem headers stay free of warnings in the
// programs that include them.  It instantiates both trees, the contexts,
// the loggers, padding, the STL allocators, and create () and destroy ().
#include <vector>

#include <cookmem_mt.h>
#include "unittest.h"

typedef cookmem::SimpleMemContext<cookmem::MmapArena, cookmem::StatsLogger, cookmem::PtrAVLTree> AvlContext;

static int
test1 ()
{
    cookmem::SimpleMemContext<> rbCtx (cookmem::MAX_PADDING_SIZE);
    AvlContext avlCtx;
    cookmem::CachedMemContext<> cachedCtx;

    std::vector<void*> rbPtrs;
    std::vector<void*> avlPtrs;
    for (int i = 0; i < 2000; ++i)
    {
        rbPtrs.push_back (rbCtx.allocate (static_cast<std::size_t> (16 + i * 7)));
        avlPtrs.push_back (avlCtx.allocate (static_cast<std::size_t> (300 + i * 13)));
        cachedCtx.deallocate (cachedCtx.allocate (100));
    }
    void* aligned = rbCtx.allocateAligned (100, 64);
    ASSERT_NE (nullptr, aligned);
    ASSERT_EQ (true, rbCtx.resizeInPlace (aligned, 50));
    rbCtx.deallocate (aligned);

    for (std::size_t i = 0; i < rbPtrs.size (); i += 2)
    {
        rbCtx.deallocate (rbPtrs[i]);
        avlCtx.deallocate (avlPtrs[i]);
    }
    rbCtx.validate ();
    avlCtx.validate ();

    cookmem::Allocator<int> allocator (cachedCtx);
    std::vector<int, cookmem::Allocator<int>> values (allocator);
    values.push_back (1);

    // Assigning these containers also assigns their allocators.  Compilers can
    // leave out a warning inside a system header, so assign directly too.
    typedef cookmem::Allocator<int, cookmem::TLSContextProvider<cookmem::CachedMemContext<>, AvlContext>> TLSAllocator;
    std::vector<int, TLSAllocator> source (3, 1);
    std::vector<int, TLSAllocator> target;
    target = source;
    TLSAllocator tlsAllocator;
    tlsAllocator = source.get_allocator ();
    ASSERT_EQ (true, tlsAllocator == target.get_allocator ());
    ASSERT_EQ (std::size_t (3), target.size ());

    const AvlContext& constCtx = avlCtx;
    ASSERT_EQ (std::size_t (2000), constCtx.getLogger ().getStats ().getNumAllocations ());
    return 0;
}

struct WarnBase
{
    virtual ~WarnBase () {}
    int m_base = 0;
};

struct WarnDerived : public WarnBase
{
    explicit WarnDerived (int value) : m_value (value) {}
    int m_value;
};

static int
test2 ()
{
    cookmem::SimpleMemContext<> memCtx;
    WarnBase* obj = memCtx.create<WarnDerived> (5);
    const int* num = memCtx.create<int> (7);
    ASSERT_EQ (7, *num);
    memCtx.destroy (num);
    memCtx.destroy (obj);
    return 0;
}

static int
test3 ()
{
    cookmem::SimpleGeneralMemContext<> memCtx;
    cookmem::SimpleGeneralMemContext<cookmem::MmapArena, cookmem::StatsLogger> statsCtx (cookmem::MAX_PADDING_SIZE);
    cookmem::SimpleGeneralMemContext<cookmem::MmapArena, cookmem::GeneralStatsLogger> generalStatsCtx;
    for (std::size_t size = 1; size < 3000000; size = size * 3)
    {
        memCtx.deallocate (memCtx.reallocate (memCtx.allocate (size), size * 2));
        statsCtx.deallocate (statsCtx.reallocate (statsCtx.allocate (size), size * 2));
        generalStatsCtx.deallocate (generalStatsCtx.reallocate (generalStatsCtx.allocate (size), size * 2));
    }
    memCtx.destroy (memCtx.create<int> (7));
    memCtx.validate ();
    statsCtx.validate ();
    memCtx.releaseAll ();
    generalStatsCtx.forEachLogger ([] (const cookmem::GeneralStatsLogger& logger)
    {
        ASSERT_EQ (std::size_t (0), logger.getStats ().getCurrentAllocated ());
    });
    return 0;
}

int
main ()
{
    try
    {
        ASSERT_EQ (0, test1 ());
        ASSERT_EQ (0, test2 ());
        ASSERT_EQ (0, test3 ());
    }
    catch (const unittest::UnitTestException& ex)
    {
        std::cout << "Assertion failed at " << ex.getFile () << ":" << ex.getLine () << std::endl;
        return 1;
    }
    return 0;
}
