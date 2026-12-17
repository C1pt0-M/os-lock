#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
# Build outside the tree. The optional MR patch is applied to a private copy.
set -euo pipefail
export LC_ALL=C
repo=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd -P)
fail() { printf 'ERROR: %s\n' "$*" >&2; exit 1; }
[[ $# == 2 ]] || fail 'Usage: build-contest.sh core|mr|rc2|rc2-debug|rc2-short|rc3|rc3-debug|rc3-fault|rc4|rc4-fault|rc4-perf|rc5|rc5-fault|rc5-perf|rc6|rc6-fault|rc6-perf|rc7|rc7-fault|rc7-perf|rc8|rc8-fault|rc8-perf|rc10|rc10-fault|rc10-perf|rc11|rc11-fault|rc11-perf|rc12|rc12-fault|rc12-perf|rc13|rc13-fault|rc13-perf|rc14|rc14-fault|rc14-perf NEW_OUTPUT_DIR'
out=$(realpath -m -- "$2")
[[ $out != "$repo" && $out != "$repo/"* && "$repo$out" != *[[:space:]]* ]] ||
    fail 'Use a new directory outside the source tree. Paths must not contain whitespace.'
src=$repo
profile=--contest
version=-proj63-rc1
opts=()
case $1 in
    core) ;;
    mr) profile=--contest-mr; version+=-mr; opts=(-e RWLOCK_PI_MULTI) ;;
    rc2|rc2-debug|rc2-short|rc3|rc3-debug|rc3-fault|rc4|rc4-fault|rc4-perf|rc5|rc5-fault|rc5-perf|rc6|rc6-fault|rc6-perf|rc7|rc7-fault|rc7-perf|rc8|rc8-fault|rc8-perf|rc10|rc10-fault|rc10-perf|rc11|rc11-fault|rc11-perf|rc12|rc12-fault|rc12-perf|rc13|rc13-fault|rc13-perf|rc14|rc14-fault|rc14-perf)
        profile=--contest-rc2
        version=-proj63-$1
        opts=(-e RWLOCK_PI_MULTI -e RWLOCK_PI_PAIRED -e RWLOCK_PI_PAIRED_MR
              -d RWLOCK_PI_PAIRED_MR_TEST)
        if [[ $1 == *-fault || $1 == *-perf ]]; then
            opts=(-e RWLOCK_PI_MULTI -e RWLOCK_PI_PAIRED -e RWLOCK_PI_PAIRED_MR
                  -e RWLOCK_PI_PAIRED_MR_TEST)
            if [[ $1 == *-fault ]]; then opts+=(-e KASAN -e KASAN_GENERIC -e KASAN_OUTLINE); fi
        fi
        if [[ $1 == *-debug || $1 == *-fault ]]; then
            opts+=(-e DEBUG_KERNEL -e PROVE_LOCKING -e DEBUG_RT_MUTEXES
                   -e DEBUG_ATOMIC_SLEEP -e DEBUG_LIST -e DEBUG_PREEMPT)
        fi ;;
    *) fail 'Unknown profile.' ;;
esac
jobs=${JOBS:-8}
[[ $jobs =~ ^[1-9][0-9]*$ ]] || fail 'JOBS must be a positive integer.'
[[ $(uname -m) == x86_64 ]] || fail 'This build profile uses a native x86-64 toolchain.'
[[ -x /bin/busybox ]] || fail 'Install busybox-static.'
mkdir -- "$out"
build=$out/build
mkdir "$build"
if [[ $1 != core ]]; then
    src=$out/source
    mkdir "$src"
    tar -C "$repo" --exclude=.git -cf - . | tar -C "$src" -xf -
    (
        cd "$src"
        lab=os-lock/research/multi-reader
        deltas=(mr-v7.diff)
        if [[ $profile == --contest-rc2 ]]; then
            deltas+=(chain/b3-on-mr.diff unified/paired-mr.diff unified/mix/short.diff)
            if [[ $1 != rc2-short ]]; then deltas+=(unified/mix/batch/batch.diff); fi
        fi
        for delta in "${deltas[@]}"; do
            patch --batch --fuzz=0 -p1 <"$lab/$delta"
            sha256sum "$lab/$delta" >>"$out/patches.sha256"
        done
        if [[ $1 == rc[345678]* || $1 == rc1[0-4]* ]]; then
            patch --batch --fuzz=0 -p1 <os-lock/rc3/track.diff
            sha256sum os-lock/rc3/track.diff >>"$out/patches.sha256"
        fi
        if [[ $1 == rc[45678]* || $1 == rc1[0-4]* ]]; then
            patch --batch --fuzz=0 -p1 <os-lock/rc4/deep.diff
            sha256sum os-lock/rc4/deep.diff >>"$out/patches.sha256"
        fi
        if [[ $1 == rc[5678]* || $1 == rc1[0-4]* ]]; then
            patch --batch --fuzz=0 -p1 <os-lock/rc5/handoff.diff
            sha256sum os-lock/rc5/handoff.diff >>"$out/patches.sha256"
        fi
        if [[ $1 == rc[678]* || $1 == rc1[0-4]* ]]; then
            patch --batch --fuzz=0 -p1 <os-lock/rc6/progress.diff
            sha256sum os-lock/rc6/progress.diff >>"$out/patches.sha256"
        fi
        if [[ $1 == rc[78]* || $1 == rc1[0-4]* ]]; then
            patch --batch --fuzz=0 -p1 <os-lock/rc7/budget.diff
            sha256sum os-lock/rc7/budget.diff >>"$out/patches.sha256"
        fi
        if [[ $1 == rc8* || $1 == rc1[0-4]* ]]; then
            patch --batch --fuzz=0 -p1 <os-lock/rc8/adaptive.diff
            sha256sum os-lock/rc8/adaptive.diff >>"$out/patches.sha256"
        fi
        if [[ $1 == rc1[0-4]* ]]; then
            patch --batch --fuzz=0 -p1 <os-lock/rc10/drain.diff
            sha256sum os-lock/rc10/drain.diff >>"$out/patches.sha256"
        fi
        if [[ $1 == rc1[1-4]* ]]; then
            patch --batch --fuzz=0 -p1 <os-lock/rc11/peer.diff
            sha256sum os-lock/rc11/peer.diff >>"$out/patches.sha256"
        fi
        if [[ $1 == rc1[234]* ]]; then
            patch --batch --fuzz=0 -p1 <os-lock/rc12/drain.diff
            sha256sum os-lock/rc12/drain.diff >>"$out/patches.sha256"
        fi
        if [[ $1 == rc1[34]* ]]; then
            patch --batch --fuzz=0 -p1 <os-lock/rc13/peers.diff
            sha256sum os-lock/rc13/peers.diff >>"$out/patches.sha256"
        fi
        if [[ $1 == rc14* ]]; then
            patch --batch --fuzz=0 -p1 <os-lock/rc14/owner.diff
            sha256sum os-lock/rc14/owner.diff >>"$out/patches.sha256"
        fi
    )
fi
cp "$repo/OS_LOCK_BASELINE.config" "$build/.config"
"$src/scripts/config" --file "$build/.config" --set-str LOCALVERSION "$version" \
    -d LOCALVERSION_AUTO -e MUTEX_PI -e RWSEM_PI -e RWLOCK_PI \
    -d RWSEM_PI_SCHED_BOOST "${opts[@]}"
make -C "$src" O="$build" LOCALVERSION= olddefconfig
if [[ $profile == --contest-rc2 ]]; then
    for ((i=0; i<${#opts[@]}; i+=2)); do
        if [[ ${opts[i]} == -e ]]; then
            grep -qx "CONFIG_${opts[i+1]}=y" "$build/.config" || fail "Missing ${opts[i+1]}"
        else
            ! grep -qx "CONFIG_${opts[i+1]}=y" "$build/.config" || fail "Unexpected ${opts[i+1]}"
        fi
    done
fi
make -C "$src" O="$build" LOCALVERSION= -j"$jobs" bzImage modules_prepare
if [[ ! -s $build/Module.symvers ]]; then cp "$build/vmlinux.symvers" "$build/Module.symvers"; fi
"$repo/os-lock/run-pi-demo.sh" "$profile" "$build" --prepare-only --out "$out/demo"
cp "$build/arch/x86/boot/bzImage" "$build/.config" "$out/demo/"
(cd "$out/demo" && sha256sum bzImage initramfs.cpio.gz .config > SHA256SUMS)
printf 'Prepared %s. Run the full test with:\n%s/os-lock/run-pi-demo.sh %s --prebuilt %s/demo/bzImage %s/demo/initramfs.cpio.gz\n' \
    "$1" "$repo" "$profile" "$out" "$out"
