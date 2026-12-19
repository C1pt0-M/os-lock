# proj63：Linux 锁优先级传递（RC14 最终参赛版）

> **赛题编号与名称**：`proj63` — Linux 锁优先级传递  
> **参赛队伍**：新疆大学 · 闪动如蝴蝶在双颊（队伍 ID：`T2026107559913964`）  
> **源码基线**：Linux stable `5.10.274`（上游提交 `3a323bc22`）  
> **最终冻结版本**：**RC14**（完整内核源码树镜像见 [GitHub `C1pt0-M/os-lock` (`proj63`)](https://github.com/C1pt0-M/os-lock/tree/proj63)）

---

## 一、赛题背景与作品简介

优先级翻转是指高优先级任务通过锁机制访问共享资源时，若该锁被低优先级任务占有，高优先级任务可能被中/低优先级任务持续阻塞，从而严重影响 Linux 实时性与系统稳定性。

本项目面向 **通用（非 PREEMPT_RT）Linux 5.10.274 内核**，严格围绕赛题要求完成以下目标：
- **实现 `mutex`、`rwsem`、`rwlock` 的优先级继承（PI）与链式传递支持**；
- **通过内核 Kconfig 宏开关控制优先级继承相关特性**（`CONFIG_MUTEX_PI`、`CONFIG_RWSEM_PI`、`CONFIG_RWLOCK_PI`、`CONFIG_RWSEM_PI_SCHED_BOOST`、`CONFIG_LOCK_PI_STATS`、`CONFIG_RWLOCK_PI_PAIRED`、`CONFIG_RWLOCK_PI_MULTI`、`CONFIG_RWLOCK_PI_PAIRED_MR`）；
- **提供与原生锁在无竞争开销、优先级反转时延、并发吞吐及多写者尾延迟方面的定量对比测试数据**。

本作品采用 **三层递进 + 零膨胀共存** 架构：
1. **第一层（核心三锁零膨胀共存 PI）**：`mutex`（32 B）与 `rwsem`（40 B）通过 `RT_MUTEX_PI_TAG` 低位标记与 `union` 复用实现按对象显式 PI 且原生结构体与真实 Slab（`filp` 256 B 等 7 类 Slab 315/315 项读数）零膨胀；保留原生 8 B 自旋 `rwlock_t` 中断安全语义，独立提供任务上下文 `rwlock_pi_t`（40 B），打通三锁全部 6 种排列 × 同/跨核共 **12 条异构跨锁 PI 链**与单/多 waiter 取消交棒。
2. **第二层（`rwsem` 排空反转的锁-调度跨层协同，Boost C）**：默认关闭的 `CONFIG_RWSEM_PI_SCHED_BOOST` 通过 RCU 挂牌 + 每任务 4 槽延迟登记 + CFS 本地重加权，将 4–20 vCPU 下 `rwsem` 多读者 `DRAIN` 中位时延压低 **31%–53%**（P99 最高降 **77.4%**）。
3. **第三层（RC1–RC14 配对多读者真 PI、四级 OOM 回退与自适应并发演进）**：在最终冻结交付版 **RC14** 中，通过 B3 配对多读者真 PI 后端（`CONFIG_RWLOCK_PI_PAIRED_MR`）直接向多名活跃并发读者传递实时优先级并接入跨锁链；针对极端分配失败构建四级应急记录回退栈（全局 8 条 → 每任务 2 条 → 64 条分组共享 → 锁内 PI 互斥兜底），结合写者提前通告、队首批量交接与核数/竞争自适应轮询大幅优化多写者进度与尾延迟。
4. **严格验证闭环**：完成 LKMM（`herd7`）弱序内存模型修复、x86-64 / ARM64 双架构全套回归、两台 8 核 KVM 超 1 小时合计 **868,892,966 次**读写 + **2,240 轮**故障注入零告警长测、RC14 `rtmutex.c` `owner` 增强 KCSAN 目标告警清零（22/118 → **0/0**）及双核取消 **6,400/6,400** 专项验证。

---

## 二、作品文档与演示视频

- **技术报告与实验总览**：详见 [docs/](docs/) 目录
  - [docs/proj63_技术方案与成果总览.md](docs/proj63_技术方案与成果总览.md)（架构原理、设计取舍、完整对比数据、已知边界与答辩要点）
  - [docs/figures/](docs/figures/)（7 张原理图与实测对比科研图表）
  - [docs/OS_LOCK_README.md](docs/OS_LOCK_README.md)（详细工程复现手册）
- **作品解说视频（百度网盘）**：
  - 链接：`待补充（视频录制上传后在此填入百度网盘分享链接）`
  - 提取码：`待补充`
- **完整内核源码树镜像（因 GitLab 单包 50 MiB 限制提供备选）**：
  - [https://github.com/C1pt0-M/os-lock](https://github.com/C1pt0-M/os-lock)（默认分支 `gitee-work` 与最终标签 `proj63`）

---

## 三、仓库目录结构

> 为满足 GitLab 单次推送 50 MiB 限制并方便评委在网页直接审阅核心代码，本仓库收录了 **RC14 修改/新增的全部 29 个核心内核源码文件**、相对官方 `linux-5.10.274` 的完整补丁、内核配置、完整测试框架、长测原始数据与一键拉取构建脚本。
> 本仓保留了从完整 Linux 5.10.274 开发树提取的 2026-11-15 至 2026-12-19 连续研发提交历史（剥离未改动上游内核文件以符合 GitLab 50 MiB 单包限制），完整内核源码树镜像见 GitHub。

| 目录 / 文件 | 说明 |
|---|---|
| `src/` | RC14 修改/新增的 **全部 29 个内核核心文件**（按内核原路径展开，网页可直接审阅代码与注释，与 `patches/effective.sha256` 逐字节一致） |
| `patches/` | `rc14-5.10.274.patch`（相对原生 `5.10.274` 的 29 文件合集补丁，`+3,261 / -133`）、`00-core-base-5.10.274.patch`（Stage 1–6 基础补丁）及完整 SHA-256 校验清单 |
| `configs/` | `rc14.config`（RC14 冻结配置）、`rc14-fault.config`（KASAN 与锁调试配置）、`OS_LOCK_BASELINE.config` |
| `os-lock/` | 全部内核测试模块（`mutex_pi_test.c`、`rwsem_pi_test.c`、`rwlock_pi_test.c`、`pi_matrix.c`）、16 份阶段补丁、`rc14/demo.sh`、ARM64 验证与双核取消专项脚本 |
| `scripts/` | `verify-repo.sh`（离线完整性校验）、`setup-and-demo.sh`（自动拉取官方 `linux-5.10.274` 并一键打补丁、编译与启动 KVM 演示） |
| `results/` | 8.69 亿次小时级长测逐轮数据 `rc13-rounds.csv`、KCSAN 统计 CSV、KVM 快速验收日志与原生基线对照 CSV |
| `docs/` | RC14 完整技术方案总览、高清架构与实测图表、正式技术报告与 AI 使用说明 |
| `Dockerfile` | 与已验证环境一致的 Ubuntu 22.04 编译与 QEMU/KVM 镜像配置 |
| `LICENSE` | Linux 内核源码开源协议（GPL-2.0-only） |

---

## 四、一键校验、编译与复现

> 已验证环境：x86-64 Ubuntu 22.04、GCC 11.4、QEMU/KVM（4 vCPU / 2 GiB 客体内存，无需替换宿主内核）。

### 1. 离线仓库完整性校验（无需下载内核源码，1 秒完成）

```bash
./scripts/verify-repo.sh
```

验证 `src/` 下全部 29 个最终内核文件、补丁文件与 `os-lock/` 测试输入与冻结散列值逐字节一致。

### 2. 安装编译与演示依赖（或使用根目录 `Dockerfile`）

```bash
sudo apt-get update && sudo apt-get install -y \
  build-essential bc bison flex libssl-dev libelf-dev libncurses-dev \
  busybox-static qemu-system-x86 python3 cpio patch gzip xz-utils rsync kmod curl
```

### 3. 一键自动拉取官方 Linux `5.10.274`、打补丁、编译并运行 KVM 演示

```bash
# 自动从镜像源下载官方 linux-5.10.274.tar.xz，打补丁校验后构建并运行快速演示（输出 PI QUICK PASS）
./scripts/setup-and-demo.sh quick

# 运行完整功能与多场景回归（输出 PI DEMO PASS）
PI_ACCEL=kvm ./scripts/setup-and-demo.sh full

# 如本地已有官方 linux-5.10.274 源码目录或压缩包，可直接复用（免下载）：
./scripts/setup-and-demo.sh --linux-src /path/to/linux-5.10.274 quick
./scripts/setup-and-demo.sh --tarball /path/to/linux-5.10.274.tar.xz quick
```

### 4. 手工单补丁方式（适用于已有官方 `linux-5.10.274` 源码树）

```bash
cd /path/to/linux-5.10.274
patch -p1 < /path/to/proj63-os-lock/patches/rc14-5.10.274.patch
cp /path/to/proj63-os-lock/configs/rc14.config .config
make olddefconfig && make -j$(nproc) bzImage modules_prepare
```

---

## 五、开源协议与参考说明

- **源代码协议**：本项目基于 Linux Kernel `5.10.274`，内核及内核模块源码遵循 **GPL-2.0-only** 开源协议（见 [LICENSE](LICENSE)）。
- **文档协议**：本作品新增技术文档与图表遵循 **CC-BY-SA 4.0** 开源协议。
- **参考与原创边界**：
  - 底层优先级继承红黑树与链式传递框架基于 Linux `5.10.274` 原生 `kernel/locking/rtmutex.c` 与 `Documentation/pi-futex.txt`；
  - 读写锁基本排空状态机借鉴了 Linux 上游 `PREEMPT_RT` `rwbase_rt` 的 `READER_BIAS` + 准入门设计思路；
  - 其余按锁零膨胀共存布局、5.10 `rtmutex` 慢路径 acquire 排序与 RC14 `owner` 并发访存修复、`rwbase_pi` 全序 reopen 修复、Scheduler Boost C 跨层协同、配对 MR 多读者真 PI、四级 OOM 回退栈与自适应轮询策略均为本参赛队原创设计与实现，详见 [docs/proj63_技术方案与成果总览.md](docs/proj63_技术方案与成果总览.md) 第三章。
