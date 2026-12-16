#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Validate counters and worker progress before comparing policies."""
import re
import sys
from collections import defaultdict
from pathlib import Path
from statistics import median

MODES = ['short', 'local', 'spread', 'both', 'shared']


def parse(path, cpu, order):
    def require(condition):
        if not condition:
            raise ValueError(path)

    text = path.read_text()
    require(not re.search('BUG:|WARNING:|Oops:|Call Trace:|panic -|soft lockup|KASAN:', text))
    require(text.count('GUEST_EXIT=0\n') == text.count(f'MIX_PASS order={order}\n') == 1)
    require(f'smp: Brought up 1 node, {cpu} CPUs' in text)
    rows = re.findall(r'\] ((?:MIX|PROBE),.*)', text)
    require(len(rows) == 90)
    for i in range(5):
        mode = (i + 2 * order) % 5
        key = MODES[mode]
        for timed in (0, 1):
            tag, name, index, unused, *raw = rows.pop(0).split(',')
            require((tag, name, int(index), int(unused)) == ('PROBE', key, mode, 0))
            counts = list(map(int, raw))
            slow, skip, hit, closed, busy, few, extra, budget, won = counts
            require(min(counts) >= 0 and won <= extra and
                    hit == closed + busy + few + extra and
                    16 * extra <= budget <= 128 * extra and budget % 16 == 0)
            require((mode >= 2 or not hit) and (mode in (1, 3) or not skip)
                    and (mode != 4 or not busy))
            tasks = []
            for j in range(8):
                fields = rows.pop(0).split(',')
                require(fields[:5] == ['MIX', key, '7', str(timed), str(j)])
                values = list(map(int, fields[5:]))
                ops, finish, usage, nv, ni, p50, p99, peak = values
                require(min(values) >= 0 and 0 < ops <= 262144 and
                        p50 <= p99 <= peak <= finish and finish > 0 and
                        (finish >= 400000000 if timed else ops == 5000))
                tasks.append(values)
            n = sum(x[0] for x in tasks)
            w = tasks[-1]
            require(hit <= w[0] and skip <= slow <= n - w[0])
            yield (key, timed), [n * 1e6 / max(x[1] for x in tasks), w[0],
                                 w[6] / 1000, sum(x[2] for x in tasks) / n / 1000], counts


def report(folder):
    for cpu in (4, 8):
        data = defaultdict(list)
        for order in range(3):
            for case, metrics, counts in parse(folder / str(cpu) / f'run{order}.serial', cpu, order):
                data[case].append((metrics, counts))
        print('cpu policy mode kops/s writes writerP99_us cpu_us/op | summed counters: '
              'rSlow skipped limit closed busy few extra budget won')
        for key in MODES:
            for timed in (0, 1):
                stats, counters = zip(*data[key, timed])
                print(cpu, key, 'window' if timed else 'fixed',
                      *(f'{median(xs):.1f}' for xs in zip(*stats)), '|',
                      *map(sum, zip(*counters)))


if __name__ == '__main__':
    report(Path(sys.argv[1]))
