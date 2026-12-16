#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
set -euo pipefail
lab=$(cd "$(dirname "$0")" && pwd)
[[ $# == 1 ]] || { echo "Usage: $0 BUILD_DIR" >&2; exit 2; }
cd "$1"
[[ -s kernel/arch/x86/boot/bzImage && -s kernel/Module.symvers ]]
mkdir -p probe
cp "$lab"/{edge,cost}.c probe/
patch --batch --fuzz=0 -o probe/join_test.c "$lab/../chain/join_test.c" <"$lab/port-join.diff"
patch --batch --fuzz=0 -o probe/pair_matrix.c "$lab/../../../pi_matrix.c" <"$lab/port-matrix.diff"
profile=()
if grep -qx CONFIG_RWLOCK_PI_PAIRED_SPILL=y kernel/.config; then
    profile=(--spill)
    for item in edge:edge chain:join_test; do
        patch --batch --fuzz=0 "probe/${item#*:}.c" <"$lab/spill/${item%:*}.diff"
    done
    if [[ -f src/include/linux/rwlock_mr_types.h ]]; then
        profile=(--fit)
        for item in edge:edge chain:join_test; do
            patch --batch --fuzz=0 "probe/${item#*:}.c" <"$lab/fit/${item%:*}.diff"
        done
    fi
fi
echo 'obj-m := join_test.o edge.o pair_matrix.o cost.o' >probe/Makefile
make -C kernel M="$PWD/probe" LOCALVERSION= KCFLAGS=-Werror modules
nm -u probe/join_test.ko >imports.txt
if grep -Eq ' (mr3_|pi_(read|write)_)' imports.txt; then exit 1; fi
if (( ${#profile[@]} )); then
    grep -q ' paired_mr_read_guarded$' imports.txt
    grep -q ' paired_mr_release_guarded$' imports.txt
fi
awk '/ paired_(read|write)_/ {print $2}' imports.txt | sort >paired.txt
diff -u <(printf 'paired_%s\n' {read,write}_{lock,trylock,unlock}) paired.txt
cat >guest.list <<LIST
dir /bin 0755 0 0
dir /proc 0555 0 0
dir /sys 0555 0 0
dir /dev 0755 0 0
nod /dev/console 0600 0 0 c 5 1
nod /dev/null 0666 0 0 c 1 3
file /bin/busybox /bin/busybox 0755 0 0
file /init $lab/guest 0755 0 0
file /pair_matrix.ko $PWD/probe/pair_matrix.ko 0644 0 0
file /cost.ko $PWD/probe/cost.ko 0644 0 0
file /edge.ko $PWD/probe/edge.ko 0644 0 0
file /join_test.ko $PWD/probe/join_test.ko 0644 0 0
LIST
kernel/usr/gen_init_cpio -t 0 guest.list | gzip -n >probe.gz
sha256sum kernel/.config kernel/arch/x86/boot/bzImage probe/join_test.ko probe/edge.ko probe/pair_matrix.ko probe/cost.ko probe.gz >build-id.txt
bash "$lab/boot.sh" kernel/arch/x86/boot/bzImage probe.gz . "${profile[@]}"
