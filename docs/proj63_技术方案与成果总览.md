# proj63：Linux 锁优先级传递 —— 技术方案、演进思路与实验成果总览

> **赛题来源**：2026 全国大学生计算机系统能力大赛 · 操作系统设计赛（西北区域赛）`proj63`（Linux 锁优先级传递，出题/指导：谢秀奇、成坚 / 华为）  
> **源码基线**：Linux stable `5.10.274`（上游提交 `3a323bc22`）  
> **最终冻结版本**：**RC14（最终参赛版）** — GitHub 默认分支 `gitee-work` 与附注标签 `proj63` 指向交付提交 `3c59d5460`，代码冻结标签 `proj63-rc14` 指向 `a94530b30`（历史基线标签 `proj63-rc2` 保留于 `75236d8b6`）；代码托管仓库 `https://github.com/C1pt0-M/os-lock`  
> **定位说明**：本文档系统梳理了本作品从零基线、基础三锁零膨胀共存、双架构（x86-64 / ARM64）验证到 RC1–RC14 多读者真 PI 演进与小时级稳定性长测的全部设计思路、上游参考依据、原创改进点与完整实验数据，便于审阅与直接填入大赛正式技术报告模板。

---

## 一、赛题要求与作品核心定位

### 1.1 赛题目标对照
- **核心功能**：为 Linux 内核的 **`mutex`、`rwsem`、`rwlock`** 实现优先级继承（Priority Inheritance, PI）与链式传递支持，并通过**内核宏开关（Kconfig）**控制特性启用。
- **工程与评测要求**：基于 Linux `4.19` / `5.10` 或社区主线实现，能够编译、安装并稳定运行；清晰阐述算法思路；提供与原生锁在时延、吞吐等方面的定量对比测试数据。

### 1.2 作品的核心工程定位
Linux 社区在 `PREEMPT_RT` 中通过“将全系统几乎所有自旋锁和读写锁全局替换为可睡眠 RT 锁 + 强制中断线程化”来支持锁优先级继承，但这会带来全局吞吐下降、中断架构大改、驱动兼容性受限及结构体膨胀。

本作品面向 **通用（非 PREEMPT_RT）Linux 5.10 内核**，提出并实现了一套 **“三层递进 + 零膨胀共存 + 多读者真 PI 与双架构可观测”** 的按锁 PI 架构：
1. **第一层（核心三锁零膨胀共存 PI）**：通过 `CONFIG_MUTEX_PI`、`CONFIG_RWSEM_PI`、`CONFIG_RWLOCK_PI` 三个相互独立、默认关闭的宏开关提供按锁显式启用的 PI 能力；在不扩大原生 `mutex`（32 B）、`rwsem`（40 B）、`rwlock_t`（8 B）及真实内核 Slab 缓存的前提下，打通三类锁之间任意排列的 12 条跨锁优先级传递链。
2. **第二层（`rwsem` 排空反转的锁-调度跨层协同）**：针对匿名读者读写锁在 `DRAIN` 阶段无法执行传统多读者 PI 的开放难题，提出并集成了默认关闭的可选机制 `CONFIG_RWSEM_PI_SCHED_BOOST`（**Scheduler Boost C**），通过“RCU 发布排空需求 + 每任务延迟登记 + CFS 调度器本地重加权”将 4–20 vCPU 排空中位延迟压低 31%–53%，并与“锁层固定槽代理 PI（路线 D+）”及“写快路径优化”形成系统定量对比。
3. **第三层（RC1–RC14 配对多读者真 PI、OOM 四级回退与自适应并发演进）**：在最终冻结交付版 **RC14** 中，进一步通过 `CONFIG_RWLOCK_PI_PAIRED` / `CONFIG_RWLOCK_PI_MULTI` / `CONFIG_RWLOCK_PI_PAIRED_MR` 提供 **B3 配对多读者真 PI 后端（MR v7）**，可向多名已登记并发读者直接传递实时优先级并支持跨锁链传播与取消恢复；针对极端内存分配失败设计了**四级应急读者记录回退机制**（保证共享应急池耗尽后仍不丢读者 PI），并通过写者提前通告、队首批量交接与核数/竞争自适应轮询大幅优化多写者进度与尾延迟；在 8 核 KVM（普通版 + KASAN 故障注入版）下完成超 1 小时 **8.69 亿次**读写稳定性长测，并在 RC14 清零了 `rtmutex` `owner` 并发访存的 KCSAN 目标告警（22 / 118 → 0 / 0）。
4. **底层并发正确性与双架构闭环**：结合 Linux 内核内存模型（LKMM / `herd7`）形式化验证，发现并修复了 Linux 5.10 `rtmutex` 慢路径 acquire 排序缺口、`rwbase_pi_reopen` 弱序数据发布缺口、`rwsem_is_contended()` 写者误判缺陷以及 RC14 `rtmutex` `owner` 单次访问标记；核心三锁与 Boost C 完成 **x86-64（KVM）与 ARM64（4 核 Cortex-A53 MTTCG）双架构全套实测**，并提供零快路径开销的 `/proc/lock_pi_stats`（`CONFIG_LOCK_PI_STATS`）实时观测接口。

### 1.3 内核核心改动规模（相对原版 `5.10.274`）
代码采用“基础内核零膨胀核心 + 16 份有序补丁构建最终 RC14 交付内核”的分层组织方式：
- **核心三锁 + Boost C + 观测底座（Stage 1–6，主工作树直接合入）**：共涉及 **20 个内核文件（`+1,428 / -101` 行）**，关闭 Boost C 时所有原生锁零膨胀。
- **最终参赛交付版 RC14（含配对 MR 多读者真 PI、RC3–RC14 全部演进，合集补丁 `rc14-5.10.274.patch`）**：相对原版 Linux `5.10.274`（`3a323bc22`）共涉及 **29 个内核文件（`+3,261 / -133` 行）**，精确分模块统计如下：

| 模块 | 涉及文件 | 相对 `5.10.274` 增量规模 | 控制宏 |
|---|---|---:|---|
| **RT-Mutex 公共底座、内存序与 RC14 `owner` 加固** | `include/linux/rtmutex.h`、`kernel/locking/rtmutex.c`、`kernel/locking/rtmutex_common.h` | +426 / -88 | 任一 PI 宏开启时启用 Tag |
| **Mutex PI** | `include/linux/mutex.h`、`kernel/locking/mutex.c`、`kernel/locking/locktorture.c` | +198 / -3 | `CONFIG_MUTEX_PI` |
| **共享读写引擎 `rwbase_pi` 与 rwsem PI** | `kernel/locking/rwbase_pi.[ch]`、`include/linux/rwsem.h`、`kernel/locking/rwsem.c` | +470 / -16 | `CONFIG_RWSEM_PI` |
| **任务上下文 `rwlock_pi_t` 与 B3 配对接口** | `include/linux/rwlock.h`、`include/linux/rwlock_types.h`、`include/linux/rwlock_pi.h`、`kernel/locking/rwlock_pi.c` | +423 / -21 | `CONFIG_RWLOCK_PI`、`CONFIG_RWLOCK_PI_PAIRED` |
| **多读者真 PI 后端（MR v7 / 配对 MR / RC3–RC13 演进）** | `include/linux/rwlock_mr3.h`、`kernel/locking/rwlock_mr3.c`、`kernel/locking/rwlock_mr3_poll.h`、`kernel/locking/rwlock_mr_common.h`、`kernel/locking/rwlock_paired_mr.h`、`kernel/fork.c` | +1,235 / -0 | `CONFIG_RWLOCK_PI_MULTI`、`CONFIG_RWLOCK_PI_PAIRED_MR` |
| **调度器侧协同（Boost C 与 MR 调度挂钩）** | `include/linux/sched.h`、`include/trace/events/sched.h`、`kernel/sched/{core.c,fair.c,sched.h}` | +254 / -5 | `CONFIG_RWSEM_PI_SCHED_BOOST`（默认 `n`）等 |
| **运行期统计观测 `/proc/lock_pi_stats`** | `include/linux/lock_pi_stats.h`、`kernel/locking/lock_pi_stats.c` | +138 / -0 | `CONFIG_LOCK_PI_STATS`（默认 `n`） |
| **Kconfig 与 Kbuild** | `kernel/Kconfig.locks`、`kernel/locking/Makefile` | +117 / -0 | — |
| **合计（最终 RC14 相对原版 `5.10.274`）** | **29 个内核文件** | **+3,261 / -133** | 全部按需可开关 |

---

## 二、总体架构与十步演进路线

### 2.1 系统分层架构图

```text
+-------------------------------------------------------------------------------+
|                          用户态 / 外置验证与观测层                              |
|  mutex_pi_test.ko | rwsem_pi_test.ko | rwlock_pi_test.ko | pi_matrix/rc3-14   |
|  ./os-lock/rc14/demo.sh (一键验收)  | /proc/lock_pi_stats (零快路径观测)        |
+-------------------------------------------------------------------------------+
|                           内核对外按锁 PI 接口层                               |
|  Mutex PI (32 B)      rwsem PI (40 B/56 B)    rwlock_pi_t (40 B)  B3 配对 MR  |
|  mutex_init_pi()      init_rwsem_pi()         rwlock_init_pi()    (144 B)     |
|  DEFINE_MUTEX_PI()    DECLARE_RWSEM_PI()      pi_read/write_*()   多读者真 PI |
|  (union 零膨胀)       init_rwsem_pi_boost()   (原生 rwlock 8 B)   +自备 guard |
+----------+---------------------+---------------------+---------------+--------+
           |                     |                     |               |
           |                     +----------+----------+               |
           |                                |                          v
           |                   +------------v-------------+  +--------------------+
           |                   | 共享读写状态机 rwbase_pi  |  | 多读者真 PI 引擎    |
           |                   | readers + DRAIN + 全序   |  | rwlock_mr3.c (RC14)|
           |                   | reopen (030332928)       |  | ·四级 OOM 安全回退  |
           |                   +-----+---------------+----+  | ·写者通告+批量交接  |
           |                         |               |       | ·核数/竞争自适应轮询|
           v                         v               v       +---------+----------+
+----------------------------------------------+  +-----------------+  |
|         共享 RT-Mutex PI 传递底座             |  | CFS 调度协同    |  |
|  owner 偏移 0 + RT_MUTEX_PI_TAG (8UL)        |  | (Boost C，可选) |  |
|  5.10 慢路径 acquire 排序修复 (05098346e)     |  | 延迟登记+重加权 |  |
|  RC14 owner 单次访问加固 (ce1f07631, KCSAN 0) |  +-----------------+  |
|  三锁 6 排列 12 条异构跨锁链 + 多读者跨锁传播  |<----------------------+
+----------------------------------------------+
```

### 2.2 分阶段演进脉络
1. **Stage 0（基线确立与工具链固定）**：导入纯净 Linux `5.10.274`（`3a323bc22`），固化 `OS_LOCK_BASELINE.config`（`SMP` + `PREEMPT` + `kvm-clock` + `slab_nomerge`），复现导师提供的用户态 `bench.c` / `bench_sleep.c` 及校验版 `bench_checked.c`，建立同口径对照基准。
2. **Stage 1（Mutex PI）**：设计 `RT_MUTEX_PI_TAG` 低位标记 + `union` 零膨胀布局，实现 `CONFIG_MUTEX_PI`，打通单锁、两级链、跨核、信号取消（`interruptible`/`killable`）、`mutex_lock_io_nested`、Lockdep 及 `locktorture` 压测。
3. **Stage 2（rwsem PI 与 `rtmutex` 底座加固）**：基于 `rt_mutex` 准入门 + 原子读者计数实现 `CONFIG_RWSEM_PI`；期间发现并修复 Linux 5.10 `rtmutex` 慢路径 acquire 内存序缺陷（`05098346e`）；探索串行化、并发门控、固定槽代理 PI（D+）等多条路线。
4. **Stage 3（抽离 `rwbase_pi` 与独立任务上下文 `rwlock_pi_t`）**：抽离公共读写引擎 `rwbase_pi.c` 供 `rwsem` 与 `rwlock_pi_t` 共享；保留原生 8 B `rwlock_t` 不变，新增 40 B 任务上下文可睡眠 `rwlock_pi_t`，实现三锁全部 6 种排列 × 同/跨 CPU 共 12 条异构跨锁 PI 链并通过 KASAN / KCSAN / 1.10 亿次压力验证。
5. **Stage 4（LKMM 形式化审查与并发语义修复）**：独立审查结合 `herd7 7.58` 发现 `rwbase_pi_reopen()` 弱序双快读旧值漏洞并修复为全序 `atomic_add_return()`（`030332928`）；补全 `rtmutex` owner 的 `READ_ONCE` 采样（`b8bbaae87`）；审计并修复 `rwsem_is_contended()` 写者持锁恒返回 true 的语义 Bug（`1eff71e6d`）。
6. **Stage 5（`rwsem` 多读者 DRAIN 探索与 Boost C 正式集成）**：针对匿名读者 `DRAIN` 长尾，完整实现并对比“锁层固定槽 D+”与“调度器延迟重加权 Boost C”，开展 4–20 vCPU 扩展矩阵、固定绑核双层追踪及 Btrfs `commit_root_sem` 原生实测；将默认关闭的 `CONFIG_RWSEM_PI_SCHED_BOOST` 合入主分支（`a3f47cb53`）。
7. **Stage 6（ARM64 弱序跨架构验证与 `/proc/lock_pi_stats` 观测闭环）**：新增零快路径开销的 `CONFIG_LOCK_PI_STATS`（`44239a310`）；交叉编译 ARM64 Linux 5.10 内核并在 4 核 Cortex-A53 MTTCG QEMU 下跑通全套三锁 + 12 链 + 单/多 waiter 取消 + Boost C 回归，反汇编核实 ARM64 硬件全序屏障指令；同步支持 `non-owner` 成对读与真 UP 单核运行（`aa65274f1`）。
8. **Stage 7（RC1–RC2：多读者真 PI `MR v7` 与 B3 配对接口融合）**：构建可睡眠多读者真 PI 后端 `rwlock_mr3.c`（`MR v7`），通过显式登记记录向全部活跃读者实时传递优先级并接入跨锁链；RC2（`proj63-rc2` · `75236d8b6`）整合 B3 配对接口、16/256 次有限重试与有界批量读者交接，完成首个 63 分钟 5.04 亿次稳定性长测冻结。
9. **Stage 8（RC3–RC4：极端 OOM 下的四级读者记录回退，保住多读者 PI）**：修复 RC2 在共享 8 条应急记录耗尽后读者退化为计数导致丢失 PI 的缺陷。RC3（`5e0f133f3`）引入“全局 8 条应急记录 → 每任务内嵌 2 条记录 → 锁内备用记录 + 独立 PI 互斥锁”三级兜底及 `paired_mr_read_guarded()` 自备记录接口；RC4（`c8ca8f7a7`）在任务预留用尽与锁内串行之间插入 64 条分组共享记录（8 组 × 8 条），将深层嵌套 8 读吞吐提升至 RC3 的 14.3×（4 核）与 107.0×（8 核）。
10. **Stage 9–10（RC5–RC14：公平性与尾延迟自适应收敛、8.69 亿次长测与 KCSAN 收口冻结）**：RC5–RC13 依次落地写者提前通告、写解锁直接批量放行队首最多 8 名普通读者、排队后有限轮询（8 核多写者进度 +521%–+724%、P99 降 70.8%–80.8%）、低核数预算收敛、3–4 核动态预算与 5+ 核末位读者排空追加轮询，并在 RC13 完成两台 8 核 KVM（普通版 + KASAN 故障注入版）超 1 小时 **868,892,966 次**读写与 2,240 轮故障注入零告警长测；RC14（`ce1f07631` + `a94530b30` + `3c59d5460`）为 `rtmutex.c` `owner` 并发访存补齐 `READ_ONCE`/`WRITE_ONCE`（增强 KCSAN 目标告警 **22/118 → 0/0**），修复双核取消测试阻塞采样时机（6,400/6,400 全通过），并完成最终参赛版冻结与 GitHub 交付。

---

## 三、明确边界：参考了什么 vs 我们的改进与创新

为确保学术诚信与答辩经得起内核专家深挖，下表清晰区分**上游参考**与**本作品自身设计与改进**：

| 维度 | 参考来源（上游 / 社区已有工作） | 本作品的改进、原创设计与工程突破 |
|---|---|---|
| **PI 传递底层机制** | Linux 5.10 内核原生 `kernel/locking/rtmutex.c`（红黑树等待队列、`pi_waiters`、链式遍历 `rt_mutex_adjust_prio_chain`）与 `Documentation/pi-futex.txt`。 | ① 挪动 `rt_mutex.owner` 至偏移 0 并引入不可变位标 `RT_MUTEX_PI_TAG (8UL)`，打通外层锁 `union` 复用；<br>② 发现并修复 5.10 慢路径成功获取缺少 acquire 排序的问题（`05098346e`）、owner 采样 `READ_ONCE` 加固（`b8bbaae87`）以及 RC14 等待位/交接单次访问标记（`ce1f07631`，目标 KCSAN 告警 140→0）；<br>③ 新增 `rt_mutex_lock_locked_nolockdep` 等无重复 Lockdep 记账的内部接口及 MR 批量交接/登记原语。 |
| **读写锁基本状态机** | 借鉴 Linux 5.15+ 合入主线的 `PREEMPT_RT` `kernel/locking/rwbase_rt.c` 思想（`READER_BIAS` 负偏置 + `rt_mutex` 准入门 + 写者 `DRAIN` 排空）。 | ① 将其适配为**通用非 RT 内核下的按锁共存引擎 `rwbase_pi.c`**，与原生 `rwsem` 在 40 B 内零膨胀共存；<br>② 用 `herd7` LKMM 发现了 `rwbase_pi_reopen()` 仅用 release 导致连续两个快读者在弱序架构丢失写者发布的缺口，升级为全序 `atomic_add_return()`（`030332928`）；<br>③ 修复 `rwsem_is_contended()` 在写者持锁态恒返 true 的语义缺陷（`1eff71e6d`），准确区分 DRAIN 与写者门等待。 |
| **Mutex / rwlock 架构选型** | `PREEMPT_RT`（`CONFIG_RT_MUTEX_FULL`）将全系统 `mutex`/`rwsem`/`rwlock`/`spinlock` 全局转为可睡眠 RT 锁。 | **面向非 PREEMPT_RT 通用内核的零膨胀共存与安全边界设计**：<br>① `mutex` / `rwsem` 按对象 `*_init_pi()` 显式启用，普通锁与 7 类真实 Slab（含 `filp` 256 B）**零字节膨胀**、原生快路径退化 `<0.5 ns`；<br>② 不强改全局 8 B 自旋 `rwlock_t`（避免非线程化中断死锁与 Slab 膨胀），独立设计 40 B 任务上下文 `rwlock_pi_t` 与运行期上下文保护（`pi_require_context`），并在 RC1–RC14 进一步提供 B3 配对 MR 多读者真 PI 后端。 |
| **多读者 DRAIN 反转难题** | 上游 `PREEMPT_RT` `rwbase_rt` 至今不支持多读者 DRAIN 阶段 PI；赛题参考了 LWN *Utilization inversion and proxy execution* 的调度/锁协同问题意识。 | **系统推进了三条递进方案并全部落地可复核证据**：<br>① **Scheduler Boost C（`CONFIG_RWSEM_PI_SCHED_BOOST`，默认关）**：锁-调度跨层延迟重加权，普通读零调度锁，4–20 vCPU DRAIN 中位延迟降 **31%–53%**，并用真实 Btrfs 观测界定适用边界；<br>② **路线 D+（独立研究分支）**：固定 K=2/4 槽位逐槽代理真 PI，量化揭示对象膨胀（104/168 B）与 LKMM/KCSAN 复杂度的硬权衡；<br>③ **配对 MR 多读者真 PI（`CONFIG_RWLOCK_PI_PAIRED_MR`，RC1–RC14 最终冻结）**：通过显式读者登记表实现**真正的多读者实时优先级继承与跨锁链传播**，并用四级 OOM 回退机制（全局 8 条 → 每任务 2 条 → 64 条分组共享 → 锁内 PI 互斥兜底）消除分配失败失真，结合写者通告、队首批量交接与核数自适应轮询兼顾吞吐、公平性与尾延迟。 |
| **验证与可观测性** | Linux 内核自带 `tools/memory-model/`（LKMM）、`locktorture`、KASAN/KCSAN 及 `kernel/locking/lock_events.c` 的 per-CPU 统计范式。 | ① 构建跨 x86-64 与 ARM64 的自动化 QEMU 一键验证体系与 RC14 离线核验/一键演示入口 `./os-lock/rc14/demo.sh`；<br>② 在 ARM64 `vmlinux` 反汇编中直接验证 `ldaddal` 与 `stlxr + dmb ish` 弱序屏障；<br>③ 完成两台 8 核 KVM 超 1 小时 **8.69 亿次**读写 + 2,240 轮分配失败故障注入长测，以及 6,400 次双核取消专项验证与 `/proc/lock_pi_stats` 观测闭环。 |

---

## 四、核心模块实现细节与每一步设计取舍

### 4.1 共享底座：指针低位 Tag 与零膨胀内存布局
- **位分配原理**：Linux `task_struct` 按 `L1_CACHE_BYTES`（x86-64 / ARM64 均为 64 B）对齐，指针低 6 位恒为 `0`。
  - 原生 `mutex->owner` 占 bit 0–2（`WAITERS=0x01`、`HANDOFF=0x02`、`PICKUP=0x04`）；
  - 原生 `rwsem->owner` 占 bit 0–2（`READER_OWNED=1<<0`、`RD_NONSPINNABLE=1<<1`、`WR_NONSPINNABLE=1<<2`）；
  - `rt_mutex->owner` 占 bit 0（`RT_MUTEX_HAS_WAITERS = 1UL`）；
  - **bit 3（`RT_MUTEX_PI_TAG = 8UL`）三方均未使用**，且锁初始化发布后终身不可变。
- **结构体对齐与编译期保障**：
  - 将 `struct rt_mutex` 的 `owner` 字段移至偏移 0；
  - `struct mutex`（32 B）中 `union { struct rt_mutex pi_lock; struct { atomic_long_t owner; ... }; }` 使两个 `owner` 严格重合于偏移 0；
  - `struct rw_semaphore`（40 B）中 `union { struct { atomic_long_t count; atomic_long_t owner; ... }; struct { atomic_t readers; struct rt_mutex gate; } pi; }` 利用 4 B `readers` + 4 B 对齐填充，使 `pi.gate.owner` 严格重合于原生 `owner`（偏移 8）；
  - 通过 `static_assert` 在编译期强制校验偏移一致、字段等宽、掩码无冲突及 `L1_CACHE_BYTES >= 2 * RT_MUTEX_PI_TAG`。
- **`rtmutex.c` 底座修复（`05098346e`）**：
  - 原版 5.10 的 `rt_mutex_set_owner()` 与 `fixup_rt_mutex_waiters()` 仅使用 `WRITE_ONCE`，当上一持有者通过无锁快路径 `cmpxchg_release` 释放时，慢路径获取者缺乏配对的 acquire 语义；修复为 `xchg_acquire`，并在 `mark_rt_mutex_waiters()` 成功 RMW 后补充 `smp_mb__after_atomic()`。

### 4.2 Mutex PI（`CONFIG_MUTEX_PI`）
- **显式接口**：`mutex_init_pi(lock)` / `DEFINE_MUTEX_PI(name)` 将 `owner` 初始化为 `RT_MUTEX_PI_TAG`；关宏时退化为原生初始化。
- **零侵入分发**：在 `mutex_lock` / `mutex_unlock` / `mutex_lock_interruptible` / `mutex_lock_killable` / `mutex_trylock` / `mutex_lock_io_nested` 入口检查 `mutex_uses_pi(lock)`（测试 `owner & 8UL`），PI 实例直接路由至 `rt_mutex_*_nolockdep()`（外层 `mutex` 自身保留 Lockdep 记账，避免双记账）；`__mutex_owner()` 自动屏蔽 tag 与 waiter 位，因此 `mutex_is_locked()`、`mutex_trylock_recursive()`、`mutex_destroy()` 天然兼容。

### 4.3 读写锁共享状态机 `rwbase_pi.c` 与 rwsem PI（`CONFIG_RWSEM_PI`）
共享引擎仅由一个 32 位原子计数 `atomic_t readers` 和一把 `struct rt_mutex gate` 构成，计数划分三个互不重叠的状态区间：
- **开放态（空闲 / `N` 个活跃读者）**：`RWBASE_PI_READER_BIAS`（`INT_MIN`）至 `INT_MIN + N`（**严格 `< 0`**）；
- **排空态（DRAIN，写者持 `gate` 等 `N` 个老读者退出）**：`0` 至 `N`（**`0 <= count < 2^30`**）；
- **写者独占态**：`RWBASE_PI_WRITER_BIAS`（`1 << 30`）。

关键路径与修复：
1. **读快路径**（`rwbase_pi_read_trylock`）：当 `count < 0` 时直接 `atomic_try_cmpxchg_acquire(readers, &count, count + 1)`，**不碰 `gate` 和自旋锁**，实现多读者完全并发。
2. **读慢路径**（`rwbase_pi_read_slowlock`）：快读失败后持 `gate->wait_lock` 调用 `rt_mutex_lock_locked_nolockdep(gate, state)` 阻塞并**向持 `gate` 的写者捐赠优先级**；获取 `gate` 后 `atomic_inc(readers)` 并立刻释放 `gate`，放行后续并发读者。
3. **写路径与 DRAIN**（`rwbase_pi_write_lock`）：先抢 `gate`（触发对前任写者的 PI）→ 锁 `wait_lock` 减去 `INT_MIN` 关闭读入口 → 循环等待 `readers == 0` 后置为 `WRITER_BIAS`；若 `killable` 收到信号，则 `rwbase_pi_reopen` 加回 `INT_MIN` 回滚并解锁 `gate`。
4. **读解锁**（`rwbase_pi_read_unlock`）：`if (unlikely(atomic_dec_and_test(readers)))` 仅在写者排空且自身是最后退出的读者时进入 `rwbase_pi_wake_writer()` 唤醒 `rt_mutex_owner(gate)`。
5. **写解锁 / 降级与弱序发布修复（`030332928`）**：`rwbase_pi_write_release()` 调用 `rwbase_pi_reopen()` 一次性将 `WRITER_BIAS` 恢复为 `INT_MIN`（或 `downgrade_write` 时的 `INT_MIN + 1`）。`herd7` 模型证明若 reopen 仅用 `atomic_add_return_release()`，第二个快读者读取第一个快读者更新后的计数时，在弱序架构（ARM64）上可能读到写者之前的旧数据（`Sometimes 1 8`）；改为全序 `atomic_add_return()` 后彻底消除反例（`Never 0 7`），且在 x86-64 上与原先指令完全一致（零退化）。
6. **`rwsem_is_contended()` 语义修复（`1eff71e6d`、`7a529aed7`）**：原实现 `atomic_read(&sem->pi.readers) > 0` 在写者独占态（`1 << 30`）无等待者时误报 `true`；进一步移除 `count < 0` 早退分支后，即便在 `downgrade_write()` 已将 `readers` 重新开放（`< 0`）而 `gate` 仍挂有等待写者的交接窗口，也能准确返回 `1`（仅在活跃 DRAIN `0 < count < WRITER_BIAS` 或 `gate.owner & RT_MUTEX_HAS_WAITERS` 时返回 `1`）。
7. **成对 `non-owner` 读支持与 Boost 槽隔离（`7a529aed7`）**：PI `rwsem` 支持成对使用 `down_read_non_owner()` 与 `up_read_non_owner()`——可转交读锁计入 `readers`、参与写者排空并在跨任务释放时唤醒等待写者，同时主动跳过每任务 Boost C 槽登记，避免跨任务释放后残留槽位。

### 4.4 任务上下文 rwlock PI（`CONFIG_RWLOCK_PI`）
- **为何单拆 `rwlock_pi_t`**：原生 `rwlock_t` 为 8 B 关抢占自旋锁，广泛用于硬件中断/软中断（`read_lock_irqsave`/`_bh`）以及 `struct file`（256 B Slab）等海量对象；在非 PREEMPT_RT 内核里强改全局 `rwlock_t` 会引发中断上下文睡眠死锁与全机 Slab 膨胀。
- **契约与防护**：独立定义 40 B 类型 `rwlock_pi_t` 与 6 个公开 API（`pi_read_lock`、`pi_write_lock`、`pi_read_trylock`、`pi_write_trylock`、`pi_read_unlock`、`pi_write_unlock`），共享 `rwbase_pi.c`，不可中断。入口通过 `pi_require_context()` 严检 `in_interrupt() || in_atomic() || irqs_disabled() || current->state != TASK_RUNNING`（`trylock` 警告并返回 0，`void` 加锁及非 owner 写解锁触发 `WARN + BUG` 防止无保护进入临界区）；Lockdep 开启时拦截同实例递归加锁。
- **关宏回退**：`CONFIG_RWLOCK_PI=n` 时别名映射到原生 `rwlock_t`（不提供 PI 且临界区不可睡眠），关闭态不导出任何 rwlock PI 符号。

### 4.5 多读者 DRAIN 难题深度探索与 Boost C（`CONFIG_RWSEM_PI_SCHED_BOOST`）
写者进入 `DRAIN` 后，存量读者是匿名的，RT-Mutex 无法向所有读者捐赠优先级。我们对比了两条路线：
- **路线 D+（独立分支 `experiment/rwsem-pi-dplus-complete`，未合入）**：在 `rwsem` 内置 K=2 或 K=4 个 `rt_mutex` 槽，快读占槽后复查关门状态，写者按升序依次抢占各槽以实现真正的多读者代理 PI。虽能把 2/4 读者反转从 `8.78 / 10.28 ms` 降到 `1.12 / 2.26 ms`，但对象膨胀至 **104 / 168 B**、混合负载无普遍收益、且触发 5 条 `RTM-owner` KCSAN 告警与 `herd7` 组合验证未闭环，因此保留为独立对照研究。
- **路线 C / Scheduler Boost C（已合入主分支，默认关闭 `CONFIG_RWSEM_PI_SCHED_BOOST=n`）**：采用**锁-调度跨层协同**，将“锁主动推给所有读者”反转为“调度器本地按需拉取”：
  1. **RCU 按需挂牌**：仅显式调用 `init_rwsem_pi_boost()` 的对象，在写者真正进入 DRAIN 睡眠前通过 `rcu_assign_pointer(sem->pi.drainer, current)` 发布写者指针，获锁或取消前清零。
  2. **每任务 4 槽延迟登记**：读者拿读锁时仅关本地中断，将 `sem` 写入 `current->rwsem_boost_held[0..3]`，**快路径完全不拿 `rq->lock` 或 `pi_lock`**；普通短读在解锁时见 `rwsem_boost_active == false` 直接返回，零调度锁成本。只有读者持锁跨过切出（`__schedule`）、本地时钟（`scheduler_tick`）或公平类入队（`enqueue_task_fair`）时，才顺手挂入 `rq->rwsem_boost_holders`。
  3. **本地 CFS 重加权（无跨核 IPI、无反向锁序）**：`rwsem_boost_tick()` 每 tick 每 rq 最多轮转 8 个持锁者，在 `rcu_read_lock()` 下读取其最多 4 把锁上的实时 `READ_ONCE(writer->prio)`（可动态感知晚到的 Mutex PI 捐赠与撤销），取最强需求并映射至 CFS 权重（最高 `nice -20`），调用 `reweight_task()` 并触发 `resched_curr(rq)`。采样端绝不回取 `gate->wait_lock`；释放前先同步恢复权重再解锁 `rwbase_pi`，迁移/离开公平类时在 `dequeue_task_fair()` 提前复原基础权重。
  4. **诚实边界与规范表述**：PI `rwsem` 实现了写者 Gate 等待阶段的优先级继承；对于多读者 DRAIN 阶段，提供了可选的 CFS 权重辅助机制（Boost C），以缓解部分被抢占读者导致的等待长尾，但该机制**不等价于传统 RT-Mutex 优先级继承**——仅改善 CFS 公平类读者的 CPU 抢占等待，不改 `p->prio`、不升 RT/DL 类，面对 `SCHED_FIFO` 干扰者不会越级抢占（已由 `suite=14` 负向边界测试在双架构实测验证）。**空间成本在编译期按 Kconfig 决定**：一旦开启 `CONFIG_RWSEM_PI_SCHED_BOOST=y`，`struct rw_semaphore` 类型布局即从 40 B 增至 **56 B**（即使某个对象未调用 `init_rwsem_pi_boost()`），且 `struct task_struct` 会增加 4 槽与链表跟踪字段（`rwsem_boost_held[4]` 等），按对象选择仅控制运行期是否启用 Boost 行为；关闭此开关时仍保持 40 B 零膨胀；启用 Boost 的普通读路径增加 ~25 ns。

### 4.6 运行时可观测统计（`CONFIG_LOCK_PI_STATS`）
- 实现于 `include/linux/lock_pi_stats.h` 与 `kernel/locking/lock_pi_stats.c`，默认关闭（`n`），关闭时全部插桩编译为空内联函数。
- 使用 `DEFINE_PER_CPU` 数组 + `atomic_t lock_pi_max_chain_depth` 仅在慢路径/提权路径计数（不改变任何锁结构体大小，不碰无竞争快路径），通过 `/proc/lock_pi_stats` 实时查看汇总，写入 `"0"` 即可清零重置。
- **统计口径澄清（`7a529aed7`）**：`pi_*` 汇总包含 PI-futex 在内的全部 RT-Mutex 使用者；`rwbase_pi_*` 与 `boost_c_*` 分别对应 PI 读写锁排空与 `rwsem` 调度辅助。

### 4.7 配对多读者真 PI 后端与 RC1–RC14 演进（`CONFIG_RWLOCK_PI_PAIRED_MR`）
为彻底攻克“多读者持锁期间高优先级写者（或迟到高优读者）被阻塞时无法逐读者实时提权”的难题，最终参赛交付版 **RC14** 在保留基础三锁零膨胀核心不变的前提下，通过 16 份有序补丁构建了配对多读者真 PI 后端（核心文件 `kernel/locking/rwlock_mr3.c`、`rwlock_mr3_poll.h`、`rwlock_mr_common.h`、`rwlock_paired_mr.h`）：

1. **显式读者登记与多读者实时 PI（RC1–RC2）**：
   - 每个活跃读者在读桶中挂载一条 `struct mr3_guard` 登记记录。高优先级写者关闭读入口并进入排空后，遍历全部已登记活跃读者，直接沿 RT-Mutex / 调度器优先级链路向所有读者捐赠实时优先级（如 `120 → 49`），并支持与 `mutex` / `rwsem` 组成跨锁传递链；写者取消（`-EINTR`）或读者退出时精确撤销并恢复原优先级。
   - 通过 B3 配对接口将可睡眠 MR 后端映射到显式初始化的 `struct rwlock_pi_pair`，复用标准读写调用形态，同时原生 `rwlock_t` 依然保持 8 B 自旋语义不受影响。
2. **四级 OOM 安全读者记录回退栈（RC3–RC4）**：
   - RC2 在读者记录分配失败且 8 条全局共享应急记录全部占满时会退化为纯计数，保留互斥但丢失对后续读者的实时 PI。
   - **RC3（`5e0f133f3`）与 RC4（`c8ca8f7a7`）彻底消除该盲区**，为阻塞读建立四级完整登记回退栈，确保任何深度下都不退化为匿名计数：
     1. 优先复用任务本地缓存或非阻塞分配；
     2. 分配失败时借用 **8 条全局应急记录**；
     3. 仍耗尽时使用**当前任务内嵌的 2 条私有记录**（`task_struct` 仅在启用配对 MR 配置下从 7040 增至 7168 B，`kernel/fork.c` 创建子任务时清空副本）；
     4. 任务预留用尽后，从 **64 条分组共享记录**（8 组 × 8 条，按 CPU 起始组跨组原子位图借用，释放时按地址原子归还，`rwlock_pi.o` BSS 增加 4,608 B）借用，保住深层嵌套并发读吞吐；
     5. 全部共享与私有记录仍耗尽时，获取**目标锁内备用记录**（由锁内独立 PI 互斥锁保护，`sizeof(struct rwlock_pi_pair)` 为 144 B）再进入 MR 登记——此时最深回退可串行化但仍保持完整 PI 传递与跨锁传播。此外提供 `paired_mr_read_guarded()` / `paired_mr_release_guarded()` 允许调用方自备栈/静态 `mr3_guard` 彻底跳过分配；`read_trylock` 维持非阻塞失败语义。
3. **写者通告、队首批量交接与核数/竞争自适应轮询（RC5–RC13）**：
   - **写者提前通告与直接批量交接（RC5，`8c8e5d389`）**：竞争写者抢门失败立即递增 `writers` 通告计数以抑制快读持续插队；成功写入释放时在持有入口锁期间以 release 语义重新开放登记，并调用 `rt_mutex_mr_grant()` 直接从队首连续放行最多 8 名合格普通读者（遇到写者、RT/可中断等待者或忙桶即停），避免“先唤醒领头读者再二次交接”的调度开销。
   - **排队后有限轮询与核数自适应预算（RC6–RC8）**：RC6（`82799efb8`）在进入 PI 队列后引入有限轮询显著扭转高核数多写者饥饿与尾延迟；RC7（`416d43b26`）区分 1 核 / 2–4 核 / 5+ 核三档预算，低核数下读者入队即睡眠以消除无效自旋 CPU；RC8（`9bb7bc6e8`）在 3–4 核上根据已通告写者数、在线 CPU 数及剩余待排空读者数实时收敛预算（通告写者 +1 达在线 CPU 数时立即清零转睡眠）。
   - **5+ 核写者排空追加轮询收敛（RC10–RC13）**：5 核及以上入口持有者关门等待读者退出时首段最多轮询 512 次，满足条件时最多追加 1,536 次（每 32 次复查在线核数、本地运行队列竞争、通告写者与读者数，每次检查读者清空、优先级变化与调度请求）：无其他通告写者时可等待最多 `nr_online_cpus - 1` 名读者（RC12），有其他通告写者时仅在剩最后 1 名读者且其他通告写者不超过 `nr_online_cpus - 2` 时继续短暂轮询（RC13，`3f4faf2a4`）。无锁采样仅决定等待策略，最终互斥与唤醒确认仍在等待队列锁下由 `mr3_empty()` 完成。
4. **RC14 `rtmutex` `owner` 并发单次访问加固与双核采样修正（`ce1f07631`、`a94530b30`）**：
   - `rtmutex.c` 的 `owner` 字段同时承载任务指针、`RT_MUTEX_HAS_WAITERS` 位与 `RT_MUTEX_PI_TAG`。RC14 对调试版设等待位、普通版清等待位以及唤醒队首交接路径补齐 `READ_ONCE` / `WRITE_ONCE` 单次访问标记，约束编译器撕裂/重读（保留原锁互斥、CAS 与屏障语义）。
   - 同步修复测试夹具中双核取消用例的阻塞采样时机：按调度器 `try_to_wake_up()` 顺序依次确认任务状态、`on_rq == 0` 和 SMP 下的 `on_cpu == 0`，避免任务刚置睡眠态但尚在运行队列时提前误判优先级未传递。

---

## 五、完整测试与实验结果汇总

> **口径声明**：下列数据严格按实验批次与运行环境分列，不跨批次混拼中位数；全部为合成 KVM/QEMU 或专项内核观测数据，正面收益与代价/反例一并如实呈现。

### 5.1 统一对比环境与方法（冻结基线对比 `final-baseline-comparison`，基点 `290d0b5b8`）
- **版本口径说明**：§5.1–§5.6 的 9 次独立启动统一性能对比，对比的是**原版 `baseline`（`3a323bc22`）**与**首版冻结交付 `000`/`111`（提交 `290d0b5b8`）**；后续在 `030332928`、`1eff71e6d`、`a3f47cb53`、`44239a310`、`8cb4a991b`、`8c88bbbb9`、`7a529aed7` 上完成的修复、Boost C 集成、边界与多 waiter 取消测试补全、UP/non-owner/降级加固及双架构演示验证单列于 §5.7–§5.12，不将历史基线表混作最终 `HEAD` 的全量重测。
- **宿主机 / 客体**：Windows 11 + Ubuntu 22.04 WSL2，GCC 11.4.0，QEMU 6.2.0/KVM，4 vCPU、2 GiB、`kvm-clock`、`slab_nomerge`、无探针。
- **防漂移设计**：三镜像按 `baseline/000/111`、`000/111/baseline`、`111/baseline/000` 轮换顺序完成 **3 轮 9 次独立启动**；先按单客体取中位数，再取 3 次启动中位数。

### 5.2 类型大小与真实 Slab 零膨胀验证（315/315 完全一致）

| 锁结构体 `sizeof` (B) | 原版 `baseline` | 冻结 `000`（全关） | 冻结 `111`（三 PI 开、Boost 关） | `111 + Boost C`（显式开启） |
|---|---:|---:|---:|---:|
| `struct mutex` | 32 | 32 | **32** | 32 |
| `struct rw_semaphore` | 40 | 40 | **40** | 56 |
| `rwlock_t`（原生） | 8 | 8 | **8** | 8 |
| `rwlock_pi_t`（独立 PI 型） | 不提供 | 8（原生别名） | **40** | 40 |

7 类真实内核 Slab Cache × 5 项属性（`object_size / slab_size / align / order / objs_per_slab`）× 9 次客体启动共 **315/315 项读数完全一致**（三 PI 开启、Boost 关闭）：

| 真实 Slab Cache | `baseline` | `000` | `111`（三 PI 开、Boost 关） |
|---|---|---|---|
| `filp` | `256 / 256 / 64 / 0 / 16` | 一致 | **一致（256 B 槽不变）** |
| `inode_cache` | `568 / 576 / 8 / 2 / 28` | 一致 | **一致** |
| `mm_struct` | `1016 / 1024 / 64 / 2 / 16` | 一致 | **一致** |
| `TCP` | `2200 / 2240 / 64 / 3 / 14` | 一致 | **一致** |
| `UDP` | `1088 / 1088 / 64 / 3 / 30` | 一致 | **一致** |
| `UNIX` | `1024 / 1024 / 64 / 2 / 16` | 一致 | **一致** |
| `fasync_cache` | `48 / 48 / 8 / 0 / 85` | 一致 | **一致** |

### 5.3 内核无竞争锁开销（x86-64/KVM，单位：`ns / 加解锁对`）
每客体 31 批 × 100,000 对取中位数，再取 3 次启动中位数：

| 锁路径 | `baseline` 原生 | `000` 原生 | `111` 原生 | `111` PI | 关键结论 |
|---|---:|---:|---:|---:|---|
| **Mutex** | 13.872 | 14.223 | 13.894 | **14.362** | 原生零退化，PI 仅增加 ~0.47 ns |
| **rwsem 读** | 11.809 | 11.994 | 11.641 | **12.372** | 快路径读仅增 ~0.73 ns |
| **rwsem 写** | 12.088 | 12.237 | 11.674 | **49.790** | 因写加/解锁进出 `gate->wait_lock`（独立写快路径分支可压至 ~18 ns） |
| **rwlock 读** | 12.247 | 12.536 | 10.980 | **20.556** | 睡眠型读比原生自旋慢 ~9.6 ns |
| **rwlock 写** | 6.290 | 6.456 | 6.223 | **55.230** | 睡眠型写开销显著高于自旋（写快路径分支可压至 ~25 ns） |

### 5.4 优先级反转消除与响应时延对比（x86-64/KVM）

#### （1）Mutex 与 rwsem 反转对比（高优任务 H 从请求到获锁时延，单位：`ms`）
调度优先级设置（内核 `task_struct::prio` 数值越小优先级越高，因此 **H > M > L**）：
- **L（低优持锁者）**：`SCHED_NORMAL, nice 0`（内核 `prio 120`）
- **M（中优干扰者）**：`SCHED_FIFO, sched_priority=1`（`sched_set_fifo_low()`，内核 `prio 98`）
- **H（高优等待者）**：`SCHED_FIFO, sched_priority=50`（`sched_set_fifo()`，内核 `prio 49`）

负载参数：Mutex 场景中 L 持锁忙等 5 ms、M 忙等 30 ms；rwsem 场景中同 CPU 下 L 忙等 2 ms、M 忙等 12 ms。

| 场景 | 中优干扰 M | `baseline` 原生 | `000` 原生 | `111` 原生 | `111` PI | 优先级轨迹（L） |
|---|---|---:|---:|---:|---:|---|
| **Mutex** | 无（M=0） | 5.005 | 5.003 | 5.003 | **5.006** | 原生 `120`；PI `120→49→120` |
| **Mutex** | **有（M=1）** | 35.051 | 35.062 | 35.047 | **5.005** | **消除全部 30 ms 反转** |
| **rwsem `WAIT_GATE`** | 无（M=0） | 2.007 | 2.006 | 2.006 | **2.010** | PI 写者 `120→49→120` |
| **rwsem `WAIT_GATE`** | **有（M=1）** | 14.041 | 14.048 | 14.032 | **2.010** | **消除全部 12 ms 反转** |
| **rwsem `DRAIN`（无 Boost）** | 无（M=0） | 2.007 | 2.006 | 2.007 | 2.006 | 读者保持 `120` |
| **rwsem `DRAIN`（无 Boost）** | **有（M=1）** | 14.053 | 14.039 | 14.037 | **14.045** | **已知边界：匿名读者不获 PI** |

#### （2）rwlock 四组响应场景与反例对照（有 M=12 ms 干扰，L 忙等 ~2 ms）

| 场景与指标 | `baseline` 原生 | `111` 原生 | `111` PI (`rwlock_pi_t`) | 机制解释 |
|---|---:|---:|---:|---|
| **同核无关高优任务响应**（ms） | 2.352 | 2.182 | **0.000872（0.87 µs）** | **提升 ~2500×**：PI 持锁不关抢占，不阻塞无关高优任务 |
| **跨核 L 写 / H 读 H 的 CPU 耗时**（µs） | 2530.2 | 2176.8 | **20.1** | **降耗 ~99%**：睡眠等待取代跨核忙等空转（墙钟仍约 2.6 ms） |
| **跨核 L 写 / H 写 H 的 CPU 耗时**（µs） | 2852.0 | 2233.5 | **22.5** | **降耗 ~99%**：同上（且写 owner 完成 `120→49→120` PI 提升） |
| **同核 L 写 / H 读、写墙钟响应**（ms） | 2.25 / 2.36 | 2.36 / 2.46 | **2.26 / 2.26** | PI 写者被提至 49 抵御 M 抢占，墙钟与原生持平 |
| **L 读 / H 写 `DRAIN` 反例**（ms） | 2.292 | 2.285 | **14.180（恶化）** | **如实披露反例**：原生读者关抢占挡住 M；PI 读者可被 M 抢占且无多读者 PI |

### 5.5 并发读写吞吐与写争用代价（8 worker × 25,000 次，2.5 µs 忙等临界区）

| 锁类型 | 读写配比 | `111` 原生（`kops/s` / `CPU ns/op`） | `111` PI（`kops/s` / `CPU ns/op`） | 趋势说明 |
|---|---|---|---|---|
| **rwsem** | 8R0W（纯读） | 1445.3 / 2727.9 | **1410.5 / 2764.3** | 接近原生（-2.4%），并发读不串行化 |
| **rwsem** | 7R1W（读多写少） | 737.1 / 3679.0 | **805.3 / 2921.7** | 读多写少吞吐与 CPU 均不逊于原生 |
| **rwsem** | 4R4W（均衡争用） | 323.9 / 6879.3 | **160.9 / 10105.4** | **写争用代价**：RT-Mutex 无乐观自旋，切出/唤醒开销占主导 |
| **rwsem** | 0R8W（纯写争用） | 292.2 / 10354.1 | **118.8 / 12143.8** | 同上（实时优先级确定性换取纯写吞吐） |
| **rwlock** | 8R0W（纯读） | 1424.5 / 2751.6 | **1381.8 / 2844.9** | 接近原生（-3.0%） |
| **rwlock** | 7R1W | 826.3 / 4709.2 | **754.7 / 2957.1** | 睡眠等待显著降低无效自旋 CPU 消耗 |
| **rwlock** | 4R4W | 450.1 / 8638.0 | **156.9 / 10588.0** | 睡眠锁写密集吞吐低于自旋锁 |
| **rwlock** | 0R8W | 346.8 / 11338.9 | **126.7 / 11397.1** | 同上 |

### 5.6 三锁异构链、构建矩阵、用户态 PI-futex 与原版 `bench`
- **构建与多环境异构链**：**19/19 编译配置通过**（普通 SMP 8 种开关组合、调试/Lockdep SMP 8 种、UP 单核 3 种，证明三个开关完全解耦）；**72/72 三锁异构链通过**（`mutex` / `rwsem` / `rwlock_pi_t` 全部 6 种排列 × 2 种部署 × 6 套环境，其中 1 vCPU 环境的两种部署均为同 CPU），逐链验证根持有者 `120→49→120`、两级中间持有者 `98→49→49→98` 逐层传递与复原。
- **用户态 PI-futex 回归**（验证 `05098346e` 未破坏既有 PI-futex）：单锁 `none 120.07 ms → pi 20.02 ms`，两级链 `none 120.07 ms → pi 20.03 ms`，三镜像一致。
- **导师原版 `bench` / `bench_sleep` / `bench_checked`**：三镜像同静态二进制实测中位 P50 基本一致（T0 22–24 ns，T1/T2 241–295 ns）；`bench_sleep` 与 `bench_checked` 在全部 9 次启动中均触发默认 RT 带宽限流（`1000000/950000 µs`），导致最大尾值达数秒级，原始记录完整保留，不作删改或错误归因。

### 5.7 形式化内存序（LKMM）与 ARM64 硬件屏障验证
- **`rwbase_pi_reopen` 通用 LKMM 检查（`herd7 7.58`）**：
  - 修复前（`atomic_add_return_release`）：双快读者旧值查询 **`Sometimes 1 8`**（证明弱序架构存在丢写者发布漏洞）；
  - 修复后（`atomic_add_return`，提交 `030332928`）：旧值查询变为 **`Never 0 7`**，且双读者同时读到新值可达。
- **ARM64 `vmlinux` 反汇编实证**（`build-arm64-111-boost`）：
  - `rwbase_pi_write_release`：ARMv8.1 LSE 路径生成全序 **`ldaddal w20, w0, [x19]`**；ARMv8.0 LL/SC 路径（Cortex-A53 实跑）生成 **`ldxr` + `stlxr` + `dmb ish`**（全内部可共享域内存屏障）；
  - `rwbase_pi_read_trylock`：生成 `casa`（LSE）或 `ldaxr` + `stxr`（LL/SC，仅 acquire 语义），从真实硬件指令层面闭环印证了 `030332928` 修复的必要性。

### 5.8 多读者 DRAIN 专题：Boost C 扩展矩阵、双层追踪与 Btrfs 真实观测

#### （1）4–20 vCPU 扩展矩阵与固定绑核对照（DRAIN 尾段延迟，单位：`ms`）
场景：高优写者（`nice -10`）、低优读者（`nice +19`）、公平类竞争任务（`nice 0`），每读者 3 ms CPU 工作。

| 拓扑与布局 | 常规未绑核：Gate PI (A) → Boost C 中位 | 中位降幅 | 固定绑核：A（中位 / P95 / P99） | 固定绑核：C（中位 / P95 / P99） |
|---|---|---:|---:|---:|
| **4 vCPU / 2 reader（分散）** | 383.2 → **181.1** | **-52.8%** | 385.1 / 412.8 / 419.4 | **179.1 / 196.0 / 215.1** |
| **8 vCPU / 6 reader（分散）** | 361.7 → **246.9** | **-31.7%** | 431.8 / 457.3 / 464.6 | **243.2 / 253.0 / 257.9** |
| **16 vCPU / 8 reader（分散）** | 409.4 → **223.2** | **-45.5%** | — | — |
| **20 vCPU / 16 reader（分散）** | 412.2 → **222.0** | **-46.1%** | 393.8 / 438.4 / 568.2 | **220.7 / 245.4 / 263.6** |
| **20 vCPU / 16 reader（同 rq）** | 446.4 → **301.2** | **-32.5%** | 415.1 / 509.7 / 556.5 | **299.7 / 336.2 / 360.2** |

- **关键长尾压缩**：未绑核 20 vCPU / 16 reader 分散场景下，P99 从 **1107.5 ms 骤降至 250.0 ms**（-77.4%）。
- **双层调度追踪归因**：Guest `sched_switch` 追踪证实，末位读者的 **Guest runnable 等待时间**解释了本批追踪中 **99.9% 的 DRAIN 尾段均值差**（A 组开工后完整抢占区间中位 205–211 ms，C 组分散样本几乎消除该抢占区间）；WSL 宿主侧 QEMU vCPU 等待仅 4–7.5 µs，排除宿主调度主导干扰。
- **开销与代价**：Boost 对象的无竞争读为 `40.6–42.2 ns/对`（比 Gate PI 增加 `24.9–27.1 ns`）；固定绑核同优先级 16R1W 吞吐 `1475.2 → 1405.7 kops/s`（**-4.7%**）；20 vCPU / 16 reader 满载时 tick 轮询跨核总开销仅占单核 ~0.36%。
- **Btrfs `commit_root_sem` 原生观测结论**：在真实 reflink 增量 send + 空间缓存 + 前台事务提交（20 客体 240 次 sync、144 次前台提交追踪）中，虽捕捉到多读者阻塞写者的最长 **33.304 ms** 样本（其中 runnable 等 CPU 14.545 ms、I/O 等待 18.567 ms），但无额外同核 CPU 压力时目标写获取最大仅 **218 µs**；据此做出克制工程判断——**不默认转换 Btrfs，Boost C 保持默认关闭的按对象 opt-in 机制**。

### 5.9 独立探索对照分支（未合入主干，保留可复核证据）
1. **写快路径优化（分支 `feature/rwbase-fastpath` · `d501bda21`）**：绕开无竞争写路径上的 `gate->wait_lock`，稳态三轮配对重测（原版频段标尺 max/min ≤ 1.057×）显示无竞争 PI 写：rwsem **`52.2 → 17.9 ns/对`**、rwlock **`57.8 → 25.3 ns/对`**；但 rwlock 在 7R1W / 4R4W 吞吐三轮同向小幅回退且未走 sanitizer 门禁，故保留独立分支。
2. **D+ 固定槽多读者代理 PI（分支 `experiment/rwsem-pi-dplus-complete` · `cec729830`）**：K=4 纯读吞吐达路线 A 的 **99.5%**（1387.7 kops/s），有 M 干扰时 2/4 读者反转从 `8.78 / 10.28 ms` 压到 **`1.12 / 2.26 ms`**；但普通对象膨胀至 `104 / 168 B`，KCSAN 命中 5 条 `RTM-owner` 报告阻塞门禁，且 `herd7` 组合模型（`os-lock/research/dplus-lkmm/`）仅完成局部 `Never`，故保留为历史研究对照。

### 5.10 安全、内存检测与高强度压力测试
- **KASAN**：Stage 2（rwsem）与 Stage 3（rwlock + 三锁全回归）均 **5/5 客体 PASS，零 KASAN 报告、零 BUG/WARNING/Oops**（含 20 s 4R4W 高并发 311 万次操作）。
- **KCSAN**：Stage 3 门禁功能 **5/5 PASS**，打印 6 条已审计历史遗留告警（原版 `mutex_spin_on_owner` `on_cpu` ×2、`tick_do_timer_cpu` ×3、`nohz` idle mask ×1）；第二轮压测留存 11 条同类历史告警（原生 Mutex `on_cpu` ×2、NO_HZ ×9）。**已打印报告中新增 PI / `rwbase_pi` / `rwlock_pi` 命中为 0**（按严谨口径不宣称“全内核 KCSAN 零告警”）。
- **可靠性压力**：`rwlock_pi_t` 第二轮 9 场景压力矩阵 **45/45 通过**，累计完成约 **1.10 亿次**无排他错误加解锁（覆盖 1R1W~8R8W、长读者、混合 trylock、持锁迁移及 4 项启动失败清理注错）；Boost C 候选 20 s 4R4W 完成 **3,002,686 次**操作、0 错误，Lockdep 全程 `debug_locks=1`。

### 5.11 基础三锁与 Boost C 双架构实测闭环（Stage 6：`8c88bbbb9`，核心内核同 `44239a310`）

| 验证维度 | x86-64（KVM 4 vCPU，`build-demo-111-boost`） | ARM64（QEMU Cortex-A53 MTTCG 4 vCPU，`build-arm64-111-boost`） |
|---|---|---|
| **总判定与耗时** | **`PI DEMO PASS (three locks + Boost C; 12/12 chains + 4/4 cancel + 4/4 multi-cancel)`**（~49.7 s） | **`ARM64 PI DEMO PASS (three locks + Boost C; 12/12 chains + 4/4 cancel + 4/4 multi-cancel)`**（~50.3 s） |
| **Mutex 反转（M=30 ms）** | 原生 ~35.05 ms → PI ~5.01 ms | 原生 ~35.25 ms → PI **~5.08 ms**（`120→49→120`） |
| **rwsem `WAIT_GATE`（M=12 ms）** | 原生 ~14.04 ms → PI ~2.01 ms | 原生 ~14.22 ms → PI **~2.05 ms**（`120→49→120`） |
| **`rwsem_is_contended` 新回归** | 7 状态表 + 实时 DRAIN/GATE/取消全 `PASS` | 7 状态表 + 实时 DRAIN/GATE/取消全 `PASS` |
| **三锁 12 条异构 PI 链（`suite=1`）** | **12/12 `PASS`** | **12/12 `PASS`** |
| **异构三锁链单 waiter 取消（`suite=8`）** | **4/4 `PASS`**（`mutex→rwlock_pi→rwsem` 与 `rwsem→rwlock_pi→mutex` 同/跨核：`root=120/98/49/98/120`、`L1/L2=98/49/98/98`、`H_ret=-4`，超时/失败路径严禁并发读取活 PI 树，正常退出后 `pi_waiters`/`top->waiters` 与 `HAS_WAITERS` 全清零） | **4/4 `PASS`**（全部 4 组优先级轨迹、`-EINTR` 退出及等待队列/标记清理与 x86-64 完全一致） |
| **异构三锁链多 waiter 与非 top 取消（`suite=9`）** | **4/4 `PASS`**（顶层同时挂入 `W_LOW (105)` / `W_MID (98)` / `W_TOP (49)` 三个 killable waiter，依次撤非 top 保持 `49` → 撤 top 平滑交棒次高 `98` → 撤次高回落 `115` 并清队列 → `root` 释放回 `120`：`120/115/115/105/98/49/49/98/115/120`，`rets=-4/-4/-4`） | **4/4 `PASS`**（全部 4 组 10 步优先级阶梯轨迹与次高 donor 交棒、队列清零与 x86-64 完全一致） |
| **Boost C 8 组回归（含 `suite=14`）** | 全部 `PASS`（2 读者 DRAIN：`404.7→171.3 ms`，开工到释放 `208.0→3.0 ms`；`boost-fifo-boundary`：读者权重提至 `90891264`/`prio 139`，被 FIFO `prio 98` 抢占 12.00 ms，释放/写获锁 `16.943 / 17.034 ms`，权重恢复 `15360`） | 全部 `PASS`（2 读者 DRAIN：`487.5→331.7 ms`，开工到释放 `276.1→3.9 ms`；`boost-fifo-boundary`：读者权重提至 `90891264`/`prio 139`，被 FIFO `prio 98` 抢占 12.02 ms，释放/写获锁 `20.133 / 20.394 ms`，权重恢复 `15360`） |
| **`/proc/lock_pi_stats` 10 项全局计数** | 本轮（`8c88bbbb9`）6 项一致累计事件：`pi_boost=244`, `pi_deboost=219`, `pi_chain_walk=61`, `pi_waiter_cancel=25`, `rwbase_pi_drain_sleep=61`, `boost_c_slot_full=1`；独立极值 **`pi_max_chain_depth=3`**；Boost 调度时序 3 项：`lazy_enqueue=44`, `reweight_up=46`, `reweight_down=46` | 本轮（`8c88bbbb9`）6 项累计事件与最大链深**与 x86-64 一致**；Boost 调度时序 3 项：`lazy_enqueue=45`, `reweight_up=47`, `reweight_down=47`（本轮两端均观测到 `reweight_up == reweight_down`；注：`pi_*` 含 PI-futex 在内的全部 RT-Mutex，逐链轨迹与逐任务权重复原由各用例断言单独验证） |

> **Stage 6 增量加固（`aa65274f1` / 原本地 `7a529aed7`）**：
> - **真 UP（`CONFIG_SMP=n`）内核**：修复 `rwsem_pi_test.c` / `rwlock_pi_test.c` 访问 `task_struct.on_cpu` 的编译错误，`run-pi-demo.sh` 自动识别 UP 配置并以单 vCPU 启动，成功编译加载全部 3 个模块且完整演示以 `GUEST_EXIT=0` 结束；
> - **ARM64 + Boost C 回归**：新增 `pi_non_owner`、`boost_non_owner`（验证成对跨任务读不占 Boost 槽且正常唤醒写者）及 `pi_downgrade_queued_writers`（验证降级时 `rwsem_is_contended()` 检出 `gate` 等待写者与后续互斥）全部通过；三锁链 12/12、单取消 4/4、多 waiter 取消 4/4（因新增 `non-owner` / 降级用例，ARM64 完整演示 `rwbase_pi_drain_sleep` 计数增至 `64`）；
> - **全关 PI + `LOCKDEP` 配置**：三 PI 宏全关且开启 `LOCKDEP` 下相关对象编译检查通过。
> - 此外，同步验证了 **Boost 关闭（默认配置 `build-demo-111`）** 下 `struct rw_semaphore` 保持 **40 B**、`file=256 / inode=568 / mm=1008` 零膨胀。ARM64 验证基于 QEMU 4 核 Cortex-A53 MTTCG 模拟及 `vmlinux` 反汇编，尚未在 ARM64 实体物理服务器上复测。

### 5.12 核心锁与调度协同路径函数级代码审查（Stage 6 底座）
针对外部技术审核报告提出的重点审查清单，对基础三锁与 Boost C 的 4 个核心实现文件完成了逐函数审查，**未发现并发安全、状态机损坏或内存生命周期缺陷**：
- **`kernel/locking/rwbase_pi.c`**：6 个函数严格维护 `readers` 三态边界（`INT_MIN..INT_MIN+N` / `0..N` DRAIN / `1<<30` 写者）；`drainer` RCU 指针仅由 `gate` 持有者在 `gate->wait_lock` 保护下发布，并在 DRAIN 成功与 `-EINTR` 取消路径均无条件执行 `RCU_INIT_POINTER(*drainer, NULL)`；写释放通过全序 `rwbase_pi_reopen` 保证弱序架构跨读者可见性。
- **`kernel/locking/rwsem.c`**：所有 PI 分发入口经 `rwsem_uses_pi()` 隔离，成对 `down/up_read_non_owner()` 直接走 `rwbase_pi` 匿名读计数路径并跳过 Boost 槽登记；读解锁先释放 Lockdep `dep_map` 再调用 `rwsem_boost_read_releasing()`，避免与 `pi_lock -> rq->lock` 锁序冲突。仅存在一处无害极小窗口：`downgrade_write` 中 `rwsem_boost_read_acquired()` 位于 `rwbase_pi_write_release()` 之后，若瞬间被抢占只会稍晚一步登记，不影响锁正确性或对象生命周期。
- **`kernel/locking/rwlock_pi.c`**：全部 6 个公开 API 均执行上下文检查（`pi_require_context` / `pi_invalid_context`）与防重入检查（`pi_require_not_held`），等待态固定 `TASK_UNINTERRUPTIBLE`，`pi_write_unlock()` 校验 `rt_mutex_owner(&lock->gate) == current`。
- **`kernel/sched/fair.c`（Boost C）**：`rwsem_boost_held[]` 与 `rwsem_boost_nr` 仅由 `current` 在关中断下修改，远端 `enqueue` 跳过 `task_current(rq, p)`，`dequeue` 直接恢复基础权重不读 slot 数组。若任务懒入链表后从未触发提权，释放锁后会保留空节点至下一次 tick/切出或 dequeue 摘除，但因 `rwsem_boost_nr == 0` 不会解引用已释放 `sem`，无 UAF 风险。

### 5.13 RC1–RC14 多读者真 PI 演进验证、小时级长测与 KCSAN 收口（最终版 `proj63` / `3c59d5460`）

> **版本口径**：本节数据来自最终交付分支 `contest-rc14` / 标签 `proj63`（x86-64 KVM，Ubuntu 22.04，GCC 11.4，4 vCPU / 8 vCPU），与 §5.1–§5.12 的基础三锁零膨胀对照与 ARM64 演示严格分列。

#### （1）配对多读者功能矩阵与极端 OOM 分配失败注入（RC1–RC4）
- **多读者全场景功能回归**：每轮覆盖基础与独立 MR 矩阵 87 项（含 `read_write`、`many_write`、`late_reader`、`cancel_writer`）、配对锁矩阵 27 项、队列与双写者交错边界 60 项，以及三锁 12 条跨锁链、单/多 waiter 取消与原三锁全量回归，普通版与 KASAN 调试版均 **100% PASS**。
- **极端分配失败注入专项（RC3–RC4，`rc3/test.sh`）**：通过任务局部开关强制读锁常规分配失败并预先占满全局 8 条应急记录，在 **1、2、3、4、8 vCPU**（KASAN + Lockdep + RT-Mutex 调试开启）上逐轮验证：
  - RC3：1/4/8 vCPU 各 32 轮（共 96 轮）通过，每轮 18 名深层读者全部由 `120 → 49 → 120` 完整提权与撤销，且打通“高优写者 → 深层读者 → 下游 PI 互斥锁持有者”的跨锁传递链；
  - RC4：验证 64 条分组共享记录全量并发借用 + 第 65 名读者使用锁内记录同时持锁，65 名读者全员提权、取消、跨核释放与回收通过；在 4 / 8 vCPU 深层分配失败负载下，**8 读吞吐分别提升至 RC3 的 14.3 倍和 107.0 倍**，7 读 1 写定量总吞吐分别提升 **+128.9% / +163.5%**。

#### （2）多写者竞争、公平性与尾延迟演进（RC5–RC13，x86-64 KVM 交替配对实测）
每组实验均为 400 ms 窗口（临界区忙等 2.5 µs，任务局部深层分配失败路径），严格按不同启动顺序轮换、预热后取各轮中位数再计算配对变化中位数：

| 演进阶段 | 核心机制变更 | 关键定量收益（相对上一基线） | 如实记录的代价 / 边界 |
|---|---|---|---|
| **RC5**（`8c8e5d389`） | 写者提前通告 + 写解锁直接放行队首最多 8 名读者 | 深层 7R1W 写加锁 P99 **−43.1%**（4 核）/ **−51.9%**（8 核）；写全程 P99 **−22.8% / −25.1%**；最慢读 P99 **−38.9% / −66.9%** | 8 核 7R1W 线程完成数 Jain 公平指数由 0.999 降至 0.914 |
| **RC6**（`82799efb8`） | PI 排队后有限轮询 + 连续四写者/队中取消回归 | 8 核多写者大幅扭转：**6R2W / 4R4W / 2R6W** 写者进度分别 **+681.6% / +724.5% / +521.1%**，写全程 P99 分别 **−80.8% / −72.2% / −70.8%** | 4 核读吞吐与 CPU 消耗因轮询偏高 |
| **RC7**（`416d43b26`） | 低核数（1 / 2–4 核）裁剪轮询预算、读者入队即睡 | 4 核 7R1W（普通 / 任务备用 / 深层）读吞吐 **+34.6% / +36.4% / +27.4%**，单次 CPU 时间 **−42.7% / −40.8% / −38.4%** | — |
| **RC8**（`9bb7bc6e8`） | 3–4 核按通告写者与待排空读者数动态缩放预算 | 4 核普通 7R1W 读吞吐 **+6.2%**、最慢写者进度 **+31.1%**、写全程 P99 **−19.4%** | 单次 CPU 时间 +12.8% |
| **RC10–RC12** | 5+ 核末位/多读者排空追加轮询（最多 512+1536 次） | RC10 八核深层 7R1W / 4R4W 写全程 P99 **−27.07% / −25.35%**；RC11 双写者 P99 降 **25%–27%**；RC12 单写者 P99 相对 RC11 再降 **9.35%–13.50%** | RC12 下 2R6W P99 相对 RC11 略升 8.86%；250 µs 长临界区 CPU 上升 44.39% |
| **RC13**（`3f4faf2a4`，最终轮询定型） | 末位读者追加轮询按 `nr_online_cpus - 2` 约束通告写者数（85,065 组状态边界单测全通过） | 8 核完整套件 **4R4W / 2R6W** 写全程 P99 相对 RC12 分别 **−14.71% / −6.52%**（相对 RC11 **−19.86% / −5.07%**）；仅交替复测分别 **−6.74% / −4.83%**（各四升四降）；6 写者等读者退出阻塞由每千次 1.61 降至 0.33 次 | 固定 1000 次单写紧跟纯读时偶现回退（独立定量测试为 −2.92%）；250 µs 超长读者临界区 2R6W P99 +5.45% |

#### （3）小时级稳定性长测（RC13 实测，RC14 沿用同一轮询实现）
数据源自冻结记录 `os-lock/rc14/frozen/rc13-rounds.csv`，两台 8 vCPU KVM 客体分别连续运行超过 1 小时（每镜像 7 轮 × ~540 s + 故障注入）：

| 客体镜像 | 连续运行时间 | 成功读操作 | 成功写操作 | 读写合计 | 排空次数 | 持锁迁移次数 | 异常 / KASAN / Lockdep 告警 |
|---|---:|---:|---:|---:|---:|---:|---|
| **普通版 `rc13`** | 3,798.35 s（~63.3 min） | 362,632,781 | 179,037,508 | **541,670,289** | 2,798,892 | 191,415 | **0** |
| **KASAN 故障注入版 `rc13-fault`** | 3,973.61 s（~66.2 min） | 246,017,654 | 81,205,023 | **327,222,677** | 2,655,549 | 90,558 | **0**（含 **2,240 轮**登记分配故障注入） |
| **两台合计** | **> 2 小时（单台 > 1 小时）** | **608,650,435** | **260,242,531** | **868,892,966** | **5,454,441** | **281,973** | **0 崩溃、0 死锁、0 内存泄漏** |

#### （4）RC14 专项收口验证（`a94530b30` / `3c59d5460`）
- **RT-Mutex `owner` 单次访问验证**：宿主侧提取桩函数覆盖 **12,291 组**地址与标签组合全通过；相同增强 KCSAN 配置（关闭 `ASSUME_PLAIN_WRITES_ATOMIC` 与 `REPORT_VALUE_CHANGE_ONLY`，开启 `INTERRUPT_WATCHER`）与负载下，`rtmutex.c` `owner` 目标并发告警在普通派生版（2/4/8 核）由 RC13 的 **22 条降至 0 条**，在调试派生版（1/2/3/4/8 核）由 **118 条降至 0 条**。
- **双核优先级取消专项（`os-lock/rc14/cancel.md`）**：修正阻塞采样时机后，在 2 vCPU KVM（分别以默认参数及 `nohz=off`）下，普通版、KASAN 版与 KCSAN 版连续运行多等待者取消（suite 9）与单等待者取消（suite 8），共 **6,400 / 6,400 个功能用例全部通过**（无隐藏重试）。
- **最终交付核验**：普通版与 KASAN 版 4 核完整回归通过；离线交付包 `proj63-rc14.tar.gz`（243 MB）解压、70,942 个文件校验与 KVM 快速演示全部通过。

---

## 六、已知边界与答辩高频问题预案

### 6.1 明确边界（不夸大、不隐瞒）
1. **不是 `PREEMPT_RT` 硬实时内核**：不承诺生产环境硬实时最坏延迟上界，不把中断处理器改为线程化中断。
2. **默认不自动替换内核现有锁调用点**：打开各 Kconfig 开关仅提供能力与接口，不强行改动未验证的既有内核子系统。
3. **三层读写锁机制的清晰适用边界**：
   - **基础零膨胀模式（`core`：`rwsem` / `rwlock_pi_t`）**：100% 零膨胀（32 / 40 / 8 B），`WAIT_GATE` 支持对写者的实时 PI，但匿名读者 `DRAIN` 阶段不提供逐读者 RT 级 PI；
   - **可选调度辅助（`CONFIG_RWSEM_PI_SCHED_BOOST` / Boost C，默认关）**：仅在 CFS 公平类内通过 `reweight_task` 缓解 `rwsem` 排空长尾，不改 `p->prio`、压不住 `SCHED_FIFO` 抢占，开启时 `rw_semaphore` 增至 56 B；
   - **最终 RC14 配对 MR 多读者真 PI（`CONFIG_RWLOCK_PI_PAIRED_MR`）**：已实现**真正的多读者 RT 级优先级继承、跨锁链传播与 OOM 四级回退**，代价是仅限可睡眠任务上下文（禁止 IRQ/BH、递归、升级、跨任务释放）、启用配对 MR 配置时 `rwlock_pi_pair` 为 144 B / `task_struct` 增至 7168 B / `rwlock_pi.o` BSS 增加 4,608 B，且最深回退至锁内备用记录时会串行化。
4. **验证环境边界**：核心三锁 + Boost C 已完成 x86-64（KVM）与 ARM64（QEMU 4 核 Cortex-A53 MTTCG）双架构回归；RC1–RC14 的配对 MR 故障注入、多写者压测与 8.69 亿次小时级长测均在 **x86-64 SMP KVM** 环境完成，故障注入针对读者登记分配失败，未模拟整机 OOM killer，也尚未在 ARM64 实体服务器或物理真机上复跑小时级长测。
5. **与赛题原生 `rwlock_t` 的验收边界**：赛题要求为 `rwlock`、`rwsem`、`mutex` 提供 PI 支持；本实现保留原生 8 B 自旋 `rwlock_t` 不变（出于非 `PREEMPT_RT` 中断安全与 Slab 零膨胀考量），为任务上下文提供 `rwlock_pi_t` 与配对 MR 多读者真 PI 接口，答辩时宜主动说明该架构取舍。
6. **KCSAN 诚实口径**：RC14 已将增强 KCSAN 下 `rtmutex.c` `owner` 的目标并发报告从 22 / 118 降至 **0 / 0**，但全内核严格 KCSAN 仍未通过——Linux 5.10 上游的 `nohz`、`tick_do_timer_cpu` 及双核取消复测中的 `hrtimer` 路径仍有上游告警，故不宣称“全内核零竞态”。

### 6.2 评委高频追问与标准回答要点
1. **问：你这 `rwlock_pi_t` 和 `rwsem PI` 共用 `rwbase_pi.c`，那它和直接改造 `rwlock_t` 有什么区别？为什么不改原生 `rwlock_t`？**
   - **答**：在非 PREEMPT_RT 内核里，原生 `rwlock_t` 是 8 B 关抢占自旋锁且广泛用于硬件中断/软中断及 `struct file`（256 B Slab）。若直接将全局 `rwlock_t` 改为可睡眠 RT 锁，会在硬中断上下文直接死锁且导致全机 Slab 膨胀。保留原生 `rwlock_t`、独立出任务上下文 `rwlock_pi_t` 与配对 MR 接口，既保住了原生中断路径与 Slab 零膨胀，又在可睡眠任务上下文提供了比自旋锁低 2500 倍的无关高优任务响应延迟、节省 99% 跨核空转 CPU、并完整支持三锁异构 PI 链与多读者真 PI。
2. **问：读写锁多个读者持锁时，高优先级写者被阻塞怎么解决？**
   - **答**：这是社区至今开放的难题（`PREEMPT_RT` `rwbase_rt` 同样不支持）。我们按场景与空间预算给出了**三层递进方案**：① 对要求零膨胀的 `rwsem`，提供默认关闭的锁-调度跨层延迟重加权 **Boost C**（4–20 vCPU 压低 31%–53% DRAIN 中位时延与 77% P99）；② 在独立研究分支定量评估了固定槽代理 PI（路线 D+）的膨胀与复杂度代价；③ 在最终交付版 **RC14** 中实现了**配对 MR 多读者真 PI 后端（`RWLOCK_PI_PAIRED_MR`）**，显式登记活跃读者、直接向所有读者传递 RT 优先级并接入跨锁链，同时设计了四级 OOM 安全回退栈与核数自适应轮询，彻底解决“分配失败丢 PI”与“多写者尾延迟”两大工程痛点。
3. **问：为什么开启 PI 后 4R4W / 0R8W 写密集吞吐下降了一半？算不算性能退化？**
   - **答**：这是**实时优先级确定性与纯吞吐的经典权衡**。原生 `mutex`/`rwsem` 依赖 OSQ 乐观自旋换取高争用吞吐，而 `rt_mutex` 为保证优先级确定性与可抢占性不做无界乐观自旋，争用时进入睡眠与优先级树维护。我们在读多写少（8R0W/7R1W）与无竞争 Mutex 上基本持平；对于配对 MR 多读者场景，我们还在 RC5–RC13 中通过写者提前通告、队首批量交接和有界自适应轮询，将 8 核多写者进度提升了 **+521%–+724%**、写全程 P99 压缩 **70.8%–80.8%**，实现了实时性与高并发尾延迟的良好平衡。
4. **问：怎么证明你的并发实现在高并发、弱序架构与极端 OOM 下可靠？**
   - **答**：我们做了四层闭环：① **形式化内存序 + ARM64 实测**：用 `herd7` LKMM 主动发现并修复了 `rwbase_pi_reopen` 双快读弱序旧值漏洞与 5.10 `rtmutex` 慢路径 acquire 缺陷，反汇编核实 ARM64 `ldaddal` / `stlxr + dmb ish` 屏障，并在 4 核 ARM64 Cortex-A53 QEMU 跑通全套三锁 + 12 链 + 单/多取消 + Boost C；② **极端 OOM 注入**：RC3–RC4 强制分配失败并占满共享应急池，验证 18–65 名深层读者全员 `120→49→120` 提权不丢失；③ **小时级长测**：RC13 两台 8 核 KVM（普通版 + KASAN 故障注入版）连续跑满超 1 小时，合计 **8.69 亿次**读写 + 2,240 轮故障注入零告警；④ **KCSAN 精准清零与诚实边界**：RC14 将 `rtmutex owner` 增强 KCSAN 告警由 22/118 清零至 0/0，同时如实区分并披露 Linux 5.10 上游 `nohz`/`tick`/`hrtimer` 噪声。

---

## 七、关键提交里程碑与一键复现命令

### 7.1 核心 Git 里程碑（`gitee-work` 分支）
- `3a323bc22`：Linux `5.10.274` 原始基线（`baseline-5.10.274`）
- `f486844dc` ~ `c89b51169`：Stage 1 — `CONFIG_MUTEX_PI`（低位 tag + union 零膨胀 + 直连 RT-Mutex + `locktorture`）
- `05098346e`：修复 Linux 5.10 `rtmutex` 慢路径 acquire 内存序缺口
- `d894ee2a6` ~ `c4249e546`：Stage 2 — `CONFIG_RWSEM_PI`（门控 PI + 多场景回归）
- `640716cca` ~ `290d0b5b8`：Stage 3 — 抽离 `rwbase_pi` + `CONFIG_RWLOCK_PI` + 三锁 12 条异构链
- `b8bbaae87`、`030332928`：`rtmutex` owner `READ_ONCE` 加固与 `rwbase_pi_reopen` 通用 LKMM 全序修复
- `1eff71e6d`：修复 PI `rwsem_is_contended()` 写者持锁误判
- `a3f47cb53`：正式合入默认关闭的 `CONFIG_RWSEM_PI_SCHED_BOOST`（Boost C）
- `014fec864`：集成 Boost C 全套回归与 ARM64 QEMU 验证脚本 `run-pi-demo-arm64.sh`
- `44239a310`：新增默认关闭的 `CONFIG_LOCK_PI_STATS`（`/proc/lock_pi_stats`）并完成双架构实测
- `8cb4a991b`：补充 Boost C 的 `SCHED_FIFO` 负向边界用例（`suite=14`）与异构三锁链中途 `SIGKILL` 取消用例（`suite=8`），完成双架构闭环与函数级代码审查
- `8c88bbbb9`：加固 `chain_cancel()` 超时/失败路径的 PI 内部字段读取防护（响应复核 §4.6），并新增异构三锁链多 waiter 竞争与非 top waiter 取消回归（`suite=9`）
- `aa65274f1`（原本地 `7a529aed7`）：支持 PI `rwsem` 成对 `down/up_read_non_owner()`（跳过 Boost 槽）、修复 `downgrade_write()` 时 `rwsem_is_contended()` 漏看 `gate` 等待者、修复 `CONFIG_SMP=n` UP 测试模块编译并支持 `run-pi-demo.sh` 单核启动，同时澄清 `/proc/lock_pi_stats` 统计范围
- `75236d8b6`（标签 `proj63-rc2`）：整合 B3 配对接口 + MR v7 多读者真 PI + 批量读者交接，完成首个 63 分钟 5.04 亿次稳定性长测冻结
- `5e0f133f3`（RC3）与 `c8ca8f7a7`（RC4）：实现极端分配失败下每任务 2 条私有记录、64 条分组共享记录与锁内 PI 互斥兜底，彻底保住多读者 PI 并提升深层嵌套并发读吞吐 14.3×/107.0×
- `8c8e5d389` ~ `3f4faf2a4`（RC5–RC13）：依次落地写者提前通告、写解锁直接批量放行读者、排队后有限轮询、低核数预算、3–4 核动态预算与 5+ 核排空追加轮询收敛，完成两台 8 核 KVM 超 1 小时 **8.69 亿次**读写与 2,240 轮故障注入零告警长测
- `ce1f07631`、`a94530b30`（标签 `proj63-rc14`）：补齐 `rtmutex.c` `owner` 并发单次访问标记（增强 KCSAN 目标告警 22/118 → 0/0），修正双核取消阻塞采样时机（6,400/6,400 全通过）
- `3c59d5460`（GitHub 默认分支 `gitee-work` 与最终附注标签 `proj63`）：正式冻结 RC14 为默认参赛入口，集成 `./os-lock/rc14/demo.sh`、冻结配置、29 文件校验清单与离线包核验

### 7.2 现场演示一键复现命令（GitHub `C1pt0-M/os-lock` / WSL Ubuntu 22.04）
```bash
# 【首选】1. 最终参赛版 RC14（默认分支 gitee-work / 标签 proj63）一键校验、构建与演示
./os-lock/rc14/demo.sh verify     # 离线核对源码输入与 16 份补丁清单
./os-lock/rc14/demo.sh            # 一键构建（首次）并启动 4 vCPU KVM 快速演示（PI QUICK PASS）
PI_ACCEL=kvm ./os-lock/rc14/demo.sh full   # 完整功能回归（PI DEMO PASS）

# 2. 离线演示包（无网环境直接解压运行，含预构建内核与 initramfs）
sha256sum -c proj63-rc14.tar.gz.sha256
tar -xzf proj63-rc14.tar.gz && cd proj63-rc14 && ./run.sh

# 3. 基础三锁 + Boost C 跨架构演示（含 ARM64 4 核 Cortex-A53 MTTCG QEMU）
./os-lock/run-pi-demo.sh /home/jack/os-lock/build-demo-111-boost
./os-lock/run-pi-demo-arm64.sh /home/jack/os-lock/build-arm64-111-boost
```

### 7.3 配套技术报告与答辩配图
详见 [figures/README.md](figures/README.md)（含基础三锁 + Boost C + ARM64 阶段的 7 张高质量图注、统计口径、原始数据溯源表与重绘脚本）：
- **架构与原理图（Draw.io `.drawio` / `.png` / `.svg` / `.pdf`）**：`fig1_architecture`、`fig2_union_memory_layout`、`fig3_rwbase_state_boost`
- **实测科研图表（matplotlib `.png` 300 DPI / `.svg` / `.pdf` / 灰度预览）**：`fig4_inversion_latency`、`fig5_uncontended_throughput`、`fig6_boost_c_scaling`、`fig7_multichain_cancel_trace`
- **RC14 增补建议**：现有 7 张配图覆盖 Stage 0–6（基础三锁零膨胀 + Boost C + ARM64），最终排入技术报告或答辩 PPT 时，可按 §4.7 与 §5.13 增补 1–2 张配图（如“配对 MR 四级 OOM 安全回退机制图”与“RC5–RC13 多写者尾延迟收敛及 8.69 亿次长测汇总图”）。
