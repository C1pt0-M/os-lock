#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Test accounting and boundary failures without editing a serial log."""
import sys
from pathlib import Path
from unittest.mock import Mock

from bound_check import verify
from check import counters, parse, schedule


def must_reject(fn, *args):
    try:
        fn(*args)
    except ValueError:
        return
    raise ValueError("accepted corrupt guest input")


def probe(raw):
    path = Mock()
    path.read_text.return_value = raw
    rows = list(parse(path, 4, 0, 'probe', windows=schedule('probe', 0)))
    return list(counters(path, rows))


if __name__ == '__main__':
    logs = Path(sys.argv[1])
    raw = (logs/'probe/4/run0.serial').read_text()
    probe(raw)
    lines = raw.splitlines(keepends=True)
    i = next(i for i, row in enumerate(lines) if 'ADMIT,p8,' in row)
    for col in (2, 3, 4, 5, 6, 7, 8, 9):
        fields = lines[i].strip().split(',')
        fields[col] = str(10**12)
        must_reject(probe, ''.join(lines[:i] + [','.join(fields)+'\n'] + lines[i+1:]))
    must_reject(probe, ''.join(lines[:i]+lines[i+1:]))
    must_reject(probe, raw.replace('ADMIT,p8,', 'ADMIT,p2,', 1))
    raw = (logs/'bound/4.serial').read_text()
    verify(raw, 4)
    for mode in range(5):
        needle = f'BOUND,0,{mode},'
        before, _, after = raw.partition(needle)
        must_reject(verify, before + needle + '9\n' + after.split('\n', 1)[1], 4)
    print('Rejected 15 malformed or inconsistent samples.')
