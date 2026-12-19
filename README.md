# proj63：Linux 锁优先级传递

2026 全国大学生计算机系统能力大赛操作系统设计赛（西北区域赛）参赛作品。

- 赛题：`proj63` — Linux 锁优先级传递
- 队伍：新疆大学 · 闪动如蝴蝶在双颊（`T2026107559913964`）
- 基线：Linux `5.10.274`（完整内核源码树镜像：[github.com/C1pt0-M/os-lock](https://github.com/C1pt0-M/os-lock)）

## 项目简介

本项目基于非 PREEMPT_RT 的通用 Linux `5.10.274` 内核，为 `mutex`、`rwsem` 和 `rwlock` 提供按对象显式启用的优先级继承（PI）与跨锁链式传递支持，所有特性均由 Kconfig 宏独立控制。

主要实现内容：

- `CONFIG_MUTEX_PI` / `CONFIG_RWSEM_PI` / `CONFIG_RWLOCK_PI`：利用 `task_struct` 指针低位标记（`RT_MUTEX_PI_TAG`）和 `union` 布局复用，在不扩大原生 `mutex`（32 B）、`rwsem`（40 B）与自旋 `rwlock_t`（8 B）及既有 Slab 缓存的前提下实现按锁 PI；任务上下文读写锁独立为 `rwlock_pi_t`（40 B），避免非线程化中断路径死锁。三类锁支持全部 6 种排列 × 同/跨核共 12 条跨锁传递链与等待者取消恢复。
- `CONFIG_RWSEM_PI_SCHED_BOOST`：默认关闭的可选机制，在写者排空（DRAIN）阶段通过 RCU 标记和每任务延迟登记对被抢占的 CFS 读者做本地重加权，4–20 vCPU 下可将排空中位时延降低 31%–53%。
- `CONFIG_RWLOCK_PI_PAIRED_MR`：配对多读者 PI 后端，支持写者同时向多名已登记读者传递实时优先级并接入跨锁链；包含四级内存分配失败回退（全局应急记录、任务内嵌记录、分组共享记录、锁内备用记录）以及写者通告、队首批量交接和按核数调整的轮询策略。
- `CONFIG_LOCK_PI_STATS`：默认关闭的 `/proc/lock_pi_stats` 慢路径统计接口。

验证覆盖 x86-64（KVM）与 ARM64（4 核 QEMU）功能回归、LKMM（`herd7`）内存模型检查、两台 8 核 KVM 超 1 小时合计 8.69 亿次读写及 2,240 轮分配失败故障注入，以及双核取消 6,400 用例回归。

## 文档与视频

- 技术方案与实验数据：[docs/proj63_技术方案与成果总览.md](docs/proj63_技术方案与成果总览.md)
- 图表：[docs/figures/](docs/figures/)
- 工程复现细节：[docs/OS_LOCK_README.md](docs/OS_LOCK_README.md)
- 解说视频（百度网盘）：
  - 链接：待补充
  - 提取码：待补充

## 目录说明

| 路径 | 内容 |
|---|---|
| `src/` | 修改与新增的 29 个内核文件（按 Linux 源码树路径组织） |
| `patches/` | 针对 `linux-5.10.274` 的合并补丁 `rc14-5.10.274.patch`、基础三锁补丁 `00-core-base-5.10.274.patch` 及 SHA-256 清单 |
| `configs/` | 内核配置 `rc14.config`、KASAN/锁调试配置 `rc14-fault.config`、基线配置 `OS_LOCK_BASELINE.config` |
| `os-lock/` | 内核测试模块、分阶段演进补丁、KVM/ARM64 测试与校验脚本 |
| `scripts/` | 校验脚本 `verify-repo.sh` 与构建演示脚本 `setup-and-demo.sh` |
| `results/` | 8.69 亿次长测逐轮数据、KCSAN 统计、KVM 运行日志与原生基线对照 CSV |
| `docs/` | 技术方案文档与实验图表 |
| `Dockerfile` | Ubuntu 22.04 编译与 QEMU/KVM 环境配置 |

## 编译与运行

测试环境为 x86-64 Ubuntu 22.04、GCC 11.4、QEMU/KVM（4 vCPU，2 GiB 内存）。

安装依赖（或直接使用根目录 `Dockerfile`）：

```bash
sudo apt-get update && sudo apt-get install -y \
  build-essential bc bison flex libssl-dev libelf-dev libncurses-dev \
  busybox-static qemu-system-x86 python3 cpio patch gzip xz-utils rsync kmod curl
```

校验本地仓库输入：

```bash
./scripts/verify-repo.sh
```

拉取官方 `linux-5.10.274`、应用补丁并运行演示：

```bash
./scripts/setup-and-demo.sh quick
PI_ACCEL=kvm ./scripts/setup-and-demo.sh full
```

如果本地已有 `linux-5.10.274` 源码目录或压缩包，可直接指定路径复用：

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
- 本项目文档与图表遵循 **CC-BY-SA 4.0** 协议。
- 优先级传递队列基于 Linux `5.10.274` 原生 `kernel/locking/rtmutex.c` 与 `Documentation/pi-futex.txt`，读写锁排空状态机参考了上游 `PREEMPT_RT` `rwbase_rt` 的设计思路；其余改动边界见 [docs/proj63_技术方案与成果总览.md](docs/proj63_技术方案与成果总览.md) 第三章。
