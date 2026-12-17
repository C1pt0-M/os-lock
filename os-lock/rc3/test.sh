#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
# Usage: test.sh RC3_TO_RC8_OR_RC10_TO_RC14_FAULT_OUTPUT NEW_OUTPUT
set -euo pipefail
export LC_ALL=C
here=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd -P)
[[ $# == 2 ]] || { echo 'Usage: test.sh RC3_TO_RC8_OR_RC10_TO_RC14_FAULT_OUTPUT NEW_OUTPUT' >&2; exit 2; }
build=$(realpath -e -- "$1/build")
out=$(realpath -m -- "$2")
[[ $build$out != *[[:space:]]* && $out != "${here%/os-lock/rc3}/"* ]]
version=$(<"$build/include/config/kernel.release")
[[ $version == *-proj63-rc[345678]-fault || $version == *-proj63-rc1[0-4]-fault ]]
for flag in RWLOCK_PI_PAIRED_MR_TEST PROVE_LOCKING DEBUG_RT_MUTEXES DEBUG_ATOMIC_SLEEP KASAN_GENERIC; do
    grep -qx "CONFIG_${flag}=y" "$build/.config"
done
mkdir -- "$out"
cp "$here/pressure.c" "$out/"
cd "$out"
if [[ $version == *-rc[45678]-fault || $version == *-proj63-rc1[0-4]-fault ]]; then
    patch -s --batch --fuzz=0 pressure.c <"$here/../rc4/parallel.diff"
fi
echo 'obj-m := pressure.o' >Makefile
make -s -C "$build" M="$out" LOCALVERSION= KCFLAGS=-Werror modules
cat >init <<'INIT'
#!/bin/busybox sh
set -eu
[ "$$" = 1 ] || exit 2
trap 'rc=$?; echo GUEST_EXIT=$rc; /bin/busybox poweroff -f' EXIT
/bin/busybox insmod /pressure.ko
/bin/busybox rmmod pressure
INIT
cat >list <<LIST
dir /bin 0755 0 0
dir /dev 0755 0 0
nod /dev/console 0600 0 0 c 5 1
nod /dev/null 0666 0 0 c 1 3
file /init $out/init 0755 0 0
file /bin/busybox /bin/busybox 0755 0 0
file /pressure.ko $out/pressure.ko 0644 0 0
LIST
"$build/usr/gen_init_cpio" -t 0 list | gzip -n >test.gz
kernel="$build/arch/x86/boot/bzImage"
sha256sum "$kernel" "$build/.config" pressure.c pressure.ko test.gz >SHA256SUMS
cpus=(1 4 8)
if [[ $version == *-rc7-fault ]]; then cpus=(1 2 4 8); fi
if [[ $version == *-rc8-fault || $version == *-proj63-rc1[0-4]-fault ]]; then cpus=(1 2 3 4 8); fi
for n in "${cpus[@]}"; do
    echo "Testing $version on $n vCPU"
    log="pressure-$n.serial"
    timeout -k 5s 180s qemu-system-x86_64 -accel kvm -cpu host -m 3G -smp "$n" \
        -nographic -no-reboot -nic none -kernel "$kernel" -initrd test.gz \
        -append 'console=ttyS0 rdinit=/init loglevel=7 oops=panic panic=1' \
        </dev/null 2>&1 | tr -d '\r' >"$log"
    grep -Fq "Linux version $version " "$log"
    grep -Fq 'KernelAddressSanitizer initialized' "$log"
    grep -Fq "RC3_TEST cpus=$n " "$log"
    grep -F 'RC3_CHAIN reader=49 downstream=49' "$log"
    grep -F 'RC3_DONATE pending=18 deep=49 loan=49 slot1=49 slot2=49 guarded=49' "$log"
    if grep -E 'WARNING:|BUG:|Call Trace:|KASAN:|Oops:|Kernel panic|lockup|_FAIL|possible circular locking|inconsistent lock state|turning off the locking correctness validator|blocked for more than' "$log"; then
        exit 1
    fi
    diff -u <(seq -f 'PRESSURE,%g,PASS' 0 31) <(sed -n 's/^.*] \(PRESSURE,.*\)$/\1/p' "$log")
    if [[ $version == *-rc[45678]-fault || $version == *-proj63-rc1[0-4]-fault ]]; then
        grep -F 'RC4_PARALLEL banked=64 pending=65 first=49 last=49' "$log"
        diff -u <(seq -f 'PARALLEL,%g,PASS' 0 31) <(sed -n 's/^.*] \(PARALLEL,.*\)$/\1/p' "$log")
    fi
    [[ $(grep '^GUEST_EXIT=' "$log") == GUEST_EXIT=0 ]]
    grep -q 'reboot: Power down' "$log"
    echo "PASS $n vCPU x 32 rounds"
done
