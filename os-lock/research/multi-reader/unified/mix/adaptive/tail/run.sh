#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
set -euo pipefail
lab=$(cd "$(dirname "$0")" && pwd)
[[ $# == 2 ]] || { echo "Usage: $0 NEW_COMPACT_BUILD NEW_LOG_DIR" >&2; exit 2; }
mkdir "$2"
b=$(realpath "$1")
logs=$(realpath "$2")
"$lab/../../prepare.sh" "$b" base
"$lab/../../rebuild.sh" "$b" short
"$lab/../build.sh" "$b" spread
"$lab/build.sh" "$b" trace
"$lab/probe.sh" "$b" "$logs"
python3 "$lab/report.py" probe "$logs/probe" | tee "$logs/probe/summary.txt"
"$lab/matched.sh" "$b" "$logs"
for v in wide cap; do "$lab/build.sh" "$b" "$v"; done
"$lab/compare.sh" "$b" "$logs"
"$lab/regress.sh" "$b" "$logs"
"$lab/verify.sh" "$logs"
