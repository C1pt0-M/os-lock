#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
set -euo pipefail
lab=$(cd "$(dirname "$0")" && pwd)
[[ $# == 2 && $2 =~ ^(trace|wide|cap|matched)$ ]] || { echo "Usage: $0 BUILD trace|wide|cap|matched" >&2; exit 2; }
cd "$1"
out=$PWD/$2
file=kernel/locking/rwlock_mr3.c
grep -qx CONFIG_RWLOCK_PI_PAIRED_MR_TEST=y kernel/.config
[[ -s spread/bzImage && -s short/mr3.c && -f src/$file ]]
patch -s --batch --fuzz=0 -o spread/mr3.c short/mr3.c <"$lab/../spread.diff"
patch -s --batch --fuzz=0 -o "src/$file" spread/mr3.c <"$lab/$2.diff"
make -s -C src O="$PWD/kernel" LOCALVERSION= -j"${JOBS:-16}" bzImage modules_prepare
cp kernel/vmlinux.symvers kernel/Module.symvers
mkdir -p "$out"
cp kernel/arch/x86/boot/bzImage "$out/"
patch -s --batch --fuzz=0 -o "$out/mix.c" "$lab/../../mix.c" <"$lab/module.diff"
if [[ $2 == matched ]]; then patch -s --batch --fuzz=0 "$out/mix.c" <"$lab/twins.diff"; fi
echo "obj-m := mix.o" >"$out/Makefile"
if [[ $2 == trace ]]; then echo "ccflags-y += -DTRACE_TAIL" >>"$out/Makefile"; fi
make -s -C kernel M="$out" LOCALVERSION= KCFLAGS=-Werror modules
sed "s|^file /mix.ko .*|file /mix.ko $out/mix.ko 0644 0 0|" short/guest.list >"$out/guest.list"
kernel/usr/gen_init_cpio -t 0 "$out/guest.list" | gzip -n >"$out/mix.gz"
