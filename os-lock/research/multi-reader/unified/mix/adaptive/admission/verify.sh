#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
set -euo pipefail
lab=$(cd "$(dirname "$0")" && pwd)
u=$(realpath "$lab/../../..")
[[ $# == 1 ]] || exit 2
logs=$(realpath "$1")
python3 -B "$lab/check_bad.py" "$logs"
python3 -B "$lab/windows.py" "$logs" | diff -u "$logs/windows.csv" -
for stage in probe matrix final; do
    python3 -B "$lab/check.py" "$stage" "$logs/$stage" | diff -u "$logs/$stage/summary.txt" -
done
python3 "$lab/bound_check.py" "$logs/bound" | diff -u "$logs/bound/summary.txt" -
python3 "$lab/../../check.py" "$logs/original"/{short,spread,initial-a128,admit-passes} |
    diff -u "$logs/original/summary.txt" -
python3 "$u/eval/check.py" "$logs/passes.serial" | diff -u "$logs/passes.txt" -
python3 "$u/check.py" "$logs/special"
python3 "$lab/../../loads.py" "$logs/loads" --admission | diff -u "$logs/loads/summary.txt" -
echo "Admission checks passed."
