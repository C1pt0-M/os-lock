# 构建与测试说明

本文档说明基于 Linux `5.10.274` 的构建步骤、Kconfig 配置及各类回归测试的运行方式。

## 一、快速构建与运行

测试环境为 x86-64 Ubuntu 22.04、GCC 11.4、QEMU/KVM（4 vCPU，2 GiB 内存），全程在虚拟机内运行，无需更换宿主内核。确认当前用户可读写 `/dev/kvm`，源码和输出路径不要包含空格。

```bash
sudo apt-get install -y build-essential bc bison flex libssl-dev libelf-dev \
  libncurses-dev busybox-static qemu-system-x86 python3 cpio patch gzip \
  xz-utils rsync kmod curl
```

在仓库根目录执行：

```bash
# 拉取 linux-5.10.274、打补丁并运行快速演示（成功输出 PI QUICK PASS）
./scripts/setup-and-demo.sh quick

# 运行完整功能与多场景回归（成功输出 PI DEMO PASS）
PI_ACCEL=kvm ./scripts/setup-and-demo.sh full
```

如果已经组装好 Linux `5.10.274` 源码目录，也可以直接调用 `./os-lock/rc14/demo.sh`：

| 用途 | 命令 | 预期输出 |
|---|---|---|
| 仅构建内核与测试模块 | `JOBS=8 ./os-lock/rc14/demo.sh build` | `RC14 build` |
| 快速演示 | `PI_ACCEL=kvm ./os-lock/rc14/demo.sh quick` | `PI QUICK PASS` |
| 完整功能回归 | `PI_ACCEL=kvm ./os-lock/rc14/demo.sh full` | `PI DEMO PASS` |

相关配置文件与专项测试说明：

- 默认配置：[../configs/rc14.config](../configs/rc14.config)
- KASAN 与锁调试配置：[../configs/rc14-fault.config](../configs/rc14-fault.config)
- 双核取消复测：[../os-lock/rc14/cancel.md](../os-lock/rc14/cancel.md)
- 故障注入与压力回归：[../os-lock/rc14/README.md](../os-lock/rc14/README.md)

## 二、Kconfig 开关说明

新增特性都在 `kernel/Kconfig.locks` 中通过宏开关控制，未显式调用 PI 初始化接口的锁仍走原版路径：

| Kconfig 宏 | 说明 | 对象大小（x86-64） |
|---|---|---|
| `CONFIG_MUTEX_PI` | `mutex_init_pi()` / `DEFINE_MUTEX_PI()` | `struct mutex` 32 B |
| `CONFIG_RWSEM_PI` | `init_rwsem_pi()` / `DECLARE_RWSEM_PI()`，支持成对 `down/up_read_non_owner()` | `struct rw_semaphore` 40 B |
| `CONFIG_RWSEM_PI_SCHED_BOOST` | 默认关闭；`init_rwsem_pi_boost()` 启用写者排空时的 CFS 读者重加权 | 开启后 `struct rw_semaphore` 56 B |
| `CONFIG_RWLOCK_PI` | 独立任务上下文 `rwlock_pi_t` 与 `pi_read/write_*()` | 原生 `rwlock_t` 8 B，`rwlock_pi_t` 40 B |
| `CONFIG_RWLOCK_PI_PAIRED_MR` | 配对多读者 PI 后端，支持向多名活跃读者传递实时优先级与四级 OOM 回退 | `struct rwlock_pi_pair` 144 B，`task_struct` +128 B |
| `CONFIG_LOCK_PI_STATS` | 默认关闭；`/proc/lock_pi_stats` 慢路径统计（写入 `"0"` 清零） | 无额外开销 |

## 三、基础三锁、单核 UP 与 ARM64 验证

在组装好的 Linux `5.10.274` 源码目录中，可单独构建基础三锁（不启用配对多读者后端）、单核 UP 或 ARM64 版本：

### 1. x86-64 基础三锁 / 单核 UP

```bash
build=/tmp/proj63-core-build
mkdir -p "$build"
cp OS_LOCK_BASELINE.config "$build/.config"
scripts/config --file "$build/.config" --set-str LOCALVERSION -demo-111 \
  -d LOCALVERSION_AUTO -e MUTEX_PI -e RWSEM_PI -e RWLOCK_PI
# 验证单核 UP 时追加：scripts/config --file "$build/.config" -d SMP -e PREEMPT
make O="$build" LOCALVERSION= olddefconfig
make O="$build" LOCALVERSION= -j8 bzImage modules_prepare
[ -s "$build/Module.symvers" ] || cp "$build/vmlinux.symvers" "$build/Module.symvers"
./os-lock/run-pi-demo.sh "$build"
```

回归涵盖三锁单锁与原生/PI 反转对照、6 种排列 × 同/跨核共 12 条跨锁 PI 链、4 组单 waiter 取消与 4 组多 waiter 取消（成功标志：`DEMO_PASS`、`12 条 RLP_CHAIN PASS`、`GUEST_EXIT=0` 与 `PI DEMO PASS`）。开启 `CONFIG_RWSEM_PI_SCHED_BOOST=y` 时会自动追加运行 Boost C 回归；开启 `CONFIG_LOCK_PI_STATS=y` 时会在测试结束打印 `/proc/lock_pi_stats`。

### 2. ARM64 交叉编译与 4 核 QEMU 验证

安装 `gcc-aarch64-linux-gnu` 与 `qemu-system-arm` 后执行（脚本会自动静态编译极简 C `/init`）：

```bash
build_arm64=/tmp/proj63-arm64-build
mkdir -p "$build_arm64"
make O="$build_arm64" ARCH=arm64 CROSS_COMPILE=aarch64-linux-gnu- LOCALVERSION= defconfig
scripts/config --file "$build_arm64/.config" --set-str LOCALVERSION -arm64-111-boost \
  -d LOCALVERSION_AUTO -e PREEMPT -e RT_MUTEXES -e FUTEX -e FUTEX_PI \
  -e MODULES -e MODULE_UNLOAD -e MUTEX_PI -e RWSEM_PI -e RWSEM_PI_SCHED_BOOST -e RWLOCK_PI
make O="$build_arm64" ARCH=arm64 CROSS_COMPILE=aarch64-linux-gnu- LOCALVERSION= olddefconfig
make O="$build_arm64" ARCH=arm64 CROSS_COMPILE=aarch64-linux-gnu- LOCALVERSION= -j8 Image modules_prepare
./os-lock/run-pi-demo-arm64.sh "$build_arm64"
```

在 4 核 Cortex-A53 MTTCG 模拟下通过后输出 `ARM64 PI DEMO PASS`。

## 四、使用约束与测试结果概览

- 可睡眠 PI 读写锁接口只用于允许睡眠的进程上下文（`TASK_RUNNING`），不能用于 IRQ、BH、递归加锁、读升写或跨任务释放；原生自旋 `rwlock_t` 保持原语义。
- 基础 `rwsem` 与 `rwlock_pi_t` 的排空阶段不对匿名读者做实时提权；`CONFIG_RWSEM_PI_SCHED_BOOST` 在 CFS 调度类内提升读者权重，面对 `SCHED_FIFO` 任务仍按 RT 优先级调度。
- 配对多读者后端在共享应急记录耗尽后会依次回退到任务内嵌记录、分组共享记录和锁内 PI 互斥记录，最深一层回退允许串行化，`trylock` 允许失败。
- 底层并发修复包含 Linux `5.10` `rt_mutex` 慢路径 acquire 排序补齐、`rwbase_pi_reopen()` 全序发布修复（通过 `herd7` LKMM 验证，ARM64 反汇编确认生成 `ldaddal` / `stlxr + dmb ish`）以及 `rwsem_is_contended()` 写者态与降级交接窗口修复。
- 两台 8 核 KVM 长测数据见 [../results/rc13-rounds.csv](../results/rc13-rounds.csv)（普通版与 KASAN 故障注入版各运行超 1 小时，合计 868,892,966 次读写、2,240 轮分配失败故障注入，无崩溃、死锁、KASAN 或 Lockdep 报错）。
- 增强 KCSAN 下 `rtmutex.c` `owner` 路径告警已由 22 / 118 降至 0 / 0；Linux `5.10` 上游 `nohz`、`tick_do_timer_cpu` 及 `hrtimer` 路径的原生告警记录保留在 [../results/rc14-kcsan.csv](../results/rc14-kcsan.csv)。

原版基线对照方法见 [OS_LOCK_BASELINE.md](OS_LOCK_BASELINE.md)。
