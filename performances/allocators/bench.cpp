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
/*
 * Compare CookMem with other allocators, in one process per measurement.
 *
 * Usage: bench <allocator> <workload> <threads> [milliseconds] [latency]
 *
 *   allocator   general   one GeneralMemContext for all threads
 *               own       a SimpleMemContext per thread
 *               cached    a CachedMemContext per thread
 *               locked    one SimpleMemContext behind one std::mutex
 *               dlmalloc  dlmalloc.c with its locks turned on
 *               nedmalloc=<library>  nedmalloc, from a shared library
 *               malloc    whatever malloc is; LD_PRELOAD (or DYLD_INSERT_LIBRARIES
 *                         on macOS) selects others
 *
 * Prints one line: million operations per second, peak RSS in MB, page
 * faults, then for "latency" the percentiles in ns, and for the workload
 * "memory" the requested MB, the RSS while they are in use and the RSS after
 * everything was freed.
 */
#include <cookmem_mt.h>

#include <dlfcn.h>
#include <sys/resource.h>
#ifdef __APPLE__
#include <mach/mach.h>
#endif
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

extern "C"
{
void* dlmalloc (size_t);
void dlfree (void*);
void* dlrealloc (void*, size_t);
}

typedef std::chrono::steady_clock Clock;

struct Malloc
{
    enum { CROSS_THREAD = 1 };
    void* allocate (size_t n) { return malloc (n); }
    void deallocate (void* p) { free (p); }
    void* reallocate (void* p, size_t n) { return realloc (p, n); }
};

struct DlMalloc
{
    enum { CROSS_THREAD = 1 };
    void* allocate (size_t n) { return dlmalloc (n); }
    void deallocate (void* p) { dlfree (p); }
    void* reallocate (void* p, size_t n) { return dlrealloc (p, n); }
};

// nedmalloc's own functions, since its names for replacing malloc are not
// reliable on Linux.
struct NedMalloc
{
    enum { CROSS_THREAD = 1 };
    static std::string s_library;
    void* (*m) (size_t);
    void (*f) (void*);
    void* (*r) (void*, size_t);
    void (*end) (void*);

    NedMalloc ()
    {
        void* lib = dlopen (s_library.c_str (), RTLD_NOW | RTLD_LOCAL);
        if (!lib) { fprintf (stderr, "%s\n", dlerror ()); abort (); }
        load (lib, "nedmalloc", m);
        load (lib, "nedfree", f);
        load (lib, "nedrealloc", r);
        load (lib, "neddisablethreadcache", end);
    }
    template<class F> static void load (void* lib, const char* name, F& fn)
    {
        void* p = dlsym (lib, name);
        if (!p) { fprintf (stderr, "%s not found\n", name); abort (); }
        memcpy (&fn, &p, sizeof (p));
    }
    void* allocate (size_t n) { return m (n); }
    void deallocate (void* p) { f (p); }
    void* reallocate (void* p, size_t n) { return r (p, n); }
};
std::string NedMalloc::s_library;

// nedmalloc only frees the cache of a thread that asks for it before it ends.
template<class A> void endThread (A&) {}
void endThread (NedMalloc& a) { a.end (nullptr); }

struct General
{
    enum { CROSS_THREAD = 1 };
    cookmem::SimpleGeneralMemContext<> c;
    void* allocate (size_t n) { return c.allocate (n); }
    void deallocate (void* p) { c.deallocate (p); }
    void* reallocate (void* p, size_t n) { return c.reallocate (p, n); }
};

struct Locked
{
    enum { CROSS_THREAD = 1 };
    std::mutex m;
    cookmem::SimpleMemContext<> c;
    void* allocate (size_t n) { std::lock_guard<std::mutex> l (m); return c.allocate (n); }
    void deallocate (void* p) { std::lock_guard<std::mutex> l (m); c.deallocate (p); }
    void* reallocate (void* p, size_t n) { std::lock_guard<std::mutex> l (m); return c.reallocate (p, n); }
};

template<class Context> struct Own
{
    enum { CROSS_THREAD = 0 };
    static Context& c ()
    {
        static thread_local Context context;
        return context;
    }
    void* allocate (size_t n) { return c ().allocate (n); }
    void deallocate (void* p) { c ().deallocate (p); }
    void* reallocate (void* p, size_t n) { return c ().reallocate (p, n); }
};

// "discard": a context can drop everything at once, others free each block.
template<class A> void discard (A& a, std::vector<void*>& v) { for (void* p : v) a.deallocate (p); }
template<class C> void discard (Own<C>&, std::vector<void*>&) { Own<C>::c ().releaseAll (); }

struct Random
{
    unsigned r;
    explicit Random (unsigned seed) : r (seed * 2654435761u + 12345u) { if (!r) r = 1; }
    unsigned next () { r ^= r << 13; r ^= r >> 17; r ^= r << 5; return r; }
    unsigned below (unsigned n) { return (unsigned) (((unsigned long long) next () * n) >> 32); }
};

// Sizes spread evenly over the powers of two, so that small ones are common.
struct Sizes
{
    std::vector<unsigned> v;
    Sizes (double lo, double hi) : v (4096)
    {
        for (size_t i = 0; i < v.size (); ++i)
            v[i] = (unsigned) (lo * std::pow (hi / lo, (i + 0.5) / v.size ()));
    }
    unsigned pick (Random& r) const { return v[r.next () >> 20]; }
};

enum Phase { WAIT, WARM, MEASURE, STOP };
std::atomic<int> g_phase (WAIT);
std::atomic<int> g_ready (0);
bool g_latency = false;

struct alignas (128) Result
{
    double rate;
    std::vector<unsigned> allocNs, freeNs;
    Result () : rate (0) {}
};

struct alignas (128) Mailbox
{
    std::atomic<void**> q;
    Mailbox () : q (nullptr) {}
};

void waitForStart ()
{
    ++g_ready;
    while (g_phase.load () == WAIT)
        std::this_thread::yield ();
}

// Repeat a batch until told to stop.  Each thread uses its own clock, so slow
// batches do not distort the rate.
template<class F> void
measure (Result& res, F batch)
{
    waitForStart ();
    double ops = 0;
    bool started = false;
    Clock::time_point begin;
    for (;;)
    {
        int p = g_phase.load (std::memory_order_relaxed);
        if (!started && p >= MEASURE)
        {
            started = true;
            begin = Clock::now ();
            ops = 0;
            res.allocNs.clear ();
            res.freeNs.clear ();
        }
        else if (p == STOP)
            break;
        ops += batch ();
    }
    res.rate = ops / std::chrono::duration<double> (Clock::now () - begin).count ();
}

unsigned nsSince (Clock::time_point t)
{
    return (unsigned) std::chrono::duration_cast<std::chrono::nanoseconds> (Clock::now () - t).count ();
}

template<class A> struct Timed
{
    A& a;
    Result& res;
    unsigned allocs, frees;
    Timed (A& a_, Result& r) : a (a_), res (r), allocs (0), frees (0) {}
    void* allocate (size_t size)
    {
        void* p;
        if (g_latency && ++allocs % 16 == 0)
        {
            Clock::time_point t = Clock::now ();
            p = a.allocate (size);
            res.allocNs.push_back (nsSince (t));
        }
        else
            p = a.allocate (size);
        if (!p) { fprintf (stderr, "out of memory\n"); abort (); }
        *(volatile char*) p = 1;
        return p;
    }
    void deallocate (void* p)
    {
        if (g_latency && ++frees % 16 == 0)
        {
            Clock::time_point t = Clock::now ();
            a.deallocate (p);
            res.freeNs.push_back (nsSince (t));
        }
        else
            a.deallocate (p);
    }
};

template<class A> void
churn (Timed<A>& a, Random& r, const Sizes& sizes, std::vector<void*>& live, int n)
{
    for (int i = 0; i < n; ++i)
    {
        void*& p = live[r.below ((unsigned) live.size ())];
        if (p) a.deallocate (p);
        p = a.allocate (sizes.pick (r));
    }
}

struct Node { Node* next; unsigned key; char* value; };
struct alignas (128) Shard
{
    std::mutex m;
    Node* buckets[64];
    Shard () { memset (buckets, 0, sizeof (buckets)); }
};

double rssMB ()
{
#ifdef __APPLE__
    // Freed pages can stay resident until the system needs them, and are not
    // part of this number.
    task_vm_info_data_t info;
    mach_msg_type_number_t count = TASK_VM_INFO_COUNT;
    if (task_info (mach_task_self (), TASK_VM_INFO, (task_info_t) &info, &count) != KERN_SUCCESS) abort ();
    return info.phys_footprint / 1048576.0;
#else
    long total = 0, resident = 0;
    FILE* f = fopen ("/proc/self/statm", "r");
    if (!f || fscanf (f, "%ld %ld", &total, &resident) != 2) abort ();
    fclose (f);
    return resident * (double) sysconf (_SC_PAGESIZE) / 1048576;
#endif
}

template<class A> int
run (const std::string& w, int T, int ms)
{
    static A a;
    static const Sizes small (8, 512), mixed (16, 32768), large (65536, 2097152), window (16, 2048);
    std::vector<std::atomic<void*>> slots (4096);
    for (auto& x : slots) x = nullptr;
    std::unique_ptr<Mailbox[]> mail (new Mailbox[T]);
    std::unique_ptr<Shard[]> shards (new Shard[256]);
    std::unique_ptr<Result[]> res (new Result[T]);
    static void* END;
    const bool cross = w == "exchange" || w == "prodcons" || w == "table" || w == "handover";
    if (cross && !A::CROSS_THREAD) return 2;
    if (w == "prodcons" && T % 2) return 2;

    if (w == "memory")
    {
        // A fixed amount of work: how much memory do the live blocks need?
        std::atomic<long long> bytes (0);
        std::atomic<int> done (0), go (0);
        double before = rssMB ();
        std::vector<std::thread> v;
        for (int t = 0; t < T; ++t)
            v.emplace_back ([&, t]
            {
                Random r (t + 1);
                std::vector<std::pair<char*, unsigned>> live (10000);
                for (int i = 0; i < 1000000; ++i)
                {
                    auto& x = live[r.below (10000)];
                    if (x.first) a.deallocate (x.first);
                    x.second = mixed.pick (r);
                    x.first = (char*) a.allocate (x.second);
                    if (!x.first) abort ();
                    for (unsigned k = 0; k < x.second; k += 4096) x.first[k] = 1;
                    x.first[x.second - 1] = 1;
                }
                long long sum = 0;
                for (auto& x : live) sum += x.second;
                bytes += sum;
                ++done;
                while (!go) std::this_thread::yield ();
                for (auto& x : live) if (x.first) a.deallocate (x.first);
                ++done;
                while (go != 2) std::this_thread::yield ();
            });
        while (done < T) std::this_thread::yield ();
        double inUse = rssMB () - before;
        go = 1;
        while (done < 2 * T) std::this_thread::yield ();
        double after = rssMB () - before;
        go = 2;
        for (auto& x : v) x.join ();
        printf ("0 0 0 %.1f %.1f %.1f\n", bytes / 1048576.0, inUse, after);
        return 0;
    }

    std::vector<std::thread> v;
    for (int t = 0; t < T; ++t)
        v.emplace_back ([&, t]
        {
            Random r (t + 1);
            Timed<A> ta (a, res[t]);
            if (w == "small" || w == "mixed" || w == "large")
            {
                const Sizes& s = w == "small" ? small : w == "mixed" ? mixed : large;
                const int n = w == "large" ? 4 : 100;
                std::vector<void*> live (w == "large" ? 16 : 1000);
                measure (res[t], [&] { churn (ta, r, s, live, n); return n; });
                for (void* p : live) if (p) a.deallocate (p);
            }
            else if (w == "lifo64")
            {
                void* p[100];
                measure (res[t], [&]
                {
                    for (int i = 0; i < 100; ++i) p[i] = ta.allocate (64);
                    for (int i = 100; i-- > 0;) ta.deallocate (p[i]);
                    return 100;
                });
            }
            else if (w == "fifo")
            {
                std::vector<void*> live (1024);
                unsigned pos = 0;
                measure (res[t], [&]
                {
                    for (int i = 0; i < 100; ++i)
                    {
                        void*& p = live[pos++ % 1024];
                        if (p) ta.deallocate (p);
                        p = ta.allocate (window.pick (r));
                    }
                    return 100;
                });
                for (void* p : live) if (p) a.deallocate (p);
            }
            else if (w == "realloc")
            {
                // 16 blocks grow in turn, by half each time, up to 64 KB
                measure (res[t], [&]
                {
                    char* p[16] = {};
                    int n = 0;
                    for (size_t size = 32; size < 65536; size += size / 2)
                        for (int i = 0; i < 16; ++i, ++n)
                        {
                            p[i] = (char*) (p[i] ? a.reallocate (p[i], size) : a.allocate (size));
                            if (!p[i]) abort ();
                            p[i][size - 1] = 1;
                        }
                    for (int i = 0; i < 16; ++i) a.deallocate (p[i]);
                    return n;
                });
            }
            else if (w == "discard")
            {
                std::vector<void*> all (10000);
                measure (res[t], [&]
                {
                    for (auto& p : all) p = ta.allocate (small.pick (r));
                    discard (a, all);
                    return (int) all.size ();
                });
            }
            else if (w == "exchange")
            {
                measure (res[t], [&]
                {
                    for (int i = 0; i < 100; ++i)
                    {
                        void* p = slots[r.below (4096)].exchange (ta.allocate (small.pick (r)));
                        if (p) ta.deallocate (p);
                    }
                    return 100;
                });
            }
            else if (w == "prodcons")
            {
                const int B = 100;
                std::atomic<void**>& q = mail[t / 2].q;
                if (t % 2 == 0)
                {
                    measure (res[t], [&]
                    {
                        void** b = (void**) a.allocate (B * sizeof (void*));
                        if (!b) abort ();
                        for (int i = 0; i < B; ++i) b[i] = ta.allocate (small.pick (r));
                        while (q.load (std::memory_order_acquire)) std::this_thread::yield ();
                        q.store (b, std::memory_order_release);
                        return B + 1;
                    });
                    while (q.load ()) std::this_thread::yield ();
                    q.store (&END);
                }
                else
                {
                    waitForStart ();
                    for (;;)
                    {
                        void** b;
                        while (!(b = q.load (std::memory_order_acquire))) std::this_thread::yield ();
                        if (b == &END) break;
                        q.store (nullptr, std::memory_order_release);
                        for (int i = 0; i < B; ++i) a.deallocate (b[i]);
                        a.deallocate (b);
                    }
                }
            }
            else if (w == "table")
            {
                // A global hash table: half lookups, a quarter each of
                // inserts (or replaced values) and removals.
                measure (res[t], [&]
                {
                    for (int i = 0; i < 100; ++i)
                    {
                        unsigned key = r.below (65536), op = r.next () >> 30;
                        Shard& s = shards[key % 256];
                        std::lock_guard<std::mutex> l (s.m);
                        Node** n = &s.buckets[key / 256 % 64];
                        while (*n && (*n)->key != key) n = &(*n)->next;
                        if (op == 0)
                        {
                            char* value = (char*) ta.allocate (small.pick (r));
                            if (*n)
                                ta.deallocate ((*n)->value);
                            else
                            {
                                *n = (Node*) ta.allocate (sizeof (Node));
                                (*n)->next = nullptr;
                                (*n)->key = key;
                            }
                            (*n)->value = value;
                        }
                        else if (op == 1 && *n)
                        {
                            Node* old = *n;
                            *n = old->next;
                            ta.deallocate (old->value);
                            ta.deallocate (old);
                        }
                        else if (*n)
                            *(volatile char*) (*n)->value;
                    }
                    return 100;
                });
            }
            else if (w == "handover")
            {
                // Like the Larson benchmark: short-lived threads, each of
                // which takes over the blocks of the one before.
                std::vector<void*> live (1000);
                measure (res[t], [&]
                {
                    std::thread ([&] { churn (ta, r, small, live, 5000); endThread (a); }).join ();
                    return 5000;
                });
                for (void* p : live) if (p) a.deallocate (p);
            }
            else
            {
                fprintf (stderr, "unknown workload\n");
                abort ();
            }
        });
    while (g_ready.load () < T) std::this_thread::yield ();
    g_phase = WARM;
    std::this_thread::sleep_for (std::chrono::milliseconds (ms / 4));
    g_phase = MEASURE;
    std::this_thread::sleep_for (std::chrono::milliseconds (ms));
    g_phase = STOP;
    for (auto& x : v) x.join ();
    for (auto& x : slots) if (x) a.deallocate (x);
    for (int i = 0; i < 256; ++i)
        for (Node* n : shards[i].buckets)
            while (n) { Node* next = n->next; a.deallocate (n->value); a.deallocate (n); n = next; }

    double rate = 0;
    for (int t = 0; t < T; ++t) rate += res[t].rate;
    rusage u;
    getrusage (RUSAGE_SELF, &u);
#ifdef __APPLE__
    u.ru_maxrss /= 1024;     // bytes
#endif
    printf ("%.3f %.1f %ld", rate / 1e6, u.ru_maxrss / 1024.0, u.ru_minflt);
    if (g_latency)
        for (int k = 0; k < 2; ++k)
        {
            std::vector<unsigned> all;
            for (int t = 0; t < T; ++t)
            {
                std::vector<unsigned>& x = k ? res[t].freeNs : res[t].allocNs;
                all.insert (all.end (), x.begin (), x.end ());
            }
            std::sort (all.begin (), all.end ());
            for (double q : {0.5, 0.99, 0.999, 0.9999})
                printf (" %u", all.empty () ? 0 : all[(size_t) (q * (all.size () - 1))]);
        }
    printf ("\n");
    return 0;
}

int
main (int argc, char** argv)
{
    if (argc < 4) return 1;
    std::string a = argv[1], w = argv[2];
    int T = atoi (argv[3]), ms = argc > 4 ? atoi (argv[4]) : 400;
    g_latency = argc > 5;
    if (a.compare (0, 10, "nedmalloc=") == 0)
    {
        NedMalloc::s_library = a.substr (10);
        return run<NedMalloc> (w, T, ms);
    }
    return a == "general" ? run<General> (w, T, ms) : a == "own" ? run<Own<cookmem::SimpleMemContext<>>> (w, T, ms)
         : a == "cached" ? run<Own<cookmem::CachedMemContext<>>> (w, T, ms)
         : a == "locked" ? run<Locked> (w, T, ms) : a == "dlmalloc" ? run<DlMalloc> (w, T, ms)
         : a == "malloc" ? run<Malloc> (w, T, ms) : 1;
}
