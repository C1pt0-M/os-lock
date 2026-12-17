#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
set -euo pipefail
[[ $# == 3 || $# == 4 ]] || { echo 'Usage: cancel.sh BUILD MODULE_DIR NEW_OUTPUT [ROUNDS]' >&2; exit 2; }
here=$(cd "$(dirname "$0")" && pwd)
build=$(realpath -e "$1")
modules=$(realpath -e "$2")
out=$(realpath -m "$3")
rounds=${4:-100}
[[ $rounds =~ ^[1-9][0-9]{0,2}$ && $modules$out$here != *[[:space:]]* ]]
kernel=$build/arch/x86/boot/bzImage
san=0
if grep -qx 'CONFIG_KCSAN=y' "$build/.config"; then san=1; fi
mkdir "$out"
cd "$out"
cat >list <<LIST
dir /bin 0755 0 0
dir /dev 0755 0 0
dir /proc 0555 0 0
dir /sys 0755 0 0
nod /dev/console 0600 0 0 c 5 1
nod /dev/null 0666 0 0 c 1 3
nod /dev/kmsg 0600 0 0 c 1 11
file /init $here/cancel-init 0755 0 0
file /bin/busybox /bin/busybox 0755 0 0
file /paired.ko $modules/paired.ko 0644 0 0
file /state.ko $modules/state.ko 0644 0 0
LIST
"$build/usr/gen_init_cpio" -t 0 list | gzip -n >initrd.gz
sha256sum "$kernel" "$build/.config" "$modules"/{paired.c,paired.ko,state.ko} initrd.gz >SHA256SUMS
version=$(<"$build/include/config/kernel.release")
status=0
for mode in default periodic; do
    extra=
    if [[ $mode == periodic ]]; then extra=' nohz=off'; fi
    echo "Testing $version on 2 vCPUs ($mode, $rounds rounds per suite)"
    timeout -k 5s "$((120 + 2*rounds))s" qemu-system-x86_64 -accel kvm -cpu host -smp 2 -m 3G \
        -nographic -no-reboot -nic none -kernel "$kernel" -initrd initrd.gz \
        -append "console=ttyS0 rdinit=/init loglevel=7 oops=panic panic=1 ROUNDS=$rounds SAN=$san$extra" \
        </dev/null 2>&1 | tr -d '\r' >"$mode.serial"
    python3 -B "$here/check-cancel.py" "$mode.serial" "$version" "$rounds" "$san" || status=1
done
exit "$status"
