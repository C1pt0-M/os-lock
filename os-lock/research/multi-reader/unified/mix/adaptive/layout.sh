#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
# Compare the size of the real registry symbol under the same x86 configuration.
set -euo pipefail
lab=$(cd "$(dirname "$0")" && pwd)
[[ $# == 1 ]] || exit 2
cd "$1"
out=$(mktemp -d "$PWD/adapt-layout.XXXXXXXX")
cp short/mr3.c "$out/short.c"
for v in spread feedback; do
    patch -s --batch --fuzz=0 -o "$out/$v.c" short/mr3.c <"$lab/$v.diff"
done
printf 'obj-m := short.o spread.o feedback.o\nccflags-y += -I%s/src/kernel/locking\n' "$PWD" >"$out/Makefile"
make -s -C kernel M="$out" LOCALVERSION= KCFLAGS=-Werror short.o spread.o feedback.o
for v in short spread feedback; do
    size=$(nm -S "$out/$v.o" | awk '$4 == "mr3_tables" {print $2}')
    [[ -n $size ]]
    echo "$v registry bytes per possible CPU $((16#$size))"
    (( 16#$size == 512 ))
done
