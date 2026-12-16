#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
# Build the three exact header sets using this kernel's generated config.
set -euo pipefail
lab=$(cd "$(dirname "$0")" && pwd)
[[ $# == 1 ]] || { echo "Usage: $0 FIT_BUILD_DIR" >&2; exit 2; }
cd "$1"
k=$PWD/kernel
s=$PWD/src
grep -qx CONFIG_RWLOCK_PI_PAIRED_SPILL=y "$k/.config"
d=$(mktemp -d "$PWD/layout.XXXXXXXX")
trap 'rm -rf -- "$d"' EXIT
cd "$d"
mkdir fit
# Only copy the files touched by either delta.
while read -r file; do
    (cd "$s"; cp --parents "$file" "$d/fit/")
done < <(awk '/^\+\+\+ b\// {print substr($2,3)}' "$lab/fit.diff")
cp -r fit compact
patch -s -R -d compact -p1 --batch --fuzz=0 <"$lab/fit.diff"
cp -r compact spill
patch -s -d spill -p1 --batch --fuzz=0 <"$lab/../spill/task-guard.diff"
cat >Makefile <<'END'
obj-m := inspect.o
LINUXINCLUDE := -I$(src)/$(variant)/arch/x86/include -I$(src)/$(variant)/include $(LINUXINCLUDE)
END
declare -A baseline
for variant in compact spill fit; do
    for fault in on off; do
        {
            if [[ $fault == off ]]; then echo '#undef CONFIG_RWLOCK_PI_PAIRED_MR_TEST'; fi
            if [[ $variant == compact ]]; then echo '#undef CONFIG_RWLOCK_PI_PAIRED_SPILL'; fi
            echo '#include <linux/rwlock_pi.h>'
            echo 'char task[sizeof(struct task_struct)];'
            echo 'char thread[offsetof(struct task_struct, thread)];'
            echo 'char fpu[offsetof(struct thread_struct, fpu)];'
            echo 'char fixed_state[sizeof(((struct task_struct *)0)->thread.fpu.state)];'
            echo 'char state[offsetof(struct task_struct, thread.fpu.state)];'
            echo 'char pair[sizeof(struct rwlock_pi_pair)];'
            echo 'char guard[sizeof(struct mr3_guard)];'
            echo 'char pi_top[offsetof(struct task_struct, pi_top_task)];'
            if [[ $variant == fit ]]; then
                echo 'char embedded[sizeof(struct mr3_node)];'
                echo 'char offset[offsetof(struct thread_struct, paired_spill)];'
            fi
        } >inspect.c
        make -s -C "$k" M="$PWD" variant="$variant" KCFLAGS=-Werror LOCALVERSION= inspect.o
        row=$(nm -S -t d inspect.o | awk '/ B / {printf "%s=%d ",$4,$2}')
        printf '%s test=%s %s\n' "$variant" "$fault" "$row"
        common=$(nm -S -t d inspect.o | awk '$3 == "B" && $4 != "embedded" && $4 != "offset" {print $4,$2}')
        if [[ $variant == compact ]]; then baseline[$fault]=$common; fi
        if [[ $variant == spill ]]; then [[ $row == *'task=7104 '* ]]; fi
        if [[ $variant == fit ]]; then
            [[ $row == *'task=7040 '* && $row == *'embedded=40 '* && $row == *'offset=152 '* ]]
            [[ $common == "${baseline[$fault]}" ]]
        fi
    done
done
nm -S -t d "$k/kernel/locking/rwlock_pi.o" | awk '/ b pair_reserve(_map)?$/ {printf "%s=%d\n",$4,$2}'
