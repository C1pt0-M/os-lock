#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
# Reuse the original suite 3 on the three paired implementations only.
set -euo pipefail
lab=$(cd "$(dirname "$0")" && pwd)
[[ $# == 2 || ( $# == 3 && $3 =~ ^--(adaptive|admission)$ ) ]] || {
    echo "Usage: $0 BUILD NEW_LOG_DIR [--adaptive|--admission]" >&2
    exit 2
}
paths=(base short candidate)
if [[ ${3:-} == --adaptive ]]; then paths=(short spread feedback); fi
if [[ ${3:-} == --admission ]]; then paths=(short initial-a128 admit-passes); fi
b=$(realpath "$1")
logs=$(realpath -m "$2")
mkdir "$logs"
cd "$b"
[[ -s eval/rc.ko && -f eval/guest.list ]]
sed '/^insmod \/four.ko/,$d' "$lab/../eval/guest" >eval/loads
echo 'run 3 2' >> eval/loads
sed -e "s|^file /init .*|file /init $b/eval/loads 0755 0 0|" -e '/^file \/four.ko/d' \
    eval/guest.list >eval/loads.list
kernel/usr/gen_init_cpio -t 0 eval/loads.list | gzip -n >loads.gz
sha256sum loads.gz eval/rc.ko "${paths[@]/%//bzImage}" >"$logs/build-id.txt"
for n in 0 1 2; do
    for i in 0 1 2; do
        version=${paths[(i + 3 - n) % 3]}
        echo "$version run$n"
        log=$logs/$version$n.serial
        timeout -k 4s 110s qemu-system-x86_64 -accel tcg,thread=multi -cpu max -smp 4 -m 2G \
            -kernel "$version/bzImage" -initrd loads.gz -nographic -no-reboot -nic none \
            -append "console=ttyS0 rdinit=/init loglevel=7 oops=panic panic=1" </dev/null 2>&1 |
            tr -d '\r' >"$log"
        grep -qx 'GUEST_EXIT=0' "$log" || { tail -12 "$log"; exit 1; }
    done
done
python3 "$lab/loads.py" "$logs" "${@:3}" | tee "$logs/summary.txt"
