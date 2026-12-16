#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
set -euo pipefail
lab=$(cd "$(dirname "$0")" && pwd)
b=$(realpath "$1")
logs=$(realpath "$2")
cd "$b"
# Adapt only the disposable copy made by unified/build.sh.
u=$b/src/os-lock/research/multi-reader/unified
[[ -s batch/bzImage && -s group-probe/bzImage && $(realpath "$u") == "$u" && ! "$u/check.py" -ef "$lab/../../check.py" ]] || exit 2
sed -i 's/"remove_waiter"/"unlink_rt_waiter"/' "$u/check.py"
sed -i 's/-accel tcg,thread=multi -cpu max/-accel kvm -cpu host/g' \
    "$u"/{boot.sh,eval/boot.sh,mix/loads.sh}
sed -i 's#kernel/arch/x86/boot/bzImage#batch/bzImage#g' "$u"/{run.sh,eval/prepare.sh}
sed -i 's/^paths=(base short candidate)/paths=(short batch)/; s/for i in 0 1 2;/for i in 0 1;/; s/(i + 3 - n) % 3/(i + n) % 2/' "$u/mix/loads.sh"
sed -i "s/'base', 'short', 'candidate'/'short', 'batch'/" "$u/mix/loads.py"
"$u/run.sh" "$b"
mkdir "$logs/special"
cp {trace4,single,quad,eight}.serial build-id.txt "$logs/special/"
"$u/eval/prepare.sh" "$b"
cp eval/build-id.txt "$logs/eval-id.txt"
"$u/eval/boot.sh" batch/bzImage eval.gz "$logs/batch.serial" 0 | tee "$logs/batch.txt"
"$u/mix/loads.sh" "$b" "$logs/loads"
names=(short batch)
for n in 0 1 2; do
    for i in 0 1; do
        v=${names[(i+n)%2]}
        MIX_CPUS=4 MIX_INITRD="$b/short/mix.gz" "$lab/boot.sh" "$b/$v" "$logs/original/$v" "$n"
    done
done
sha256sum {short,batch}/bzImage short/mix.gz >"$logs/original/build-id.txt"
python3 "$lab/../check.py" "$logs/original"/{short,batch} | tee "$logs/original/summary.txt"
