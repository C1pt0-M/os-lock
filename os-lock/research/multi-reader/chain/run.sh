#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
set -euo pipefail
lab=$(cd "$(dirname "$0")" && pwd)
[[ $# == 1 ]] || { echo "Usage: $0 BUILD_DIR" >&2; exit 2; }
cd "$1"
[[ -s kernel/arch/x86/boot/bzImage && -s kernel/Module.symvers ]]
mkdir -p probe
cp "$lab/join_test.c" probe/
echo 'obj-m := join_test.o' >probe/Makefile
make -C kernel M="$PWD/probe" LOCALVERSION= KCFLAGS=-Werror modules
nm -u probe/join_test.ko | awk '/ paired_/ {print $2}' | sort >paired.txt
diff -u <(printf 'paired_%s\n' {read,write}_{lock,trylock,unlock}) paired.txt
cat >guest.list <<LIST
dir /bin 0755 0 0
dir /proc 0555 0 0
dir /sys 0555 0 0
dir /dev 0755 0 0
nod /dev/console 0600 0 0 c 5 1
nod /dev/null 0666 0 0 c 1 3
file /bin/busybox /bin/busybox 0755 0 0
file /init $lab/guest 0755 0 0
file /join_test.ko $PWD/probe/join_test.ko 0644 0 0
LIST
kernel/usr/gen_init_cpio -t 0 guest.list | gzip -n >probe.gz
sha256sum kernel/.config kernel/arch/x86/boot/bzImage probe/join_test.ko probe.gz >build-id.txt
bash "$lab/boot.sh" kernel/arch/x86/boot/bzImage probe.gz .
