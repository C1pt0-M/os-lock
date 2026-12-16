#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Check rotated boots and summarize per-boot metrics, never pool wait percentiles."""
from collections import defaultdict
from pathlib import Path
import re
from statistics import median
import sys

PATHS = ['single', 'mr', 'pair']
DRAIN = dict(queue=(0, 0), short=(16, 0), long=(1024, 0),
             dr16=(256, 16), dr64=(256, 64), dr256=(256, 256))
SCREEN = dict(queue=(0, 256), short=(16, 256), w0=(256, 0), w16=(256, 16),
              both0=(0, 0), both16=(16, 16), open=(256, 257),
              open16=(16, 257), open0=(0, 257), w64=(0, 64))
TUNE = dict(r0=(0, 256), r16=(16, 256), r0w512=(0, 512),
            r16w512=(16, 512), r0w1024=(0, 1024), r16w1024=(16, 1024))


def check(path, order, extra):
    def require(ok, msg):
        if not ok:
            raise ValueError(f'{path}: {msg}')

    text = path.read_text()
    cpus = 8 if path.parent.parent.name == 'eight' else 4
    require(f'smp: Brought up 1 node, {cpus} CPUs' in text, 'wrong CPU count')
    require(not re.search(r'BUG:|WARNING:|Oops:|Kernel panic|Call Trace:|soft lockup|'
                          r'KASAN:|blocked for more than|rcu: INFO:', text), 'kernel warning')
    require(re.findall(r'^GUEST_EXIT=(.*)$', text, re.M) == ['0'] and
            re.findall(r'MIX_PASS order=(.*)', text) == [str(order)], 'incomplete boot')
    records = re.findall(r'\] ((?:MIX|PROBE),.*)', text)
    sequence = [(p, tm) for p in PATHS[order:] + PATHS[:order] for tm in (0, 1)]
    keys = list(extra)
    for p in keys[2*order:] + keys[:2*order]:
        sequence.extend((p, tm) for tm in ((0, 1) if extra == TUNE else (0,)))
    require(len(records) == len(sequence) * (8 + bool(extra)), 'record count')
    for key, tm in sequence:
        counts = []
        if extra:
            tag, name, rb, db, *fields = records.pop(0).split(',')
            counts = list(map(int, fields))
            default = (256, 256 if extra in (SCREEN, TUNE) else 0)
            require((tag, name, int(rb), int(db)) == ('PROBE', key, *extra.get(key, default))
                    and len(counts) == 9 and min(counts) >= 0, 'probe')
            slow, rg, wg, scans, visits, enrol, drain, wait, spin = counts
            require(slow >= rg and scans <= visits and drain <= scans and
                    wait + spin == drain and (key != 'single' or not any(counts)), 'counters')
        rows = []
        for i in range(8):
            tag, name, nr, mode, worker, *fields = records.pop(0).split(',')
            require((tag, name, int(nr), int(mode), int(worker)) ==
                    ('MIX', key, 7, tm, i), 'worker order')
            row = list(map(int, fields))
            n, end, cpu, nv, ni, p50, p99, top = row
            require(min(row) >= 0 and 0 < n <= 262144 and 0 < end and p50 <= p99 <= top <= end
                    and (end >= 400000000 if tm else n == 5000), 'sample')
            rows.append(row)
        ops = sum(r[0] for r in rows)
        elapsed = max(r[1] for r in rows)
        writer = rows[-1]
        if counts:
            require(slow <= ops - writer[0] and wg <= writer[0], 'gate count')
        yield (key, tm), [ops * 1e6 / elapsed, writer[0] * 1e9 / elapsed,
                          sum(r[2] for r in rows) / ops / 1000,
                          sum(r[3] for r in rows) * 1000 / ops,
                          writer[6] / 1000, max(r[6] for r in rows[:-1]) / 1000,
                          writer[0], min(r[0] for r in rows[:-1]),
                          min(r[1] for r in rows[:-1]) * 100 / elapsed,
                          writer[1] * 100 / elapsed, *counts]


def summarize(directory):
    extra = {'diag': DRAIN, 'screen': SCREEN, 'tune': TUNE}.get(directory.name, {})
    grouped = defaultdict(list)
    files = sorted(directory.glob('*.serial'))
    if [p.name for p in files] != [f'run{i}.serial' for i in range(3)]:
        raise ValueError(f'{directory}: expected exactly three boots')
    for order, path in enumerate(files):
        for case, values in check(path, order, extra):
            grouped[case].append(values)
    print(directory.name, 'PASS 3 boots, median of each column')
    print('path mode kops/s w/s cpu_us/op voluntary/1k wP99_us worstRP99_us wOps minROps '
          'firstR% Wfinish% kops/s(0,1,2)' +
          (' slow rGate wGate scan visit enrol drain wait spin' if extra else ''))
    for key in PATHS + list(extra):
        for tm in ([0] if key in extra and extra != TUNE else [0, 1]):
            values = grouped[key, tm]
            med = list(map(median, zip(*values)))
            print(key, 'window' if tm else 'fixed', *(f'{x:.1f}' for x in med[:6]),
                  *med[6:8], *(f'{x:.1f}' for x in med[8:10]),
                  ','.join(f'{v[0]:.1f}' for v in values), *med[10:])


if __name__ == '__main__':
    if len(sys.argv) < 2:
        sys.exit('Usage: check.py LOG_DIRECTORY ...')
    for item in sys.argv[1:]:
        summarize(Path(item))
