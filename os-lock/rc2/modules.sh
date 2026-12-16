#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
set -euo pipefail
o=$(cd "$(dirname "$0")/.." && pwd)
u=$o/research/multi-reader/unified
cd "$1"
patch -s --fuzz=0 --batch -o pair_matrix.c "$o/pi_matrix.c" <"$u/port-matrix.diff"
patch -s --fuzz=0 --batch -o paired.c "$o/rwlock_pi_test.c" <"$u/eval/rc1.diff"
patch -s --fuzz=0 --batch paired.c <"$o/rc2/stack.diff"
patch -s --fuzz=0 --batch -o queue.c "$u/mix/batch/bound.c" <"$o/rc2/queue.diff"
cp "$o/rc2/state.c" .
echo 'obj-m += pair_matrix.o paired.o queue.o state.o' >>Makefile
