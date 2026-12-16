#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
set -euo pipefail
lab=$(cd "$(dirname "$0")" && pwd)
[[ $# == 2 ]] || { echo "Usage: $0 IMAGES LOG_DIR" >&2; exit 2; }
for n in 0 1 2; do
    case $n in
        0) versions=(base short candidate) ;;
        1) versions=(candidate base short) ;;
        2) versions=(short candidate base) ;;
    esac
    for version in "${versions[@]}"; do
        echo "$version run$n"
        "$lab/boot.sh" "$1/$version" "$2/$version" "$n"
    done
done
python3 "$lab/check.py" "$2"/{base,short,candidate}
