#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
set -euo pipefail
lab=$(cd "$(dirname "$0")" && pwd)
[[ $# == 2 ]] || exit 2
logs=$(realpath "$2")/bound
cd "$1"
mkdir "$logs" bound
cp "$lab/bound.c" bound/
echo 'obj-m := bound.o' > bound/Makefile
make -s -C kernel M="$PWD/bound" LOCALVERSION= KCFLAGS=-Werror modules
sed -e 's@insmod /mix.ko .*@insmod /bound.ko@' -e 's/rmmod mix/rmmod bound/' "$lab/../../guest" >bound/guest
sed -e "s|^file /mix.ko .*|file /bound.ko $PWD/bound/bound.ko 0644 0 0|" \
    -e "s|^file /init .*|file /init $PWD/bound/guest 0755 0 0|" short/guest.list >bound/guest.list
kernel/usr/gen_init_cpio -t 0 bound/guest.list | gzip -n >bound/guest.gz
sha256sum admit-passes/bzImage bound/{guest.gz,bound.ko} >"$logs/build-id.txt"
for n in 1 4 8; do
    log="$logs/$n.serial"
    timeout -k 3s 90s qemu-system-x86_64 -accel tcg,thread=multi -cpu max -smp "$n" -m 2G \
        -kernel admit-passes/bzImage -initrd bound/guest.gz -nographic -no-reboot -nic none \
        -append "console=ttyS0 rdinit=/init loglevel=7 oops=panic panic=1" </dev/null 2>&1 |
        tr -d '\r' >"$log"
    grep -qx GUEST_EXIT=0 "$log" || { tail -15 "$log"; exit 1; }
    grep "BOUND_PASS cpus=$n" "$log"
done
