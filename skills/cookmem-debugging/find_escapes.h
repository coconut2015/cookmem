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
#ifndef COOKMEM_FIND_ESCAPES_H
#define COOKMEM_FIND_ESCAPES_H

#include <cookmem.h>

#include <cstddef>
#include <cstdint>
#include <cstring>

/**
 * Find the memory of one context that still points into another context, for
 * debugging.  Call it just before the inner context is released:
 *
 *     findEscapes (parent, child,
 *                  [] (void* holder, std::size_t offset, void* target)
 *     {
 *         std::fprintf (stderr, "%p + %zu -> %p\n", holder, offset, target);
 *     });
 *     child.releaseAll ();
 *
 * It looks at every pointer-sized and pointer-aligned word of each allocation
 * in outer, and reports the words that are an address in the segments of
 * inner, or in the inner context object itself.  The latter are mostly
 * allocators that are bound to the inner context.
 *
 * - It does not see pointers in globals, on the stack, in the global heap, or
 *   in other contexts, and no pointers that are not aligned, as in packed
 *   structs.  Call it once for each context that outlives inner.
 * - A report can be a false alarm: an old value in unused memory, such as the
 *   spare capacity of a vector, or a number that looks like an address.
 *   Valgrind and MemorySanitizer can complain about reading such memory.
 * - It has to run before inner is released.  Afterwards inner no longer knows
 *   which memory was its own.
 *
 * @param   outer
 *          the context that is kept.
 * @param   inner
 *          the context that is about to be released.  Pass the type that the
 *          program uses, not a base class.
 * @param   report
 *          called as report (holder, offset, target) for each word found.
 *          holder is the allocation in outer, offset is the position of the
 *          word in bytes, and target is its value.  It must not allocate from
 *          or free memory of outer.
 * @return  the number of words found.
 */
template<class Outer, class Inner, class Report>
std::size_t
findEscapes (Outer& outer, Inner& inner, Report report)
{
    std::size_t count = 0;
    const std::uintptr_t begin = reinterpret_cast<std::uintptr_t> (&inner);
    const std::uintptr_t end = begin + sizeof (Inner);

    outer.forEachAllocation ([&] (void* holder, std::size_t size)
    {
        for (std::size_t offset = 0; offset + sizeof (void*) <= size; offset += sizeof (void*))
        {
            std::uintptr_t address;
            std::memcpy (&address, static_cast<char*> (holder) + offset, sizeof (address));
            void* target = reinterpret_cast<void*> (address);
            if ((address >= begin && address < end) ||
                inner.contains (static_cast<typename Inner::pointer> (target)))
            {
                report (holder, offset, target);
                ++count;
            }
        }
    });
    return count;
}

#endif  // COOKMEM_FIND_ESCAPES_H
