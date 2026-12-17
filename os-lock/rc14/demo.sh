#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
# Use the frozen contest profile, without changing the historical runners.
set -euo pipefail
repo=$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd -P)
cd "$repo"
frozen=os-lock/rc14/frozen
usage() {
    echo 'Usage: ./os-lock/rc14/demo.sh [quick|full|build|verify] [OUTPUT_DIR]'
}
mode=${1:-quick}
case "$mode" in
    -h|--help) usage; exit 0 ;;
    quick|full|build|verify) ;;
    *) usage >&2; exit 2 ;;
esac
[[ $# -le 2 ]] || { usage >&2; exit 2; }
sha256sum --quiet -c "$frozen/SHA256SUMS"
sha256sum --quiet -c "$frozen/series.sha256"
sha256sum --quiet -c "$frozen/base.sha256"
echo 'RC14 contest inputs verified'
if [[ $mode == verify && $# -lt 2 ]]; then exit 0; fi

out=$(realpath -m -- "${2:-$HOME/proj63-rc14-build}")
demo=$out/demo
if [[ ! -e $out && $mode != verify ]]; then
    ./os-lock/build-contest.sh rc14 "$out"
fi
cmp "$frozen/series.sha256" "$out/patches.sha256"
(cd "$out/source" && sha256sum --quiet -c "$repo/$frozen/effective.sha256")
(cd "$demo" && sha256sum --quiet -c SHA256SUMS)
(cd "$demo/modules" && sha256sum --quiet -c "$repo/$frozen/modules.sha256")
grep -qx 'CONFIG_LOCALVERSION="-proj63-rc14"' "$demo/.config"
./scripts/extract-ikconfig "$demo/bzImage" | cmp - "$demo/.config"
if ! cmp -s "$frozen/rc14.config" "$demo/.config"; then
    echo "Configuration differs from RC14. Check toolchain and diff $frozen/rc14.config $demo/.config" >&2
    if [[ $mode == verify ]]; then exit 1; fi
fi
echo "RC14 build: $out"
case "$mode" in
    verify|build) exit 0 ;;
    quick) export PI_QUICK=1 ;;
    full) export PI_QUICK=0 ;;
esac
exec ./os-lock/run-pi-demo.sh --contest-rc2 --prebuilt "$demo/bzImage" "$demo/initramfs.cpio.gz"
