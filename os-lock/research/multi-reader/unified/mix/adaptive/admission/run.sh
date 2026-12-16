#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
set -euo pipefail
lab=$(cd "$(dirname "$0")" && pwd)
[[ $# == 2 ]] || { echo "Usage: $0 FRESH_COMPACT_BUILD NEW_LOG_DIR" >&2; exit 2; }
b=$(realpath "$1")
mkdir "$2"
logs=$(realpath "$2")
"$lab/../../prepare.sh" "$b" base
"$lab/../../rebuild.sh" "$b" short
"$lab/../build.sh" "$b" spread
"$lab/../initial/build.sh" "$b" a128
for v in probe matrix; do
    "$lab/stage.sh" "$b" "$logs" "$v"
    python3 -B "$lab/check.py" "$v" "$logs/$v" | tee "$logs/$v/summary.txt"
done
"$lab/build.sh" "$b" passes
"$lab/bound.sh" "$b" "$logs"
python3 "$lab/bound_check.py" "$logs/bound" | tee "$logs/bound/summary.txt"
"$lab/final.sh" "$b" "$logs"
python3 -B "$lab/windows.py" "$logs" >"$logs/windows.csv"
python3 -B "$lab/check.py" final "$logs/final" | tee "$logs/final/summary.txt"
"$lab/regress.sh" "$b" "$logs"
"$lab/../../loads.sh" "$b" "$logs/loads" --admission
"$lab/verify.sh" "$logs"
