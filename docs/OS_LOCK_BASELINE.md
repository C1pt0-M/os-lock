# Linux 5.10.274 原版基线与基准测试说明

本文档记录性能对照所用的原版 Linux 内核来源、基线配置以及用户态基准程序的复现方式。

## 一、上游源码基线

- 项目：Linux stable kernel
- 仓库：https://git.kernel.org/pub/scm/linux/kernel/git/stable/linux-stable.git
- 分支与版本：`linux-5.10.y` / `5.10.274`
- 固定提交：`3a323bc22b881a5bdc1646080f93f5ecb22850bf`

所有内核对比均以该原版提交为基准，不将关闭 Kconfig 宏后的修改分支直接等同于原版内核。

## 二、基线测试环境

- 宿主：Ubuntu 22.04（WSL2）、GCC 11.4.0、GNU Make 4.3、QEMU 6.2.0 / KVM
- 客体：4 vCPU、2 GiB 内存、时钟源 `kvm-clock`、内核版本后缀 `-baseline`
- 配置文件：[../configs/OS_LOCK_BASELINE.config](../configs/OS_LOCK_BASELINE.config)（启用 `SMP`、`PREEMPT` 与 `FUTEX_PI`，非 PREEMPT_RT 实时内核）

注意保持 KVM 客体时钟源为 `kvm-clock`，避免将回退到 HPET 的运行记录混入同一批基线数据。

## 三、用户态基准程序说明

- `os-lock/bench.c` 与 `os-lock/bench_sleep.c`：原版用户态测试程序，保持原文件未修改，通过 `PTHREAD_PRIO_INHERIT` 互斥锁在争用时进入内核 PI-futex / `rt_mutex` 路径。
  - `bench.c` SHA-256：`df907efea0193729ba21cbddb364acd1dac6c2b9961e97894f21d5526d32b0d4`
  - `bench_sleep.c` SHA-256：`684448699d59eaeb6136d8b46f81ab84afe196e4aba3edbdbb38ef10f1180f6e`
- `os-lock/bench_checked.c`：校验版夹具，保留三线程持锁睡眠负载（默认每线程 500,000 次、睡眠 1,000 ns），增加了 pthread/时钟返回值检查、调度策略与优先级核验及 `nanosleep` 信号重试；短检查版 `bench_checked_smoke` 以 `-DITERATIONS=1000` 编译，仅用于启动后自检。

默认内核参数下，高占比 `SCHED_FIFO` 负载会触发 `sched_rt_runtime_us` 带宽限流（`950000 / 1000000 us`），`bench_sleep` 与 `bench_checked` 的最大尾延迟会反映该限流行为，对比时需固定相同内核参数。

## 四、重建与运行基线镜像

在官方 `linux-5.10.274` 源码目录中放入 `OS_LOCK_BASELINE.config` 与 `os-lock/` 后，使用源码树外的构建目录编译：

```bash
mkdir -p ../build-baseline
cp OS_LOCK_BASELINE.config ../build-baseline/.config
make O=../build-baseline olddefconfig
make O=../build-baseline -j8 bzImage
```

编译用户态测试并启动基线虚拟机：

```bash
# 仅编译测试并打包 initramfs
./os-lock/run-baseline.sh --prepare-only

# 启动 4 vCPU KVM 客体
./os-lock/run-baseline.sh
```

客体启动后可核对内核与时钟源并运行基准程序：

```sh
uname -r
cat /sys/devices/system/clocksource/clocksource0/current_clocksource
timeout 30 /bin/bench_checked_smoke
timeout 300 /bin/bench_checked
timeout 300 /bin/bench_sleep
timeout 30 /bin/bench
```
