#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
set -euo pipefail
lab=$(cd "$(dirname "$0")" && pwd)
[[ $# == 2 ]] || { echo "Usage: $0 BUILD LOG_DIR" >&2; exit 2; }
build=$(realpath "$1")
for n in 0 1 2; do
    case $n in
        0) variants=(short spread feedback) ;;
        1) variants=(feedback short spread) ;;
        2) variants=(spread feedback short) ;;
    esac
    for group in four eight; do
        cpus=4
        initrd=$build/short/mix.gz
        if [[ $group == eight ]]; then
            cpus=8
            initrd=$build/eight/mix.gz
        fi
        for v in "${variants[@]}"; do
            echo "$group $v run$n"
            MIX_CPUS=$cpus MIX_INITRD=$initrd "$lab/../boot.sh" "$build/$v" "$2/$group/$v" "$n"
        done
    done
done
for group in four eight; do
    python3 "$lab/../check.py" "$2/$group"/{short,spread,feedback} | tee "$2/$group/summary.txt"
done
