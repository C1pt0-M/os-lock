#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
set -euo pipefail
lab=$(cd "$(dirname "$0")" && pwd)
[[ $# == 3 || ( $# == 4 && ( $4 == --spill || $4 == --fit ) ) ]] || { echo "Usage: $0 BZIMAGE PROBE.GZ LOG_DIR [--spill|--fit]" >&2; exit 2; }
kernel=$1 initrd=$2 logs=$3
mkdir -p "$logs"
boot_probe() {
    local name=$1 cpus=$2 rounds=$3 stacks=$4
    timeout -k 3s 100s qemu-system-x86_64 -accel tcg,thread=multi -cpu max -smp "$cpus" -m 2G \
       -kernel "$kernel" -initrd "$initrd" -nographic -no-reboot -nic none \
       -append "console=ttyS0 rdinit=/init loglevel=7 oops=panic panic=1 ROUNDS=$rounds STACKS=$stacks" \
       </dev/null 2>&1 | tr -d '\r' >"$logs/$name.serial"
    grep "JOIN_PASS rounds=$rounds cpus=$cpus" "$logs/$name.serial"
    grep -qx 'GUEST_EXIT=0' "$logs/$name.serial"
    if grep -Eq 'WARNING:|BUG:|Oops:|Kernel panic|JOIN_FAIL|EDGE_FAIL|MATRIX_FAIL' "$logs/$name.serial"; then exit 1; fi
}
boot_probe trace4 4 1 1
boot_probe single 1 20 0
boot_probe quad 4 20 0
boot_probe eight 8 20 0
python3 "$lab/check.py" "$logs" "${@:4}"
