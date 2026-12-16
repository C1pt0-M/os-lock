#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
set -euo pipefail
lab=$(cd "$(dirname "$0")" && pwd)
[[ $# == 1 ]] || { echo "Usage: $0 COMPACT_BUILD_DIR" >&2; exit 2; }
cd "$1"
grep -qx CONFIG_RWLOCK_PI_PAIRED_MR=y kernel/.config
if grep -qx CONFIG_RWLOCK_PI_PAIRED_SPILL=y kernel/.config; then exit 2; fi
mkdir -p eval
cp "$lab/four.c" eval/
patch --batch --fuzz=0 -o eval/rc.c "$lab/../../../../rwlock_pi_test.c" <"$lab/rc1.diff"
echo 'obj-m := rc.o four.o' >eval/Makefile
make -s -C kernel M="$PWD/eval" LOCALVERSION= KCFLAGS=-Werror modules
nm -u eval/rc.ko >eval/rc.imports
for role in read write; do
    for op in lock trylock unlock; do
        grep -q " paired_${role}_${op}$" eval/rc.imports
    done
done
if grep -q ' mr3_' eval/rc.imports; then exit 1; fi
cat >eval/guest.list <<LIST
dir /bin 0755 0 0
dir /proc 0555 0 0
dir /sys 0555 0 0
dir /dev 0755 0 0
nod /dev/console 0600 0 0 c 5 1
nod /dev/null 0666 0 0 c 1 3
file /bin/busybox /bin/busybox 0755 0 0
file /init $lab/guest 0755 0 0
file /rc.ko $PWD/eval/rc.ko 0644 0 0
file /four.ko $PWD/eval/four.ko 0644 0 0
LIST
kernel/usr/gen_init_cpio -t 0 eval/guest.list | gzip -n >eval.gz
sha256sum kernel/.config kernel/arch/x86/boot/bzImage eval/{rc,four}.ko eval.gz >eval/build-id.txt
