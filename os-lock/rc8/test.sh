#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0
# Compile the same policy header that is used by the two kernel slow paths.
set -euo pipefail
[[ $# == 1 ]] || { echo 'Usage: test.sh RC8_PATCHED_SOURCE' >&2; exit 2; }
here=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd -P)
tmp=$(mktemp -d)
trap 'rm -rf -- "$tmp"' EXIT
"${HOSTCC:-cc}" -std=c11 -O2 -Wall -Wextra -Werror -I"$1/kernel/locking" \
    "$here/policy.c" -o "$tmp/policy"
"$tmp/policy"
