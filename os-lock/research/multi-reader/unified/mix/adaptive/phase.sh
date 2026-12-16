#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
set -euo pipefail
lab=$(cd "$(dirname "$0")" && pwd)
[[ $# == 2 ]] || exit 2
unset MIX_INITRD
"$lab/build.sh" "$1" phase
for n in 0 1 2; do
    MIX_CPUS=8 "$lab/../boot.sh" "$1/phase" "$2/phase" "$n"
done
(cd "$1" && sha256sum phase/{bzImage,mix.ko,mix.gz}) >"$2/phase/build-id.txt"
python3 "$lab/phase.py" "$2/phase" | tee "$2/phase/summary.txt"
