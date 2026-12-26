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
// Tests the helper of the debugging skill in skills/cookmem-debugging.
#include "../skills/cookmem-debugging/find_escapes.h"

#include <cstddef>
#include <cstring>
#include <string>
#include <vector>

#include "unittest.h"

typedef cookmem::CachedMemContext<> Context;
typedef cookmem::Allocator<char> CharAllocator;
typedef std::basic_string<char, std::char_traits<char>, CharAllocator> String;
typedef cookmem::Allocator<String> StringAllocator;
typedef std::vector<String, StringAllocator> StringVector;

struct Node
{
    int         value;
    const char* name;
};

static const char* const LONG_TEXT = "a string that is too long for the small buffer of std::string";

static void
ignoreEscape (void*, std::size_t, void*)
{
}

template<class Inner>
static std::size_t
countEscapes (Context& outer, Inner& inner)
{
    return findEscapes (outer, inner, ignoreEscape);
}

// The tests that expect no escapes only store small numbers besides pointers,
// since text can look like an address on 32-bit platforms.

// A copied struct still points to the name in the child context.
static int
testStruct ()
{
    Context parent;
    Context child (parent, true);

    char* name = static_cast<char*> (child.callocate (1, 100));
    name[0] = 'n';
    Node* node = parent.create<Node> ();
    node->value = 1;
    node->name = name;

    void* foundHolder = nullptr;
    std::size_t foundOffset = 0;
    void* foundTarget = nullptr;
    std::size_t count = findEscapes (parent, child,
                                     [&] (void* holder, std::size_t offset, void* target)
    {
        foundHolder = holder;
        foundOffset = offset;
        foundTarget = target;
    });
    ASSERT_EQ (1u, count);
    ASSERT_EQ (true, foundHolder == node);
    ASSERT_EQ (offsetof (Node, name), foundOffset);
    ASSERT_EQ (true, foundTarget == name);

    // A pointer to the middle of an allocation is found too.
    node->name = name + 10;
    ASSERT_EQ (1u, countEscapes (parent, child));

    // Copy the name as well.
    char* copy = static_cast<char*> (parent.allocate (100));
    std::memcpy (copy, name, 100);
    node->name = copy;
    ASSERT_EQ (0u, countEscapes (parent, child));

    // A pointer from the child to the parent is fine: the parent lives longer.
    *static_cast<void**> (child.allocate (sizeof (void*))) = node;
    ASSERT_EQ (0u, countEscapes (parent, child));
    return 0;
}

// An address in the context object is reported as well, for allocators that
// are bound to the context.  The context can also have another value type.
static int
testContextObject ()
{
    typedef cookmem::CachedMemContext<cookmem::MmapArena, cookmem::NoActionMemLogger, cookmem::PtrRBTree, char> CharContext;
    Context parent;
    CharContext child;
    void** holder = static_cast<void**> (parent.callocate (2, sizeof (void*)));
    ASSERT_EQ (0u, countEscapes (parent, child));
    holder[0] = &child;
    ASSERT_EQ (1u, countEscapes (parent, child));
    holder[1] = child.allocate (1);
    ASSERT_EQ (2u, countEscapes (parent, child));

    // The address just past the object is not part of it.
    holder[0] = &child + 1;
    ASSERT_EQ (1u, countEscapes (parent, child));
    return 0;
}

// Copying a string keeps the allocator of the source, so the vector is in the
// parent context but its strings are not.
static int
testStrings ()
{
    Context child;

    {
        Context parent;
        StringVector strings ((StringAllocator (parent)));
        String source (LONG_TEXT, CharAllocator (child));
        strings.push_back (source);
        ASSERT_EQ (true, parent.contains (strings.data ()));

        // Both the text and the allocator are found.
        const void* text = strings[0].data ();
        bool foundText = false;
        bool foundContext = false;
        findEscapes (parent, child, [&] (void*, std::size_t, void* target)
        {
            foundText = foundText || target == text;
            foundContext = foundContext || target == &child;
        });
        ASSERT_EQ (true, foundText);
        ASSERT_EQ (true, foundContext);
    }
    {
        // A short text is inside the string, but the allocator still belongs
        // to the child.
        Context parent;
        StringVector strings ((StringAllocator (parent)));
        String source ("short", CharAllocator (child));
        strings.push_back (source);
        ASSERT_EQ (true, countEscapes (parent, child) >= 1);
    }
    {
        // Create the string with the allocator of the parent.
        Context parent;
        StringVector strings ((StringAllocator (parent)));
        String source (100, '\0', CharAllocator (child));
        strings.emplace_back (source.data (), source.size (), CharAllocator (parent));
        ASSERT_EQ (0u, countEscapes (parent, child));
    }
    return 0;
}

int
main (int argc, const char* argv[])
{
    try
    {
        ASSERT_EQ (0, testStruct ());
        ASSERT_EQ (0, testContextObject ());
        ASSERT_EQ (0, testStrings ());
    }
    catch (const unittest::UnitTestException& ex)
    {
        std::cout << "Assertion failed at " << ex.getFile () << ":" << ex.getLine () << std::endl;
        return 1;
    }
    return 0;
}
