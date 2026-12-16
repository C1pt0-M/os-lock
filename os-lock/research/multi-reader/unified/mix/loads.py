#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Check the paired-only control using the original suite 3."""
from itertools import product
from pathlib import Path
import re
from statistics import median
import sys


def sample(path):
    text = path.read_text()

    def require(condition):
        if not condition:
            raise ValueError(path)

    require(not re.search(r'BUG:|WARNING:|Oops:|Kernel panic|Call Trace:|soft lockup|,FAIL', text))
    require(text.count('GUEST_EXIT=0\n') == text.count('RLP_SUITE,3,PASS\n') == 1)
    require('smp: Brought up 1 node, 4 CPUs' in text)
    mixes = (8, 7, 4, 0)
    rows = re.findall(r'\] RLP_WORK,(.*)', text)
    require(len(rows) == 32)
    for row, (nr, i) in zip(rows, product(mixes, range(8))):
        kind, readers, idx, cpu, ops, _, _, bad = map(int, row.split(','))
        require((kind, readers, idx, cpu, ops, bad) == (2, nr, i, i % 4, 5000, 0))
    rows = re.findall(r'\] RLP_LOAD,(.*)', text)
    require(len(rows) == 4)
    results = []
    for nr, row in zip(mixes, rows):
        kind, pressure, readers, ns, ops, cpu, peak, bad = map(int, row.split(','))
        require((kind, pressure, readers, ops, bad) == (2, 0, nr, 40000, 0) and ns > 0)
        results.append((ops * 1e6 / ns, cpu / ops / 1000))
    return results


if __name__ == '__main__':
    if len(sys.argv) not in (2, 3) or sys.argv[2:] not in ([], ['--adaptive'], ['--admission']):
        sys.exit('Usage: loads.py LOG_DIR [--adaptive|--admission]')
    logs = Path(sys.argv[1])
    versions = {
        '': ('base', 'short', 'candidate'),
        '--adaptive': ('short', 'spread', 'feedback'),
        '--admission': ('short', 'initial-a128', 'admit-passes'),
    }[sys.argv[2] if len(sys.argv) == 3 else '']
    print('path mix median_kops/s median_cpu_us/op kops/s(0,1,2)')
    for version in versions:
        boots = [sample(logs / f'{version}{n}.serial') for n in range(3)]
        for name, values in zip(('8R', '7R1W', '4R4W', '8W'), zip(*boots)):
            rates, cpu = zip(*values)
            print(version, name, f'{median(rates):.1f}', f'{median(cpu):.1f}',
                  ','.join(f'{x:.1f}' for x in rates))
