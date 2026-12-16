#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
set -euo pipefail
lab=$(cd "$(dirname "$0")" && pwd)
u=$(realpath "$lab/../../..")
[[ $# == 2 ]] || exit 2
b=$(realpath "$1")
logs=$(realpath "$2")
cmp "$b/kernel/arch/x86/boot/bzImage" "$b/admit-passes/bzImage"
"$u/eval/prepare.sh" "$b"
"$u/eval/boot.sh" "$b/admit-passes/bzImage" "$b/eval.gz" "$logs/passes.serial" 0 |
    tee "$logs/passes.txt"
"$u/run.sh" "$b"
mkdir "$logs/special"
cp "$b"/{trace4,single,quad,eight}.serial "$logs/special/"
versions=(short spread initial-a128 admit-passes)
for n in 0 1 2; do
    for i in 0 1 3 2; do
        v=${versions[(i+n)%4]}
        echo "Original module $n $v"
        MIX_CPUS=4 MIX_INITRD="$b/short/mix.gz" \
            "$lab/../../boot.sh" "$b/$v" "$logs/original/$v" "$n"
    done
done
python3 "$lab/../../check.py" "$logs/original"/{short,spread,initial-a128,admit-passes} |
    tee "$logs/original/summary.txt"
(cd "$b" && sha256sum short/mix.{ko,gz} eval.gz probe.gz) >"$logs/build-id.txt"
