#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
# Compile probes against this kernel, without loading any object on the host.
set -euo pipefail
[[ $# == 1 ]] || { echo "Usage: $0 BUILD_DIR" >&2; exit 2; }
lab=$(cd "$(dirname "$0")" && pwd)
if [[ -f $1/src/include/linux/rwlock_mr_types.h ]]; then
    exec "$lab/fit/layout.sh" "$1"
fi
cd "$1"
k=$PWD/kernel
s=$PWD/src/include/linux/sched.h
[[ -s "$k/kernel/locking/rwlock_pi.o" && -s "$s" ]]
d=$(mktemp -d "$PWD/layout.XXXXXXXX")
trap 'rm -rf -- "$d"' EXIT
cd "$d"
if grep -qx CONFIG_RWLOCK_PI_PAIRED_SPILL=y "$k/.config"; then
    layouts=(compact spill)
    cp "$s" spill.h
    { echo '#undef CONFIG_RWLOCK_PI_PAIRED_SPILL'; cat "$s"; } >compact.h
else
    layouts=(previous compact)
    cp "$s" compact.h
    # Reverse just the two field changes relative to the first paired-MR build.
    sed '/Immutable registry CPU while linked/d; /unsigned int[[:space:]]*bucket_cpu;/d; /unsigned int[[:space:]]*paired_counted;/d' compact.h >previous.h
fi
echo 'obj-m := inspect.o' > Makefile
for layout in "${layouts[@]}"; do
    for fault in on off; do
        {
            if [[ $fault == off ]]; then
                echo '#undef CONFIG_RWLOCK_PI_PAIRED_MR_TEST'
            fi
            echo "#include \"$layout.h\""
            if [[ $layout == spill ]]; then
                echo 'char guard_bytes[sizeof(struct mr3_guard)];'
            fi
            echo 'char task_bytes[sizeof(struct task_struct)];'
            echo 'char source_bytes[sizeof(struct rw_mr_source)];'
            echo 'char next_offset[offsetof(struct task_struct, pi_top_task)];'
        } >inspect.c
        make -s -C "$k" M="$PWD" KCFLAGS=-Werror LOCALVERSION= inspect.o
        printf '%s test=%s ' "$layout" "$fault"
        nm -S -t d inspect.o | awk '/ (guard_bytes|task_bytes|source_bytes|next_offset)$/ {printf "%s=%d ",$4,$2} END {print ""}'
    done
done
nm -S -t d "$k/kernel/locking/rwlock_pi.o" | awk '/ b pair_reserve(_map)?$/ {printf "%s=%d\n",$4,$2}'
