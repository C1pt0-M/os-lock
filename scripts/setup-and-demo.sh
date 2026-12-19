#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
# Assemble an official Linux 5.10.274 tree with proj63 RC14 and invoke ./os-lock/rc14/demo.sh.
set -euo pipefail

repo=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd -P)

usage() {
    cat <<'EOF'
Usage:
  ./scripts/setup-and-demo.sh [OPTIONS] [verify|build|quick|full]

Options:
  --linux-src DIR    Use an existing vanilla linux-5.10.274 source directory (copied to workspace)
  --tarball FILE     Use an existing linux-5.10.274.tar.xz archive
  --workdir DIR      Directory for assembled tree and build output (default: $HOME/proj63-rc14-work)
  -h, --help         Show this help message

Examples:
  ./scripts/setup-and-demo.sh verify
  ./scripts/setup-and-demo.sh quick
  PI_ACCEL=kvm JOBS=8 ./scripts/setup-and-demo.sh full
  ./scripts/setup-and-demo.sh --linux-src /path/to/linux-5.10.274 verify
EOF
}

linux_src=""
tarball=""
workdir="${HOME}/proj63-rc14-work"
mode="quick"

while [[ $# -gt 0 ]]; do
    case "$1" in
        --linux-src) linux_src=$2; shift 2 ;;
        --tarball)   tarball=$2; shift 2 ;;
        --workdir)   workdir=$2; shift 2 ;;
        -h|--help)   usage; exit 0 ;;
        verify|build|quick|full) mode=$1; shift ;;
        *) echo "ERROR: unknown argument: $1" >&2; usage >&2; exit 2 ;;
    esac
done

workdir=$(realpath -m -- "$workdir")
[[ "$workdir" != *[[:space:]]* ]] || { echo "ERROR: workdir must not contain spaces: $workdir" >&2; exit 1; }

tree_dir="$workdir/linux-5.10.274-proj63"
build_dir="$workdir/build-rc14"
mkdir -p "$workdir"

download_tarball() {
    local dst="$1"
    local urls=(
        "https://mirrors.tuna.tsinghua.edu.cn/kernel/v5.x/linux-5.10.274.tar.xz"
        "https://mirrors.ustc.edu.cn/kernel.org/linux/kernel/v5.x/linux-5.10.274.tar.xz"
        "https://cdn.kernel.org/pub/linux/kernel/v5.x/linux-5.10.274.tar.xz"
    )
    for url in "${urls[@]}"; do
        echo "Downloading Linux 5.10.274 from $url ..."
        if command -v curl >/dev/null 2>&1; then
            if curl -fL --connect-timeout 20 --retry 2 -o "$dst.part" "$url"; then
                mv "$dst.part" "$dst"
                return 0
            fi
        elif command -v wget >/dev/null 2>&1; then
            if wget -T 20 -t 2 -O "$dst.part" "$url"; then
                mv "$dst.part" "$dst"
                return 0
            fi
        else
            echo "ERROR: install curl or wget, or pass --tarball / --linux-src" >&2
            exit 1
        fi
        rm -f "$dst.part"
    done
    echo "ERROR: failed to download linux-5.10.274.tar.xz from all mirrors" >&2
    exit 1
}

if [[ ! -f "$tree_dir/.proj63_prepared" ]]; then
    rm -rf "$tree_dir"
    mkdir -p "$tree_dir"
    if [[ -n "$linux_src" ]]; then
        [[ -d "$linux_src/kernel" ]] || { echo "ERROR: invalid --linux-src: $linux_src" >&2; exit 1; }
        echo "Copying vanilla Linux 5.10.274 from $linux_src ..."
        tar -C "$linux_src" --exclude=.git -cf - . | tar -C "$tree_dir" -xf -
    else
        if [[ -z "$tarball" ]]; then
            tarball="$workdir/linux-5.10.274.tar.xz"
            if [[ ! -f "$tarball" ]]; then
                download_tarball "$tarball"
            fi
        fi
        [[ -f "$tarball" ]] || { echo "ERROR: tarball not found: $tarball" >&2; exit 1; }
        echo "Extracting $tarball ..."
        tar -C "$tree_dir" --strip-components=1 -xf "$tarball"
    fi

    echo "Applying proj63 core base patch onto Linux 5.10.274 ..."
    (cd "$tree_dir" && patch --batch --fuzz=0 -p1 < "$repo/patches/00-core-base-5.10.274.patch")

    echo "Installing os-lock test suite and baseline config ..."
    cp "$repo/configs/OS_LOCK_BASELINE.config" "$tree_dir/OS_LOCK_BASELINE.config"
    cp "$repo/docs/OS_LOCK_README.md" "$tree_dir/OS_LOCK_README.md"
    cp "$repo/docs/OS_LOCK_BASELINE.md" "$tree_dir/OS_LOCK_BASELINE.md"
    cp -a "$repo/os-lock" "$tree_dir/os-lock"

    (cd "$tree_dir" && ./os-lock/rc14/demo.sh verify)
    touch "$tree_dir/.proj63_prepared"
    echo "Prepared proj63 RC14 workspace at: $tree_dir"
else
    echo "Reusing prepared workspace: $tree_dir"
fi

cd "$tree_dir"
if [[ "$mode" == "verify" ]]; then
    exec ./os-lock/rc14/demo.sh verify
else
    exec ./os-lock/rc14/demo.sh "$mode" "$build_dir"
fi
