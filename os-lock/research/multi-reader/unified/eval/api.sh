#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
# Compile API boundaries without running invalid operations in the kernel.
set -euo pipefail
[[ $# == 1 ]] || { echo "Usage: $0 COMPACT_BUILD_DIR" >&2; exit 2; }
cd "$1"
mkdir -p api/off api/mod
k=$PWD/kernel
s=$PWD/src
off=$PWD/api/off
mod=$PWD/api/mod
echo 'obj-m := example.o' >"$mod/Makefile"
cp "$k/.config" "$off/.config"
"$s/scripts/config" --file "$off/.config" -d RWLOCK_PI_PAIRED -d RWLOCK_PI_PAIRED_MR -d RWLOCK_PI_PAIRED_MR_TEST
make -s -C "$s" O="$off" LOCALVERSION= olddefconfig
grep -qx '# CONFIG_RWLOCK_PI_PAIRED is not set' "$off/.config"
grep -qx 'CONFIG_RWLOCK_PI_MULTI=y' "$off/.config"
make -s -C "$s" O="$off" LOCALVERSION= -j"${JOBS:-8}" modules_prepare kernel/locking/rwlock_pi.o fs/exec.o
compile() {
    make -s -C "$1" M="$mod" LOCALVERSION= KCFLAGS=-Werror example.o
}
cat >"$mod/example.c" <<'CODE'
#include <linux/rwlock_pi.h>
static DEFINE_PAIRED_RWLOCK(pair);
static DEFINE_NATIVE_RWLOCK(spin);
static DEFINE_RWLOCK(ordinary);
void test(unsigned long flags)
{
	read_lock_irqsave(&ordinary, flags);
	read_unlock_irqrestore(&ordinary, flags);
	write_lock_bh(&spin);
	write_unlock_bh(&spin);
	read_lock(&pair);
	read_unlock(&pair.front);
	write_lock(&pair.front);
	write_unlock(&pair);
	if (read_trylock(&pair))
		read_unlock(&pair);
	if (write_trylock(&pair))
		write_unlock(&pair);
}
CODE
compile "$off"
if nm "$mod/example.o" "$off/kernel/locking/rwlock_pi.o" "$off/fs/exec.o" | grep -E ' (paired_|__rwlock_init_paired)'; then exit 1; fi
echo 'B3 off, MR on, ordinary + native + paired callers compiled, no paired imports'
mkdir -p api/enabled
cp "$mod/Makefile" "$mod/example.c" api/enabled/
mod=$PWD/api/enabled
compile "$k"
nm -u "$mod/example.o" >api/imports.txt
for role in read write; do
    for op in lock trylock unlock; do grep -q " paired_${role}_${op}$" api/imports.txt; done
done
echo 'B3 on, MR on, six paired imports and spin-only IRQ/BH compiled'
reject() {
    cat >"$mod/example.c" <<CODE
#include <linux/rwlock_pi.h>
void bad(void) { $2 }
CODE
    if compile "$k" >"api/$1.log" 2>&1; then echo "unexpected success: $1"; exit 1; fi
    grep -Eq "error: .*($3)" "api/$1.log"
    echo "rejected $1"
}
reject bare_init 'rwlock_t a; rwlock_init_paired(&a);' 'incompatible pointer type|BUILD_BUG_ON failed'
reject native_init 'rwlock_native_t a; rwlock_init_paired(&a);' 'incompatible pointer type|BUILD_BUG_ON failed'
reject pair_irq 'struct rwlock_pi_pair a; unsigned long f; rwlock_init_paired(&a); read_lock_irqsave(&a, f); read_unlock_irqrestore(&a, f);' 'BUILD_BUG_ON failed'
reject pair_bh 'struct rwlock_pi_pair a; rwlock_init_paired(&a); write_lock_bh(&a); write_unlock_bh(&a);' 'BUILD_BUG_ON failed'
reject copy 'rwlock_native_t a; struct rwlock_pi_pair p; rwlock_init_paired(&p); a = p.front; read_lock(&a);' 'incompatible types'
