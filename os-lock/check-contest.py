#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Check complete trial sets, including negative controls. No speed threshold."""
import argparse
from collections import Counter
from itertools import product
from pathlib import Path
import re
from statistics import median


def require(condition, message):
    if not condition:
        raise SystemExit("contest check failed: " + message)


def check(text, mr, quick=False):
    require(not re.search(r'BUG:|WARNING:|Oops:|Kernel panic|general protection fault|'
                          r'Call Trace:|MATRIX_FAIL|,FAIL\b', text), "kernel or test error")
    lines = [re.sub(r'^\[\s*\d+\.\d+\]\s*', '', s) for s in text.splitlines()]

    def rows(tag):
        return [s.split(',')[1:] for s in lines if s.startswith(tag + ',')]

    def exact(tag, width, expected):
        data = rows(tag)
        found = Counter(tuple(r[:width]) for r in data)
        want = Counter(tuple(map(str, item)) for item in expected)
        require(found == want, f"{tag} missing {list(want-found)[:2]} extra {list(found-want)[:2]}")
        return data

    def once(line):
        require(lines.count(line) == 1, line)

    once('GUEST_EXIT=0')
    cases = ['write_read', 'write_write', 'lower_waiter', 'equal_waiter',
             'read_read', 'read_write', 'many_write', 'late_reader', 'cancel_writer']
    active = {'mutex': cases[1:4], 'rwsem': cases, 'rwlock_pi': cases[:-1]}
    if mr:
        active['mr'] = cases
    expected = [(lock, c, n) for lock, group in active.items()
                for c in group for n in range(1, 4)]
    for lock, c, n, owner, status in exact('PI_CASE', 3, expected):
        high = c in cases[:4] or (lock == 'mr' and c != 'read_read')
        require(owner == ('owner=49' if high else 'owner=120') and status == 'PASS',
                f"{lock} {c} trial {n} priority")
    once(f'PI_MATRIX_PASS,rounds=3,cases={len(expected)},mr={int(mr)}')
    once('DEMO_PASS,matrix')
    print(f"PI matrix: {len(expected)}/{len(expected)}. {', '.join(active)}")
    print('First holder effective priority, 3 checks per cell. Smaller is higher.')
    print('holder -> request   ' + ''.join(f'{name:>12}' for name in active))
    measured = {(name, case): field.split('=')[1]
                for name, case, trial, field, _ in rows('PI_CASE') if trial == '1'}
    for case in cases:
        print(f'{case:20}' + ''.join(f'{measured.get((name, case), "-"):>12}' for name in active))
    if quick:
        once('PI_QUICK_DONE')
        return
    once('PI_DEMO_DONE')
    for label in ('rwlock-reliability','rwsem-mixed','mutex','rwsem','rwlock',
                  'rwsem-inversion-0','rwsem-inversion-1','rwlock-inversion-0',
                  'rwlock-inversion-1','three-lock-chain','three-lock-chain-cancel',
                  'three-lock-multi-cancel'):
        once('DEMO_PASS,' + label)
    mixes = ['1r1w','4r4w','8r1w','1r8w','8r8w','writers','long_readers','mixed_try','migration']
    for row in exact('RLP_R2_CASE', 1, [(s,) for s in mixes]):
        require(row[-1] == '0', 'rwlock stress ' + row[0])
    for row in exact('RWC_LOAD', 2, product([1], (8,7,4,0))):
        require(row[-1] == '0', 'rwsem load ' + row[1])
    for row in exact('RWC_WORK', 3, product([1], (8,7,4,0), range(8))):
        require(row[-1] == '0' and int(row[5]) == 25000, 'rwsem work count')
    for row in exact('RLP_GATE', 3, product(range(2), repeat=3)):
        require(row[3:] == ['120/49/120', 'PASS'], 'rwlock gate')
    for row in exact('MPT_CROSS_CPU', 2, product(range(1,13), ('ordinary','pi'))):
        require(row[-1] == 'PASS' and row[4] == row[6], 'mutex cross-CPU')
    for tag, count in [('MPT_CHAIN',1), ('MPT_SIGNAL',2), ('MPT_SIGNAL_EXTRA',6),
                       ('RWT_PI_GATE',7), ('RWT_PI_DRAIN',1), ('RWT_PI_CANCEL',1)]:
        group = rows(tag)
        require(len(group)==count and all(r[-1]=='PASS' for r in group), tag)
    for case in ('parallel_readers','rtbase_downgrade','pi_non_owner',
                 'interruptible_reader_during_drain','pi_downgrade_queued_writers'):
        once(f'RWT_CASE,{case},PASS')
    for case in ('parallel_readers','write_excludes_try','drain_no_reader_donation',
                 'drain_excludes_new_trylocks','migration_while_read_and_write_held'):
        once(f'RLP_CASE,{case},PASS')
    for tag, n in [('RLP_CHAIN',6),('RLP_CHAIN_CANCEL',2),('RLP_CHAIN_MULTI_CANCEL',2)]:
        for row in exact(tag, 2, product(range(n),range(2))):
            require(row[-1] == 'PASS', tag)
    modes = ('mutex','rt_mutex','mutex_init_pi','DEFINE_MUTEX_PI')
    mt = exact('MPT_RESULT', 3, product(range(1,6), modes, range(2)))
    sem = exact('RWC_LATENCY', 4, product(range(2),range(1,13),range(2),range(2)))
    groups = [(0,0),(0,1),(1,0),(1,1),(2,1),(3,0)]
    rw = exact('RLP_INV', 5, [(k,g,w,m,t) for k,(g,w),m,t in
                              product(range(2),groups,range(2),range(6))])
    for r in mt:
        require(r[-1] == 'PASS' and r[6] == r[8] and int(r[4]) > 0, 'mutex restore')
    for r in sem:
        path = 'NATIVE' if r[0]=='0' else ('WAIT_GATE' if r[2]=='1' else 'DRAIN')
        require(r[-1] == 'PASS' and r[4] == path and r[9] == r[11] and
                int(r[13]) > int(r[12]), 'rwsem path or restore')
    for r in rw:
        require(len(r)==13 and r[10]==r[12] and int(r[5]) > 0, 'rwlock restore')
    print('Stress: 9 rwlock + 4 rwsem. Chains: 12 + 4 single + 4 multiple cancellations.')
    print('Interference trials with/without M: mutex 40, rwsem 96, rwlock 144.')
    print('Median wait (ms), M present, this guest only; native -> PI')
    for name, pairs in [
        ('mutex', [[int(r[4]) for r in mt if r[1]==mode and r[2]=='1']
                   for mode in ('mutex','mutex_init_pi')]),
        ('rwsem writer holds / reader waits', [[int(r[13])-int(r[12]) for r in sem
          if r[0]==k and r[2:4]==['1','1']] for k in '01']),
        ('rwsem reader holds / writer waits', [[int(r[13])-int(r[12]) for r in sem
          if r[0]==k and r[2:4]==['0','1']] for k in '01'])]:
        print(f'{name}: {median(pairs[0])/1e6:.3f} -> {median(pairs[1])/1e6:.3f}')
    print('rwlock cross-CPU high reader CPU time (us), M present, native -> PI')
    print(' -> '.join(f"{median(int(r[7]) for r in rw if r[:4]==[k,'1','0','1'])/1e3:.3f}"
                      for k in '01'))


if __name__ == '__main__':
    parser = argparse.ArgumentParser()
    parser.add_argument('log', type=Path)
    parser.add_argument('mr', choices=['0','1'])
    parser.add_argument('--quick', action='store_true')
    args = parser.parse_args()
    check(args.log.read_text(errors='replace'), args.mr == '1', args.quick)
