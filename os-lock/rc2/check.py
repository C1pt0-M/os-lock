#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Validate both the RC1/MR trial set and the separate B3 + MR section."""
from collections import Counter
from itertools import product
from pathlib import Path
import re
import runpy
import sys

base = runpy.run_path(str(Path(__file__).resolve().parents[1] / 'check-contest.py'))
require = base['require']


def check(text, quick, duration=None):
    # USB init sends both userspace markers and printk events to /dev/kmsg.
    text = re.sub(r'^\[\s*\d+\.\d+\]\s*', '', text, flags=re.M)
    if 'PROJ63_BOOT quick=' in text:
        require(re.findall(r'^PROJ63_BOOT quick=(.*)$', text, re.M) == [str(int(quick))],
                'USB boot mode')
    require(duration or text.count('RC2_BEGIN\n') == text.count('RC2_END\n') == 1, 'RC2 delimiters')
    require(not re.search(r'WARNING:|BUG:|Oops:|Kernel panic|Call Trace:|soft lockup|'
                          r'blocked for more than|Disabling lock debugging|'
                          r'turning off the locking correctness validator|'
                          r'possible circular locking|inconsistent lock state|KASAN:|'
                          r'general protection fault|_FAIL\b|,FAIL\b', text), 'guest failure')
    require(re.findall(r'^GUEST_EXIT=(.*)$', text, re.M) == ['0'], 'guest exit')
    if not duration:
        require(re.findall(r'^CPUS=(.*)$', text, re.M) == ['0-3'], 'four online CPUs')
    pre, _, rest = text.partition('RC2_BEGIN\n')
    part, _, post = rest.partition('RC2_END\n')
    states = re.findall(r'^RC2_STATE,(.*)', text, re.M)
    require(len(states) == 1 and (duration or 'RC2_STATE,' in post), 'final lockdep state')
    version, *flags = states[0].split(',')
    require(re.fullmatch(r'5\.10\.\d+-proj63-(?:rc2(?:-short|-debug)?|rc3(?:-fault|-debug)?|rc(?:[45678]|1[0-4])(?:-fault|-perf)?)', version)
            and 'Linux version ' + version + ' ' in text, 'version mismatch')
    debug = version.endswith(('-debug', '-fault'))
    require(flags == ['1' if debug else '0'] * 3 + ['8' if duration else '4'], 'debug configuration')
    lines = (text if duration else part).splitlines()

    def rows(tag):
        return [x.split(',')[1:] for x in lines if x.startswith(tag + ',')]

    def exact(tag, expected):
        require(rows(tag) == [list(map(str, row)) for row in expected], tag)

    queues = [(10, 0), (6, 1), (8, 0), (6, 1), (6, 0)]
    if re.search(r'-rc(?:[5678]|1[0-4])', version):
        queues.append((8, 2))
    if re.search(r'-rc(?:[678]|1[0-4])', version):
        queues.extend([(6, 4), (6, 3)])
    exact('QUEUE', [(n, i, readers, writers) for n in range(10)
                    for i, (readers, writers) in enumerate(queues)])
    require(lines.count('BOUND_PASS cpus=' + ('8' if duration else '4')) == 1, 'queue result')
    if duration:
        require('Hypervisor detected: KVM' in text and 'reboot: Power down' in text and
                re.findall(r'RLP_R2_CONFIG,seed=\d+,seconds=(\d+)', text) == [str(duration)]
                and re.findall(r'B3_RUN suite=(\d+) kind=(\d+)', text) == [('7', '2')], 'stress guest')
        exact('RLP_SUITE', [(7, 'PASS')])
        workers_ok(rows, duration)
        print(version, f'PASS 8 vCPU, {10 * len(queues)} queue cases, 9 stress cases x', duration, 'seconds')
        return
    require(post.splitlines().count('DEMO_PASS,rc2-state') == 1, 'state module')

    cases = ('write_read', 'write_write', 'lower_waiter', 'equal_waiter', 'read_read',
             'read_write', 'many_write', 'late_reader', 'cancel_writer')
    exact('PI_CASE', [('paired_mr', c, n, 'owner=120' if c == 'read_read' else 'owner=49', 'PASS')
                      for n, c in product(range(1, 4), cases)])
    exact('PAIRED_MATRIX_PASS', [('rounds=3', 'cases=27', 'mr=1')])
    suites = [] if quick else [(1, 2), (8, 2), (9, 2), (7, 2), (3, 0), (3, 2)]
    runs = re.findall(r'B3_RUN suite=(\d+) kind=(\d+) pair=\d+ task=\d+', part)
    require(runs == [(str(s), str(k)) for s, k in suites], 'paired suites')
    exact('RLP_SUITE', [(s, 'PASS') for s, _ in suites])
    exact('DEMO_PASS', [('paired-matrix',), ('paired-queue',)] +
          [(f'paired-{s}' if s != 3 else f'load-{k}',) for s, k in suites])
    if not quick:
        stress(rows)
    base['check'](pre + post, True, quick)
    print(version, f'PASS paired matrix 27, queue {10 * len(queues)}, debug', int(debug))


def stress(rows):
    for tag, n in [('RLP_CHAIN', 6), ('RLP_CHAIN_CANCEL', 2), ('RLP_CHAIN_MULTI_CANCEL', 2)]:
        data = rows(tag)
        require(Counter((int(x[0]), int(x[1])) for x in data) == Counter(product(range(n), range(2)))
                and all(x[-1] == 'PASS' for x in data), tag)
    workers_ok(rows, 2)
    loads = rows('RLP_LOAD')
    require([(int(x[0]), int(x[2])) for x in loads] == list(product((0, 2), (8, 7, 4, 0)))
            and all(len(x) == 8 and x[1] == '0' and int(x[3]) > 0 and x[4] == '40000'
                    and x[-1] == '0' for x in loads), 'load')
    workers = rows('RLP_WORK')
    require([tuple(map(int, x[:5])) for x in workers] ==
            [(k, r, i, i % 4, 5000) for k, r, i in product((0, 2), (8, 7, 4, 0), range(8))]
            and all(len(x) == 8 and x[-1] == '0' for x in workers), 'load workers')
    print('Paired chains 20, stress 9, original load kops/s (native 0, paired 2)')
    for kind, _, nr, elapsed, *_ in loads:
        print(kind, nr, round(40000e6 / int(elapsed), 1))


def workers_ok(rows, seconds):
    mixes = [('1r1w', 1, 1), ('4r4w', 4, 4), ('8r1w', 8, 1), ('1r8w', 1, 8),
             ('8r8w', 8, 8), ('writers', 0, 8), ('long_readers', 8, 1),
             ('mixed_try', 8, 8), ('migration', 4, 4)]
    cases = rows('RLP_R2_CASE')
    require([(a, int(r), int(w)) for a, r, w, t, e in cases] == mixes and
            all(int(x[-2]) >= seconds * 10**9 and x[-1] == '0' for x in cases), 'stress cases')
    workers = rows('RLP_R2_WORK')
    require([(x[0], int(x[1]), int(x[2])) for x in workers] ==
            [(name, i, int(i >= r)) for name, r, w in mixes for i in range(r+w)] and
            all(len(x) == 10 and int(x[3]) > 0 and x[-1] == '0' for x in workers), 'stress work')


if __name__ == '__main__':
    if len(sys.argv) == 4 and sys.argv[2] == '--stress' and 2 <= int(sys.argv[3]) <= 60:
        check(Path(sys.argv[1]).read_text(errors='replace'), False, int(sys.argv[3]))
        sys.exit(0)
    if len(sys.argv) != 3 or sys.argv[2] not in ('0', '1'):
        sys.exit('Usage: check.py SERIAL_LOG 0|1 (full|quick)')
    check(Path(sys.argv[1]).read_text(errors='replace'), sys.argv[2] == '1')
