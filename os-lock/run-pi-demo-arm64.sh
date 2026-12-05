#!/usr/bin/env bash
set -euo pipefail
export LC_ALL=C

fail() { printf 'ERROR: %s\n' "$*" >&2; exit 1; }
usage() {
    printf 'Usage: %s <arm64_build_dir> [--prepare-only] [--out <dir>]\n' "$0"
}
check_path() { [[ $1 != *[[:space:]]* ]] || fail "Whitespace in path: $1"; }

repo=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd -P)
prepare=false
out=
case ${1:-} in
    -h|--help) usage; exit 0 ;;
    ''|-*) usage >&2; exit 2 ;;
    *)
        build=$(realpath -e -- "$1")
        shift
        while (($#)); do
            case $1 in
                --prepare-only) prepare=true; shift ;;
                --out)
                    [[ $# -ge 2 && -n $2 ]] || { usage >&2; exit 2; }
                    out=$(realpath -m -- "$2"); shift 2 ;;
                *) usage >&2; exit 2 ;;
            esac
        done
        ;;
esac

check_path "$repo"
check_path "$build"
[[ $build != "$repo" && $build != "$repo/"* ]] || fail 'Use an out-of-tree kernel build.'
kernel="$build/arch/arm64/boot/Image"
[[ -s $kernel ]] || fail "Missing ARM64 kernel Image: $kernel"
if [[ ! -s $build/Module.symvers && -s $build/vmlinux.symvers ]]; then
    cp -- "$build/vmlinux.symvers" "$build/Module.symvers"
fi
for file in .config Module.symvers Makefile include/config/kernel.release; do
    [[ -s $build/$file ]] || fail "Missing $build/$file"
done
for opt in ARM64 MUTEX_PI RWSEM_PI RWLOCK_PI SMP MODULES MODULE_UNLOAD; do
    grep -qx "CONFIG_$opt=y" "$build/.config" || fail "CONFIG_$opt=y is required."
done
[[ -x $build/usr/gen_init_cpio ]] || fail 'Missing usr/gen_init_cpio; build Image first.'
command -v aarch64-linux-gnu-gcc >/dev/null || fail 'Missing aarch64-linux-gnu-gcc.'
if ! $prepare; then
    command -v qemu-system-aarch64 >/dev/null || fail 'Missing qemu-system-aarch64.'
fi

boost=false
if grep -qx "CONFIG_RWSEM_PI_SCHED_BOOST=y" "$build/.config"; then
    boost=true
fi

if [[ -z $out ]]; then
    tmp=$(realpath -e -- "${TMPDIR:-/tmp}")
    check_path "$tmp"
    [[ $tmp != "$repo" && $tmp != "$repo/"* ]] || fail 'TMPDIR must be outside the repository.'
    out=$(mktemp -d "$tmp/os-lock-pi-demo-arm64.XXXXXX")
else
    check_path "$out"
    [[ $out != "$repo" && $out != "$repo/"* ]] || fail 'Output must be outside the repository.'
    mkdir -- "$out" || fail '--out must be a new directory with an existing parent.'
fi
printf 'Output: %s\n' "$out"

mkdir -- "$out/modules"
cp -- "$repo"/os-lock/{Makefile,mutex_pi_test.c,rwsem_pi_test.c,rwlock_pi_test.c} "$out/modules/"
if ! make -C "$build" M="$out/modules" ARCH=arm64 CROSS_COMPILE=aarch64-linux-gnu- \
        LOCALVERSION= KCFLAGS=-Werror modules >"$out/build.log" 2>&1; then
    tail -n 30 "$out/build.log" >&2; fail 'ARM64 module build failed.'
fi

if $boost; then
    aarch64-linux-gnu-gcc -Wall -Wextra -Werror -O2 -static \
        "$repo/os-lock/rwsem_test_dl.c" -o "$out/rwsem-test-dl"
fi

cat >"$out/init.c" <<'EOF'
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <linux/reboot.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/reboot.h>
#include <sys/syscall.h>
#include <unistd.h>

static void print_sysfile(const char *tag, const char *path)
{
	char buf[128];
	int fd = open(path, O_RDONLY);
	ssize_t n;

	if (fd < 0) {
		printf("%s=unavailable\n", tag);
		return;
	}
	n = read(fd, buf, sizeof(buf) - 1);
	close(fd);
	if (n < 0)
		n = 0;
	while (n > 0 && (buf[n - 1] == '\n' || buf[n - 1] == '\r'))
		n--;
	buf[n] = '\0';
	printf("%s=%s\n", tag, buf);
	fflush(stdout);
}

static int run_mod(const char *name, const char *path, const char *mod,
		   const char *params)
{
	int fd = open(path, O_RDONLY);

	if (fd < 0) {
		printf("DEMO_FAIL,%s,open=%d\n", name, errno);
		fflush(stdout);
		return 1;
	}
	if (syscall(SYS_finit_module, fd, params, 0) != 0) {
		int e = errno;

		close(fd);
		printf("DEMO_FAIL,%s,insmod=%d\n", name, e);
		fflush(stdout);
		return 1;
	}
	close(fd);
	if (syscall(SYS_delete_module, mod, 0) != 0) {
		printf("DEMO_FAIL,%s,rmmod=%d\n", name, errno);
		fflush(stdout);
		return 1;
	}
	printf("DEMO_PASS,%s\n", name);
	fflush(stdout);
	return 0;
}

static void dump_stats(const char *path)
{
	char buf[1024];
	int fd = open(path, O_RDONLY);
	ssize_t n;

	if (fd < 0)
		return;
	printf("=== %s ===\n", path);
	while ((n = read(fd, buf, sizeof(buf))) > 0)
		fwrite(buf, 1, (size_t)n, stdout);
	close(fd);
	printf("=== END %s ===\n", path);
	fflush(stdout);
}

static void reset_stats(const char *path)
{
	int fd = open(path, O_WRONLY);

	if (fd < 0)
		return;
	if (write(fd, "0\n", 2) < 0)
		printf("STATS_RESET_WARN=%d\n", errno);
	close(fd);
}

int main(void)
{
	int rc = 0;

	if (mount("proc", "/proc", "proc", 0, NULL) != 0 ||
	    mount("sysfs", "/sys", "sysfs", 0, NULL) != 0) {
		printf("MOUNT_FAIL=%d\n", errno);
		rc = 1;
		goto out;
	}
	printf("ARCH=aarch64\n");
	print_sysfile("CPUS", "/sys/devices/system/cpu/online");
	print_sysfile("CLOCK", "/sys/devices/system/clocksource/clocksource0/current_clocksource");
	reset_stats("/proc/lock_pi_stats");

	rc |= run_mod("mutex", "/mutex_pi_test.ko", "mutex_pi_test", "");
	if (rc) goto out;
	rc |= run_mod("rwsem", "/rwsem_pi_test.ko", "rwsem_pi_test", "suite=0");
	if (rc) goto out;
	rc |= run_mod("rwsem-inversion-0", "/rwsem_pi_test.ko", "rwsem_pi_test", "suite=3 pi_mode=0");
	if (rc) goto out;
	rc |= run_mod("rwsem-inversion-1", "/rwsem_pi_test.ko", "rwsem_pi_test", "suite=3 pi_mode=1");
	if (rc) goto out;
	rc |= run_mod("rwlock-inversion-0", "/rwlock_pi_test.ko", "rwlock_pi_test", "suite=4 kind=0");
	if (rc) goto out;
	rc |= run_mod("rwlock-inversion-1", "/rwlock_pi_test.ko", "rwlock_pi_test", "suite=4 kind=1");
	if (rc) goto out;
	rc |= run_mod("rwlock", "/rwlock_pi_test.ko", "rwlock_pi_test", "suite=0 kind=1");
	if (rc) goto out;
	rc |= run_mod("three-lock-chain", "/rwlock_pi_test.ko", "rwlock_pi_test", "suite=1 kind=1");
	if (rc) goto out;
	rc |= run_mod("three-lock-chain-cancel", "/rwlock_pi_test.ko", "rwlock_pi_test", "suite=8 kind=1");
	if (rc) goto out;
	rc |= run_mod("three-lock-multi-cancel", "/rwlock_pi_test.ko", "rwlock_pi_test", "suite=9 kind=1");
	if (rc) goto out;

	if (access("/rwsem-test-dl", X_OK) == 0) {
		rc |= run_mod("boost-functional", "/rwsem_pi_test.ko", "rwsem_pi_test", "suite=6");
		if (rc) goto out;
		rc |= run_mod("boost-deadline", "/rwsem_pi_test.ko", "rwsem_pi_test", "suite=12");
		if (rc) goto out;
		rc |= run_mod("boost-slots", "/rwsem_pi_test.ko", "rwsem_pi_test", "suite=13");
		if (rc) goto out;
		rc |= run_mod("boost-fifo-boundary", "/rwsem_pi_test.ko", "rwsem_pi_test", "suite=14");
		if (rc) goto out;
		rc |= run_mod("boost-dense16", "/rwsem_pi_test.ko", "rwsem_pi_test",
			      "suite=11 readers=16 pi_mode=1 boost_mode=1");
		if (rc) goto out;
		rc |= run_mod("boost-migrate", "/rwsem_pi_test.ko", "rwsem_pi_test",
			      "suite=8 rounds=3 pi_mode=1 boost_mode=1");
		if (rc) goto out;
		rc |= run_mod("boost-drain-a", "/rwsem_pi_test.ko", "rwsem_pi_test",
			      "suite=7 readers=2 rounds=3 pi_mode=1 boost_mode=0");
		if (rc) goto out;
		rc |= run_mod("boost-drain-c", "/rwsem_pi_test.ko", "rwsem_pi_test",
			      "suite=7 readers=2 rounds=3 pi_mode=1 boost_mode=1");
		if (rc) goto out;
	}
	dump_stats("/proc/lock_pi_stats");
	printf("PI_DEMO_DONE\n");
out:
	printf("GUEST_EXIT=%d\n", rc);
	fflush(stdout);
	sync();
	reboot(LINUX_REBOOT_CMD_POWER_OFF);
	for (;;)
		pause();
}
EOF

aarch64-linux-gnu-gcc -Wall -Wextra -Werror -O2 -static "$out/init.c" -o "$out/init"

cat >"$out/initramfs.list" <<EOF
dir /proc 0555 0 0
dir /sys 0555 0 0
dir /dev 0755 0 0
nod /dev/console 0600 0 0 c 5 1
nod /dev/null 0666 0 0 c 1 3
file /init $out/init 0755 0 0
EOF
for module in mutex_pi_test rwsem_pi_test rwlock_pi_test; do
    printf 'file /%s.ko %s/modules/%s.ko 0644 0 0\n' "$module" "$out" "$module" >>"$out/initramfs.list"
done
if $boost; then
    printf 'file /rwsem-test-dl %s/rwsem-test-dl 0755 0 0\n' "$out" >>"$out/initramfs.list"
fi

initrd="$out/initramfs.cpio.gz"
"$build/usr/gen_init_cpio" "$out/initramfs.list" | gzip -n >"$initrd"
gzip -t -- "$initrd"
sha256sum -- "$kernel" "$initrd" >"$out/artifacts.sha256"
printf 'Prepared: %s\n' "$initrd"
if $prepare; then exit 0; fi

log="$out/serial.log"
if ! timeout -k 10s 600s qemu-system-aarch64 \
    -machine virt -cpu cortex-a53 -accel tcg,thread=multi -smp 4 -m 2G \
    -kernel "$kernel" -initrd "$initrd" -nographic -no-reboot -nic none \
    -append 'console=ttyAMA0 rdinit=/init nokaslr slab_nomerge loglevel=7' \
    </dev/null 2>&1 | tr -d '\r' | tee "$log"; then
    fail "ARM64 QEMU failed or timed out: $log"
fi
if grep -E 'BUG:|WARNING:|Oops:|Kernel panic|Internal error:|Call [Tt]race:|,FAIL([,[:space:]]|$)' "$log" >&2; then
    fail "Guest reported a failure: $log"
fi

need() { grep -Eq -- "$1" "$log" || fail "Missing marker ($1): $log"; }
need '^ARCH=aarch64(\[|$)'
need '^CPUS=0-3(\[|$)'
need '^GUEST_EXIT=0(\[|$)'
need '^PI_DEMO_DONE(\[|$)'
grep -q 'reboot: Power down' "$log" || fail "No clean shutdown: $log"

for name in mutex rwsem rwsem-inversion-{0,1} rwlock-inversion-{0,1} rwlock three-lock-chain three-lock-chain-cancel three-lock-multi-cancel; do
    need "^DEMO_PASS,$name(\[|$)"
done
need 'MPT_RESULT,.*,(mutex_init_pi|DEFINE_MUTEX_PI),.*,PASS$'
need 'RWT_PI_GATE,.*PASS$'
need 'RLP_SUITE,0,PASS$'
need 'RLP_SUITE,1,PASS$'
need 'RLP_SUITE,8,PASS$'
need 'RLP_SUITE,9,PASS$'
[[ $(grep -c 'RLP_CHAIN_MULTI_CANCEL,' "$log") == 4 ]] || fail 'Expected four multi-cancel records'
for permutation in {0..5}; do
    for placement in 0 1; do
        [[ $(grep -Ec "RLP_CHAIN,$permutation,$placement,.*PASS\$" "$log") == 1 ]] || fail "Missing or repeated chain: $permutation/$placement"
    done
done
for order in 0 1; do
    for placement in 0 1; do
        [[ $(grep -Ec "RLP_CHAIN_CANCEL,$order,$placement,.*PASS\$" "$log") == 1 ]] || fail "Missing or repeated chain cancel: $order/$placement"
        [[ $(grep -Ec "RLP_CHAIN_MULTI_CANCEL,$order,$placement,.*,PASS\$" "$log") == 1 ]] || fail "Missing or repeated multi-cancel: $order/$placement"
    done
done
if $boost; then
    for name in boost-functional boost-deadline boost-slots boost-fifo-boundary boost-dense16 boost-migrate boost-drain-a boost-drain-c; do
        need "^DEMO_PASS,$name(\[|$)"
    done
    need 'RWT_BOOST_FIFO_BOUNDARY,.*PASS$'
    printf 'ARM64 PI DEMO PASS (three locks + Boost C; 12/12 chains + 4/4 cancel + 4/4 multi-cancel)\n'
else
    printf 'ARM64 PI DEMO PASS (three locks; 12/12 chains + 4/4 cancel + 4/4 multi-cancel)\n'
fi
printf 'Serial log: %s\n' "$log"
