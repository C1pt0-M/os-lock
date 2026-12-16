#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
set -euo pipefail
lab=$(cd "$(dirname "$0")" && pwd)
[[ $# == 2 && $2 =~ ^(probe|matrix|passes)$ ]] || exit 2
cd "$1"
out=$PWD/admit-$2
file=kernel/locking/rwlock_mr3.c
grep -qx CONFIG_RWLOCK_PI_PAIRED_MR_TEST=y kernel/.config
[[ -s initial-a128/bzImage && -s spread/mr3.c ]]
patch -s --batch --fuzz=0 -o initial-a128/mr3.c spread/mr3.c <"$lab/../initial/a128.diff"
patch -s --batch --fuzz=0 -o "src/$file" initial-a128/mr3.c <"$lab/passes.diff"
if [[ $2 != passes ]]; then
    patch -s --batch --fuzz=0 "src/$file" <"$lab/tune.diff"
fi
if [[ $2 == probe ]]; then
    patch -s --batch --fuzz=0 "src/$file" <"$lab/probe.diff"
fi
make -s -C src O="$PWD/kernel" LOCALVERSION= -j"${JOBS:-16}" bzImage modules_prepare
cp kernel/vmlinux.symvers kernel/Module.symvers
mkdir -p "$out"
cp kernel/arch/x86/boot/bzImage "$out/"
patch -s --batch --fuzz=0 -o "$out/mix.c" "$lab/../../mix.c" <"$lab/../tail/module.diff"
if [[ $2 != passes ]]; then
    patch -s --batch --fuzz=0 "$out/mix.c" <"$lab/../initial/pairs.diff"
    patch -s --batch --fuzz=0 "$out/mix.c" <"$lab/matrix.diff"
fi
if [[ $2 == probe ]]; then
    patch -s --batch --fuzz=0 "$out/mix.c" <"$lab/counters.diff"
fi
echo "obj-m := mix.o" >"$out/Makefile"
make -s -C kernel M="$out" LOCALVERSION= KCFLAGS=-Werror modules
sed "s|^file /mix.ko .*|file /mix.ko $out/mix.ko 0644 0 0|" short/guest.list >"$out/guest.list"
kernel/usr/gen_init_cpio -t 0 "$out/guest.list" | gzip -n >"$out/mix.gz"
