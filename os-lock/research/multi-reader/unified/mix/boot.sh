#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
set -euo pipefail
[[ $# == 3 ]] || { echo "Usage: $0 IMAGE_DIR LOG_DIR ORDER" >&2; exit 2; }
[[ $3 =~ ^[012]$ ]] || exit 2
cpus=${MIX_CPUS:-4}
[[ $cpus == 4 || $cpus == 8 ]] || exit 2
mkdir -p "$2"
log=$2/run$3.serial
[[ ! -e "$log" ]] || exit 2
timeout -k 4s 110s qemu-system-x86_64 -accel tcg,thread=multi -cpu max -smp "$cpus" -m 2G \
    -kernel "$1/bzImage" -initrd "${MIX_INITRD:-$1/mix.gz}" -nographic -no-reboot -nic none \
    -append "console=ttyS0 rdinit=/init loglevel=7 oops=panic panic=1 ORDER=$3" </dev/null 2>&1 |
    tr -d '\r' >"$log"
grep -qx 'GUEST_EXIT=0' "$log" || { tail -20 "$log"; exit 1; }
grep "MIX_PASS order=$3" "$log"
