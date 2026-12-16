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
for stage in trace screen paired final; do
    if [[ $stage == final ]]; then
        "$lab/final.sh" "$b" "$logs"
    else
        "$lab/stage.sh" "$b" "$logs" "$stage"
    fi
    python3 "$lab/report.py" "$stage" "$logs/$stage" | tee "$logs/$stage/summary.txt"
done
"$lab/regress.sh" "$b" "$logs"
"$lab/stage.sh" "$b" "$logs" fine
python3 "$lab/report.py" fine "$logs/fine" | tee "$logs/fine/summary.txt"
"$lab/verify.sh" "$logs"
