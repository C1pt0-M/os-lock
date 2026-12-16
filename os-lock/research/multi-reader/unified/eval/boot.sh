#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
set -euo pipefail
lab=$(cd "$(dirname "$0")" && pwd)
order=${4:-0}
[[ ( $# == 3 || $# == 4 ) && $order =~ ^[012]$ && ! -e $3 ]] || { echo "Usage: $0 BZIMAGE EVAL.GZ NEW_LOG [0|1|2]" >&2; exit 2; }
timeout -k 5s 240s qemu-system-x86_64 -accel tcg,thread=multi -cpu max -smp 4 -m 2G \
    -kernel "$1" -initrd "$2" -nographic -no-reboot -nic none \
    -append "console=ttyS0 rdinit=/init loglevel=7 oops=panic panic=1 ORDER=$order" </dev/null 2>&1 |
    tr -d '\r' >"$3"
grep -qx 'GUEST_EXIT=0' "$3" || { tail -12 "$3"; exit 1; }
python3 "$lab/check.py" "$3"
