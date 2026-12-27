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
#include <iostream>
#include <cstdlib>
#include <cstring>
#include <map>
#include <set>

#include <cookmem/avltree.h>
#include "unittest.h"

struct Node
{
    std::size_t dummy[7];
};

static int
test1 ()
{
    Node n[20];
    std::size_t size;
    cookmem::PtrAVLTree list;

    ASSERT_EQ (true, list.isEmpty ());
    ASSERT_EQ (nullptr, list.remove (size = 0));

    for (int i = 0; i < 20; ++i)
    {
        ASSERT_EQ (false, list.contains (&n[i]));
    }

    list.add (&n[0], 10);
    list.add (&n[1], 20);
    list.add (&n[2], 30);
    list.add (&n[3], 40);
    list.add (&n[4], 50);
    list.add (&n[5], 20);
    list.add (&n[6], 40);
    list.add (&n[7], 80);
    list.add (&n[8], 150);
    list.add (&n[9], 250);
    list.add (&n[10], 60);
    list.add (&n[11], 220);
    list.add (&n[12], 330);
    list.add (&n[13], 440);
    list.add (&n[14], 550);
    list.add (&n[15], 320);
    list.add (&n[16], 340);
    list.add (&n[17], 430);
    list.add (&n[18], 10);
    list.add (&n[19], 20);

    ASSERT_EQ (false, list.isEmpty ());
    list.printGraph();

    for (int i = 0; i < 20; ++i)
    {
        ASSERT_EQ (true, list.contains (&n[i]));
    }

    ASSERT_EQ (&n[8], list.remove (size = 100));
    ASSERT_EQ (false, list.contains (&n[8]));

    ASSERT_EQ (&n[14], list.remove (size = 550));
    ASSERT_EQ (false, list.contains (&n[14]));

    ASSERT_EQ (&n[19], list.remove (size = 20));
    ASSERT_EQ (false, list.contains (&n[19]));
    ASSERT_EQ (&n[5], list.remove (size = 20));
    ASSERT_EQ (false, list.contains (&n[5]));
    ASSERT_EQ (&n[1], list.remove (size = 20));
    ASSERT_EQ (false, list.contains (&n[1]));
    ASSERT_EQ (&n[7], list.remove (size = 80));
    ASSERT_EQ (&n[2], list.remove (size = 25));
    ASSERT_EQ (nullptr, list.remove (size = 10000));
    ASSERT_EQ (&n[15], list.remove (size = 300));
    ASSERT_EQ (&n[12], list.remove (size = 300));
    ASSERT_EQ (&n[16], list.remove (size = 300));
    ASSERT_EQ (&n[17], list.remove (size = 300));
    ASSERT_EQ (&n[4], list.remove (size = 45));
    ASSERT_EQ (&n[10], list.remove (size = 45));
    ASSERT_EQ (&n[13], list.remove (size = 300));
    ASSERT_EQ (&n[11], list.remove (size = 200));
    ASSERT_EQ (220UL, size);
    ASSERT_EQ (&n[9], list.remove (size = 200));
    ASSERT_EQ (&n[18], list.remove (size = 10));
    ASSERT_EQ (&n[0], list.remove (size = 10));
    ASSERT_EQ (&n[6], list.remove (size = 10));
    ASSERT_EQ (&n[3], list.remove (size = 10));

    ASSERT_EQ (true, list.isEmpty ());
    ASSERT_EQ (nullptr, list.remove (size = 0));
    return 0;
}

static int
test2 ()
{
    Node n[1];
    std::size_t size;
    cookmem::PtrAVLTree list;

    list.add (&n[0], 10);
    list.remove ((size = 10));

    return 0;
}

static int
test3 ()
{
    Node n[1];
    cookmem::PtrAVLTree list;

    list.add (&n[0], 10);
    list.remove (&n[0]);

    return 0;
}

static int
test4 ()
{
    Node n[20];
    std::size_t size;
    cookmem::PtrAVLTree list;

    ASSERT_EQ (true, list.isEmpty ());
    ASSERT_EQ (nullptr, list.remove (size = 0));

    for (int i = 0; i < 20; ++i)
    {
        ASSERT_EQ (false, list.contains (&n[i]));
    }

    list.add (&n[0], 10);
    list.add (&n[1], 20);
    list.add (&n[2], 30);
    list.add (&n[3], 40);
    list.add (&n[4], 50);
    list.add (&n[5], 20);
    list.add (&n[6], 40);
    list.add (&n[7], 80);
    list.add (&n[8], 150);
    list.add (&n[9], 250);
    list.add (&n[10], 60);
    list.add (&n[11], 220);
    list.add (&n[12], 330);
    list.add (&n[13], 440);
    list.add (&n[14], 550);
    list.add (&n[15], 320);
    list.add (&n[16], 340);
    list.add (&n[17], 430);
    list.add (&n[18], 10);
    list.add (&n[19], 20);

    list.remove (&n[8]);
    list.remove (&n[14]);
    list.remove (&n[19]);
    list.remove (&n[5]);
    list.remove (&n[1]);
    list.remove (&n[7]);
    list.remove (&n[2]);
    list.remove (&n[15]);
    list.remove (&n[12]);
    list.remove (&n[16]);
    list.remove (&n[17]);
    list.remove (&n[4]);
    list.remove (&n[10]);
    list.remove (&n[13]);
    list.remove (&n[11]);
    list.remove (&n[9]);
    list.remove (&n[18]);
    list.remove (&n[0]);
    list.remove (&n[6]);
    list.remove (&n[3]);

    ASSERT_EQ (true, list.isEmpty ());

    return 0;
}

static int
test5 ()
{
    Node searchNodes[11];
    cookmem::PtrAVLTree searchList;
    const std::size_t searchValues[] =
        { 100, 50, 150, 25, 75, 125, 175, 10, 40, 60, 90 };
    for (std::size_t i = 0; i < 11; ++i)
    {
        searchList.add (&searchNodes[i], searchValues[i]);
    }
    std::size_t requested = 95;
    ASSERT_EQ (&searchNodes[0], searchList.remove (requested));
    ASSERT_EQ (std::size_t (100), requested);

    Node n[8];
    cookmem::PtrAVLTree list;

    list.add (&n[0], 20);
    list.add (&n[1], 10);
    list.add (&n[2], 40);
    list.add (&n[3], 5);
    list.add (&n[4], 15);
    list.add (&n[5], 30);
    list.add (&n[6], 50);
    list.add (&n[7], 35);
    list.remove (&n[0]);

    ASSERT_EQ (true, list.contains (&n[1]));
    ASSERT_EQ (true, list.contains (&n[2]));
    ASSERT_EQ (true, list.contains (&n[3]));
    ASSERT_EQ (true, list.contains (&n[4]));
    ASSERT_EQ (true, list.contains (&n[5]));
    ASSERT_EQ (true, list.contains (&n[6]));
    ASSERT_EQ (true, list.contains (&n[7]));
    ASSERT_EQ (false, list.isEmpty ());

    Node duplicates[3];
    cookmem::PtrAVLTree duplicateList;
    std::size_t size = 10;
    duplicateList.add (&duplicates[0], 10);
    duplicateList.add (&duplicates[1], 10);
    duplicateList.add (&duplicates[2], 10);
    ASSERT_EQ (&duplicates[2], duplicateList.remove (size));
    duplicateList.remove (&duplicates[1]);
    ASSERT_EQ (false, duplicateList.contains (&duplicates[1]));
    ASSERT_EQ (true, duplicateList.contains (&duplicates[0]));
    duplicateList.remove (&duplicates[0]);
    ASSERT_EQ (true, duplicateList.isEmpty ());
    return 0;
}

static int
test6 ()
{
    const std::size_t count = 128;
    Node nodes[count];
    bool present[count] = {};
    bool initialized[count] = {};
    std::size_t values[count] = {};
    std::size_t activeCount = 0;
    std::map<std::size_t, std::set<std::size_t> > active;
    cookmem::PtrAVLTree list;
    std::srand (1);

    for (int step = 0; step < 3000; ++step)
    {
        if (activeCount < count && (active.empty () || std::rand () % 2 == 0))
        {
            std::size_t id = static_cast<std::size_t> (std::rand ()) % count;
            while (present[id])
            {
                id = (id + 1) % count;
            }
            std::size_t value = static_cast<std::size_t> (std::rand ()) % 64;
            list.add (&nodes[id], value);
            values[id] = value;
            active[value].insert (id);
            present[id] = true;
            initialized[id] = true;
            ++activeCount;
        }
        else if (std::rand () % 2 == 0)
        {
            std::size_t id = static_cast<std::size_t> (std::rand ()) % count;
            while (!present[id])
            {
                id = (id + 1) % count;
            }
            std::size_t value = values[id];
            list.remove (&nodes[id]);
            active[value].erase (id);
            if (active[value].empty ())
            {
                active.erase (value);
            }
            present[id] = false;
            --activeCount;
        }
        else
        {
            std::size_t requested = static_cast<std::size_t> (std::rand ()) % 70;
            std::map<std::size_t, std::set<std::size_t> >::iterator expected =
                active.lower_bound (requested);
            std::size_t actual = requested;
            Node* removed = static_cast<Node*> (list.remove (actual));
            if (expected == active.end ())
            {
                ASSERT_EQ (nullptr, removed);
            }
            else
            {
                ASSERT_NE (nullptr, removed);
                ASSERT_EQ (expected->first, actual);
                std::size_t id = static_cast<std::size_t> (removed - nodes);
                ASSERT_EQ (1u, expected->second.erase (id));
                present[id] = false;
                --activeCount;
                if (expected->second.empty ())
                {
                    active.erase (expected);
                }
            }
        }

        ASSERT_EQ (active.empty (), list.isEmpty ());
        for (std::size_t id = 0; id < count; ++id)
        {
            if (initialized[id])
            {
                ASSERT_EQ (present[id], list.contains (&nodes[id]));
            }
        }
    }

    return 0;
}

/**
 * canGrowInPlace: a node can grow only up to (not including) the next
 * larger size, and never when it has a list or is in a list.
 */
static int
test7 ()
{
    const int count = 15;
    // insertion order that creates nodes with and without right subtrees
    const int order[count] = { 7, 3, 11, 1, 5, 9, 13, 0, 2, 4, 6, 8, 10, 12, 14 };
    Node nodes[count];
    Node duplicate;
    Node outsider;
    cookmem::PtrAVLTree list;

    // sizes are 100, 200, ..., 1500
    for (int i = 0; i < count; ++i)
    {
        list.add (&nodes[order[i]], (order[i] + 1) * 100);
    }

    for (int i = 0; i < count - 1; ++i)
    {
        const std::size_t nextSize = (i + 2) * 100;
        ASSERT_EQ (true, list.canGrowInPlace (&nodes[i], nextSize - 1));
        ASSERT_EQ (false, list.canGrowInPlace (&nodes[i], nextSize));
    }
    // The largest node can grow to any size.
    ASSERT_EQ (true, list.canGrowInPlace (&nodes[count - 1], 1000000));

    // Nodes with the same size are kept in a list, so neither the tree node
    // nor the list node can grow in place.
    list.add (&duplicate, 300);
    ASSERT_EQ (false, list.canGrowInPlace (&nodes[2], 350));
    ASSERT_EQ (false, list.canGrowInPlace (&duplicate, 350));
    list.remove (&duplicate);
    ASSERT_EQ (true, list.canGrowInPlace (&nodes[2], 350));

    // A node that is not in the tree cannot grow.
    list.add (&outsider, 2000);
    list.remove (&outsider);
    ASSERT_EQ (false, list.canGrowInPlace (&outsider, 2100));

    // The memory pool grows a node by updating the size field of the chunk,
    // which is the size of the node (the second word).  The tree must stay
    // valid afterward.
    nodes[2].dummy[1] = 350;
    for (int i = 0; i < count; ++i)
    {
        ASSERT_EQ (true, list.contains (&nodes[i]));
    }

    std::size_t size = 301;
    ASSERT_EQ (&nodes[2], static_cast<Node*> (list.remove (size)));
    ASSERT_EQ (std::size_t (350), size);

    return 0;
}

/**
 * Get a child of a node in the tree.  The words of the node are: reserved,
 * size, left, right, next and height.
 *
 * @param   index
 *          2 for the left child and 3 for the right child.
 */
static const Node*
getChild (const Node* node, int index)
{
    const Node* child;
    memcpy (&child, &node->dummy[index], sizeof (child));
    return child;
}

/**
 * Get the height of a tree.
 *
 * @param   balanced
 *          set to false if the heights of the two children of a node differ
 *          by more than 1.
 */
static int
getTreeHeight (const Node* node, bool& balanced)
{
    if (node == nullptr)
    {
        return 0;
    }
    int left = getTreeHeight (getChild (node, 2), balanced);
    int right = getTreeHeight (getChild (node, 3), balanced);
    if (left - right > 1 || right - left > 1)
    {
        balanced = false;
    }
    return 1 + (left > right ? left : right);
}

/** Check that a tree that has only the given nodes, without lists, is balanced. */
static bool
isBalanced (const std::set<const Node*>& nodes)
{
    std::set<const Node*> roots (nodes);
    for (const Node* node : nodes)
    {
        roots.erase (getChild (node, 2));
        roots.erase (getChild (node, 3));
    }
    ASSERT_EQ (nodes.empty () ? 0u : 1u, roots.size ());
    bool balanced = true;
    if (!roots.empty ())
    {
        getTreeHeight (*roots.begin (), balanced);
    }
    return balanced;
}

/** The tree stays balanced when nodes are removed. */
static int
test8 ()
{
    // The removed node, 272, is replaced with its only child.
    {
        const std::size_t sizes[] = { 304, 272, 336, 256, 320, 352, 368 };
        Node nodes[7];
        std::set<const Node*> present;
        cookmem::PtrAVLTree tree;
        for (int i = 0; i < 7; ++i)
        {
            tree.add (&nodes[i], sizes[i]);
            present.insert (&nodes[i]);
        }
        ASSERT_EQ (true, isBalanced (present));
        tree.remove (&nodes[1]);
        present.erase (&nodes[1]);
        ASSERT_EQ (true, isBalanced (present));
    }

    // Random additions and removals of nodes with different sizes.
    const int count = 64;
    for (unsigned int seed = 1; seed <= 20; ++seed)
    {
        Node nodes[count];
        std::set<const Node*> present;
        cookmem::PtrAVLTree tree;
        unsigned int random = seed;
        for (int step = 0; step < 1000; ++step)
        {
            random = random * 1103515245u + 12345u;
            Node* node = &nodes[(random >> 16) % count];
            if (present.erase (node) != 0)
            {
                tree.remove (node);
            }
            else
            {
                tree.add (node, static_cast<std::size_t> (node - nodes) + 1);
                present.insert (node);
            }
            ASSERT_EQ (true, isBalanced (present));
        }
    }
    return 0;
}

// Print a size that is negative if it is printed as a signed number.
// CMakeLists.txt checks the output.
static int
test9 ()
{
    Node n[1];
    cookmem::PtrAVLTree tree;
    tree.add (&n[0], ~static_cast<std::size_t> (0));
    tree.printGraph ();
    return 0;
}

/** Set the fields of a tree node (see PtrAVLTree::Node). */
static void
setNode (Node& node, std::size_t size, Node* left, Node* right, int height)
{
    node.dummy[1] = size;
    std::memcpy (&node.dummy[2], &left, sizeof (left));
    std::memcpy (&node.dummy[3], &right, sizeof (right));
    node.dummy[4] = 0;
    node.dummy[5] = 0;
    // The byte after the padding.
    reinterpret_cast<unsigned char*> (&node.dummy[5])[1] = static_cast<unsigned char> (height);
}

/**
 * A tree can be higher than the number of bits of a pointer.  Such a tree has
 * millions of nodes, so this only has the nodes on the longest path, and one
 * node in the place of each subtree next to it, which only needs the height.
 */
static int
test10 ()
{
    const int length = static_cast<int> (sizeof (void*)) * 11;
    Node root;
    Node leftTree;
    Node path[sizeof (void*) * 11];
    Node rightTrees[sizeof (void*) * 11];
    Node node;
    std::size_t size;

    cookmem::PtrAVLTree tree;
    tree.add (&root, 100);
    setNode (root, 100, &leftTree, &path[0], length + 1);
    setNode (leftTree, 50, nullptr, nullptr, length);
    for (int i = 0; i < length; ++i)
    {
        const bool isLeaf = i == length - 1;
        setNode (path[i],
                 static_cast<std::size_t> (1000 - i),
                 isLeaf ? nullptr : &path[i + 1],
                 isLeaf ? nullptr : &rightTrees[i],
                 length - i);
        setNode (rightTrees[i], 2000, nullptr, nullptr, length - i - 1);
    }

    // Add and remove a node at the end of the path.
    tree.add (&node, 200);
    ASSERT_EQ (true, tree.contains (&node));
    tree.remove (&node);
    ASSERT_EQ (true, tree.contains (&path[length - 1]));
    tree.add (&node, 200);
    ASSERT_EQ (&node, tree.remove (size = 101));
    ASSERT_EQ (200u, size);

    // The last node of the path takes the place of the root.
    tree.remove (&root);
    for (int i = 0; i < length; ++i)
    {
        ASSERT_EQ (true, tree.contains (&path[i]));
    }
    ASSERT_EQ (&path[0], getChild (&path[length - 1], 3));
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
        ASSERT_EQ (0, test6 ());
        ASSERT_EQ (0, test7 ());
        ASSERT_EQ (0, test8 ());
        ASSERT_EQ (0, test9 ());
        ASSERT_EQ (0, test10 ());
    }
    catch (const unittest::UnitTestException& ex)
    {
        std::cout << "Assertion failed at " << ex.getFile () << ":" << ex.getLine () << std::endl;
        return 1;
    }
    return 0;
}
