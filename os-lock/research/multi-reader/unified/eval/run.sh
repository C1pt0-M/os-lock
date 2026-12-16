#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
set -euo pipefail
lab=$(cd "$(dirname "$0")" && pwd)
[[ $# == 1 ]] || { echo "Usage: $0 COMPACT_BUILD_DIR" >&2; exit 2; }
build=$(realpath "$1")
"$lab/prepare.sh" "$build"
"$lab/api.sh" "$build"
"$lab/layout.sh" "$build"
logs=$(mktemp -d "$build/assessment.XXXXXXXX")
echo "Logs in $logs"
for n in 0 1 2; do
    "$lab/boot.sh" "$build/kernel/arch/x86/boot/bzImage" "$build/eval.gz" "$logs/run$n.serial" "$n"
done
python3 "$lab/check.py" "$logs"/run*.serial
