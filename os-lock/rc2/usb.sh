#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
# Stage regular files only. Never choose a device or write a partition table.
set -euo pipefail
[[ $# -ge 2 ]] || { echo "Usage: $0 NEW_DIR RC2_BUILD [MORE_RC2_BUILDS...]"; exit 2; }
here=$(cd "$(dirname "$0")" && pwd)
loader=${EFI_LOADER:-/usr/lib/systemd/boot/efi/systemd-bootx64.efi}
[[ -r "$loader" ]] || { echo "Set EFI_LOADER to systemd-bootx64.efi" >&2; exit 2; }
out=$(realpath -m "$1")
shift
mkdir "$out"
mkdir -p "$out"/{EFI/BOOT,loader/entries,proj63}
cp "$loader" "$out/EFI/BOOT/BOOTX64.EFI"
echo PROJ63-RC2-LOGS >"$out/PROJ63.TAG"
tmp=$(mktemp -d)
trap 'rm -r -- "$tmp"' EXIT
index=0
for build in "$@"; do
    demo=$(realpath "$build/demo")
    (cd "$demo" && sha256sum -c SHA256SUMS)
    name=$(sed -n 's/^CONFIG_LOCALVERSION="-proj63-\(.*\)"$/\1/p' "$demo/.config")
    [[ $name =~ ^rc2(-debug|-short)?$ && ! -e "$out/proj63/$name.efi" ]] || exit 2
    for option in EFI_STUB DEVTMPFS FB_EFI FRAMEBUFFER_CONSOLE VFAT_FS USB_STORAGE; do
        grep -qx "CONFIG_$option=y" "$demo/.config"
    done
    cp "$demo/bzImage" "$out/proj63/$name.efi"
    echo "file /usb-init $here/usb-init 0755 0 0" >"$tmp/list"
    cat "$demo/initramfs.cpio.gz" >"$out/proj63/$name.gz"
    "$build/build/usr/gen_init_cpio" -t 0 "$tmp/list" | gzip -n >>"$out/proj63/$name.gz"
    for mode in quick full; do
        q=0
        [[ $mode != quick ]] || q=1
        file="$index-$name-$mode.conf"
        if [[ $index == 0 ]]; then
            printf 'default %s\ntimeout 15\neditor no\n' "$file" >"$out/loader/loader.conf"
        fi
        cat >"$out/loader/entries/$file" <<ENTRY
title Proj63 $name $mode
linux /proj63/$name.efi
initrd /proj63/$name.gz
options rdinit=/usb-init maxcpus=4 log_buf_len=4M printk.devkmsg=on console=ttyS0,115200n8 console=tty0 loglevel=7 PI_QUICK=$q
ENTRY
        index=$((index+1))
    done
done
(cd "$out" && sha256sum EFI/BOOT/* loader/loader.conf loader/entries/* proj63/* PROJ63.TAG >SHA256SUMS)
