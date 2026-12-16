#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
set -euo pipefail
lab=$(cd "$(dirname "$0")" && pwd)
unset MIX_INITRD
"$lab/build.sh" "$1" probe
for cpu in 4 8; do
    for n in 0 1 2; do
        MIX_CPUS=$cpu "$lab/boot.sh" "$1/group-probe" "$2/probe/$cpu" "$n"
    done
done
(cd "$1" && sha256sum group-probe/{bzImage,mix.ko,mix.gz}) >"$2/probe/build-id.txt"
