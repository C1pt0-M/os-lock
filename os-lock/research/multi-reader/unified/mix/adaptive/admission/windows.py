#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Export same-kernel groups and independent windows without rounding inputs."""
import csv
import sys
from pathlib import Path

from check import IMAGES, parse, schedule


def collect(logs):
    for cpu in (4, 8):
        for boot in range(3):
            path = logs/'matrix'/str(cpu)/f'run{boot}.serial'
            rows = parse(path, cpu, boot, 'matrix', windows=schedule('matrix', boot))
            for i, (key, ms, result, *_) in enumerate(rows):
                yield 'matrix', cpu, boot, i//4, i % 4, key, ms, result
        for boot in range(4):
            for image in IMAGES:
                path = logs/'final'/str(cpu)/image/str(boot)/f'run{boot%3}.serial'
                position = (0, 1, 3, 2).index((IMAGES.index(image)-boot) % 4)
                for i, row in enumerate(parse(path, cpu, boot % 3, 'final')):
                    yield 'final', cpu, boot, i, position, image, 1000, row[2]


if __name__ == '__main__':
    out = csv.writer(sys.stdout, lineterminator='\n')
    out.writerow(('stage', 'cpu', 'round', 'window_group', 'position', 'variant',
                  'ms', 'reads', 'writes', 'reads_s', 'writes_s', 'kops_s',
                  'writer_p99_ns', 'worst_reader_p99_ns', 'writer_max_ns', 'over_2ms'))
    for *key, values in collect(Path(sys.argv[1])):
        p99, rate, total, reader, peak, slow, n = values
        reads = round(n * (total*1000 / rate - 1))
        out.writerow((*key, reads, n, round(total*1000 - rate, 2), round(rate, 2),
                      round(total, 3), p99, reader, peak, slow))
