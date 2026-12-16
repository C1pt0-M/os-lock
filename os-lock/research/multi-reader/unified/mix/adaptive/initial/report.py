#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Validate each guest before computing window medians and paired changes."""
import re
import sys
from collections import defaultdict
from pathlib import Path
from statistics import mean, median

PAIRED = ('short', 'spread', 'a128', 'local')
FINE = ('spread', 'a160', 'a192', 'a224')
NAMES = ('short', 'w0', 'w16', 'w64', 'spread', 'a16')


def schedule(stage, boot):
    if stage == 'trace':
        return [('short' if (i + boot) % 2 == 0 else 'spread', 1000)
                for i in range(6)]
    if stage == 'screen':
        return [(NAMES[(j + 2 * boot + row) % 6], 1000) for row in (0, 1)
                for j in (0, 1, 5, 2, 4, 3)]
    if stage in ('paired', 'fine'):
        names = PAIRED if stage == 'paired' else FINE
        return [(names[(j + row + boot) % 4], 1000 if (row // 4 + boot) % 2 else 400)
                for row in range(8) for j in (0, 1, 3, 2)]
    if stage == 'final':
        return [(key, 1000) for key in ('one', 'two', 'three')]
    raise ValueError(stage)


def parse(path, cpu, boot, stage, *, windows=None):
    def check(ok):
        if not ok:
            raise ValueError(f'invalid {stage} log {path}')

    log = path.read_text()
    check(not re.search(r'BUG:|WARNING:|Oops:|Kernel panic|Call Trace:|soft lockup|KASAN:|blocked for more than|rcu: INFO:', log))
    check(f'smp: Brought up 1 node, {cpu} CPUs' in log)
    check(re.findall(r'^GUEST_EXIT=(.*)$', log, re.M) == ['0'])
    check(re.findall(r'MIX_PASS order=(.*)', log) == [str(boot)])
    lines = [x.split(',') for x in re.findall(r'\] ((?:SLOW|INITIAL|MIX|OVER2),.*)', log)]
    if windows is None:
        windows = schedule(stage, boot)
    for key, ms in windows:
        def row(tag):
            check(lines and lines[0][:2] == [tag, key])
            values = list(map(int, lines.pop(0)[2:]))
            check(min(values) >= 0)
            return values

        slow, initial = [], []
        if stage == 'trace':
            while lines and lines[0][0] == 'SLOW':
                slow.append(row('SLOW'))
            initial = row('INITIAL')
        count, bad = row('OVER2')
        tasks = []
        for idx in range(8):
            nr, timed, tid, n, end, usage, nv, ni, p50, p99, peak = row('MIX')
            check((nr, timed, tid) == (7, 1, idx) and 0 < n <= 262144)
            check(end >= ms * 10**6 and p50 <= p99 <= peak <= end)
            tasks.append((n, end, p99))
        check(count == n and bad <= n and (bad > 0) == (peak > 2000000)
              and (bad > n // 100) == (p99 > 2000000))
        if initial:
            entered, full, early, h16, h64, h128, h256, wall, off, switches = initial
            check(entered == full + early + h16 + h64 + h128 + h256 <= n)
            check(off <= wall <= end and switches <= nv + ni)
            check(1 + n // 100 <= len(slow) <= n and max(x[0] for x in slow) == peak)
            for wait, loop, away, sw, tries, hit, seen in slow:
                check(p99 <= wait <= peak and away <= loop <= wait and bool(sw) == bool(away))
                check(tries <= 256 and hit <= seen <= 1 and (tries or not hit))
                check(seen or not (loop or tries))
            check(sum(x[6] for x in slow) <= entered and
                  sum(x[5] for x in slow) <= h16 + h64 + h128 + h256)
            check(sum(x[4] == 256 and not x[5] for x in slow) <= full)
            check(all(sum(x[i] for x in slow) <= initial[i+6] for i in (1, 2, 3)))
        elapsed = max(x[1] for x in tasks)
        yield key, ms, (p99, n * 1e9 / elapsed, sum(x[0] for x in tasks) * 1e6 / elapsed,
                        max(x[2] for x in tasks[:7]), peak, bad, n), initial, slow
    check(not lines)


def diagnosis(cpu, key, rows):
    counts = [sum(col) for col in zip(*(x[1] for x in rows))]
    slow = [t for x in rows for t in x[2]]
    wait, wall, off = [mean(x[k] for x in slow) / 1000 for k in range(3)]
    print(cpu, key, 'writes entered full early wins1-16 17-64 65-128 129-256',
          sum(x[0][6] for x in rows), *counts[:7])
    print('loop total_us away_us switches', round(counts[7]/1000, 1),
          round(counts[8]/1000, 1), counts[9])
    print('tail switched_and_won', sum(bool(x[3]) and x[5] for x in slow))
    print('tail n entered switched full mean_us loop_us off_us residual_us',
          len(slow), sum(x[6] for x in slow), sum(bool(x[3]) for x in slow),
          sum(x[4] == 256 and not x[5] for x in slow),
          *(round(v, 1) for v in (wait, wall, off, wall - off)))


def summary(cpu, key, rows):
    p99, writes, total, reader, peak, bad, n = zip(*(x[0] for x in rows))
    print(cpu, key, *(round(x, 1) for x in (median(p99) / 1000, median(writes),
          median(total), median(reader) / 1000, max(peak) / 1000)),
          f'{sum(bad)}/{sum(n)}', f'{100 * sum(bad) / sum(n):.2f}%')



def compare(cpu, groups, ref, other):
    old = [x[0] for x in groups[ref]]
    new = [x[0] for x in groups[other]]
    if not old or len(old) != len(new):
        raise ValueError('unmatched windows')
    delta = [y[0] - x[0] for x, y in zip(old, new)]
    print(cpu, other, 'vs', ref, 'lower_p99', sum(x < 0 for x in delta), '/',
          len(delta), 'median_delta_us', round(median(delta) / 1000, 1),
          'throughput_change_pct',
          round(median((y[2]/x[2] - 1) * 100 for x, y in zip(old, new)), 1))


def report(stage, root):
    if stage not in ('trace', 'screen', 'paired', 'fine', 'final'):
        raise ValueError(stage)
    if stage != 'trace':
        print('cpu policy p99_us w/s kops/s worst_reader_p99_us max_us over2ms')
    for cpu in (4, 8):
        groups = defaultdict(list)
        if stage == 'final':
            for image, key in [('short', 'short'), ('spread', 'spread'),
                               ('initial-a128', 'a128'), ('initial-candidate', 'local')]:
                boots = []
                for boot in range(4):
                    path = root / str(cpu) / image / str(boot) / f'run{boot % 3}.serial'
                    rows = list(parse(path, cpu, boot % 3, stage))
                    groups[key].extend(row[2:] for row in rows)
                    boots.append(median(x[2][0] for x in rows))
                summary(cpu, key, groups[key])
                print('boot_p99_us', *(round(x / 1000, 1) for x in boots))
            continue
        for boot in range(3):
            path = root / str(cpu) / f'run{boot}.serial'
            for key, ms, result, initial, slow in parse(path, cpu, boot, stage):
                if stage in ('paired', 'fine'):
                    key = f'{key}_{ms}'
                groups[key].append((result, initial, slow))
        if stage in ('paired', 'fine'):
            for ms in (400, 1000):
                for key in (PAIRED if stage == 'paired' else FINE):
                    label = f'{key}_{ms}'
                    summary(cpu, label, groups[label])
                for label in (PAIRED[2:] if stage == 'paired' else FINE[1:]):
                    compare(cpu, groups, f'spread_{ms}', f'{label}_{ms}')
                if stage == 'paired':
                    compare(cpu, groups, f'short_{ms}', f'local_{ms}')
            continue
        for key in NAMES:
            if key in groups:
                (diagnosis if stage == 'trace' else summary)(cpu, key, groups[key])


if __name__ == '__main__':
    report(sys.argv[1], Path(sys.argv[2]))
