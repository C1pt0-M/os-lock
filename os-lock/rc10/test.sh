#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0
set -euo pipefail
[[ $# == 1 ]] || { echo 'Usage: test.sh RC10_TO_RC13_PATCHED_SOURCE' >&2; exit 2; }
here=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd -P)
locking=$1/kernel/locking
tmp=$(mktemp -d)
trap 'rm -rf -- "$tmp"' EXIT
sed -En '/^#define MR3_(LAST_)?DRAIN_EXTRA /,/^}/p' "$locking/rwlock_mr3.c" >"$tmp/drain.h"
"${HOSTCC:-cc}" -std=c11 -O2 -Wall -Wextra -Werror -I"$locking" -I"$tmp" \
    "$here/drain.c" -o "$tmp/drain"
"$tmp/drain"
