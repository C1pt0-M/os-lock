#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Check deterministic counts and the concurrent upper bound."""
import re
import sys
from pathlib import Path


def verify(text, cpu):
    if re.search(r'BUG:|WARNING:|Oops:|Kernel panic|Call Trace:|soft lockup|KASAN:|BOUND_FAIL', text):
        raise ValueError('kernel failure')
    if (re.findall(r'BOUND_PASS cpus=(.*)', text) != [str(cpu)]
            or re.findall(r'^GUEST_EXIT=(.*)$', text, re.M) != ['0']):
        raise ValueError('incomplete boot')
    rows = re.findall(r'\] BOUND,(.*)', text)
    if len(rows) != 50:
        raise ValueError('missing or duplicate trial')
    race = []
    for i, row in enumerate(rows):
        trial, mode, admitted = map(int, row.split(','))
        if (trial, mode) != divmod(i, 5):
            raise ValueError('wrong order')
        if mode == 4:
            if not 0 <= admitted <= 8:
                raise ValueError('too many passes')
            race.append(admitted)
        elif admitted != (8, 0, 0, 1)[mode]:
            raise ValueError('unexpected reader count')
    return race


if __name__ == '__main__':
    for n in (1, 4, 8):
        values = verify((Path(sys.argv[1]) / f'{n}.serial').read_text(), n)
        print(n, 'vCPU, 50 trials, concurrent early acquisitions', *values)
