#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
set -euo pipefail
lab=$(cd "$(dirname "$0")" && pwd)
b=$(realpath "$1")
logs=$(realpath "$2")
names=(short batch)
for n in 0 1 2 3; do
    for cpu in 4 8; do
        for i in 0 1; do
            v=${names[(n+i)%2]}
            echo "$cpu vCPU round $n $v"
            MIX_CPUS=$cpu MIX_INITRD="$b/batch/mix.gz" \
                "$lab/boot.sh" "$b/$v" "$logs/final/$cpu/$v/$n" "$((n%3))"
        done
    done
done
(cd "$b" && sha256sum kernel/.config {short,batch}/bzImage batch/mix.{ko,gz}) >"$logs/final/build-id.txt"
