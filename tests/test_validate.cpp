/*
 * Copyright (c) 2018 Heng Yuan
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
#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstring>
#include <iostream>
#include <random>
#include <utility>
#include <vector>

#include <cookmem.h>
#include "unittest.h"

typedef cookmem::SimpleMemContext<cookmem::MmapArena, cookmem::NoActionMemLogger, cookmem::PtrRBTree> RBContext;
typedef cookmem::SimpleMemContext<cookmem::MmapArena, cookmem::NoActionMemLogger, cookmem::PtrAVLTree> AVLContext;

/** Sizes of a small chunk and of a chunk in a tree. */
static const std::size_t SMALL_SIZE = 32;
static const std::size_t LARGE_SIZE = 1000;

template<class Context>
static double
timeValidate (Context& memCtx)
{
    double best = 0;
    // Use the best of a few runs, since other programs can slow down any run.
    for (int i = 0; i < 5; ++i)
    {
        std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now ();
        memCtx.validate ();
        const double time = std::chrono::duration<double> (std::chrono::steady_clock::now () - start).count ();
        best = (i == 0) ? time : (std::min) (best, time);
    }
    return best;
}

/**
 * With many free chunks of the same size, validate () searched the whole bin for
 * each of them, which took thousands of times longer.
 */
template<class Context>
static int
testTime (std::size_t size)
{
    Context memCtx;
    std::vector<void*> ptrs;
    for (int i = 0; i < 20000; ++i)
    {
        ptrs.push_back (memCtx.allocate (size));
        ASSERT_NE (nullptr, ptrs.back ());
    }
    const double used = timeValidate (memCtx);
    for (std::size_t i = 0; i < ptrs.size (); i += 2)
    {
        memCtx.deallocate (ptrs[i]);
    }
    const double holes = timeValidate (memCtx);
    std::cout << "validate: " << used << " s, with holes: " << holes << " s" << std::endl;
    // Release builds check nothing, and can take no time at all.
    ASSERT_EQ (true, holes < used * 100 + 0.01);
    return 0;
}

/** Valid contexts with free chunks of many sizes. */
template<class Context>
static int
testValid (unsigned int seed)
{
    std::mt19937 random (seed);
    Context memCtx;
    std::vector<void*> ptrs;
    for (int i = 0; i < 5000; ++i)
    {
        if (ptrs.empty () || random () % 5 < 3)
        {
            // Few different sizes, so that many chunks have the same one.
            const std::size_t size = (random () % 2 == 0) ? 16 * (random () % 20) : 1000 * (random () % 100);
            ptrs.push_back (memCtx.allocate (size));
            ASSERT_NE (nullptr, ptrs.back ());
        }
        else
        {
            std::swap (ptrs[random () % ptrs.size ()], ptrs.back ());
            memCtx.deallocate (ptrs.back ());
            ptrs.pop_back ();
        }
        if (i % 50 == 0)
        {
            memCtx.validate ();
        }
    }
    return 0;
}

#if COOKMEM_DEBUG > 0

/** The words of a free small chunk with its links. */
static const int NEXT = 2;
static const int PREV = 3;

/** Get the chunk of freed memory. */
static char*
getChunk (void* ptr)
{
    return static_cast<char*> (ptr) - 2 * sizeof (std::size_t);
}

static char*
getLink (const char* chunk, int link)
{
    char* other;
    std::memcpy (&other, chunk + link * sizeof (std::size_t), sizeof (other));
    return other;
}

static void
setLink (char* chunk, int link, char* other)
{
    std::memcpy (chunk + link * sizeof (std::size_t), &other, sizeof (other));
}

/** Put another chunk in the place of one in a small bin. */
static void
replaceChunk (char* next, char* prev, char* other)
{
    setLink (other, NEXT, next);
    setLink (other, PREV, prev);
    setLink (next, PREV, other);
    setLink (prev, NEXT, other);
}

static cookmem::PtrRBNode*
getTreeNode (void* ptr)
{
    return reinterpret_cast<cookmem::PtrRBNode*> (getChunk (ptr));
}

/** Check that validate () finds a problem. */
template<class Context>
static bool
isInvalid (Context& memCtx)
{
    try
    {
        memCtx.validate ();
    }
    catch (const cookmem::Exception&)
    {
        return true;
    }
    return false;
}

/** Allocate four chunks that are free after this, but not next to each other. */
template<class Context>
static void
makeHoles (Context& memCtx, void* (&holes)[4], const std::size_t (&sizes)[4])
{
    for (int i = 0; i < 4; ++i)
    {
        holes[i] = memCtx.allocate (sizes[i]);
        ASSERT_NE (nullptr, holes[i]);
        ASSERT_NE (nullptr, memCtx.allocate (SMALL_SIZE));
    }
    for (int i = 0; i < 4; ++i)
    {
        memCtx.deallocate (holes[i]);
    }
    ASSERT_EQ (false, isInvalid (memCtx));
}

static int
testInvalidSmall ()
{
    const std::size_t sizes[4] = { SMALL_SIZE, SMALL_SIZE, SMALL_SIZE, SMALL_SIZE };
    void* holes[4];
    {
        // A free chunk that is not in its bin.
        RBContext memCtx;
        makeHoles (memCtx, holes, sizes);
        char* chunk = getChunk (holes[1]);
        setLink (getLink (chunk, NEXT), PREV, getLink (chunk, PREV));
        setLink (getLink (chunk, PREV), NEXT, getLink (chunk, NEXT));
        ASSERT_EQ (true, isInvalid (memCtx));
    }
    for (int i = 0; i < 2; ++i)
    {
        // The links do not match, or are missing.
        RBContext memCtx;
        makeHoles (memCtx, holes, sizes);
        char* chunk = getChunk (holes[1]);
        setLink (chunk, NEXT, i == 0 ? chunk : nullptr);
        ASSERT_EQ (true, isInvalid (memCtx));
    }
    {
        // A chunk that is not in a segment, instead of one that is.
        RBContext memCtx;
        RBContext otherCtx;
        void* otherHoles[4];
        makeHoles (memCtx, holes, sizes);
        makeHoles (otherCtx, otherHoles, sizes);
        char* chunk = getChunk (holes[1]);
        char* other = getChunk (otherHoles[1]);
        char* next = getLink (chunk, NEXT);
        char* prev = getLink (chunk, PREV);
        char* otherNext = getLink (other, NEXT);
        char* otherPrev = getLink (other, PREV);
        replaceChunk (next, prev, other);
        replaceChunk (otherNext, otherPrev, chunk);
        ASSERT_EQ (true, isInvalid (memCtx));
        ASSERT_EQ (true, isInvalid (otherCtx));
    }
    return 0;
}

static int
testInvalidTree ()
{
    typedef cookmem::PtrRBNode Node;
    void* holes[4];
    {
        // Chunks that are not in the list of their tree node.
        const std::size_t sizes[4] = { LARGE_SIZE, LARGE_SIZE, LARGE_SIZE, LARGE_SIZE };
        RBContext memCtx;
        makeHoles (memCtx, holes, sizes);
        Node* node = getTreeNode (holes[0]);
        ASSERT_EQ (true, node->hasList ());
        node->removeFromList ();
        ASSERT_EQ (true, isInvalid (memCtx));
    }
    {
        // Sizes in the same tree, in the wrong order.
        const std::size_t sizes[4] = { 1100, 1120, 1140, 1100 };
        RBContext memCtx;
        makeHoles (memCtx, holes, sizes);
        Node* node = getTreeNode (holes[1]);
        ASSERT_EQ (true, node->getLeft () != nullptr);
        ASSERT_EQ (true, node->getRight () != nullptr);
        std::swap (node->getChildren ()[0], node->getChildren ()[1]);
        ASSERT_EQ (true, isInvalid (memCtx));
    }
    for (int i = 0; i < 2; ++i)
    {
        const std::size_t sizes[4] = { 1100, 1120, 1140, 1100 };
        RBContext memCtx;
        makeHoles (memCtx, holes, sizes);
        Node* node = getTreeNode (holes[1]);
        if (i == 0)
        {
            // A chunk in the list of another size, where it is never found.
            Node* right = node->getRight ();
            node->setRight (nullptr);
            node->addList (right);
        }
        else
        {
            // A loop.
            node->setLeft (node);
        }
        ASSERT_EQ (true, isInvalid (memCtx));
    }
    return 0;
}

#endif  // COOKMEM_DEBUG

int
main (int argc, const char* argv[])
{
    try
    {
        ASSERT_EQ (0, testTime<RBContext> (SMALL_SIZE));
        ASSERT_EQ (0, testTime<RBContext> (LARGE_SIZE));
        ASSERT_EQ (0, testTime<AVLContext> (LARGE_SIZE));
        for (unsigned int seed = 0; seed < 4; ++seed)
        {
            ASSERT_EQ (0, testValid<RBContext> (seed));
            ASSERT_EQ (0, testValid<AVLContext> (seed));
        }
#if COOKMEM_DEBUG > 0
        ASSERT_EQ (0, testInvalidSmall ());
        ASSERT_EQ (0, testInvalidTree ());
#endif
    }
    catch (const unittest::UnitTestException& ex)
    {
        std::cout << "Assertion failed at " << ex.getFile () << ":" << ex.getLine () << std::endl;
        return 1;
    }
    return 0;
}
