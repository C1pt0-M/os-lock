#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
set -euo pipefail
lab=$(cd "$(dirname "$0")" && pwd)
[[ $# == 2 && $2 =~ ^(batch|probe)$ ]] || exit 2
cd "$1"
out=$PWD/$2
[[ $2 != probe ]] || out=$PWD/group-probe
file=kernel/locking/rwlock_mr3.c
grep -qx CONFIG_RWLOCK_PI_PAIRED_MR_TEST=y kernel/.config
[[ -s short/bzImage && -s base/mr3.c ]]
mkdir -p originals "$out"
if [[ ! -s originals/rtmutex.c ]]; then
    cp src/kernel/locking/{rtmutex.c,rtmutex_common.h} originals/
fi
cp originals/{rtmutex.c,rtmutex_common.h} src/kernel/locking/
patch -s --batch --fuzz=0 -o "src/$file" base/mr3.c <"$lab/../short.diff"
patch -s -d src -p1 --batch --fuzz=0 <"$lab/batch.diff"
if [[ $2 == probe ]]; then
    patch -s -d src -p1 --batch --fuzz=0 <"$lab/probe.diff"
fi
make -s -C src O="$PWD/kernel" LOCALVERSION= -j"${JOBS:-16}" bzImage modules_prepare
cp kernel/vmlinux.symvers kernel/Module.symvers
cp kernel/arch/x86/boot/bzImage "$out/"
patch -s --batch --fuzz=0 -o "$out/mix.c" "$lab/../mix.c" <"$lab/../adaptive/tail/module.diff"
if [[ $2 == probe ]]; then patch -s --batch --fuzz=0 "$out/mix.c" <"$lab/module.diff"; fi
echo "obj-m := mix.o" >"$out/Makefile"
make -s -C kernel M="$out" LOCALVERSION= KCFLAGS=-Werror modules
sed "s|^file /mix.ko .*|file /mix.ko $out/mix.ko 0644 0 0|" short/guest.list >"$out/guest.list"
kernel/usr/gen_init_cpio -t 0 "$out/guest.list" | gzip -n >"$out/mix.gz"
