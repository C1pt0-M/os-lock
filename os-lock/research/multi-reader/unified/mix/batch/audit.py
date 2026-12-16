#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Cross-check the staged queues, identities and longer suite 3 rerun."""
from pathlib import Path
import hashlib
import re
from statistics import median
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from loads import sample


def require(ok, context):
    if not ok:
        raise ValueError(context)


def audit(root):
    dims = [(2, 8), (2, 4), (1, 7), (1, 5), (1, 5)]
    expected = [(i, j, *values) for i in range(10) for j, values in enumerate(dims)]
    for cpu in (1, 4, 8):
        path = root / 'bound' / f'{cpu}.serial'
        log = path.read_text()
        require(re.search(rf'smp: Brought up 1 node, {cpu} CPUs?$', log, re.M), path)
        require(re.findall(r'BOUND_PASS cpus=(.*)', log) == [str(cpu)], path)
        rows = re.findall(r'\] BOUND,(.*)', log)
        require([tuple(map(int, r.split(','))) for r in rows] == expected, path)
        print(cpu, 'vCPU PASS 10 rounds x 5 queue tests')
    ids = {}
    paths = list(root.glob('*/build-id.txt')) + [root / 'eval-id.txt']
    require(len(paths) == 8, paths)
    for path in paths:
        for row in path.read_text().splitlines():
            digest, name = row.split()
            require(re.fullmatch('[a-f0-9]{64}', digest) and
                    ids.setdefault(name, digest) == digest, row)
    require(hashlib.sha256((root/'kernel.config').read_bytes()).hexdigest() ==
            ids['kernel/.config'], 'configuration changed')
    require(len({ids[k+'/bzImage'] for k in ('short', 'batch', 'group-probe')}) == 3, ids)
    require((root/'loads/build-id.txt').read_bytes() ==
            (root/'repeat/build-id.txt').read_bytes(), 'suite 3 changed')
    for path in root.rglob('*.serial'):
        text = path.read_text()
        require('Hypervisor detected: KVM' in text and
                re.findall(r'^GUEST_EXIT=(.*)$', text, re.M) == ['0'] and
                not re.search(r'BUG:|WARNING:|Oops:|Kernel panic|Call Trace:|soft lockup|'
                              r'KASAN:|BOUND_FAIL|blocked for more than|rcu: INFO:', text), path)
    print('4 vCPU suite 3, 12 extra paired boots, median kops/s and CPU us/op')
    names = ('short', 'batch')
    series = {key: list(zip(*(sample(root/'repeat'/f'{key}{i}.serial')
                              for i in range(12)))) for key in names}
    for index, mix in enumerate(('8R', '7R1W', '4R4W', '8W')):
        for key in names:
            rates, cpu = zip(*series[key][index])
            print(key, mix, round(median(rates), 1), round(median(cpu), 1),
                  'rates', *(round(x, 1) for x in rates))
        changes = [(y[0]/x[0]-1)*100 for x, y in zip(*(series[k][index] for k in names))]
        print(mix, 'paired_median_pct', round(median(changes), 1),
              'faster', sum(v > 0 for v in changes), '/ 12')


if __name__ == '__main__':
    audit(Path(sys.argv[1]))
