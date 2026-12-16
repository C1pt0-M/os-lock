#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
set -euo pipefail
lab=$(cd "$(dirname "$0")" && pwd)
[[ $# == 2 ]] || exit 2
unset MIX_INITRD
"$lab/build.sh" "$1" matched
for n in 0 1 2; do
    MIX_CPUS=4 "$lab/../../boot.sh" "$1/matched" "$2/matched" "$n"
done
(cd "$1" && sha256sum matched/{bzImage,mix.gz,mix.ko}) >"$2/matched/build-id.txt"
python3 "$lab/report.py" matched "$2/matched" | tee "$2/matched/summary.txt"
