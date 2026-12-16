#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
set -euo pipefail
lab=$(cd "$(dirname "$0")" && pwd)
[[ $# == 2 && -r /dev/kvm && -w /dev/kvm ]] || {
    echo "Usage: $0 NEW_BUILD NEW_LOGS (requires KVM)" >&2
    exit 2
}
b=$(realpath -m "$1")
logs=$(realpath -m "$2")
mkdir "$logs"
SPILL=0 "$lab/../../build.sh" "$b"
cp "$b/kernel/.config" "$logs/kernel.config"
"$lab/../prepare.sh" "$b" base
"$lab/../rebuild.sh" "$b" short
"$lab/build.sh" "$b" batch
"$lab/compare.sh" "$b" "$logs"
"$lab/probe.sh" "$b" "$logs"
"$lab/regress.sh" "$b" "$logs"
"$lab/bound.sh" "$b" "$logs"
"$lab/repeat.sh" "$b" "$logs"
for t in final probe; do
    python3 -B "$lab/check.py" "$t" "$logs/$t" | tee "$logs/$t/summary.txt"
done
python3 -B "$lab/audit.py" "$logs" | tee "$logs/audit.txt"
"$lab/verify.sh" "$logs"
