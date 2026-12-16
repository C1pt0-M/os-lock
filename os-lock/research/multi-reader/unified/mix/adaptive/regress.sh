#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
# Run from a tree where feedback was built last. No change to exported types.
set -euo pipefail
lab=$(cd "$(dirname "$0")" && pwd)
[[ $# == 2 ]] || { echo "Usage: $0 BUILD LOG_DIR" >&2; exit 2; }
u=$(realpath "$lab/../..")
b=$(realpath "$1")
logs=$(realpath "$2")
cmp "$b/kernel/arch/x86/boot/bzImage" "$b/feedback/bzImage"
"$u/eval/prepare.sh" "$b"
"$lab/../loads.sh" "$b" "$logs/loads" --adaptive
for v in spread feedback; do
    echo "$v integration"
    "$u/eval/boot.sh" "$b/$v/bzImage" "$b/eval.gz" "$logs/$v.serial" 0 |
        tee "$logs/$v.txt"
done
"$u/run.sh" "$b"
mkdir "$logs/special-feedback"
cp "$b"/{trace4,single,quad,eight}.serial "$logs/special-feedback/"
"$u/boot.sh" "$b/spread/bzImage" "$b/probe.gz" "$logs/special-spread"
(cd "$b" && sha256sum kernel/.config {short,spread,feedback,pilot}/bzImage \
    {short,eight,pilot}/mix.{ko,gz} eval.gz probe.gz loads.gz) >"$logs/build-id.txt"
