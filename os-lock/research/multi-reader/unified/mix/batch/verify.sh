#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
set -euo pipefail
lab=$(cd "$(dirname "$0")" && pwd)
u=$(realpath "$lab/../..")
logs=$(realpath "$1")
python3 -B "$lab/audit.py" "$logs" | diff -u "$logs/audit.txt" -
for t in final probe; do
    python3 -B "$lab/check.py" "$t" "$logs/$t" | diff -u "$logs/$t/summary.txt" -
done
python3 -B "$lab/../check.py" "$logs/original"/{short,batch} | diff -u "$logs/original/summary.txt" -
python3 -B "$u/eval/check.py" "$logs/batch.serial" | diff -u "$logs/batch.txt" -
# Only the cancellation frame moved into a common unlink helper.
sed 's/"remove_waiter"/"unlink_rt_waiter"/' "$u/check.py" | python3 -B - "$logs/special"
sed "s/'base', 'short', 'candidate'/'short', 'batch'/" "$lab/../loads.py" |
    python3 -B - "$logs/loads" | diff -u "$logs/loads/summary.txt" -
echo 'Batch checks passed.'
