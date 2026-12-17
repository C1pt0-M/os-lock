#!/usr/bin/env bash
set -euo pipefail
export LC_ALL=C

fail() { printf 'ERROR: %s\n' "$*" >&2; exit 1; }
usage() {
    printf 'PI_ACCEL=auto|kvm|tcg. Set PI_QUICK=1 for the quick contest checks.\n'
    printf 'Usage: %s [--contest|--contest-mr|--contest-rc2] <build_dir> [--prepare-only] [--out <dir>]\n       %s [--contest|--contest-mr|--contest-rc2] --prebuilt <bzImage> <initramfs.cpio.gz>\n' "$0" "$0"
}
check_path() { [[ $1 != *[[:space:]]* ]] || fail "Whitespace in path: $1"; }

repo=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd -P)
contest=false
mr=0
rc2=false
case ${1:-} in
    --contest) contest=true; shift ;;
    --contest-rc2) contest=true; rc2=true; mr=1; shift ;;
    --contest-mr) contest=true; mr=1; shift ;;
esac
quick=${PI_QUICK:-0}
[[ $quick == 0 || $quick == 1 ]] || fail 'PI_QUICK must be 0 or 1.'
if [[ $quick == 1 ]] && ! $contest; then fail 'PI_QUICK requires a contest profile.'; fi
prepare=false
vcpus=4
out=
case ${1:-} in
    -h|--help) usage; exit 0 ;;
    --prebuilt)
        [[ $# == 3 ]] || { usage >&2; exit 2; }
        kernel=$(realpath -e -- "$2")
        initrd=$(realpath -e -- "$3")
        ;;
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
        check_path "$build"
        [[ $build != "$repo" && $build != "$repo/"* ]] || fail 'Use an out-of-tree kernel build.'
        kernel="$build/arch/x86/boot/bzImage"
        for file in .config Module.symvers Makefile include/config/kernel.release; do
            [[ -s $build/$file ]] || fail "Missing $build/$file (see OS_LOCK_README.md)"
        done
        for opt in MUTEX_PI RWSEM_PI RWLOCK_PI MODULES MODULE_UNLOAD; do
            grep -qx "CONFIG_$opt=y" "$build/.config" || fail "CONFIG_$opt=y is required."
        done
        if ! grep -qx 'CONFIG_SMP=y' "$build/.config"; then
            vcpus=1
        fi
        if $contest; then
            [[ $vcpus == 4 ]] || fail 'Contest profile requires SMP.'
            actual=0
            if grep -qx CONFIG_RWLOCK_PI_MULTI=y "$build/.config"; then actual=1; fi
            if grep -qx CONFIG_RWLOCK_PI_PAIRED_MR=y "$build/.config"; then
                $rc2 || fail 'Use --contest-rc2 for paired MR.'
            elif $rc2; then
                fail 'RC2 requires CONFIG_RWLOCK_PI_PAIRED_MR.'
            fi
            [[ $mr == "$actual" ]] || fail 'Contest profile does not match CONFIG_RWLOCK_PI_MULTI.'
        fi
        [[ -x $build/usr/gen_init_cpio ]] || fail 'Missing usr/gen_init_cpio; build bzImage first.'
        [[ -x /bin/busybox ]] || fail 'Install busybox-static.'
        headers=$(readelf -l /bin/busybox)
        [[ $headers != *INTERP* ]] || fail 'Install busybox-static.'
        ;;
esac
check_path "$repo"
check_path "$kernel"
[[ -s $kernel ]] || fail "Missing kernel: $kernel"
if [[ -v initrd ]]; then
    check_path "$initrd"
    [[ -s $initrd ]] || fail "Missing initramfs: $initrd"
fi
if ! $prepare; then
    command -v qemu-system-x86_64 >/dev/null || fail 'Missing qemu-system-x86_64.'
    if $contest; then
        command -v python3 >/dev/null || fail 'Contest validation requires Python 3.'
    fi
    accel=${PI_ACCEL:-auto}
    if [[ $accel == auto ]]; then
        accel=tcg
        if [[ -r /dev/kvm && -w /dev/kvm ]]; then accel=kvm; fi
    fi
    case $accel in
        kvm) machine=(-accel kvm -cpu host) ;;
        tcg) machine=(-accel tcg,thread=multi -cpu max) ;;
        *) fail 'PI_ACCEL must be auto, kvm or tcg.' ;;
    esac
    printf 'Accelerator: %s\n' "$accel"
fi
if [[ -z $out ]]; then
    tmp=$(realpath -e -- "${TMPDIR:-/tmp}")
    check_path "$tmp"
    [[ $tmp != "$repo" && $tmp != "$repo/"* ]] || fail 'TMPDIR must be outside the repository.'
    out=$(mktemp -d "$tmp/os-lock-pi-demo.XXXXXX")
else
    check_path "$out"
    [[ $out != "$repo" && $out != "$repo/"* ]] || fail 'Output must be outside the repository.'
    mkdir -- "$out" || fail '--out must be a new directory with an existing parent.'
fi
printf 'Output: %s\n' "$out"

if [[ -v build ]]; then
    boost=false
    if grep -qx "CONFIG_RWSEM_PI_SCHED_BOOST=y" "$build/.config"; then
        boost=true
    fi
    mkdir -- "$out/modules"
    cp -- "$repo"/os-lock/{Makefile,mutex_pi_test.c,rwsem_pi_test.c,rwlock_pi_test.c} "$out/modules/"
    if $contest; then
        cp "$repo/os-lock/pi_matrix.c" "$out/modules/"
        echo 'obj-m += pi_matrix.o' >>"$out/modules/Makefile"
    fi
    if $rc2; then
        "$repo/os-lock/rc2/modules.sh" "$out/modules"
        if grep -Eq -- '-proj63-rc([345678]|1[0-4])' "$build/include/config/kernel.release"; then
            patch -s --batch --fuzz=0 -d "$out/modules" -p1 <"$repo/os-lock/rc3/modules.diff"
            if grep -Eq -- '-proj63-rc([5678]|1[0-4])' "$build/include/config/kernel.release"; then
                patch -s --batch --fuzz=0 -d "$out/modules" -p1 <"$repo/os-lock/rc5/order.diff"
            fi
            if grep -Eq -- '-proj63-rc([678]|1[0-4])' "$build/include/config/kernel.release"; then
                patch -s --batch --fuzz=0 -d "$out/modules" -p1 <"$repo/os-lock/rc6/writers.diff"
            fi
            if grep -qx 'CONFIG_KASAN=y' "$build/.config"; then
                # KASAN redzones push these module-init frames over 2 KiB.
                patch -s --batch --fuzz=0 "$out/modules/rwlock_pi_test.c" <"$repo/os-lock/rc2/stack.diff"
                patch -s --batch --fuzz=0 -d "$out/modules" -p1 <"$repo/os-lock/rc3/fault-stack.diff"
            fi
        fi
    fi
    if ! make -C "$build" M="$out/modules" LOCALVERSION= KCFLAGS=-Werror modules >"$out/build.log" 2>&1; then
        tail -n 30 "$out/build.log" >&2; fail 'Module build failed.'
    fi
    if $boost; then
        gcc -Wall -Wextra -Werror -O2 -static "$repo/os-lock/rwsem_test_dl.c" -o "$out/rwsem-test-dl"
    fi
    cat >"$out/init" <<'INIT'
#!/bin/busybox sh
set -eu
export PATH=/bin
trap 'rc=$?; echo GUEST_EXIT=$rc; poweroff -f' EXIT
/bin/busybox --install -s /bin
mount -t proc proc /proc
mount -t sysfs sysfs /sys
echo "CPUS=$(cat /sys/devices/system/cpu/online)"
echo "CLOCK=$(cat /sys/devices/system/clocksource/clocksource0/current_clocksource)"
if [ -w /proc/lock_pi_stats ]; then
    echo 0 > /proc/lock_pi_stats
fi
run() {
    name=$1 module=$2; shift 2
    insmod "/$module.ko" "$@"
    rmmod "$module"
    echo "DEMO_PASS,$name"
}
INIT
    if $contest; then
        cat >>"$out/init" <<'INIT'
run matrix pi_matrix rounds=3
INIT
        if $rc2; then
            cat "$repo/os-lock/rc2/guest" >>"$out/init"
        fi
        cat >>"$out/init" <<'INIT'
if [ "${PI_QUICK:-0}" = 1 ]; then
    echo PI_QUICK_DONE
    exit 0
fi
run rwlock-reliability rwlock_pi_test suite=7 kind=1 reliability_secs=2
run rwsem-mixed rwsem_pi_test suite=2 pi_mode=1
INIT
    fi
    cat >>"$out/init" <<'INIT'
run mutex mutex_pi_test
run rwsem rwsem_pi_test suite=0
for pi in 0 1; do
    run "rwsem-inversion-$pi" rwsem_pi_test suite=3 pi_mode=$pi
    run "rwlock-inversion-$pi" rwlock_pi_test suite=4 kind=$pi
done
run rwlock rwlock_pi_test suite=0 kind=1
run three-lock-chain rwlock_pi_test suite=1 kind=1
run three-lock-chain-cancel rwlock_pi_test suite=8 kind=1
run three-lock-multi-cancel rwlock_pi_test suite=9 kind=1
if [ -x /rwsem-test-dl ]; then
    run boost-functional rwsem_pi_test suite=6
    run boost-deadline rwsem_pi_test suite=12
    run boost-slots rwsem_pi_test suite=13
    run boost-fifo-boundary rwsem_pi_test suite=14
    run boost-dense16 rwsem_pi_test suite=11 readers=16 pi_mode=1 boost_mode=1
    run boost-migrate rwsem_pi_test suite=8 rounds=3 pi_mode=1 boost_mode=1
    run boost-drain-a rwsem_pi_test suite=7 readers=2 rounds=3 pi_mode=1 boost_mode=0
    run boost-drain-c rwsem_pi_test suite=7 readers=2 rounds=3 pi_mode=1 boost_mode=1
fi
if [ -r /proc/lock_pi_stats ]; then
    echo "=== /proc/lock_pi_stats ==="
    cat /proc/lock_pi_stats
    echo "=== END /proc/lock_pi_stats ==="
fi
echo PI_DEMO_DONE
INIT
    if $rc2; then
        sed -i '/^echo PI_DEMO_DONE/i run rc2-state state
/^    echo PI_QUICK_DONE/i\    run rc2-state state' "$out/init"
    fi
    if ((vcpus == 1)); then
        echo 'echo PI_DEMO_UP' >>"$out/init"
    fi
    cat >"$out/initramfs.list" <<EOF
dir /bin 0755 0 0
dir /proc 0555 0 0
dir /sys 0555 0 0
dir /dev 0755 0 0
nod /dev/console 0600 0 0 c 5 1
nod /dev/null 0666 0 0 c 1 3
file /bin/busybox /bin/busybox 0755 0 0
file /init $out/init 0755 0 0
EOF
    modules=(mutex_pi_test rwsem_pi_test rwlock_pi_test)
    if $contest; then modules+=(pi_matrix); fi
    if $rc2; then modules+=(pair_matrix paired queue state); fi
    for module in "${modules[@]}"; do
        printf 'file /%s.ko %s/modules/%s.ko 0644 0 0\n' "$module" "$out" "$module" >>"$out/initramfs.list"
    done
    if $boost; then
        printf 'file /rwsem-test-dl %s/rwsem-test-dl 0755 0 0\n' "$out" >>"$out/initramfs.list"
    fi
    initrd="$out/initramfs.cpio.gz"
    "$build/usr/gen_init_cpio" "$out/initramfs.list" | gzip -n >"$initrd"
    printf 'Prepared: %s\n' "$initrd"
fi
gzip -t -- "$initrd"
sha256sum -- "$kernel" "$initrd" >"$out/artifacts.sha256"
if $prepare; then exit 0; fi

log="$out/serial.log"
if ! timeout -k 10s 480s qemu-system-x86_64 "${machine[@]}" -smp "$vcpus" -m 2G \
    -kernel "$kernel" -initrd "$initrd" -nographic -no-reboot -nic none \
    -append "console=ttyS0 rdinit=/init nokaslr slab_nomerge loglevel=7 phase=pilot PI_QUICK=$quick" \
    </dev/null 2>&1 | tr -d '\r' | tee "$log"; then
    fail "QEMU failed or timed out: $log"
fi
if grep -E 'BUG:|WARNING:|Oops:|Kernel panic|general protection fault|Call Trace:|,FAIL([,[:space:]]|$)' "$log" >&2; then
    fail "Guest reported a failure: $log"
fi
# Archived init prints a second copy of dmesg; never count that as a test run.
sed '/^DMESG_ARCHIVE_BEGIN$/,$d' "$log" >"$out/check.log"
check="$out/check.log"
if $rc2; then
    python3 "$repo/os-lock/rc2/check.py" "$check" "$quick"
    sed '/^RC2_BEGIN$/,/^RC2_END$/d' "$check" >"$out/base.log"
    check="$out/base.log"
elif $contest && grep -q '^RC2_BEGIN$' "$check"; then
    fail 'Use --contest-rc2 for this image.'
fi
need() { grep -Eq -- "$1" "$check" || fail "Missing marker ($1): $log"; }
need '^GUEST_EXIT=0$'
if ((vcpus == 1)) || { [[ ! -v build ]] && grep -qx PI_DEMO_UP "$check"; }; then
    need '^CPUS=0(\[|$)'
else
    need '^CPUS=0-3(\[|$)'
fi
if [[ $accel == kvm ]]; then
    need '^CLOCK=kvm-clock(\[|$)'
else
    need '^CLOCK=[a-zA-Z0-9_-]+'
fi
grep -q 'reboot: Power down' "$log" || fail "No clean shutdown: $log"
if $contest; then
    if [[ $quick == 1 ]]; then
        $rc2 || python3 "$repo/os-lock/check-contest.py" "$check" "$mr" --quick
        printf 'PI QUICK PASS (matrix and selected profile checks)\nSerial log: %s\n' "$log"
        exit 0
    fi
    need '^PI_DEMO_DONE$'
    $rc2 || python3 "$repo/os-lock/check-contest.py" "$check" "$mr"
fi
if grep -qx PI_DEMO_DONE "$check"; then
    for name in mutex rwsem rwsem-inversion-{0,1} rwlock-inversion-{0,1} rwlock three-lock-chain three-lock-chain-cancel three-lock-multi-cancel; do
        need "^DEMO_PASS,$name\$"
    done
    need 'MPT_RESULT,.*,(mutex_init_pi|DEFINE_MUTEX_PI),.*,PASS$'
    need 'RWT_PI_GATE,.*PASS$'
    need 'RLP_SUITE,0,PASS$'
    need 'RLP_SUITE,1,PASS$'
    need 'RLP_SUITE,8,PASS$'
    need 'RLP_SUITE,9,PASS$'
    [[ $(grep -c 'RLP_CHAIN_MULTI_CANCEL,' "$check") == 4 ]] || fail 'Expected four multi-cancel records'
    for permutation in {0..5}; do
        for placement in 0 1; do
            [[ $(grep -Ec "RLP_CHAIN,$permutation,$placement,.*PASS\$" "$check") == 1 ]] || fail "Missing or repeated chain: $permutation/$placement"
        done
    done
    for order in 0 1; do
        for placement in 0 1; do
            [[ $(grep -Ec "RLP_CHAIN_CANCEL,$order,$placement,.*PASS\$" "$check") == 1 ]] || fail "Missing or repeated chain cancel: $order/$placement"
            [[ $(grep -Ec "RLP_CHAIN_MULTI_CANCEL,$order,$placement,.*,PASS\$" "$check") == 1 ]] || fail "Missing or repeated multi-cancel: $order/$placement"
        done
    done
    if [[ ${boost:-false} == true ]]; then
        for name in boost-functional boost-deadline boost-slots boost-fifo-boundary boost-dense16 boost-migrate boost-drain-a boost-drain-c; do
            need "^DEMO_PASS,$name\$"
        done
        need 'RWT_BOOST_FIFO_BOUNDARY,.*PASS$'
        printf 'PI DEMO PASS (three locks + Boost C; 12/12 chains + 4/4 cancel + 4/4 multi-cancel)\n'
    else
        printf 'PI DEMO PASS (three locks; 12/12 chains + 4/4 cancel + 4/4 multi-cancel)\n'
    fi
elif [[ ! -v build ]]; then
    need 'Linux version 5\.10\.274-final-111[[:space:]]'
    need '^ALL_COMPARISONS_DONE$'
    need 'CMP_MUTEX_DONE,0$'
    for mode in 0 1; do
        for suite in 5 2 3; do need "CMP_RWSEM_DONE,$mode,$suite,0\$"; done
        for suite in 3 4; do need "CMP_RWLOCK_DONE,$mode,$suite,0\$"; done
    done
    printf 'PI DEMO PASS (archived three-lock comparison)\n'
else
    fail "Missing PI_DEMO_DONE: $log"
fi
printf 'Serial log: %s\n' "$log"
