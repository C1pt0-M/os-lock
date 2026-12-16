#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
set -euo pipefail
lab=$(cd "$(dirname "$0")" && pwd)
[[ $# == 2 ]] || exit 2
b=$(realpath "$1")
logs=$(realpath "$2")
"$lab/build.sh" "$b" a128
"$lab/build.sh" "$b" candidate
cmp "$b/initial-a128/mix.ko" "$b/initial-candidate/mix.ko"
versions=(short spread initial-candidate initial-a128)
for n in 0 1 2 3; do
    for cpu in 4 8; do
        for i in 0 1 3 2; do
            v=${versions[(n+i)%4]}
            echo "Independent boot $n $cpu $v"
            MIX_CPUS=$cpu MIX_INITRD="$b/initial-candidate/mix.gz" \
                "$lab/../../boot.sh" "$b/$v" "$logs/final/$cpu/$v/$n" "$((n%3))"
        done
    done
done
(cd "$b" && sha256sum kernel/.config {short,spread,initial-candidate,initial-a128}/bzImage \
    initial-candidate/mix.{ko,gz}) >"$logs/final/build-id.txt"
