#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
set -euo pipefail
lab=$(cd "$(dirname "$0")" && pwd)
repo=$(cd "$lab/../../../.." && pwd)
[[ $# == 1 ]] || { echo "Usage: $0 NEW_DIR" >&2; exit 2; }
out=$(realpath -m -- "$1")
[[ "$out" != "$repo" && "$out" != "$repo/"* && "$repo$out" != *[[:space:]]* ]] || exit 2
mkdir "$out"
mkdir "$out"/{src,kernel}
tar -C "$repo" --exclude=.git -cf - . | tar -C "$out/src" -xf -
cd "$out/src"
patch -p1 --fuzz=0 --batch <"$lab/../mr-v7.diff"
patch -p1 --fuzz=0 --batch <"$lab/b3-on-mr.diff"
k="$out/kernel"
cp OS_LOCK_BASELINE.config "$k/.config"
scripts/config --file "$k/.config" --set-str LOCALVERSION -proj63-join \
    -d LOCALVERSION_AUTO -e MUTEX_PI -e RWSEM_PI -e RWLOCK_PI \
    -d RWSEM_PI_SCHED_BOOST -e RWLOCK_PI_MULTI -e RWLOCK_PI_PAIRED
make O="$k" LOCALVERSION= olddefconfig
for opt in MUTEX_PI RWSEM_PI RWLOCK_PI RWLOCK_PI_PAIRED RWLOCK_PI_MULTI; do
    grep -qx "CONFIG_${opt}=y" "$k/.config"
done
make O="$k" LOCALVERSION= -j"${JOBS:-8}" bzImage modules_prepare
if [[ ! -s $k/Module.symvers ]]; then cp "$k/vmlinux.symvers" "$k/Module.symvers"; fi
