#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
set -euo pipefail
lab=$(cd "$(dirname "$0")" && pwd)
[[ $# == 2 && $2 =~ ^(pilot|spread|feedback|phase)$ ]] || { echo "Usage: $0 BUILD pilot|spread|feedback|phase" >&2; exit 2; }
cd "$1"
file=kernel/locking/rwlock_mr3.c
grep -qx CONFIG_RWLOCK_PI_PAIRED_MR_TEST=y kernel/.config
[[ -s short/bzImage && -s base/mr3.c && -f src/$file ]]
patch -s --batch --fuzz=0 -o short/mr3.c base/mr3.c <"$lab/../short.diff"
delta=$2
if [[ $2 == phase ]]; then delta=feedback; fi
patch -s --batch --fuzz=0 -o "src/$file" short/mr3.c <"$lab/$delta.diff"
if [[ $2 == phase ]]; then
    patch -s --batch --fuzz=0 "src/$file" <"$lab/phase.diff"
fi
make -s -C src O="$PWD/kernel" LOCALVERSION= -j"${JOBS:-16}" bzImage modules_prepare
cp kernel/vmlinux.symvers kernel/Module.symvers
mkdir -p "$2"
cp kernel/arch/x86/boot/bzImage "$2/"
if [[ $2 == pilot || $2 == phase ]]; then
    patch -s --batch --fuzz=0 -o "$2/mix.c" "$lab/../mix.c" <"$lab/pilot-module.diff"
    if [[ $2 == phase ]]; then
        patch -s --batch --fuzz=0 phase/mix.c <"$lab/phase-module.diff"
    fi
    printf '%s\n' 'obj-m := mix.o' 'ccflags-y += -DDIAG' >"$2/Makefile"
    make -s -C kernel M="$PWD/$2" LOCALVERSION= KCFLAGS=-Werror modules
    sed "s|^file /mix.ko .*|file /mix.ko $PWD/$2/mix.ko 0644 0 0|" short/guest.list >"$2/guest.list"
    kernel/usr/gen_init_cpio -t 0 "$2/guest.list" | gzip -n >"$2/mix.gz"
else
    "$lab/../prepare.sh" "$PWD" eight
    cp short/mix.gz "$2/"
fi
