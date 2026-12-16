#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
# Only vary the PI feature fields under a shared x86-64 configuration.
set -euo pipefail
[[ $# == 1 ]] || { echo "Usage: $0 COMPACT_BUILD_DIR" >&2; exit 2; }
cd "$1"
mkdir -p eval/layout
echo 'obj-m := size.o' >eval/layout/Makefile
for variant in core mr paired paired-test; do
    {
        if [[ $variant != paired-test ]]; then echo '#undef CONFIG_RWLOCK_PI_PAIRED_MR_TEST'; fi
        if [[ $variant == core || $variant == mr ]]; then
            echo '#undef CONFIG_RWLOCK_PI_PAIRED_MR'
            echo '#undef CONFIG_RWLOCK_PI_PAIRED'
        fi
        if [[ $variant == core ]]; then echo '#undef CONFIG_RWLOCK_PI_MULTI'; fi
        cat <<'SOURCE'
#include <linux/sched.h>
#include <linux/rwlock_pi.h>
char task_bytes[sizeof(struct task_struct)];
char owner_offset[offsetof(struct task_struct, pi_top_task)];
char native_bytes[sizeof(rwlock_t)];
char native_align[__alignof__(rwlock_t)];
char independent_bytes[sizeof(rwlock_pi_t)];
#ifdef CONFIG_RWLOCK_PI_PAIRED_MR
char pair_bytes[sizeof(struct rwlock_pi_pair)];
char pair_align[__alignof__(struct rwlock_pi_pair)];
char guard_bytes[sizeof(struct mr3_guard)];
#endif
SOURCE
    } >eval/layout/size.c
    make -s -C kernel M="$PWD/eval/layout" LOCALVERSION= KCFLAGS=-Werror size.o
    printf '%s ' "$variant"
    nm -S -t d eval/layout/size.o | awk '/ B / {printf "%s=%d ",$4,$2} END {print ""}'
done
nm -S -t d kernel/kernel/locking/{rwlock_pi,rwlock_mr3}.o |
    awk '/ (pair_reserve(_map)?|mr3_tables)$/ {printf "%s=%d\n",$4,$2}'
