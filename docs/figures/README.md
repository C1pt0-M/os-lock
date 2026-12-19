# proj63 技术报告与答辩配图索引与数据溯源

本目录收录 **2026 全国大学生计算机系统能力大赛（OS 设计赛 · 西北区域赛）`proj63`：Linux 锁优先级传递** 的全部 7 张配图（3 张 Draw.io 架构/原理图 + 4 张 matplotlib/seaborn 实测图表）。所有图表均经过程序版面/结构校验与读图视觉自检闭环，提供矢量 `.pdf` / `.svg` 与 300 DPI `.png`（数据图另附 `*_grayscale.png` 灰度色盲自检预览）。

---

## 一、架构与核心原理图（`drawio/`）

> 所有 `.drawio` 源码与 `.drawio.png` / `.svg` / `.pdf` 均可在 Draw.io Desktop（`D:\draw.io\draw.io.exe`）中二次编辑。

| 编号 | 文件名 | 推荐插入章节 | 推荐图注 |
|---|---|---|---|
| **图 1** | `drawio/fig1_architecture.{png,svg,pdf,drawio}` | 第 2 章（总体架构） / 答辩架构页 | **图 1  Linux 5.10 按对象启用优先级继承（PI）锁架构。** 由下至上展示共享 `rt_mutex` PI 传递底座、共享读写状态机 `rwbase_pi.c`、可选跨层协同 Scheduler Boost C（图中标出**仅 `init_rwsem_pi_boost()` 对象**在 DRAIN 仍有存量读者需睡眠前挂牌 `drainer`）、三组独立默认关闭 Kconfig 控制的按对象显式 PI 接口层（仅开基础三 PI 时已测配置与 7 类 Slab 零膨胀；开 Boost 时 `rw_semaphore` 编译期增至 56 B），以及双架构测试与 `/proc/lock_pi_stats` 观测层（`pi_*` 含全部 RT-Mutex 使用者）。 |
| **图 2** | `drawio/fig2_union_memory_layout.{png,svg,pdf,drawio}` | 第 4.1 节（位标与布局） / 答辩创新页 | **图 2  64 位 `owner` 指针标志位对照、`mutex`/`rwsem` `union` 复用与独立 `rwlock_pi_t` 布局。** 上部按“原生 `mutex.owner` / 原生 `rwsem.owner` / RT-Mutex PI 后端”三行逐位对照低 6 位标志（`mutex` 为 `WAITERS/HANDOFF/PICKUP`，`rwsem` 为 `READER_OWNED/RD_NONSPINNABLE/WR_NONSPINNABLE`，`rt_mutex` 为 `HAS_WAITERS` + 独占 bit 3 `RT_MUTEX_PI_TAG=8UL`）；下部展示已测普通 x86-64 配置下 `struct mutex`（32 B）与 `struct rw_semaphore`（40 B；开 Boost 编译期扩展至 56 B）的 `union` 字节复用，以及独立的任务上下文 40 B `rwlock_pi_t`（原生 8 B `rwlock_t` 零改动）。 |
| **图 3** | `drawio/fig3_rwbase_state_boost.{png,svg,pdf,drawio}` | 第 4.3 / 4.5 节（状态机与 Boost C） | **图 3  `rwbase_pi` 三态状态机与可选 Scheduler Boost C 并发协同。** 左侧明确 `readers = INT_MIN + 活跃读者数 (<0)` 仅代表读快路径开放（写者先抢 `gate` 后关读入口，释放/降级先全序 `atomic_add_return` reopen 后放 `gate`，故 `<0` 不等价于 `gate` 空闲；注：降级后 `rwsem_is_contended()` 仍检查 `gate` 等待者，成对 `down_read_non_owner()`/`up_read_non_owner()` 仅参与读计数排空、跳过按任务 Boost 槽位）；右侧以“并发线 A · 读者侧”与“并发线 B · 写者侧（DRAIN 中仍有读者时，写者在睡眠前通过 RCU 发布 `drainer`）”汇合至调度器本地采样并重算权重，释放/迁移按剩余槽需求重算，且 CFS 权重上限为 `nice -20`、不提升为 RT。 |

---

## 二、实测数据科研图表（`charts/`）

> 所有数据图使用 Okabe-Ito 色盲安全配色 + 斜线/标记冗余编码，脚本全部使用**相对路径**，在任意装有 `matplotlib`、`pandas`、`numpy`、`Pillow` 的机器上均可直接运行 `python scripts/make_fig4_fig5.py` 与 `python scripts/make_fig6_fig7.py` 重绘。

| 编号 | 文件名 | 推荐插入章节 | 推荐图注（含统计口径与样本量 `n`） |
|---|---|---|---|
| **图 4** | `charts/fig4_inversion_latency.{png,svg,pdf}` | 第 5.4 节（反转时延） / 答辩核心收益页 | **图 4  冻结 111 镜像（提交 `290d0b5b8`，x86-64/KVM 4 vCPU）优先级反转时延与跨核等待 CPU 开销对比。** 柱高为 3 次独立启动的“先单启动中位数、再取 3 次启动中位数”，散点叠加每根柱的全部原始试次（Mutex、rwsem、rwlock 均为 **3 次启动 × 6 次试次 = 每柱 `n=18`**，同场景原生+PI 两柱合计 36）。**(a)** 有中优干扰 M 时，Mutex（`35.05→5.01 ms`）与 rwsem `WAIT_GATE`（`14.03→2.01 ms`）消除反转（-85.7%）；无 Boost 的 rwsem `DRAIN`（`14.04→14.04 ms`）呈现匿名读者边界。**(b)** 对数刻度展示 `rwlock_pi_t` 四组实测：同核、与该锁无依赖的高优任务从控制端放行到完成的响应时间由 `2182 µs` 降至 `0.87 µs`（~2500×，系持锁不关抢占收益，非获取该锁变快 2500 倍）；跨核写持锁时等待者 H 的 CPU 时间下降 ~99%；同时如实披露 `L读/H写 DRAIN` 反例（`2.285→14.180 ms`）。 |
| **图 5** | `charts/fig5_uncontended_throughput.{png,svg,pdf}` | 第 5.3 / 5.5 节（无竞争开销与吞吐） | **图 5  无竞争单对开销与 8 线程并发读写吞吐对照（提交 `290d0b5b8`，x86-64/KVM 4 vCPU）。** **(a)** `baseline`、`111 原生`、`111 PI` 5 条路径的无竞争单对耗时（每组 **3 次独立启动 × 31 批 = 93 批** × 100,000 对；柱高为 3 启动中位数，误差棒为 93 批 IQR `P25–P75`；菱形为独立探索分支 `feature/rwbase-fastpath` · `d501bda21` 参考值）。**(b)** 4 种读写配比下 8 线程并发总吞吐（柱高为中位数，空心符号显式列出全部 `n=3` 次启动点）：`8R0W` 近似持平；`7R1W` 两锁方向相反（`rwsem` `737.1→805.3 kops/s` `+9.3%`，`rwlock` `826.3→754.7 kops/s` `-8.7%`）；写密集（`4R4W`、`0R8W`）两类 PI 锁吞吐均低于原生。 |
| **图 6** | `charts/fig6_boost_c_scaling.{png,svg,pdf}` | 第 5.8 / 5.11 节（Boost C 扩展与边界） | **图 6  Scheduler Boost C 多核扩展、CFS 干扰收益与 FIFO 边界对比（分口径独立计时）。** **(a)** 固定绑核下 4–20 vCPU（分散与同 rq）DRAIN 尾段延迟（柱内标注中位数及降幅，短横为 P95，顶帽上方标注 P99；另批未固定宿主绑核的 20 vCPU/16R 实验 P99 为 `1107.5→250.0 ms`，-77.4%）。**(b)** `suite=7`（CFS 干扰）**末位读者开工 → 解锁入口**耗时（`last - launch`）：x86-64 `208.0→3.0 ms`、ARM64 `276.1→3.9 ms`（-98.6%）。**(c)** `suite=14`（`SCHED_FIFO prio 98` 12 ms 干扰）**控制端放行 → 读者解锁入口**耗时（`release_ns - go`）：x86-64 `16.94 ms`、ARM64 `20.13 ms`，实证 CFS 权重提升至 `nice -20` 对应值但任务 `prio` 仍为 `139`，不越级抢占 FIFO。 |
| **图 7** | `charts/fig7_multichain_cancel_trace.{png,svg,pdf}` | 第 5.11 节（多 waiter 取消与全局统计） | **图 7  异构三锁链多 waiter 取消实测轨迹与本轮双架构全局统计（提交 `8c88bbbb9`）。** **(a)** `suite=9`（`mutex→rwlock_pi→rwsem` / `rwsem→rwlock_pi→mutex`，同核与跨核 4/4 PASS）实测 `root` 10 步主线与 `L1`（步 1–9）、`L2`（步 2–9）各自实际断言检查点（L2 第 2 步为入链前基线，第 3–8 步为阻塞期间有效优先级，第 9 步为释放后记录值）：撤除非 top waiter（`105`）全链稳守 `49`，撤除 top waiter（`49`）交棒次高 donor（`98`），撤除末位后回落 `115` 并清零等待树。**(b)** 本轮 x86-64 KVM 与 ARM64 MTTCG 完整演示的 `/proc/lock_pi_stats` 9 项累计事件计数（`pi_*` 含 PI-futex 在内的全部 RT-Mutex 使用者），并将非累计极值指标 `pi_max_chain_depth = 3` 单列展示；本轮两端 `reweight_up == reweight_down`（46/46 与 47/47），逐任务权重恢复由各测试断言单独验证。注：本图对应提交 `8c88bbbb9`（`rwbase_pi_drain_sleep=61`）；后续工作树补充降级与跨任务读回归后，ARM64 完整演示实测为 `64`。 |

---

## 三、复现口径与数据溯源表

请明确区分两类绘图数据来源（避免将“重绘汇总表”误称为“全部直接由 `data/*.csv` 计算”）：

| 图号 / 面板 | 绘图脚本数据来源 | 精确溯源（提交号 / 测试套件 / 原始文件或日志 / 字段） |
|---|---|---|
| **图 4a、图 4b** | **直接从 `data/*.csv` 实时计算** | 提交 `290d0b5b8` 冻结对比 `final-baseline-comparison/{mutex_trials,rwsem_latency,rwlock_latency}.csv`（与仓库目录字节一致）；字段：`wait_ns`、`wake_done_ns`、`h_cpu_ns`（`variant=="final-111"`, `medium==1`） |
| **图 5a 主体、图 5b** | **直接从 `data/*.csv` 实时计算** | 提交 `290d0b5b8` 冻结对比 `final-baseline-comparison/{mutex_pairs,rwsem_pairs,rwlock_pairs,rwsem_loads,rwlock_loads}.csv`；字段：`ns_pair`、`kops_s` |
| **图 5a 菱形参考点** | 脚本内嵌汇总值重绘 | 独立研究分支 `feature/rwbase-fastpath`（提交 `d501bda21`）三轮配对重测（`rwbase-fastpath-retest/`）：无竞争 PI 写 `rwsem 17.9 ns`、`rwlock 25.3 ns` |
| **图 6a** | 脚本内嵌汇总值重绘 | Boost C 扩展矩阵报告 `rwsem-scheduler-boost/rwsem-scheduler-boost-report.md` 固定绑核与未绑核表（`RWT_SCALE_DRAIN` 中位 / P95 / P99，单位 ms） |
| **图 6b、图 6c** | 脚本内嵌实测值重绘 | 提交 `8c88bbbb9` 双架构实测日志（`run-pi-demo.sh` / `run-pi-demo-arm64.sh`）：`suite=7` `RWT_SCALE_DRAIN` 字段 `last - launch`（x86-64 `208.0→3.0 ms`、ARM64 `276.1→3.9 ms`）；`suite=14` `RWT_BOOST_FIFO_BOUNDARY` 字段 `release_ns - go`（x86-64 `16.94 ms`、ARM64 `20.13 ms`） |
| **图 7a、图 7b** | 脚本内嵌实测值重绘 | 提交 `8c88bbbb9` 双架构实测日志：`suite=9` `RLP_CHAIN_MULTI_CANCEL` 日志 `root=120/115/115/105/98/49/49/98/115/120` 与 `chain_multi_waiter_cancel()` 对 `L1/L2` 的逐检查点断言；末尾 `/proc/lock_pi_stats` 实测输出（后续工作树补测降级/跨任务读后 ARM64 `rwbase_pi_drain_sleep` 为 `64`） |

---

## 四、目录结构
- `drawio/`：3 张 Draw.io 源码（`.drawio`）及导出 `.png`、`.drawio.png`（已修复 IEND）、`.svg`、`.pdf`
- `charts/`：4 张科研数据图（`.png` 300 DPI、`.svg`、`.pdf`、`_grayscale.png`）
- `data/`：从 `final-baseline-comparison/` 复制的 10 份只读原始基准 CSV（字节一致）
- `scripts/`：`plot_common.py`、`make_fig4_fig5.py`、`make_fig6_fig7.py`（全部采用相对路径，无绝对盘符依赖）
