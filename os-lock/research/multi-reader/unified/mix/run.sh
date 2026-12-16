#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
set -euo pipefail
lab=$(cd "$(dirname "$0")" && pwd)
[[ $# == 1 || ( $# == 2 && $2 == --diagnose ) ]] || {
    echo "Usage: $0 NEW_COMPACT_BUILD [--diagnose]" >&2
    exit 2
}
build=$(realpath "$1")
cd "$build"
grep -qx CONFIG_RWLOCK_PI_PAIRED_MR_TEST=y kernel/.config
if grep -qx CONFIG_RWLOCK_PI_PAIRED_SPILL=y kernel/.config; then exit 2; fi
logs=$(mktemp -d "$build/mix-logs.XXXXXXXX")
echo "Logs in $logs"
"$lab/prepare.sh" "$build" base
if [[ ${2:-} == --diagnose ]]; then
    "$lab/rebuild.sh" "$build" diag
    "$lab/rebuild.sh" "$build" screen
    "$lab/prepare.sh" "$build" tune
    for version in diag screen tune; do
        for n in 0 1 2; do
            "$lab/boot.sh" "$build/$version" "$logs/$version" "$n"
        done
        python3 "$lab/check.py" "$logs/$version"
    done
fi
for version in short candidate; do
    "$lab/rebuild.sh" "$build" "$version"
done
"$lab/compare.sh" "$build" "$logs"
