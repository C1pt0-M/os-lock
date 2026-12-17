#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
# Usage: phases.sh RC8_OR_RC10_TO_RC11_FAULT_OUTPUT NEW_OUTPUT
set -euo pipefail
export LC_ALL=C
here=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd -P)
[[ $# == 2 ]] || { echo 'Usage: phases.sh RC8_OR_RC10_TO_RC11_FAULT_OUTPUT NEW_OUTPUT' >&2; exit 2; }
build=$(realpath -e -- "$1/build")
out=$(realpath -m -- "$2")
[[ $build$out != *[[:space:]]* && $out != "${here%/os-lock/rc8}/"* ]]
version=$(<"$build/include/config/kernel.release")
[[ $version == *-proj63-rc8-fault || $version == *-proj63-rc1[012]-fault ]]
for flag in RWLOCK_PI_PAIRED_MR_TEST PROVE_LOCKING DEBUG_RT_MUTEXES DEBUG_ATOMIC_SLEEP KASAN_GENERIC; do
    grep -qx "CONFIG_${flag}=y" "$build/.config"
done
mkdir -- "$out"
cp "$here/phases.c" "$out/"
cd "$out"
echo 'obj-m := phases.o' >Makefile
make -s -C "$build" M="$out" LOCALVERSION= KCFLAGS=-Werror modules
cat >init <<'INIT'
#!/bin/busybox sh
set -eu
[ "$$" = 1 ] || exit 2
trap 'rc=$?; echo GUEST_EXIT=$rc; /bin/busybox poweroff -f' EXIT
/bin/busybox insmod /phases.ko
/bin/busybox rmmod phases
INIT
cat >list <<LIST
dir /bin 0755 0 0
dir /dev 0755 0 0
nod /dev/console 0600 0 0 c 5 1
nod /dev/null 0666 0 0 c 1 3
file /init $out/init 0755 0 0
file /bin/busybox /bin/busybox 0755 0 0
file /phases.ko $out/phases.ko 0644 0 0
LIST
"$build/usr/gen_init_cpio" -t 0 list | gzip -n >test.gz
kernel="$build/arch/x86/boot/bzImage"
sha256sum "$kernel" "$build/.config" phases.c phases.ko test.gz >SHA256SUMS
for n in 3 4; do
    echo "Testing $version on $n vCPU"
    log="phases-$n.serial"
    timeout -k 5s 180s qemu-system-x86_64 -accel kvm -cpu host -m 3G -smp "$n" \
        -nographic -no-reboot -nic none -kernel "$kernel" -initrd test.gz \
        -append 'console=ttyS0 rdinit=/init loglevel=7 oops=panic panic=1' \
        </dev/null 2>&1 | tr -d '\r' >"$log"
    grep -Fq "Linux version $version " "$log"
    grep -Fq 'KernelAddressSanitizer initialized' "$log"
    grep -Fq "RC8_PHASE_PASS cpus=$n" "$log"
    if grep -Eq 'WARNING:|BUG:|Call Trace:|KASAN:|Oops:|Kernel panic|lockup|_FAIL|possible circular locking|inconsistent lock state|turning off the locking correctness validator|blocked for more than' "$log"; then
        exit 1
    fi
    [[ $(grep '^GUEST_EXIT=' "$log") == GUEST_EXIT=0 ]]
    grep -q 'reboot: Power down' "$log"
    echo "PASS $n vCPU x 24 phases"
done
