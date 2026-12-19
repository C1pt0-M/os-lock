# 构建、测试与验证说明

本文档说明基于 Linux `5.10.274` 的构建流程、测试套件、Kconfig 配置及验证边界。

## 一、环境与快速构建

验证环境为 x86-64 Ubuntu 22.04、GCC 11.4、QEMU/KVM（4 vCPU，2 GiB 客体内存），测试全程在虚拟机内运行，不需要替换宿主内核。确保当前用户可读写 `/dev/kvm`，源码路径与输出目录不含空格。

```bash
sudo apt-get install -y build-essential bc bison flex libssl-dev libelf-dev \
  libncurses-dev busybox-static qemu-system-x86 python3 cpio patch gzip \
  xz-utils rsync kmod curl
```

在仓库根目录执行：

```bash
# 离线检查 29 个改动内核文件与 16 份补丁散列
./scripts/verify-repo.sh

# 拉取 linux-5.10.274、打补丁并校验构建输入
./scripts/setup-and-demo.sh verify

# 编译并运行快速演示（成功标志：PI QUICK PASS）
./scripts/setup-and-demo.sh quick

# 运行完整回归（成功标志：PI DEMO PASS）
PI_ACCEL=kvm ./scripts/setup-and-demo.sh full
```

如果已经准备好拼装后的 Linux `5.10.274` 源码目录，也可以直接在该目录中调用 `./os-lock/rc14/demo.sh`：

| 用途 | 命令 | 预期输出 |
|---|---|---|
| 校验构建输入 | `./os-lock/rc14/demo.sh verify` | `RC14 contest inputs verified` |
| 仅构建内核与测试模块 | `JOBS=8 ./os-lock/rc14/demo.sh build` | `RC14 build` |
| 快速演示 | `PI_ACCEL=kvm ./os-lock/rc14/demo.sh quick` | `PI QUICK PASS` |
| 完整功能回归 | `PI_ACCEL=kvm ./os-lock/rc14/demo.sh full` | `PI DEMO PASS` |

工具链版本差异可能导致 `olddefconfig` 生成的个别非核心配置项不同；未指定加速器时默认优先使用 KVM，TCG 仅用于无 KVM 环境下的功能验证，且可能出现超时。

相关配置与清单：

- 正常构建配置：[../configs/rc14.config](../configs/rc14.config)
- KASAN 与锁调试配置：[../configs/rc14-fault.config](../configs/rc14-fault.config)
- 补丁与文件校验清单：[../patches/series.sha256](../patches/series.sha256)、[../patches/effective.sha256](../patches/effective.sha256)
- 双核取消复测与故障注入说明：[../os-lock/rc14/cancel.md](../os-lock/rc14/cancel.md)、[../os-lock/rc14/README.md](../os-lock/rc14/README.md)

## 二、核心模块与 Kconfig 开关

所有新增特性均通过 `kernel/Kconfig.locks` 中的宏按需开启，未显式调用 PI 初始化接口的对象保持原版实现与布局：

| Kconfig 宏 | 作用范围 | 对象大小（x86-64） |
|---|---|---|
| `CONFIG_MUTEX_PI` | `mutex_init_pi()` / `DEFINE_MUTEX_PI()` | `struct mutex` 保持 32 B |
| `CONFIG_RWSEM_PI` | `init_rwsem_pi()` / `DECLARE_RWSEM_PI()`，支持成对 `down/up_read_non_owner()` | `struct rw_semaphore` 保持 40 B |
| `CONFIG_RWSEM_PI_SCHED_BOOST` | 默认关闭；`init_rwsem_pi_boost()` 启用 DRAIN 阶段 CFS 读者重加权 | 开启后 `struct rw_semaphore` 为 56 B |
| `CONFIG_RWLOCK_PI` | 独立任务上下文 `rwlock_pi_t` 与 `pi_read/write_*()` | 原生 `rwlock_t` 保持 8 B，`rwlock_pi_t` 为 40 B |
| `CONFIG_RWLOCK_PI_PAIRED_MR` | 配对多读者 PI 后端，支持向多名活跃读者传递实时优先级与四级 OOM 回退 | `struct rwlock_pi_pair` 144 B，`task_struct` +128 B |
| `CONFIG_LOCK_PI_STATS` | 默认关闭；`/proc/lock_pi_stats` 慢路径运行计数（写入 `"0"` 清零） | 不改变锁对象大小 |

## 三、单独构建核心三锁、UP 单核与 ARM64 演示

在拼装好的 Linux `5.10.274` 源码目录中，可独立验证基础三锁（不启用配对多读者后端）、单核 UP 与 ARM64 交叉编译：

### 1. 基础三锁（x86-64 SMP / UP）

```bash
build=/tmp/proj63-core-build
mkdir -p "$build"
cp OS_LOCK_BASELINE.config "$build/.config"
scripts/config --file "$build/.config" --set-str LOCALVERSION -demo-111 \
  -d LOCALVERSION_AUTO -e MUTEX_PI -e RWSEM_PI -e RWLOCK_PI
# 验证单核 UP 时额外执行：scripts/config --file "$build/.config" -d SMP -e PREEMPT
make O="$build" LOCALVERSION= olddefconfig
make O="$build" LOCALVERSION= -j8 bzImage modules_prepare
[ -s "$build/Module.symvers" ] || cp "$build/vmlinux.symvers" "$build/Module.symvers"
./os-lock/run-pi-demo.sh "$build"
```

若同时开启 `CONFIG_RWSEM_PI_SCHED_BOOST=y`，脚本会自动追加运行 Boost C 回归与 `SCHED_FIFO` 边界用例；若开启 `CONFIG_LOCK_PI_STATS=y`，会在测试前后读取并打印 `/proc/lock_pi_stats`。

### 2. ARM64 交叉编译与 4 核 QEMU 验证

需要安装 `gcc-aarch64-linux-gnu` 与 `qemu-system-arm`（脚本自动静态交叉编译极简 C `/init`，不需要外部 rootfs）：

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

在 4 核 Cortex-A53 MTTCG 下通过后输出 `ARM64 PI DEMO PASS`。

## 四、使用约束与已知边界

- 所有可睡眠 PI 读写锁接口仅限 `TASK_RUNNING` 且允许睡眠的进程上下文，不可用于 IRQ、BH、递归加锁、读升写或跨任务释放；原生自旋 `rwlock_t` 保持原语义不变。
- 基础 `rwsem` 与 `rwlock_pi_t` 的 `DRAIN` 阶段不向匿名读者传递实时优先级；`CONFIG_RWSEM_PI_SCHED_BOOST` 仅提升 CFS 读者权重，不改变任务调度类，面对 `SCHED_FIFO` 干扰不会越级抢占。
- 配对多读者后端在共享应急记录耗尽后依次回退至任务内嵌记录、分组共享记录和锁内 PI 互斥记录以保持优先级传递，最深回退允许串行化，`trylock` 允许失败；故障注入针对读者登记分配失败，未模拟整机 OOM killer。
- 长测数据见 [../results/rc13-rounds.csv](../results/rc13-rounds.csv)（两台 8 核 KVM 各运行超 1 小时，合计 868,892,966 次读写、2,240 轮分配失败故障注入，无崩溃、卡死、KASAN 或 Lockdep 告警）。
- 增强 KCSAN 下 `rtmutex.c` `owner` 目标并发报告已由 22 / 118 降至 0 / 0，但 Linux `5.10` 上游的 `nohz`、`tick_do_timer_cpu` 及 `hrtimer` 路径仍存在上游竞态报告（见 [../results/rc14-kcsan.csv](../results/rc14-kcsan.csv)），不宣称全内核零竞态。
- 性能与长测数据均来自合成 KVM 负载，不代表物理机或硬实时最坏时延上界。基线对照方法见 [OS_LOCK_BASELINE.md](OS_LOCK_BASELINE.md)。
