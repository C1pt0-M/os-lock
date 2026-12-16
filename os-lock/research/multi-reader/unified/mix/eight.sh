#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
set -euo pipefail
lab=$(cd "$(dirname "$0")" && pwd)
[[ $# == 2 ]] || { echo "Usage: $0 BUILD LOG_ROOT" >&2; exit 2; }
build=$(realpath "$1")
"$lab/prepare.sh" "$build" eight
MIX_CPUS=8 MIX_INITRD="$build/eight/mix.gz" "$lab/compare.sh" "$build" "$2/eight"
