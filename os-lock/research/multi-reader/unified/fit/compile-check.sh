#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
# Test both preprocessor branches without modifying the built kernel or config.
set -euo pipefail
[[ $# == 1 ]] || { echo "Usage: $0 FIT_BUILD_DIR" >&2; exit 2; }
cd "$1"
k=$PWD/kernel
s=$PWD/src/kernel/locking
grep -qx CONFIG_RWLOCK_PI_PAIRED_SPILL=y "$k/.config"
d=$(mktemp -d "$PWD/compile.XXXXXXXX")
trap 'rm -rf -- "$d"' EXIT
cd "$d"
echo 'obj-m := rwlock_pi.o rwlock_mr3.o' >Makefile
for mode in off on; do
    for name in rwlock_pi rwlock_mr3; do
        {
            echo '#undef CONFIG_RWLOCK_PI_PAIRED_MR_TEST'
            if [[ $mode == off ]]; then echo '#undef CONFIG_RWLOCK_PI_PAIRED_SPILL'; fi
            echo "#include \"$s/$name.c\""
        } >"${name}.c"
    done
    make -s -C "$k" M="$PWD" LOCALVERSION= KCFLAGS=-Werror rwlock_pi.o rwlock_mr3.o
    echo "test=off spill=$mode compiled"
done
