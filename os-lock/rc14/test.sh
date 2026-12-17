#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0
set -euo pipefail
[[ $# == 1 ]] || { echo 'Usage: test.sh PATCHED_SOURCE' >&2; exit 2; }
here=$(cd "$(dirname "$0")" && pwd)
tmp=$(mktemp -d)
trap 'rm -rf -- "$tmp"' EXIT
# Extract the slow-path helpers, including only the DEBUG_RT_MUTEXES setter.
sed -n -e '/^static inline unsigned long rt_mutex_owner_tag(/,/^}/p' \
       -e '/^static inline void clear_rt_mutex_waiters(/,/^}/p' \
       -e '/^# define rt_mutex_cmpxchg_release/,/^#endif/ {
               /^static inline void mark_rt_mutex_waiters(/,/^}/p
           }' \
       -e '/^static void mark_wakeup_next_waiter(/,/^}/p' \
       -e '/^bool __sched __rt_mutex_futex_unlock(/,/^}/p' \
       "$1/kernel/locking/rtmutex.c" >"$tmp/owner.h"
for tag in 0 8; do
    "${HOSTCC:-cc}" -std=c11 -O2 -Wall -Wextra -Werror -I"$tmp" \
        -DRT_MUTEX_PI_TAG=${tag}UL "$here/owner.c" -o "$tmp/owner"
    "$tmp/owner"
done
