#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
# More independent boots for suite 3, using exactly the same module.
set -euo pipefail
b=$(realpath "$1")
logs=$(realpath "$2")/repeat
mkdir "$logs"
cd "$b"
sha256sum loads.gz eval/rc.ko {short,batch}/bzImage >"$logs/build-id.txt"
cmp "$logs/build-id.txt" "$logs/../loads/build-id.txt"
paths=(short batch)
for n in {0..11}; do
    for i in 0 1; do
        version=${paths[(i+n)%2]}
        echo "$version run$n"
        log=$logs/$version$n.serial
        timeout -k 4s 110s qemu-system-x86_64 -accel kvm -cpu host -smp 4 -m 2G \
            -kernel "$version/bzImage" -initrd loads.gz -nographic -no-reboot -nic none \
            -append "console=ttyS0 rdinit=/init loglevel=7 oops=panic panic=1" </dev/null 2>&1 |
            tr -d '\r' >"$log"
        grep -qx 'GUEST_EXIT=0' "$log" || { tail -12 "$log"; exit 1; }
    done
done
