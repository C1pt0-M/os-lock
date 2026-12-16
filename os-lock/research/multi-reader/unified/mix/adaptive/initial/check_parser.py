#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Reject corrupted diagnostic and timing records without modifying the logs."""
import re
import sys
from pathlib import Path
from unittest.mock import Mock

from report import parse


def verify(path, stage, changes):
    raw = path.read_text()
    list(parse(path, 4, 0, stage))
    for pattern, replacement in changes:
        altered, count = re.subn(pattern, replacement, raw, count=1)
        if not count or altered == raw:
            raise ValueError(f'no input for {pattern}')
        test = Mock()
        test.read_text.return_value = altered
        try:
            list(parse(test, 4, 0, stage))
        except ValueError:
            continue
        raise ValueError(f'accepted invalid input for {pattern}')


if __name__ == '__main__':
    logs = Path(sys.argv[1])
    verify(logs / 'trace/4/run0.serial', 'trace', [
        (r'GUEST_EXIT=0', 'GUEST_EXIT=1'),
        (r'smp: Brought up 1 node, 4 CPUs', 'smp: Brought up 1 node, 1 CPUs'),
        (r'MIX_PASS order=0', 'MIX_PASS order=2'),
        (r'INITIAL,short,\d+,', 'INITIAL,short,0,'),
        (r'SLOW,short,\d+,\d+,\d+,', 'SLOW,short,100000000,1,5,'),
        (r'(SLOW,short,(?:\d+,){4})\d+,', r'\g<1>257,'),
        (r'MIX,short,7,1,0,', 'MIX,short,7,1,1,'),
        (r'MIX_PASS', 'BUG: MIX_PASS'),
    ])
    verify(logs / 'paired/4/run0.serial', 'paired', [
        (r'OVER2,short,', 'OVER2,local,'),
        (r'OVER2,short,\d+,\d+', 'OVER2,short,7,8'),
        (r'(MIX,short,7,1,0,\d+,)\d+,', r'\g<1>399999999,'),
        (r'MIX,short,7,1,7,', 'MIX,short,7,1,6,'),
        (r'MIX,short,7,1,1,', 'MIX,short,7,0,1,'),
    ])
    print('Rejected 13 invalid records.')
