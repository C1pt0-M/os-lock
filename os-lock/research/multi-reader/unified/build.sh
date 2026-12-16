#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
set -euo pipefail
lab=$(cd "$(dirname "$0")" && pwd)
repo=$(cd "$lab/../../../.." && pwd)
[[ $# == 1 ]] || { echo "Usage: $0 NEW_DIR" >&2; exit 2; }
out=$(realpath -m -- "$1")
[[ "$out" != "$repo" && "$out" != "$repo/"* && "$repo$out" != *[[:space:]]* ]] || exit 2
case ${SPILL:-0} in
    0) localver=-proj63-compact ;;
    1) localver=-proj63-spill ;;
    fit) localver=-proj63-fit ;;
    *) echo "SPILL must be 0, 1 or fit" >&2; exit 2 ;;
esac
mkdir "$out"
mkdir "$out"/{src,kernel}
tar -C "$repo" --exclude=.git -cf - . | tar -C "$out/src" -xf -
cd "$out/src"
for delta in "$lab/../mr-v7.diff" "$lab/../chain/b3-on-mr.diff" "$lab/paired-mr.diff"; do
    patch -p1 --fuzz=0 --batch <"$delta"
done
if [[ ${SPILL:-0} == 1 ]]; then
    patch -p1 --fuzz=0 --batch <"$lab/spill/task-guard.diff"
elif [[ ${SPILL:-0} == fit ]]; then
    patch -p1 --fuzz=0 --batch <"$lab/fit/fit.diff"
fi
k="$out/kernel"
cp OS_LOCK_BASELINE.config "$k/.config"
scripts/config --file "$k/.config" --set-str LOCALVERSION "$localver" \
    -d LOCALVERSION_AUTO -e MUTEX_PI -e RWSEM_PI -e RWLOCK_PI \
    -d RWSEM_PI_SCHED_BOOST -e RWLOCK_PI_MULTI -e RWLOCK_PI_PAIRED \
    -e RWLOCK_PI_PAIRED_MR -e RWLOCK_PI_PAIRED_MR_TEST
if [[ ${SPILL:-0} != 0 ]]; then
    scripts/config --file "$k/.config" -e RWLOCK_PI_PAIRED_SPILL
fi
make O="$k" LOCALVERSION= olddefconfig
if [[ ${SPILL:-0} != 0 ]]; then
    grep -qx CONFIG_RWLOCK_PI_PAIRED_SPILL=y "$k/.config"
fi
for opt in MUTEX_PI RWSEM_PI RWLOCK_PI RWLOCK_PI_PAIRED RWLOCK_PI_MULTI RWLOCK_PI_PAIRED_MR RWLOCK_PI_PAIRED_MR_TEST; do
    grep -qx "CONFIG_${opt}=y" "$k/.config"
done
make O="$k" LOCALVERSION= -j"${JOBS:-8}" bzImage modules_prepare
if [[ ! -s $k/Module.symvers ]]; then cp "$k/vmlinux.symvers" "$k/Module.symvers"; fi
