#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
set -euo pipefail
lab=$(cd "$(dirname "$0")" && pwd)
[[ $# == 2 ]] || exit 2
u=$(realpath "$lab/../../..")
b=$(realpath "$1")
logs=$(realpath "$2")
cmp "$b/kernel/arch/x86/boot/bzImage" "$b/cap/bzImage"

# Replay the original 400 ms measurement, including the other two paths.
for n in 0 1 2; do
    case $n in
        0) versions=(short spread wide cap) ;;
        1) versions=(spread cap short wide) ;;
        2) versions=(wide short cap spread) ;;
    esac
    for v in "${versions[@]}"; do
        echo "original $v run$n"
        MIX_CPUS=4 MIX_INITRD="$b/short/mix.gz" \
            "$lab/../../boot.sh" "$b/$v" "$logs/original/$v" "$n"
    done
done
python3 "$lab/../../check.py" "$logs/original"/{short,spread,wide,cap} |
    tee "$logs/original/summary.txt"

# Neither change modifies the ABI or the paired object layout.
"$u/eval/prepare.sh" "$b"
for v in wide cap; do
    echo "$v integration"
    "$u/eval/boot.sh" "$b/$v/bzImage" "$b/eval.gz" "$logs/$v.serial" 0 |
        tee "$logs/$v.txt"
done
"$u/run.sh" "$b"
mkdir "$logs/special-cap"
cp "$b"/{trace4,single,quad,eight}.serial "$logs/special-cap/"
"$u/boot.sh" "$b/wide/bzImage" "$b/probe.gz" "$logs/special-wide"
(cd "$b" && sha256sum kernel/.config {short,spread,wide,cap,trace}/bzImage \
    {short,wide,trace}/mix.{ko,gz} eval.gz probe.gz) >"$logs/build-id.txt"
