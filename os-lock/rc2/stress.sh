#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
# Reuse the exact modules in a published RC2 initramfs.
set -euo pipefail
[[ $# == 3 && $3 =~ ^([2-9]|[1-5][0-9]|60)$ ]] || {
    echo "Usage: $0 BUILD NEW_LOG_DIR SECONDS_PER_CASE (2..60)" >&2
    exit 2
}
here=$(cd "$(dirname "$0")" && pwd)
b=$(realpath "$1")
logs=$(realpath -m "$2")
mkdir "$logs"
(cd "$b/demo" && sha256sum -c SHA256SUMS)
grep -qx CONFIG_RWLOCK_PI_PAIRED_MR=y "$b/demo/.config"
tmp=$(mktemp -d)
trap 'rm -r -- "$tmp"' EXIT
cat >"$tmp/stress" <<'GUEST'
#!/bin/busybox sh
set -eu
export PATH=/bin
/bin/busybox --install -s /bin
trap 'rc=$?; echo GUEST_EXIT=$rc; poweroff -f' EXIT
mount -t proc proc /proc
mount -t sysfs sysfs /sys
insmod /queue.ko
rmmod queue
insmod /paired.ko suite=7 kind=2 reliability_secs="$DURATION"
rmmod paired
insmod /state.ko
rmmod state
GUEST
echo "file /stress $tmp/stress 0755 0 0" >"$tmp/list"
cat "$b/demo/initramfs.cpio.gz" >"$tmp/guest.gz"
"$b/build/usr/gen_init_cpio" -t 0 "$tmp/list" | gzip -n >>"$tmp/guest.gz"
log=$logs/8.serial
timeout -k 5s "$((3*9*$3+90))" qemu-system-x86_64 -accel kvm -cpu host -smp 8 -m 2G \
    -kernel "$b/demo/bzImage" -initrd "$tmp/guest.gz" -nographic -no-reboot -nic none \
    -append "console=ttyS0 rdinit=/stress loglevel=7 oops=panic panic=1 DURATION=$3" \
    </dev/null 2>&1 | tr -d '\r' >"$log"
python3 -B "$here/check.py" "$log" --stress "$3"
