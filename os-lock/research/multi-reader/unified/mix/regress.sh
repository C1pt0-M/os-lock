#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
# Run the original integration guest with the same external modules on both
# kernels. Neither patch changes configuration, exports or data layout.
set -euo pipefail
lab=$(cd "$(dirname "$0")" && pwd)
[[ $# == 2 ]] || { echo "Usage: $0 BUILD LOG_DIR" >&2; exit 2; }
build=$(realpath "$1")
cmp "$build/candidate/bzImage" "$build/kernel/arch/x86/boot/bzImage"
eval_dir=$lab/../eval
"$eval_dir/prepare.sh" "$build"
for n in 0 1 2; do
    versions=(candidate short)
    if (( n == 1 )); then versions=(short candidate); fi
    for version in "${versions[@]}"; do
        logs=$2/$version
        mkdir -p "$logs"
        echo "$version run$n"
        "$eval_dir/boot.sh" "$build/$version/bzImage" "$build/eval.gz" "$logs/run$n.serial" "$n"
    done
done
for version in candidate short; do
    python3 "$eval_dir/check.py" "$2/$version"/run*.serial | tee "$2/$version/summary.txt"
done
