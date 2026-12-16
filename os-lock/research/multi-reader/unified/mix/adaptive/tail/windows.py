#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Reconstruct the 96 observed windows and the four within-round comparisons."""
import csv
from pathlib import Path
import sys

from report import POLICIES, read


def analyze(root):
    table = csv.writer(sys.stdout, lineterminator='\n')
    table.writerow(('cpu', 'round', 'policy', 'window', 'writer_p99_us',
                    'writer_p50_us', 'writes_per_s', 'kops_per_s',
                    'max_reader_p99_us', 'writer_max_us', 'over_2ms', 'writes'))
    for cpu in (4, 8):
        for n in range(4):
            order = n % 3
            for policy in POLICIES:
                path = root / str(cpu) / str(n) / policy / f'run{order}.serial'
                for name, vals, *_ in read(path, cpu, order):
                    table.writerow([cpu, n + 1, policy, name,
                                    *(f'{x:.3f}' for x in vals[:6]), *vals[6:]])


if __name__ == '__main__':
    analyze(Path(sys.argv[1]))
