#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
set -euo pipefail
lab=$(cd "$(dirname "$0")" && pwd)
[[ $# == 2 && $2 =~ ^(diag|screen|short|candidate)$ ]] || { echo "Usage: $0 BUILD_DIR diag|screen|short|candidate" >&2; exit 2; }
cd "$1"
file=kernel/locking/rwlock_mr3.c
grep -qx 'CONFIG_RWLOCK_PI_PAIRED_MR=y' kernel/.config
[[ -s base/bzImage && -f base/mr3.c && -f "src/$file" ]]
delta=$2
if [[ $2 == screen || $2 == diag ]]; then delta=diagnose; fi
patch -s --batch --fuzz=0 -o "src/$file" base/mr3.c <"$lab/$delta.diff"
if [[ $2 == screen ]]; then
    patch -s --batch --fuzz=0 "src/$file" <"$lab/screen.diff"
fi
make -s -C src O="$PWD/kernel" LOCALVERSION= -j"${JOBS:-12}" bzImage modules_prepare
cp kernel/vmlinux.symvers kernel/Module.symvers
"$lab/prepare.sh" "$PWD" "$2"
