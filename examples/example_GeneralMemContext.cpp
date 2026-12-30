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
#include <cookmem_mt.h>

#include <iostream>
#include <mutex>
#include <thread>
#include <vector>

int
main (int argc, const char* argv[])
{
    (void) argc;
    (void) argv;
    // One context for all threads.
    cookmem::SimpleGeneralMemContext<> context;
    std::mutex mutex;
    std::vector<int*> numbers;

    std::vector<std::thread> workers;
    for (int i = 0; i < 4; ++i)
    {
        workers.emplace_back ([&, i]
        {
            // Most of these calls only use the cache of the thread.
            for (int k = 0; k < 10000; ++k)
            {
                context.deallocate (context.allocate (100));
            }
            int* number = context.create<int> (i * i);
            std::lock_guard<std::mutex> lock (mutex);
            numbers.push_back (number);
        });
    }
    for (std::thread& worker : workers)
    {
        worker.join ();
    }

    // Any thread can free the memory, also after the thread that allocated it
    // exited.
    int sum = 0;
    for (int* number : numbers)
    {
        sum += *number;
        context.destroy (number);
    }
    std::cout << "sum: " << sum << std::endl;

    // Return the free memory to the system.
    context.releaseEmptySegments ();
    std::cout << "footprint: " << context.getFootprint () << std::endl;
    return sum == 14 && context.getFootprint () == 0 ? 0 : 1;
}
