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
#include <cookmem.h>
#include <cookmem/sharedcontext.h>

#include <atomic>
#include <cstddef>
#include <iostream>
#include <thread>
#include <vector>

struct Result
{
    int     value;
    Result* next;

    Result (int v)
    : value (v),
      next (nullptr)
    {
    }
};

int
main (int argc, const char* argv[])
{
    (void) argc;
    (void) argv;
    // One context for all threads.
    cookmem::SimpleSharedMemContext<> context;
    std::atomic<Result*> results (nullptr);

    std::vector<std::thread> workers;
    for (int i = 0; i < 4; ++i)
    {
        workers.emplace_back ([&context, &results, i]
        {
            void* buffer = context.allocate (1000);
            Result* result = context.create<Result> (i * i);
            context.deallocate (buffer);

            // Hand the result over to the main thread.
            result->next = results.load ();
            while (!results.compare_exchange_weak (result->next, result))
            {
            }
        });
    }
    for (std::thread& worker : workers)
    {
        worker.join ();
    }

    // Any thread can free the memory, also after the thread that allocated it
    // exited.
    int sum = 0;
    for (Result* result = results.load (); result != nullptr; )
    {
        Result* next = result->next;
        sum += result->value;
        context.destroy (result);
        result = next;
    }
    std::cout << "sum: " << sum << std::endl;

    // Release what is left.  No other thread may use the context during this call.
    context.releaseAll ();
    std::cout << "footprint: " << context.getFootprint () << std::endl;
    return sum == 14 ? 0 : 1;
}
