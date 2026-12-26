# proj63：Linux 锁优先级传递

2026 全国大学生计算机系统能力大赛操作系统设计赛（西北区域赛）参赛作品。

- 赛题：`proj63` — Linux 锁优先级传递
- 队伍：新疆大学 · 闪动如蝴蝶在双颊（`T2026107559913964`）
- 基线：Linux `5.10.274`（完整内核源码树镜像：[github.com/C1pt0-M/os-lock](https://github.com/C1pt0-M/os-lock)）

## 项目简介

本项目基于通用 Linux `5.10.274` 内核，为 `mutex`、`rwsem` 和 `rwlock` 实现了按对象启用的优先级继承（PI）与跨锁链式传递，所有功能均可通过 Kconfig 宏独立开关。

主要内容：

- `CONFIG_MUTEX_PI` / `CONFIG_RWSEM_PI` / `CONFIG_RWLOCK_PI`：利用 `task_struct` 指针低位标记（`RT_MUTEX_PI_TAG`）和 `union` 复用，在保持原生 `mutex`（32 B）、`rwsem`（40 B）与自旋 `rwlock_t`（8 B）体积不变的前提下支持按锁 PI；任务上下文读写锁独立为 `rwlock_pi_t`（40 B）。三类锁支持全部 6 种排列 × 同/跨核共 12 条跨锁传递链与等待者取消恢复。
- `CONFIG_RWSEM_PI_SCHED_BOOST`：默认关闭的可选特性，在写者排空阶段通过 RCU 标记和延迟登记对被抢占的 CFS 读者做本地重加权，4/8/20 vCPU 固定绑核下排空中位时延降低 27.8%–53.5%。
- `CONFIG_RWLOCK_PI_PAIRED_MR`：配对多读者 PI 后端，支持写者同时向多名活跃读者传递实时优先级并接入跨锁链；包含内存分配失败时的四级回退机制（全局应急记录、任务内嵌记录、分组共享记录、锁内备用记录），以及写者通告、队首批量交接和按核数调整的轮询策略。
- `CONFIG_LOCK_PI_STATS`：默认关闭的 `/proc/lock_pi_stats` 统计接口。

已完成 x86-64（KVM）与 ARM64（4 核 QEMU）功能回归、LKMM（`herd7`）内存序检查、双 8 核 KVM 持续压测完成 8.69 亿次读写及 2,240 轮分配失败故障注入（最终修订后已复测），以及普通、KASAN、KCSAN 三镜像 6,400 用例双核取消回归。

## 文档与视频

- 设计文档：[面向通用 Linux 5.10 的零膨胀三锁 PI 架构与多读者优先级继承.pdf](docs/面向通用%20Linux%205.10%20的零膨胀三锁%20PI%20架构与多读者优先级继承.pdf)
- 构建与验证说明：[docs/OS_LOCK_README.md](docs/OS_LOCK_README.md)
- 原版基线说明：[docs/OS_LOCK_BASELINE.md](docs/OS_LOCK_BASELINE.md)
- 解说视频（百度网盘）：
  - 链接：https://pan.baidu.com/s/1FvTQtuKpp_89hwKL5CRAsw?pwd=cbuk
  - 提取码：`cbuk`

## 目录说明

| 路径 | 内容 |
|---|---|
| `src/` | 修改与新增的 29 个内核文件（按 Linux 源码树路径组织） |
| `patches/` | 针对 `linux-5.10.274` 的合并补丁 `rc14-5.10.274.patch` 与基础三锁补丁 `00-core-base-5.10.274.patch` |
| `configs/` | 内核配置 `rc14.config`、KASAN/锁调试配置 `rc14-fault.config`、基线配置 `OS_LOCK_BASELINE.config` |
| `os-lock/` | 内核测试模块、分阶段补丁、KVM/ARM64 测试脚本 |
| `scripts/` | `setup-and-demo.sh`（拉取源码并构建运行）与 `verify-repo.sh` |
| `results/` | 8.69 亿次长测数据、KCSAN 统计、KVM 运行日志与原生基线对照 CSV |
| `docs/` | 设计报告与构建复现说明 |
| `Dockerfile` | Ubuntu 22.04 编译与 QEMU/KVM 环境配置 |

## 编译与运行

测试环境：x86-64 Ubuntu 22.04、GCC 11.4、QEMU/KVM（4 vCPU，2 GiB 内存）。

安装依赖（或使用根目录 `Dockerfile`）：

```bash
sudo apt-get update && sudo apt-get install -y \
  build-essential bc bison flex libssl-dev libelf-dev libncurses-dev \
  busybox-static qemu-system-x86 python3 cpio patch gzip xz-utils rsync kmod curl
```

拉取官方 `linux-5.10.274`、打补丁并运行演示：

```bash
./scripts/setup-and-demo.sh quick
PI_ACCEL=kvm ./scripts/setup-and-demo.sh full
```

如果本地已有 `linux-5.10.274` 源码目录或压缩包，可以直接指定路径：

```bash
./scripts/setup-and-demo.sh --linux-src /path/to/linux-5.10.274 quick
./scripts/setup-and-demo.sh --tarball /path/to/linux-5.10.274.tar.xz quick
```

手工打补丁编译：

```bash
cd /path/to/linux-5.10.274
patch -p1 < /path/to/proj63-os-lock/patches/rc14-5.10.274.patch
cp /path/to/proj63-os-lock/configs/rc14.config .config
make olddefconfig && make -j$(nproc) bzImage modules_prepare
```

## 开源协议与参考

- 内核与测试模块源码基于 Linux `5.10.274`，遵循 **GPL-2.0-only** 协议（见 [LICENSE](LICENSE)）。
- 文档遵循 **CC-BY-SA 4.0** 协议。
- 优先级传递队列基于 Linux `5.10.274` 原生 `kernel/locking/rtmutex.c` 与 `Documentation/pi-futex.txt`，读写锁排空状态机参考了 `PREEMPT_RT` 的 `rwbase_rt` 设计思路。
