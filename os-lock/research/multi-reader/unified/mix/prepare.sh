#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
set -euo pipefail
lab=$(cd "$(dirname "$0")" && pwd)
[[ $# == 2 && $2 =~ ^(base|diag|screen|tune|eight|short|candidate)$ ]] || { echo "Usage: $0 BUILD_DIR base|diag|screen|tune|eight|short|candidate" >&2; exit 2; }
cd "$1"
out=$PWD/$2
mkdir -p "$out"
if [[ $2 == base ]]; then
    grep -qx '#define MR3_RETRIES 256' src/kernel/locking/rwlock_mr3.c
    [[ ! -e base/mr3.c ]]
    cp src/kernel/locking/rwlock_mr3.c base/mr3.c
fi
if [[ $2 == eight ]]; then
    sed 's/num_online_cpus() != 4/num_online_cpus() != 8/' "$lab/mix.c" >"$out/mix.c"
    grep -q 'num_online_cpus() != 8' "$out/mix.c"
elif [[ $2 == screen || $2 == tune ]]; then
    patch -s --batch --fuzz=0 -o "$out/mix.c" "$lab/mix.c" <"$lab/$2-module.diff"
else
    cp "$lab/mix.c" "$out/"
fi
echo 'obj-m := mix.o' >"$out/Makefile"
if [[ $2 =~ ^(diag|screen|tune)$ ]]; then echo 'ccflags-y += -DDIAG' >>"$out/Makefile"; fi
make -s -C kernel M="$out" LOCALVERSION= KCFLAGS=-Werror modules
cp kernel/arch/x86/boot/bzImage "$out/"
cat >"$out/guest.list" <<LIST
dir /bin 0755 0 0
dir /proc 0555 0 0
dir /sys 0555 0 0
dir /dev 0755 0 0
nod /dev/console 0600 0 0 c 5 1
nod /dev/null 0666 0 0 c 1 3
file /bin/busybox /bin/busybox 0755 0 0
file /init $lab/guest 0755 0 0
file /mix.ko $out/mix.ko 0644 0 0
LIST
kernel/usr/gen_init_cpio -t 0 "$out/guest.list" | gzip -n >"$out/mix.gz"
(cd "$out" && sha256sum bzImage mix.gz mix.ko mix.c >build-id.txt)
