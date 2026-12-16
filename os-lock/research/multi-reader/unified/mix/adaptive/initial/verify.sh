#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
set -euo pipefail
lab=$(cd "$(dirname "$0")" && pwd)
u=$(realpath "$lab/../../..")
[[ $# == 1 ]] || exit 2
logs=$(realpath "$1")
python3 -B "$lab/check_parser.py" "$logs"
for stage in trace screen paired final fine; do
    python3 "$lab/report.py" "$stage" "$logs/$stage" | diff -u "$logs/$stage/summary.txt" -
done
python3 "$lab/../../check.py" "$logs/original"/{short,spread,initial-a128,initial-candidate} |
    diff -u "$logs/original/summary.txt" -
python3 "$u/eval/check.py" "$logs/local.serial" | diff -u "$logs/local.txt" -
python3 "$u/eval/check.py" "$logs/a128.serial" | diff -u "$logs/a128.txt" -
python3 "$u/check.py" "$logs/special"
python3 "$u/check.py" "$logs/special-a128"
echo "Initial retry checks passed."
