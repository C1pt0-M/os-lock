#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Check alternating reader placements on one persistent lock per boot."""
import re
import sys
from pathlib import Path
from statistics import median


def read_boot(path, n):
    def require(ok):
        if not ok:
            raise ValueError(f'{path}: invalid phase or counters')

    text = path.read_text()
    require('smp: Brought up 1 node, 8 CPUs' in text and
            not re.search(r'BUG:|WARNING:|Oops:|Kernel panic|Call Trace:|soft lockup|KASAN:', text))
    require(text.count(f'MIX_PASS order={n}\n') == text.count('GUEST_EXIT=0\n') == 1)
    rows = re.findall(r'\] ((?:MIX|PROBE),.*)', text)
    require(len(rows) == 72)
    for i in range(8):
        wide = (i + n) % 2
        key = 'wide' if wide else 'packed'
        tag, name, seq, placement, *vals = rows.pop(0).split(',')
        require((tag, name, int(seq), int(placement)) == ('PROBE', key, i, wide))
        counts = list(map(int, vals))
        limit, closed, busy, few, skip, cold, warm, won, lost = counts
        require(min(counts) >= 0 and limit == closed + busy + few + skip + cold + warm
                and cold + warm == won + lost)
        tasks = []
        for j in range(8):
            row = rows.pop(0).split(',')
            require(row[:5] == ['MIX', key, '7', '1', str(j)])
            task = list(map(int, row[5:]))
            ops, end, cpu, voluntary, preempt, p50, p99, peak = task
            require(min(task) >= 0 and 0 < ops <= 262144 and
                    end >= 400000000 and p50 <= p99 <= peak <= end)
            tasks.append(task)
        require(limit <= tasks[-1][0])
        yield key, counts, tasks[-1][0]


def report(folder):
    totals = {'packed': [], 'wide': []}
    print('boot phase placement limit closed busy few skip cold warm won lost writes')
    for n in range(3):
        for i, (key, counts, writes) in enumerate(read_boot(folder / f'run{n}.serial', n)):
            print(n, i, key, *counts, writes)
            totals[key].append(counts)
    for key, rows in totals.items():
        skip, cold, warm, won, lost = map(sum, zip(*(r[4:] for r in rows)))
        print(key, 'phases', len(rows), 'skip', skip, 'cold', cold, 'warm', warm,
              'won', won, 'lost', lost, 'median wins', median(r[7] for r in rows),
              'phases with a win', sum(r[7] > 0 for r in rows))


if __name__ == '__main__':
    report(Path(sys.argv[1]))
