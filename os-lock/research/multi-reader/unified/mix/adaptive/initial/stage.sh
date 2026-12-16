#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
set -euo pipefail
lab=$(cd "$(dirname "$0")" && pwd)
[[ $# == 3 && $3 =~ ^(trace|screen|paired|fine)$ ]] || exit 2
unset MIX_INITRD
"$lab/build.sh" "$1" "$3"
for cpu in 4 8; do
    for n in 0 1 2; do
        MIX_CPUS="$cpu" "$lab/../../boot.sh" "$1/initial-$3" "$2/$3/$cpu" "$n"
    done
done
(cd "$1" && sha256sum initial-"$3"/{bzImage,mix.ko,mix.gz}) >"$2/$3/build-id.txt"
