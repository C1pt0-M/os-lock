#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
set -euo pipefail
lab=$(cd "$(dirname "$0")" && pwd)
[[ $# == 2 && $2 =~ ^(trace|screen|paired|candidate|a128|fine)$ ]] || exit 2
cd "$1"
out=$PWD/initial-$2
file=kernel/locking/rwlock_mr3.c
grep -qx CONFIG_RWLOCK_PI_PAIRED_MR_TEST=y kernel/.config
[[ -s spread/bzImage && -s short/mr3.c ]]
patch -s --batch --fuzz=0 -o spread/mr3.c short/mr3.c <"$lab/../spread.diff"
delta=$2
case $2 in
    trace) module=stats ;;
    screen) module=sweep ;;
    paired|fine) delta=paired; module=pairs ;;
    candidate|a128) module=plain ;;
esac
patch -s --batch --fuzz=0 -o "src/$file" "spread/mr3.c" <"$lab/$delta.diff"
if [[ $2 == fine ]]; then
    patch -s --batch --fuzz=0 "src/$file" <"$lab/fine.diff"
fi
make -s -C src O="$PWD/kernel" LOCALVERSION= -j"${JOBS:-16}" bzImage modules_prepare
cp kernel/vmlinux.symvers kernel/Module.symvers
mkdir -p "$out"
cp kernel/arch/x86/boot/bzImage "$out/"
patch -s --batch --fuzz=0 -o "$out/mix.c" "$lab/../../mix.c" <"$lab/../tail/module.diff"
if [[ $module != plain ]]; then
    patch -s --batch --fuzz=0 "$out/mix.c" <"$lab/$module.diff"
fi
if [[ $2 == fine ]]; then
    patch -s --batch --fuzz=0 "$out/mix.c" <"$lab/steps.diff"
fi
echo "obj-m := mix.o" >"$out/Makefile"
if [[ $2 == trace ]]; then echo "ccflags-y += -DTRACE_TAIL" >>"$out/Makefile"; fi
make -s -C kernel M="$out" LOCALVERSION= KCFLAGS=-Werror modules
sed "s|^file /mix.ko .*|file /mix.ko $out/mix.ko 0644 0 0|" short/guest.list >"$out/guest.list"
kernel/usr/gen_init_cpio -t 0 "$out/guest.list" | gzip -n >"$out/mix.gz"
