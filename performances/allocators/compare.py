#!/usr/bin/env python3
#
# Copyright (c) 2026 Heng Yuan
#
# Licensed under the Apache License, Version 2.0 (the "License");
# you may not use this file except in compliance with the License.
# You may obtain a copy of the License at
#
#     http://www.apache.org/licenses/LICENSE-2.0
#
# Unless required by applicable law or agreed to in writing, software
# distributed under the License is distributed on an "AS IS" BASIS,
# WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
# See the License for the specific language governing permissions and
# limitations under the License.
#
"""Compare CookMem with the allocators installed on this computer (Linux or macOS).

Usage: compare.py <build directory> <result directory> [rounds] [ms] [allocators]
       compare.py --build <build directory>
       compare.py --report <result directory>
       compare.py --data <result directory> <data file> <name of the computer>

--build compiles bench.cpp.  The allocators in the build directory
(libmimalloc.so and libnedmalloc.so, or .dylib on macOS) are used too.  The first form then measures: it writes raw.csv as it goes, and
report.md at the end.  Every round runs all combinations once, in random order, each
in a new process.  The allocators are names with commas between them, and all by
default.

--data writes the results as JavaScript for performances/performance_threads.html,
which loads performances/allocators_linux.js and performances/allocators_macos.js.
It works on any system.
"""
import collections, csv, glob, json, math, os, platform, random, re, statistics, subprocess, sys, time

HERE = os.path.dirname(os.path.abspath(__file__))
MAC = sys.platform == 'darwin'
THREADS = [1, 2, 4, 6, 12, 24] if MAC else [1, 2, 4, 8, 16, 24, 48]
MANY = 12 if MAC else 16
SYSTEM = 'macos' if MAC else 'glibc'
EXT = '.dylib' if MAC else '.so'
WORKLOADS = collections.OrderedDict([
    ('small', '1000 live blocks per thread, 8-512 B, random replacement'),
    ('mixed', '1000 live blocks per thread, 16 B-32 KB'),
    ('large', '16 live blocks per thread, 64 KB-2 MB'),
    ('lifo64', '100 blocks of 64 B, freed in reverse'),
    ('fifo', '1024 live blocks per thread, 16 B-2 KB, oldest freed first'),
    ('realloc', '16 blocks grown in turn from 32 B to 46 KB, half more each time (per reallocation)'),
    ('discard', 'build 10,000 blocks, drop them all (a context per thread uses `releaseAll ()`)'),
    ('exchange', 'blocks swapped at random between all threads'),
    ('prodcons', 'pairs: one thread allocates, the other frees'),
    ('table', 'one global hash table: 50% lookup, 25% insert, 25% remove'),
    ('handover', 'short-lived threads that take over the blocks of the last one'),
])
OWN = ('own', 'cached')     # a context per thread, so no memory for other threads
CROSS = ('exchange', 'prodcons', 'table', 'handover')
LATENCY = [(w, t) for w in ('small', 'exchange', 'table') for t in (1, MANY)]
PRELOADS = [('jemalloc', 'libjemalloc' + EXT + '*'), ('tcmalloc', 'libtcmalloc_minimal' + EXT + '*'),
            ('mimalloc', 'libmimalloc' + EXT + '*')]


ORDER = ['general', 'own', 'cached', 'locked', 'dlmalloc', 'nedmalloc', 'glibc', 'macos', 'jemalloc', 'tcmalloc', 'mimalloc']


def allocators(d):
    r = collections.OrderedDict((x, (x, '')) for x in ('general', 'own', 'cached', 'locked', 'dlmalloc'))
    if os.path.exists(d + '/libnedmalloc' + EXT):
        r['nedmalloc'] = ('nedmalloc=' + os.path.realpath(d + '/libnedmalloc' + EXT), '')
    r[SYSTEM] = ('malloc', '')
    for name, pattern in PRELOADS:
        found = glob.glob(d + '/' + pattern) or sorted(glob.glob('/usr/lib/*/' + pattern) + glob.glob('/usr/local/lib/' + pattern) +
                                                              glob.glob('/opt/homebrew/lib/' + pattern))
        if found:
            r[name] = ('malloc', os.path.realpath(found[0]))
    return r


def build(d):
    os.makedirs(d, exist_ok=True)
    root = os.path.join(HERE, '..', '..')
    subprocess.check_call(['gcc', '-O2', '-w', '-DUSE_LOCKS=1', '-DUSE_DL_PREFIX', '-c',
                           os.path.join(root, 'performances', 'dlmalloc.c'), '-o', d + '/dlmalloc.o'])
    subprocess.check_call(['g++', '-std=c++11', '-O2', '-DNDEBUG', '-Wall', '-faligned-new', '-I' + os.path.join(root, 'include'),
                           os.path.join(HERE, 'bench.cpp'), d + '/dlmalloc.o', '-pthread'] + ([] if MAC else ['-ldl']) + ['-o', d + '/bench'])


def one(exe, alloc, w, t, ms, latency=False):
    # Another allocator that is preloaded here must not get into the results.
    env = dict((k, v) for k, v in os.environ.items() if k not in ('LD_PRELOAD', 'DYLD_INSERT_LIBRARIES'))
    if alloc[1]:
        env['DYLD_INSERT_LIBRARIES' if MAC else 'LD_PRELOAD'] = alloc[1]
    try:
        p = subprocess.run([exe, alloc[0], w, str(t), str(ms)] + (['latency'] if latency else []),
                           env=env, stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=120)
        if p.returncode or p.stderr:
            return ['FAILED %d %s' % (p.returncode, p.stderr.decode()[:80].replace('\n', ' '))]
        return p.stdout.decode().split()
    except subprocess.TimeoutExpired:
        return ['FAILED timeout']


def measure(exe, out, rounds, ms, only):
    os.makedirs(out, exist_ok=True)
    A = allocators(os.path.dirname(exe))
    if only:
        A = collections.OrderedDict((a, A[a]) for a in only.split(','))
    jobs = []
    for w in WORKLOADS:
        for t in THREADS:
            if w == 'prodcons' and t % 2:
                continue
            jobs += [('speed', w, t, a) for a in A if not (a in OWN and w in CROSS)]
    jobs += [('latency', w, t, a) for w, t in LATENCY for a in A if not (a in OWN and w in CROSS)]
    jobs += [('memory', 'memory', t, a) for t in (1, MANY) for a in A]
    with open(out + '/info.txt', 'w') as f:
        if MAC:
            cpu = subprocess.check_output(['sysctl', '-n', 'machdep.cpu.brand_string']).decode().strip()
        else:
            cpu = [l.split(':')[1].strip() for l in open('/proc/cpuinfo') if l.startswith('model name')][0]
        print('Processor: %s, %d hardware threads  ' % (cpu, os.cpu_count()), file=f)
        print('System: %s, %s  ' % (platform.platform(), ' '.join(platform.libc_ver())), file=f)
        print('Compiler: ' + subprocess.check_output(['g++', '--version']).decode().split('\n')[0] + '  ', file=f)
        for a, x in A.items():
            if x[1] or '=' in x[0]:
                print('%s: %s  ' % (a, x[1] or x[0].split('=')[1]), file=f)
        print('%d rounds of %d ms, started %s  ' % (rounds, ms, time.strftime('%Y-%m-%d %H:%M')), file=f)
    with open(out + '/raw.csv', 'w', newline='') as f:
        c = csv.writer(f)
        for r in range(rounds):
            random.Random(r).shuffle(jobs)
            print('round %d of %d, %s, load %s' % (r + 1, rounds, time.strftime('%H:%M:%S'), os.getloadavg()), flush=True)
            for kind, w, t, a in jobs:
                c.writerow([r, kind, w, t, a] + one(exe, A[a], w, t, ms, kind == 'latency'))
                f.flush()


def load(out):
    d = collections.defaultdict(list)
    failed = []
    for row in csv.reader(open(out + '/raw.csv')):
        r, kind, w, t, a = row[:5]
        if row[5].startswith('FAILED'):
            failed.append(row)
            continue
        d[kind, w, int(t), a].append([float(x) for x in row[5:]])
    return d, failed


def settings(d, out):
    """The allocator of the system, the numbers of threads, and the larger one for latency and memory."""
    system = 'macos' if 'System: macOS' in open(out + '/info.txt').read() else 'glibc'
    return system, sorted(set(k[2] for k in d if k[0] == 'speed')), max([k[2] for k in d if k[0] == 'memory'] or [1])


def spread(values):
    """Whether the middle half of the values spreads over more than 20%."""
    v = sorted(values)
    return len(v) >= 4 and (v[-1 - len(v) // 4] - v[len(v) // 4]) > 0.2 * statistics.median(v)


def data(out, file, name):
    d, failed = load(out)
    system, threads, many = settings(d, out)
    A = [a for a in ORDER if any(k[3] == a for k in d)]
    med = lambda k, i: round(statistics.median(x[i] for x in d[k]), 3) if d.get(k) else None
    rounds, _, ms = [l for l in open(out + '/info.txt') if ' rounds of ' in l][0].split(' ms')[0].partition(' rounds of ')
    # The chart does not handle gaps or failed runs, other than those of prodcons with one thread and of a context per thread.
    missing = [(kind, w, t, a) for a in A + [system]
               for kind, w, t in [('speed', w, t) for w in WORKLOADS for t in threads] +
               [('latency', w, t) for w, _ in LATENCY for t in (1, many)] + [('memory', 'memory', t) for t in (1, many)]
               if len(d.get((kind, w, t, a), [])) != int(rounds) and not (w == 'prodcons' and t % 2) and not (a in OWN and w in CROSS)]
    if failed or missing or many == 1:
        sys.exit('The results are not complete: %s' % (failed[:5] or missing[:5] or 'only one thread'))
    info = dict(l.strip().split(': ', 1) for l in open(out + '/info.txt') if ': ' in l)
    result = collections.OrderedDict([
        ('name', name), ('processor', info['Processor']), ('compiler', info['Compiler']),
        ('date', open(out + '/info.txt').read().split('started ')[1][:10]), ('rounds', int(rounds)), ('ms', int(ms)),
        ('system', system), ('threads', threads), ('allocators', A), ('workloads', []), ('latency', []), ('memory', [])])
    for w, text in WORKLOADS.items():
        keys = lambda a: [('speed', w, t, a) for t in threads]
        result['workloads'].append(collections.OrderedDict([
            ('name', w), ('description', text),
            ('speed', collections.OrderedDict((a, [med(k, 0) for k in keys(a)]) for a in A)),
            ('varies', collections.OrderedDict((a, [int(spread(x[0] for x in d.get(k, []))) for k in keys(a)]) for a in A))]))
    for w in ('small', 'exchange', 'table'):
        for t in (1, many):
            result['latency'].append(collections.OrderedDict([
                ('workload', w), ('threads', t),
                ('ns', collections.OrderedDict((a, [med(('latency', w, t, a), 3 + i) for i in range(8)]) for a in A
                                               if d.get(('latency', w, t, a))))]))
    for t in (1, many):
        result['memory'].append(collections.OrderedDict([
            ('threads', t), ('mb', collections.OrderedDict((a, [med(('memory', 'memory', t, a), 3 + i) for i in range(3)]) for a in A))]))
    with open(file, 'w', newline='\n') as f:
        f.write('// Generated by performances/allocators/compare.py.  Do not edit.\n')
        f.write('(window.COOKMEM_ALLOCATORS = window.COOKMEM_ALLOCATORS || []).push(')
        # One line for each list of numbers.
        text = json.dumps(result, indent=1)
        text = re.sub(r'\[\s*((?:[-\d.]+|null)(?:,\s*(?:[-\d.]+|null))*)\s*\]', lambda m: '[' + re.sub(r'\s+', ' ', m.group(1)) + ']', text)
        f.write(text + ');\n')


def report(out):
    d, failed = load(out)
    # The results can be from another system.
    system, threads, many = settings(d, out)
    A = [a for a in ORDER if any(k[3] == a for k in d)]
    med = lambda k, i: statistics.median(x[i] for x in d[k]) if d.get(k) else None
    o = ['# CookMem compared with other allocators', '', open(out + '/info.txt').read(), '']

    def table(head, rows):
        o.extend(['| ' + ' | '.join(head) + ' |', '|' + '|'.join(['---:'] * len(head)) + '|'])
        o.extend('| ' + ' | '.join(r) + ' |' for r in rows)
        o.append('')

    def fmt(x):
        return '-' if x is None else '%.0f' % x if x >= 100 else '%.1f' % x if x >= 10 else '%.2f' % x

    o += ['## Overall', '', 'Geometric mean of the speed over all workloads that an allocator can run, relative to ' + system + ' (1.00).',
          '`own` and `cached` cannot run the workloads that share memory, so their numbers cover fewer workloads.', '']
    rows = []
    for t in threads:
        row = [str(t)]
        for a in A:
            q = [med(('speed', w, t, a), 0) / med(('speed', w, t, system), 0) for w in WORKLOADS
                 if med(('speed', w, t, a), 0) and med(('speed', w, t, system), 0)]
            row.append('%.2f' % math.exp(sum(map(math.log, q)) / len(q)) if q else '-')
        rows.append(row)
    table(['Threads'] + A, rows)
    o += ['## Speed', '', 'Median million operations per second.  An operation is one allocation with its deallocation, unless noted.',
          'A `~` marks results where the middle half of the rounds spreads over more than 20%.', '']
    for w, text in WORKLOADS.items():
        o += ['### ' + w, '', text, '']
        rows = []
        for t in threads:
            if not any(d.get(('speed', w, t, a)) for a in A):
                continue
            row = [str(t)]
            for a in A:
                k = ('speed', w, t, a)
                x = fmt(med(k, 0))
                if spread(y[0] for y in d.get(k, [])):
                    x += '~'
                row.append(x)
            rows.append(row)
        table(['Threads'] + A, rows)
    o += ['## Latency', '', 'Nanoseconds, sampled on one in 16 calls, ' + ('in steps of 42 ns, which is the clock.' if system == 'macos' else 'including about 20 ns for the clock.'), '']
    for w, t in [(w, t if t == 1 else many) for w, t in LATENCY]:
        o += ['### %s, %d thread%s' % (w, t, '' if t == 1 else 's'), '']
        table([''] + A, [[n] + [fmt(med(('latency', w, t, a), 3 + i)) for a in A] for i, n in
              enumerate(['allocate 50%', '99%', '99.9%', '99.99%', 'free 50%', '99%', '99.9%', '99.99%'])])
    o += ['## Memory', '', '10,000 live blocks of 16 B-32 KB per thread after 1,000,000 replacements per thread. Overhead is resident memory against requested bytes.', '']
    for t in (1, many):
        k = lambda a: ('memory', 'memory', t, a)
        o += ['%d thread%s, %s MB requested:' % (t, '' if t == 1 else 's', fmt(med(k(A[0]), 3))), '']
        table([''] + A, [['in use, MB'] + [fmt(med(k(a), 4)) for a in A],
                         ['overhead'] + ['-' if not d.get(k(a)) else '%.0f%%' % (100 * med(k(a), 4) / med(k(a), 3) - 100) for a in A],
                         ['after freeing all, MB'] + [fmt(med(k(a), 5)) for a in A]])
    o += ['## Failed runs', '', '%d' % len(failed) if failed else 'None.', ''] + ['- ' + ','.join(x) for x in failed[:20]]
    open(out + '/report.md', 'w').write('\n'.join(o) + '\n')
    print('%d measurements, %d failed' % (sum(map(len, d.values())), len(failed)))


if __name__ == '__main__':
    if sys.argv[1] == '--build':
        build(sys.argv[2])
    elif sys.argv[1] == '--report':
        report(sys.argv[2])
    elif sys.argv[1] == '--data':
        data(*sys.argv[2:5])
    else:
        measure(sys.argv[1] + '/bench', sys.argv[2], int(sys.argv[3]) if len(sys.argv) > 3 else 9,
                int(sys.argv[4]) if len(sys.argv) > 4 else 400,
                sys.argv[5] if len(sys.argv) > 5 else None)
        report(sys.argv[2])
