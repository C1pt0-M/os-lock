#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Reject partial traces and failed initializations, including insmod retries."""
from itertools import product, zip_longest
from pathlib import Path
import re
import sys


def require(ok, message):
    if not ok:
        raise ValueError(message)


def expected(rounds):
    for suite in (9, 8):
        for index in range(rounds):
            yield f'CANCEL_BEGIN,{suite},{index}'
            yield f'B3_RUN suite={suite} kind=2'
            for order, placement in product(range(2), repeat=2):
                if suite == 9:
                    yield (f'RLP_CHAIN_MULTI_CANCEL,{order},{placement},'
                           'root=120/115/115/105/98/49/49/98/115/120,rets=-4/-4/-4,PASS')
                else:
                    yield (f'RLP_CHAIN_CANCEL,{order},{placement},root=120/98/49/98/120,'
                           'L1=98/49/98/98,L2=98/49/98/98,H_ret=-4,PASS')
            yield f'RLP_SUITE,{suite},PASS'
            yield f'CANCEL_END,{suite},{index}'


def check(raw, mode, version, rounds, san):
    text = re.sub(r'^\[\s*\d+\.\d+\]\s*', '', raw, flags=re.M)
    require(mode in ('default', 'periodic') and 1 <= rounds <= 999 and san in (0, 1), 'parameters')
    cmd = f'console=ttyS0 rdinit=/init loglevel=7 oops=panic panic=1 ROUNDS={rounds} SAN={san}'
    if mode == 'periodic':
        cmd += ' nohz=off'
    require(re.findall(r'^Kernel command line: (.*)$', text, re.M) == [cmd], 'boot arguments')
    require('Hypervisor detected: KVM' in text and text.count('Linux version ') == 1 and
            'Linux version ' + version + ' ' in text, 'kernel identity')
    require(re.findall(r'^CANCEL_TEST (.*)$', text, re.M) ==
            [f'cpus=2 rounds={rounds} kcsan={san}'], 'test configuration')
    bad = re.search(r'WARNING:|BUG:(?! KCSAN:)|Oops:|Kernel panic|Call Trace:|lockup|KASAN:|'
                    r'blocked for more than|Disabling lock debugging|,FAIL\b|_FAIL\b', text)
    if bad:
        line = text.count('\n', 0, bad.start()) + 1
        raise ValueError(f'line {line} {text.splitlines()[line-1]}')
    records = []
    for line in text.splitlines():
        if line.startswith('B3_RUN '):
            match = re.fullmatch(r'(B3_RUN suite=\d+ kind=\d+) pair=\d+ task=\d+', line)
            require(match, line)
            records.append(match[1])
        elif line.startswith(('CANCEL_BEGIN,', 'CANCEL_END,', 'RLP_CHAIN', 'RLP_SUITE,')):
            records.append(line)
    for n, (actual, want) in enumerate(zip_longest(records, expected(rounds)), 1):
        require(actual == want, f'record {n} expected {want!r}, got {actual!r}')
    flags = re.findall(r'^RC2_STATE,(.*)$', text, re.M)
    require(len(flags) == 1 and flags[0] in (version+',0,0,0,2', version+',1,1,1,2'), 'final state')
    require(re.findall(r'^CANCEL_DONE errors=(.*)$', text, re.M) == ['0']
            and re.findall(r'^GUEST_EXIT=(.*)$', text, re.M) == ['0']
            and 'reboot: Power down' in text.split('GUEST_EXIT=0')[1], 'module or shutdown error')
    require(text.index('CANCEL_TEST ') < text.index('CANCEL_BEGIN,') < text.rindex('CANCEL_END,')
            < text.index('RC2_STATE,') < text.index('CANCEL_DONE ') < text.index('GUEST_EXIT=0'),
            'test order')


def diagnostics(text, san):
    report = re.search('BUG: KCSAN:.*', text)
    if report:
        raise ValueError(report[0])
    if san:
        require('kcsan: selftest: 3/3 tests passed' in text and 'blacklisted functions: none' in text
                and re.search(r'^setup_watchpoints: [1-9]\d*$', text, re.M), 'KCSAN coverage')
        for key in ('data_races', 'assert_failures', 'races_unknown_origin', 'report_races'):
            require(re.findall('^' + key + r': (\d+)$', text, re.M) == ['0'], key)


if __name__ == '__main__':
    path, version, rounds, san = sys.argv[1:]
    path = Path(path)
    raw = path.read_text()
    try:
        check(raw, path.stem, version, int(rounds), int(san))
    except ValueError as error:
        sys.exit(f'{path} cancellation rejected: {error}')
    print(f'{path} cancellation PASS {int(rounds)*2} module loads, {int(rounds)*8} cases', flush=True)
    try:
        diagnostics(raw, int(san))
    except ValueError as error:
        sys.exit(f'{path} diagnostics rejected: {error}')
