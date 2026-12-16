#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""One writer in each one-second window. Never pool window percentiles."""
from collections import defaultdict
from pathlib import Path
from statistics import median
import re
import sys

POLICIES = ('short', 'spread', 'wide', 'cap')
WINDOWS = ('one', 'two', 'three')


def read(path, cpu, order, probe=False, paired=False):
    def require(ok):
        if not ok:
            raise ValueError(f'{path}: failed validation')

    text = path.read_text()
    require(not re.search(r'BUG:|WARNING:|Oops:|Kernel panic|Call Trace:|soft lockup|KASAN:', text))
    require(f'smp: Brought up 1 node, {cpu} CPUs' in text)
    require(re.findall(r'^GUEST_EXIT=(.*)$', text, re.M) == ['0'] and
            re.findall(r'MIX_PASS order=(.*)', text) == [str(order)])
    keys = POLICIES[order:] + POLICIES[:order] if probe else WINDOWS
    if paired:
        keys = [f"{('spread', 'wide')[(i + order + j) % 2]}{i}"
                for i in range(12) for j in (0, 1)]
    records = [s.split(',') for s in re.findall(
        r'\] ((?:MIX|OVER2|SLOWEST|STAGES|HINT),.*)', text)]
    for seq, key in enumerate(keys):
        duration = 400000000 if paired and seq < 16 else 10**9
        hints = {}
        detail = []
        if probe:
            while records[0][:2] == ['SLOWEST', key]:
                detail.append(list(map(int, records.pop(0)[2:])))
            stage = records.pop(0)
            require(stage[:2] == ['STAGES', key])
            extra, cut, queued, threshold = map(int, stage[2:])
            while records[0][:2] == ['HINT', key]:
                bits, tries, wins = map(int, records.pop(0)[2:])
                require(2 <= bits <= cpu and bits not in hints and 0 <= wins <= tries)
                require(key != 'wide' or bits >= 4)
                hints[bits] = (tries, wins)
            require(extra == sum(t for t, w in hints.values()) and 0 <= cut <= extra and
                    (key == 'cap' or not cut) and (key != 'short' or not extra))
        over = records.pop(0)
        require(over[:2] == ['OVER2', key])
        writes, bad = map(int, over[2:])
        tasks = []
        for i in range(8):
            r = records.pop(0)
            require(r[:5] == ['MIX', key, '7', '1', str(i)])
            row = list(map(int, r[5:]))
            n, end, usage, nv, ni, mid, p99, peak = row
            require(min(row) >= 0 and 0 < n <= 262144 and end >= duration and
                    mid <= p99 <= peak <= end)
            tasks.append(row)
        writer = tasks[-1]
        require(writes == writer[0] and 0 <= bad <= writes and
                (bad > 0) == (writer[7] > 2000000) and
                (bad > writes // 100) == (writer[6] > 2000000))
        if probe:
            require(0 <= queued <= writes and extra <= writes and threshold == writer[6])
            require(len(detail) >= 1 + writes // 100 and max(v[0] for v in detail) == writer[7])
            for wait, initial, spin, queue, bits, won in detail:
                require(wait >= threshold and initial + spin + queue <= wait and
                        (not bits or bits in hints) and won in (0, 1))
        elapsed = max(r[1] for r in tasks)
        vals = [writer[6] / 1000, writer[5] / 1000, writes * 1e9 / elapsed,
                sum(r[0] for r in tasks) * 1e6 / elapsed,
                max(r[6] for r in tasks[:7]) / 1000, writer[7] / 1000, bad, writes]
        yield key, vals, hints, detail, cut if probe else 0
    require(not records)


def diagnostic(root):
    for cpu in (4, 8):
        groups = defaultdict(list)
        for n in range(3):
            for key, *vals in read(root / str(cpu) / f'run{n}.serial', cpu, n, True):
                groups[key].append(vals)
        print('cpu policy median_P99_us cut tail_n mean_wait_us initial_us extra_us '
              'gate_us other_us hints:win/try')
        for key in POLICIES:
            vals, hints, detail, cuts = zip(*groups[key])
            tail = sum(detail, [])
            stages = [sum(col) / len(tail) / 1000 for col in list(zip(*tail))[:4]]
            stages.append(stages[0] - sum(stages[1:]))
            print(cpu, key, round(median(v[0] for v in vals), 1), sum(cuts), len(tail),
                  *(round(x, 1) for x in stages),
                  *(f'{bit}:{sum(h[bit][1] for h in hints if bit in h)}/'
                    f'{sum(h[bit][0] for h in hints if bit in h)}'
                    for bit in sorted(set().union(*hints))))


def report(root):
    for cpu in (4, 8):
        print('cpu policy p99_us p50_us writes/s kops/s worst_reader_p99_us max_us '
              'over2ms/writes percent boot_median_p99_us')
        for key in POLICIES:
            rows, boots = [], []
            for n in range(4):
                order = n % 3
                path = root / str(cpu) / str(n) / key / f'run{order}.serial'
                data = [v for _, v, *_ in read(path, cpu, order)]
                rows.extend(data)
                boots.append(median(v[0] for v in data))
            bad, total = sum(v[6] for v in rows), sum(v[7] for v in rows)
            print(cpu, key, *(f'{median(col):.1f}' for col in list(zip(*rows))[:5]),
                  f'{max(v[5] for v in rows):.1f}', f'{bad}/{total}', f'{100*bad/total:.3f}',
                  ','.join(f'{x:.1f}' for x in boots))


def matched(root):
    by_length = defaultdict(list)
    print('boot pair ms first A_p99_us wide_p99_us A_w/s wide_w/s A_kops/s wide_kops/s')
    for n in range(3):
        data = list(read(root / f'run{n}.serial', 4, n, paired=True))
        for i in range(12):
            left, right = data[2*i:2*i+2]
            length = 400 if i < 8 else 1000
            a, w = sorted((left, right), key=lambda p: p[0])
            by_length[length].append((a[1], w[1]))
            print(n, i, length, left[0], *(f'{v[1][k]:.1f}' for k in (0, 2, 3)
                                           for v in (a, w)))
    for length, pairs in by_length.items():
        delta = [w[0] - a[0] for a, w in pairs]
        print(length, 'ms lower wide P99', sum(d < 0 for d in delta), '/', len(pairs),
              'median paired delta us', round(median(delta), 1))
        for name, values in zip(('spread', 'wide'), zip(*pairs)):
            bad = sum(r[6] for r in values)
            total = sum(r[7] for r in values)
            print(name, 'p99_us writes/s kops/s worst_reader_p99_us',
                  *(f'{median(r[k] for r in values):.1f}' for k in (0, 2, 3, 4)),
                  'over2ms', f'{bad}/{total}', f'{100*bad/total:.3f}%')


if __name__ == '__main__':
    reports = {'probe': diagnostic, 'final': report, 'matched': matched}
    if len(sys.argv) != 3 or sys.argv[1] not in reports:
        sys.exit('Usage: report.py probe|final|matched LOG_DIR')
    reports[sys.argv[1]](Path(sys.argv[2]))
