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
// Tests for destroy () when RTTI is turned off.  With the Microsoft ABI,
// destroying a polymorphic type is then a compile error, which CMakeLists.txt
// checks by defining COOKMEM_TEST_POLYMORPHIC.
#include <cstddef>
#include <iostream>

#include <cookmem.h>
#include "unittest.h"

#if !defined(_MSC_VER) && !defined(COOKMEM_TEST_POLYMORPHIC)
#define COOKMEM_TEST_POLYMORPHIC    1
#endif

static int g_liveObjects = 0;

struct Plain
{
    Plain () { ++g_liveObjects; }
    ~Plain () { --g_liveObjects; }

    int m_value = 1;
};

// A type that is not polymorphic does not need RTTI with any compiler.
static int
test1 ()
{
    cookmem::SimpleMemContext<> memCtx;
    Plain* obj = memCtx.create<Plain> ();
    ASSERT_EQ (1, g_liveObjects);
    memCtx.destroy (obj);
    ASSERT_EQ (0, g_liveObjects);
    ASSERT_EQ (false, memCtx.contains (obj, true));
    return 0;
}

#if defined(COOKMEM_TEST_POLYMORPHIC)
struct First
{
    virtual ~First () {}

    int m_first = 1;
};

struct Second
{
    virtual ~Second () {}

    int m_second = 2;
};

struct Derived : public First, public Second
{
    Derived () { ++g_liveObjects; }
    ~Derived () { --g_liveObjects; }
};

// The pointer to the second base class points inside the object.
static int
test2 ()
{
    cookmem::SimpleMemContext<> memCtx;
    Derived* obj = memCtx.create<Derived> ();
    Second* second = obj;
    ASSERT_EQ (1, g_liveObjects);
    memCtx.destroy (second);
    ASSERT_EQ (0, g_liveObjects);
    ASSERT_EQ (false, memCtx.contains (obj, true));
    memCtx.validate ();
    return 0;
}
#endif

int
main ()
{
    try
    {
        ASSERT_EQ (0, test1 ());
#if defined(COOKMEM_TEST_POLYMORPHIC)
        ASSERT_EQ (0, test2 ());
#endif
    }
    catch (const unittest::UnitTestException& ex)
    {
        std::cout << "Assertion failed at " << ex.getFile () << ":" << ex.getLine () << std::endl;
        return 1;
    }
    return 0;
}
