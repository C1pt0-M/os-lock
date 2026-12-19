# Linux 5.10.274 原版基线复现说明

本文档说明性能对照所使用的原版 Linux 内核版本、配置和用户态基准测试运行方法。

## 一、基线版本与环境

- 内核版本：Linux stable `5.10.274`（官方仓库 `linux-5.10.y` 分支）
- 测试环境：Ubuntu 22.04（WSL2）、GCC 11.4.0、QEMU 6.2.0 / KVM
- 客体配置：4 vCPU、2 GiB 内存、时钟源 `kvm-clock`
- 内核配置：[../configs/OS_LOCK_BASELINE.config](../configs/OS_LOCK_BASELINE.config)（启用 `SMP`、`PREEMPT` 和 `FUTEX_PI`）

## 二、用户态基准程序

- `os-lock/bench.c` 与 `os-lock/bench_sleep.c`：原版用户态参考测试，使用 `PTHREAD_PRIO_INHERIT` 互斥锁，在竞争时进入内核 PI-futex / `rt_mutex` 路径。
- `os-lock/bench_checked.c`：带返回值检查的校验版（默认每线程 500,000 次、睡眠 1,000 ns），增加了 pthread/时钟错误检查、调度策略核验与 `nanosleep` 信号重试；短测版本 `bench_checked_smoke` 使用 1,000 次循环，用于启动后快速自检。

默认内核参数下，高占比 `SCHED_FIFO` 负载会触发 `sched_rt_runtime_us` 带宽限流（`950000 / 1000000 us`），`bench_sleep` 与 `bench_checked` 的最大尾值会受此影响，前后对比需保持相同内核参数。

## 三、构建与运行

在原版 `linux-5.10.274` 源码目录中放入 `OS_LOCK_BASELINE.config` 与 `os-lock/` 后，使用外部目录编译：

```bash
mkdir -p ../build-baseline
cp OS_LOCK_BASELINE.config ../build-baseline/.config
make O=../build-baseline olddefconfig
make O=../build-baseline -j8 bzImage
```

编译用户态测试并启动基线虚拟机：

```bash
# 仅编译测试并生成 initramfs
./os-lock/run-baseline.sh --prepare-only

# 启动 4 vCPU KVM 虚拟机
./os-lock/run-baseline.sh
```

虚拟机启动后执行：

```sh
uname -r
cat /sys/devices/system/clocksource/clocksource0/current_clocksource
timeout 30 /bin/bench_checked_smoke
timeout 300 /bin/bench_checked
timeout 300 /bin/bench_sleep
timeout 30 /bin/bench
```
