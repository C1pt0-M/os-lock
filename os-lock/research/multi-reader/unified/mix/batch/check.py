#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Read paired 1s windows and independent 400ms accounting probes."""
from collections import defaultdict
from pathlib import Path
from statistics import median
import re
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'adaptive/initial'))
from report import parse, summary, compare

NAMES = ('one', 'two', 'four', 'eight')


def run(root, cpu, stage):
    groups, counts = defaultdict(list), defaultdict(list)
    keys = ('short', 'batch') if stage == 'final' else NAMES
    for version in (keys if stage == 'final' else ('',)):
        boots = []
        for boot in range(4 if version else 3):
            base = root / str(cpu) / version
            path = (base / str(boot) if version else base) / f'run{boot%3}.serial'
            log = path.read_text()
            windows = None if version else [
                (NAMES[(j+row+boot) % 4], 400) for row in range(4) for j in (0, 1, 3, 2)]
            rows = list(parse(path, cpu, boot % 3, stage, windows=windows))
            if 'Hypervisor detected: KVM' not in log:
                raise ValueError(path)
            stats = re.findall(r'\] COHORT,(.*)', log)
            if len(stats) != (0 if version else len(rows)):
                raise ValueError(path)
            for key, _, values, initial, slow in rows:
                groups[version or key].append((values, initial, slow))
                if version:
                    continue
                name, *fields = stats.pop(0).split(',')
                fast, gate, peer, sleep, announce, enrol, *hist = map(int, fields)
                _, ws, total, _, _, _, n = values
                reads = round(n * total * 1000 / ws) - n
                if not (key == name and len(hist) == 8 and min(map(int, fields)) >= 0
                        and sum(hist) == gate and not any(hist[1 << NAMES.index(key):])
                        and sum(i*v for i, v in enumerate(hist)) == peer
                        and fast + gate + peer == reads and sleep <= gate + peer
                        and announce <= n and enrol <= reads):
                    raise ValueError((path, name, fields, n, reads))
                counts[key].append((n, reads, gate, peer, sleep, announce, enrol))
            boots.append(median(x[2][0] for x in rows))
        if version:
            print(cpu, version, 'boot_p99_us', *(round(x/1000, 1) for x in boots))
    for key in keys:
        summary(cpu, key, groups[key])
        if counts[key]:
            n, reads, gate, peer, sleep, announce, enrol = map(sum, zip(*counts[key]))
            print(cpu, key, 'mean_batch', round((peer+gate)/gate, 2),
                  'per_write: gate peer switched announce enrol',
                  *(round(x/n, 3) for x in (gate, peer, sleep, announce, enrol)),
                  'switched_pct_of_slow', round(100*sleep/(gate+peer), 2))
    for other in keys[1:]:
        compare(cpu, groups, keys[0], other)


if __name__ == '__main__':
    if sys.argv[1] not in ('final', 'probe'):
        sys.exit('Usage: check.py final|probe LOG_DIR')
    print('cpu policy p99_us w/s kops/s worst_reader_p99_us max_us over2ms')
    for cpu in (4, 8):
        run(Path(sys.argv[2]), cpu, sys.argv[1])
