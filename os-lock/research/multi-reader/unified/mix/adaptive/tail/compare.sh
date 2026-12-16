#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
# Four balanced orders. Each policy occupies each position once.
set -euo pipefail
lab=$(cd "$(dirname "$0")" && pwd)
[[ $# == 2 ]] || exit 2
cmp "$1/wide/mix.ko" "$1/cap/mix.ko"
for n in 0 1 2 3; do
    case $n in
        0) versions=(short spread cap wide) ;;
        1) versions=(spread wide short cap) ;;
        2) versions=(wide cap spread short) ;;
        3) versions=(cap short wide spread) ;;
    esac
    for cpu in 4 8; do
        for v in "${versions[@]}"; do
            echo "round=$n cpu=$cpu $v"
            MIX_CPUS=$cpu MIX_INITRD="$1/wide/mix.gz" \
                "$lab/../../boot.sh" "$1/$v" "$2/final/$cpu/$n/$v" "$((n % 3))"
        done
    done
done
python3 "$lab/report.py" final "$2/final" | tee "$2/final/summary.txt"
python3 -B "$lab/windows.py" "$2/final" >"$2/final/windows.csv"
