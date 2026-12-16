#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Check per-window MR admissions, then compare like-for-like 7R1W windows."""
import re
import sys
from collections import defaultdict
from pathlib import Path
from statistics import median

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'initial'))
from report import parse, summary, compare

NAMES = ('a128', 'p2', 'p8', 'p32')
PROBE = (*NAMES[:3], 'a256')
IMAGES = ('short', 'spread', 'initial-a128', 'admit-passes')


def schedule(stage, boot):
    keys = PROBE if stage == 'probe' else NAMES
    for row in range(2 if stage == 'probe' else 8):
        for idx in (0, 1, 3, 2):
            yield keys[(idx + row + boot) % 4], (1000 if stage == 'probe'
                                                 or (row // 4 + boot) % 2 else 400)


def counters(path, rows):
    data = re.findall(r'\] (ADMIT|OVER2|MIX),(.*)', path.read_text())
    if len(data) != 10 * len(rows):
        raise ValueError(path)
    for i, (key, _, result, *_) in enumerate(rows):
        tag, text = data[10*i]
        name, *counts = text.split(',')
        values = list(map(int, counts))
        before, polling, passed, gate, busy, spent, announcements, drain = values
        reads = sum(int(r.split(',')[4]) for _, r in data[10*i+2:10*i+9])
        limit = int(key[1:]) if key.startswith('p') else 0
        writes = result[-1]
        if not (tag == 'ADMIT' and key == name and min(values) >= 0
                and before + polling + passed + gate + busy == reads
                and passed <= spent <= announcements * limit
                and announcements <= writes and drain <= reads):
            raise ValueError(f'{path} {key} inconsistent accounting')
        yield key, [reads, writes, *values]


def main(stage, root):
    if stage not in ('probe', 'matrix', 'final'):
        raise ValueError(stage)
    if stage == 'probe':
        print('cpu key reads writes open polling passed gate_free gate_busy spent '
              'announce enroll reads/write polls/write passed/announce gate_pct gate/write busy/write enroll/write')
    else:
        print('cpu key p99_us writes/s kops/s worst_reader_p99_us max_us over2ms')
    for cpu in (4, 8):
        if stage == 'final':
            for image in IMAGES:
                group, boots = [], []
                for n in range(4):
                    p = root / str(cpu) / image / str(n) / f'run{n%3}.serial'
                    rows = list(parse(p, cpu, n % 3, 'final'))
                    group.extend(row[2:] for row in rows)
                    boots.append(median(r[2][0] for r in rows))
                summary(cpu, image, group)
                print('boot_p99_us', *(round(v/1000, 1) for v in boots))
            continue
        groups = defaultdict(list)
        for n in range(3):
            p = root / str(cpu) / f'run{n}.serial'
            rows = list(parse(p, cpu, n, stage, windows=schedule(stage, n)))
            if stage == 'probe':
                for key, values in counters(p, rows):
                    groups[key].append(values)
            else:
                for key, ms, *row in rows:
                    groups[f'{key}_{ms}'].append(row)
        if stage == 'probe':
            for key in PROBE:
                totals = [sum(x) for x in zip(*groups[key])]
                reads, writes, _, poll, passed, gate, busy, _, announce, enrolled = totals
                print(cpu, key, *totals, round(reads/writes, 2), round(poll/writes, 2),
                      round(passed/announce, 2) if announce else 'n/a',
                      round(100*(gate+busy)/reads, 2), round((gate+busy)/writes, 2),
                      round(busy/writes, 2), round(enrolled/writes, 3))
        else:
            for ms in (400, 1000):
                for key in NAMES:
                    label = f'{key}_{ms}'
                    summary(cpu, label, groups[label])
                for key in NAMES[1:]:
                    compare(cpu, groups, f'a128_{ms}', f'{key}_{ms}')


if __name__ == '__main__':
    main(sys.argv[1], Path(sys.argv[2]))
