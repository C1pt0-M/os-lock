#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
set -euo pipefail
[[ $# == 1 ]] || { echo "Usage: $0 LOG_DIR" >&2; exit 2; }
lab=$(cd "$(dirname "$0")" && pwd)
u=$(realpath "$lab/../../..")
logs=$(realpath "$1")
python3 "$lab/report.py" probe "$logs/probe" | diff -u "$logs/probe/summary.txt" -
python3 "$lab/report.py" matched "$logs/matched" | diff -u "$logs/matched/summary.txt" -
python3 "$lab/report.py" final "$logs/final" | diff -u "$logs/final/summary.txt" -
python3 -B "$lab/windows.py" "$logs/final" | diff -u "$logs/final/windows.csv" -
python3 "$lab/../../check.py" "$logs/original"/{short,spread,wide,cap} |
    diff -u "$logs/original/summary.txt" -
for v in wide cap; do
    python3 "$u/eval/check.py" "$logs/$v.serial" | diff -u "$logs/$v.txt" -
    python3 "$u/check.py" "$logs/special-$v"
done
echo 'All tail checks passed.'
