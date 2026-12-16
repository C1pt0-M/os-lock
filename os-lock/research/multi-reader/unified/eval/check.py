#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Check actual paired-lock runs separately from the unmodified RC1 matrix."""
from collections import Counter
from itertools import product
from pathlib import Path
import re
from statistics import median
import sys


def require(condition, label):
    if not condition:
        raise ValueError(label)


def parse(path):
    data = path.read_text()
    require(not re.search(r'BUG:|WARNING:|Oops:|Kernel panic|general protection fault|'
                          r'Call Trace:|,FAIL\b|soft lockup|hung_task:', data), path.name)
    lines = [re.sub(r'^\[\s*\d+\.\d+\]\s*', '', line) for line in data.splitlines()]
    for item in ('GUEST_EXIT=0', 'B3_EVAL_DONE', 'FOUR_PASS rounds=12'):
        require(lines.count(item) == 1, item)

    def exact(tag, keys):
        rows = [line.split(',')[1:] for line in lines if line.startswith(tag + ',')]
        keys = list(keys)
        width = len(keys[0])
        require(Counter(tuple(row[:width]) for row in rows) ==
                Counter(tuple(map(str, key)) for key in keys), tag + ' coverage')
        return rows

    backends = ['single', 'mr', 'pair', 'front']
    four = exact('FOUR', product(range(12), backends, range(2)))
    for r, lock, m, count, wait, elapsed, ahead in four:
        require(count == ('0' if lock == 'single' else '4') and
                int(wait) >= int(elapsed) > 0 and ahead in ('0', '1') and
                (m == '0' or int(ahead) == int(lock == 'single')), 'four-reader PI')
    runs = [s for s in lines if s.startswith('B3_RUN ')]
    order = [2, 2, 2, 2]
    for base in range(3):
        seq = [(base+j) % 3 for j in range(3)]
        expected = [f'B3_RUN suite={s} kind={k} pair=64 task=7040'
                    for s, k in zip([1, 8, 9, 7, 4, 4, 4, 3, 3, 3], order + seq + seq)]
        if runs == expected:
            break
    else:
        raise ValueError('unexpected backend, order or layout')
    require(lines.count('RLP_CONFIG,1,1,1,sizes=8/40/40,file=256,inode=568,mm=1008') == 10,
            'compiled sizes')
    suites = [s for s in lines if s.startswith('RLP_SUITE,')]
    require(suites == [f'RLP_SUITE,{s},PASS' for s in (1, 8, 9, 7, 4, 4, 4, 3, 3, 3)],
            'suite completion')
    for tag, n, root in [('RLP_CHAIN', 6, '120/49/120'),
                         ('RLP_CHAIN_CANCEL', 2, '120/98/49/98/120'),
                         ('RLP_CHAIN_MULTI_CANCEL', 2, '120/115/115/105/98/49/49/98/115/120')]:
        for row in exact(tag, product(range(n), range(2))):
            require(row[2] == 'root=' + root and row[-1] == 'PASS', tag)
    cases = {'1r1w': (1, 1), '4r4w': (4, 4), '8r1w': (8, 1), '1r8w': (1, 8),
             '8r8w': (8, 8), 'writers': (0, 8), 'long_readers': (8, 1),
             'mixed_try': (8, 8), 'migration': (4, 4)}
    for case, nr, nw, ns, bad in exact('RLP_R2_CASE', [(x, *c) for x, c in cases.items()]):
        require(bad == '0' and int(ns) >= 2000000000, case)
    workers = exact('RLP_R2_WORK', [(x, i, int(i >= nr)) for x, (nr, nw) in cases.items()
                                    for i in range(nr + nw)])
    for row in workers:
        require(len(row) == 10 and int(row[3]) > 0 and row[-1] == '0', 'worker ' + row[0])
    for case, column, roles in [('mixed_try', 5, '01'), ('mixed_try', 6, '01'),
                                ('migration', 7, '01'), ('long_readers', 8, '0')]:
        for role in roles:
            require(sum(int(row[column]) for row in workers
                        if row[0] == case and row[2] == role) > 0, case + ' coverage')
    groups = [(0, 0), (0, 1), (1, 0), (1, 1), (2, 1), (3, 0)]
    inv = exact('RLP_INV', [(k, g, w, m, r) for k, (g, w), m, r in
                            product(range(3), groups, range(2), range(6))])
    for row in inv:
        k, g = row[:2]
        require(len(row) == 13 and row[10] == row[12] == '120' and int(row[5]) > 0,
                'inversion restoration')
        if g != '1':
            high = (g == '0' and k != '0') or (g == '2' and k == '2')
            require(row[11] == ('49' if high else '120'), 'same-CPU priority')
    warm = exact('RLP_PAIR', product(range(3), range(1, 32), range(2)))
    for k, r, write, iters, ns in warm:
        require(iters == '100000' and int(ns) > 0, 'warm path')
    mixes = (8, 7, 4, 0)
    loads = exact('RLP_LOAD', product(range(3), [0], mixes))
    for k, pressure, nr, ns, total, cpu, peak, bad in loads:
        require(bad == '0' and total == '40000' and int(ns) > 0, 'load')
    for row in exact('RLP_WORK', product(range(3), mixes, range(8))):
        require(row[4] == '5000' and row[-1] == '0', 'incomplete load')
    print(path.name, 'PASS, order', seq, '96 four-reader, 20 chains, 9 stress, 216 inversion, 12 loads')
    return four, inv, warm, loads, base


def report(paths):
    rows = [parse(p) for p in paths]
    if len(rows) == 3:
        require(sorted(run[4] for run in rows) == [0, 1, 2], 'missing rotated order')
    four, inv, warm, loads = [[r for run in rows for r in run[i]] for i in range(4)]
    print('Four readers, median writer wait in ms (M off, M on)')
    for lock in ('single', 'mr', 'pair', 'front'):
        print(lock, *[round(median(int(r[4]) for r in four if r[1:3] == [lock, m])/1e6, 3)
                      for m in '01'])
    print('Median ns per uncontended read and write, then kops/s for 8R, 7R1W, 4R4W, 8W')
    for k, name in enumerate(('native', 'single', 'pair')):
        print(name, *[round(median(int(r[4]) for r in warm if r[0] == str(k) and r[2] == w)/1e5, 1)
                      for w in '01'],
              *[round(median(int(r[4])*1e6/int(r[3]) for r in loads
                             if r[0] == str(k) and r[2] == nr), 1) for nr in '8740'])
    print('Single reader, M on, median writer wait in ms (single, pair)',
          *[round(median(int(r[6]) for r in inv if r[:4] == [k, '2', '1', '1'])/1e6, 3)
            for k in '12'])


if __name__ == '__main__':
    require(len(sys.argv) > 1, 'usage: check.py LOG ...')
    report([Path(s) for s in sys.argv[1:]])
