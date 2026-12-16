#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
set -euo pipefail
lab=$(cd "$(dirname "$0")" && pwd)
[[ $# == 2 ]] || exit 2
unset MIX_INITRD
for n in 0 1 2; do
    for cpu in 4 8; do
        echo "pilot $cpu vCPU run$n"
        MIX_CPUS=$cpu "$lab/../boot.sh" "$1/pilot" "$2/pilot/$cpu" "$n"
    done
done
