# proj63 · Linux 5.10.274 按锁优先级继承

**最终参赛版为 RC14。** 下方演示命令默认使用普通版 `rc14`。冻结代码为 `a94530b30`，附注标签 `proj63-rc14` 固定到该提交。交付分支在其上补充文档、演示脚本和校验数据。直接使用当前分支即可。若只检出标签，请使用下方的原始命令。

## 评委快速复现

在 x86-64 Linux 仓库根目录运行。已验证环境为 Ubuntu 22.04、GCC 11.4、QEMU/KVM，演示使用 4 vCPU、2 GiB 客体内存，无需替换宿主内核。确保当前用户可读写 `/dev/kvm`，源码和输出路径均不含空白。Ubuntu 可按需安装依赖。

```bash
sudo apt-get install build-essential bc bison flex libssl-dev libelf-dev libncurses-dev \
  busybox-static qemu-system-x86 python3 cpio patch gzip xz-utils rsync kmod
```

**一键演示**会先校验输入，首次编译内核与测试模块，随后启动虚拟机。后续命令复用同一构建目录。运行器输出实际加速方式和串口日志路径。

```bash
./os-lock/rc14/demo.sh
```

| 目的 | 从仓库根目录执行 | 成功标志 |
|---|---|---|
| 离线核对源码输入和补丁清单 | `./os-lock/rc14/demo.sh verify` | `RC14 contest inputs verified` |
| 仅构建或检查已有构建 | `JOBS=8 ./os-lock/rc14/demo.sh build` | `RC14 build` |
| 快速演示 | `PI_ACCEL=kvm ./os-lock/rc14/demo.sh quick` | `PI QUICK PASS` |
| 完整功能回归 | `PI_ACCEL=kvm ./os-lock/rc14/demo.sh full` | `PI DEMO PASS` |
| 严格比对构建及冻结配置 | `./os-lock/rc14/demo.sh verify "$HOME/proj63-rc14-build"` | 退出码 0 |

默认目录为 `$HOME/proj63-rc14-build`，可在模式名后传入仓库外的新路径，父目录需存在。旧目录校验失败时换新路径，不会自动删除文件。工具链可能影响生成配置，入口会提示差异，带目录的 `verify` 要求逐字节一致。未指定加速器时按 KVM 可用性自动选择，TCG 仅供尝试功能演示，可能超时。首次构建耗时取决于宿主，快速模式仅缩短客体测试。

### 原始命令与标签复现

以下命令在交付分支和冻结标签上通用。构建脚本在私有副本自动应用 16 份补丁，勿在仓库上手工叠加。保留的 `--contest-rc2` 是测试协议名，运行日志应显示 `5.10.274-proj63-rc14`。

```bash
set -e
out=$(mktemp -d)
JOBS=8 ./os-lock/build-contest.sh rc14 "$out/rc14"
d="$out/rc14/demo"
(cd "$d" && sha256sum -c SHA256SUMS)
PI_ACCEL=kvm PI_QUICK=1 ./os-lock/run-pi-demo.sh --contest-rc2 --prebuilt "$d/bzImage" "$d/initramfs.cpio.gz"
PI_ACCEL=kvm PI_QUICK=0 ./os-lock/run-pi-demo.sh --contest-rc2 --prebuilt "$d/bzImage" "$d/initramfs.cpio.gz"
```

[普通版完整配置](os-lock/rc14/frozen/rc14.config) · [KASAN 与锁调试配置](os-lock/rc14/frozen/rc14-fault.config) · [有序补丁](os-lock/rc14/frozen/series.sha256) · [应用后 29 个文件](os-lock/rc14/frozen/effective.sha256) · [冻结清单](os-lock/rc14/frozen/SHA256SUMS) · [双核取消专项](os-lock/rc14/cancel.md) · [故障注入和压力回归](os-lock/rc14/README.md)

## 成果与验证边界

- **三种锁与多读者 PI**。Mutex、rwsem、独立 `rwlock_pi_t` 按对象显式启用 PI，支持跨锁链传播和取消恢复。B3 配对接口的 MR 后端可向多名已登记读者传递优先级。基础 rwsem 和独立 PI 读写锁的匿名读者仍有排空限制。原生自旋锁保留原语义，睡眠接口不能用于 IRQ、BH、递归、升级或跨任务释放。
- **读者记录分配失败**。共享应急记录耗尽后，配对 MR 的阻塞读可用任务内嵌、分组共享与锁内备用记录维持完整登记、提权和撤销。最深回退可能串行化，trylock 允许失败。故障注入针对读者登记分配，未模拟整机 OOM。
- **性能与公平性**。提前通告写者，按队列批量交接读者，按在线核数、写者竞争与读者排空进度限制轮询。沿用 [RC13 性能数据](os-lock/rc13/README.md)，八核四写者与六写者交替复测的写全程 P99 相对 RC12 分别降低 6.74% 和 4.83%，各有四组上升、四组下降。单写者固定次数紧跟纯读时曾回退，长临界区也未必受益。未证明所有负载提速或严格无饥饿。
- **稳定性**。[RC13 长测逐轮数据](os-lock/rc14/frozen/rc13-rounds.csv)来自普通版、KASAN 版两台八核 KVM 客体，各持续一小时以上。合计 868,892,966 次成功读写、2,240 轮登记分配故障注入，未见崩溃、卡死、KASAN 或锁依赖告警。RC14 沿用该轮询实现，未重跑小时级长测。
- **RC14 专项**。RT-Mutex 的 owner 等待位和交接使用单次访问标记。增强 KCSAN 普通派生、调试派生的目标报告分别从 22、118 降至 0、0。修正阻塞采样后，双核普通版、KASAN 版和 KCSAN 版共 6,400 个取消功能用例通过，无隐藏重试。普通版与 KASAN 版四核完整回归通过。
- **全内核严格 KCSAN 仍未通过**。见 [RC13 统计](os-lock/rc14/frozen/rc13-kcsan.csv)与 [RC14 统计](os-lock/rc14/frozen/rc14-kcsan.csv)。Linux 5.10 的 nohz、tick_do_timer_cpu 等路径仍有报告，双核取消复测还出现 hrtimer 路径读取当前优先级的未知来源报告，未确定写者。专项未复现不代表全内核无竞态。验证限于上述 x86-64 KVM 环境，未证明物理机、ARM64 或硬实时最坏时延。

## 历史版本与设计演进

[RC1 场景矩阵](os-lock/CONTEST.md)和 [RC2 对照构建](os-lock/rc2/README.md)保留用于历史对比。历史标签 `proj63-rc2` 保持不变。下方首版数据和其他架构演示均按各自版本解读。

[RC3 内存不足时的优先级继承](os-lock/rc3/README.md) 覆盖配对 MR 共享应急记录耗尽后的读者提权、跨锁传递和撤销，附故障注入复现方法。

[RC4 深层嵌套并发读](os-lock/rc4/README.md) 在任务预留记录用完后增加分组共享记录，保留原有的锁内 PI 回退。

[RC5 写者通告和队列交接](os-lock/rc5/README.md) 提前通告竞争写者，允许写者解锁时直接放行队首普通读者，增加双写者顺序回归。

[RC6 多写者竞争与读写进度](os-lock/rc6/README.md) 在 PI 排队后有限轮询，增加连续四名写者和队中取消回归。

[RC7 低核数轮询预算](os-lock/rc7/README.md) 让小型系统的读者在入队后等待唤醒，并为写者保留较短的轮询时间。

[RC8 动态轮询预算](os-lock/rc8/README.md) 在三核和四核上按已通告写者和待排空读者数量调整等待预算。

[RC10 写者排空等待](os-lock/rc10/README.md) 在五核及以上为最后一名已登记读者保留一次有上限的轮询机会，出现竞争时及时转入等待。

[RC11 双写者竞争](os-lock/rc11/README.md) 在另一名写者已通告时，允许入口持有者继续短暂等候最后一名读者。

[RC12 单写者尾延迟](os-lock/rc12/README.md) 允许无其他写者通告时，在原有轮询上限内等待多名已登记读者退出。

[RC13 多写者尾延迟](os-lock/rc13/README.md) 在只剩一名读者时按在线核数限制追加轮询可容纳的通告写者数。

[RC14 RT-Mutex 持有者字段](os-lock/rc14/README.md) 为等待位更新和唤醒交接补齐单次访问标记，保留原有优先级继承标签与快速路径。

## 架构与代码地图

三锁共用 RT-Mutex PI 标签及慢路径获取修复。rwsem 与独立 PI 读写锁在此基础上共享 `rwbase_pi`。


Mutex 直连 RT-Mutex；rwsem 和 rwlock 共享读者计数、写者 gate、DRAIN 等待与唤醒机制，不把 Mutex 硬套进读写锁路径。`05098346e` 修复 RT-Mutex 慢获取成功路径的 acquire 排序，既有 PI-futex 也走该底座。

| 阶段 | 主要改动路径（相对仓库根） |
|---|---|
| Stage 1：Mutex | `include/linux/mutex.h`、`include/linux/rtmutex.h`、`kernel/Kconfig.locks`、`kernel/locking/mutex.c`、`kernel/locking/rtmutex.c`、`kernel/locking/rtmutex_common.h`、`kernel/locking/locktorture.c`、`os-lock/Makefile`、`os-lock/mutex_pi_test.c` |
| Stage 2：rwsem | `include/linux/rwsem.h`、`include/linux/rtmutex.h`、`kernel/Kconfig.locks`、`kernel/locking/rwsem.c`、`kernel/locking/rtmutex.c`、`kernel/locking/rtmutex_common.h`、`os-lock/Makefile`、`os-lock/rwsem_pi_test.c` |
| Stage 3：rwlock | `include/linux/rwlock_pi.h`、`include/linux/rtmutex.h`、`kernel/Kconfig.locks`、`kernel/locking/Makefile`、`kernel/locking/rwbase_pi.c`、`kernel/locking/rwbase_pi.h`、`kernel/locking/rwlock_pi.c`、`kernel/locking/rwsem.c`、`kernel/locking/rtmutex.c`、`kernel/locking/rtmutex_common.h`、`os-lock/Makefile`、`os-lock/rwlock_pi_test.c`、`os-lock/rwlock-pi-tests.md` |

- **Mutex（32 B）**：`mutex_init_pi()` / `DEFINE_MUTEX_PI()` 显式选择 PI。原生状态与 RT-Mutex 后端共用 union，用 owner 字低位标记区分，不在每把锁后追加后端对象。显式 PI 锁能向单一持有者捐赠，并沿阻塞链传播。
- **rwsem（40 B）**：`init_rwsem_pi()` / `DECLARE_RWSEM_PI()` 启用后，原生字段与 PI gate/读计数状态共用 union；并发读者不串行化。`WAIT_GATE` 可向持 gate 的写者捐赠；`DRAIN` 等的是活跃匿名读者，不承诺向每个读者捐赠。额外提供默认关闭的二级可选开关 `CONFIG_RWSEM_PI_SCHED_BOOST`（Boost C，详见 [rwsem-pi 设计与结果](os-lock/research/rwsem-pi/README.md)）：关闭时保持 `rw_semaphore` 40 B 零膨胀；开启后可通过 `init_rwsem_pi_boost()` 按对象启用延迟登记的 CFS 权重辅助（普通 x86-64 下 56 B），缓解被抢占 fair 读者导致的 DRAIN 长尾。
- **rwlock（原生 8 B，独立 PI 型 40 B）**：不全局扩大 `rwlock_t`，原生自旋锁和 `filp` 256 B 槽保持不变。新调用点用 `rwlock_init_pi()` / `DEFINE_RWLOCK_PI()` 与 `pi_read_*()` / `pi_write_*()`，仅用于可睡眠任务上下文。没有 PI 的 BH/IRQ 变体，类型与编译负例阻止把 PI 对象交给原生 BH/IRQ API；运行期上下文约束仍须遵守。关闭开关时类型别名到原生锁，调用点仍需遵循两种配置的共同安全子集。详见 [rwlock 契约与测试](os-lock/rwlock-pi-tests.md)。

PI rwsem 支持成对使用 `down_read_non_owner()` 和 `up_read_non_owner()`。可转交的读锁计入活跃读者，参与写者排空，跳过按任务登记的 Boost C 权重调整。

上述大小限于普通 x86-64 验收配置，不外推到 Lockdep 等调试配置。

## 基础 rwlock PI 的历史验证

原生 `rwlock_t` 布局和语义不变；普通 x86-64 配置中为 **8 B**，独立的 `rwlock_pi_t` 为 **40 B**。`CONFIG_RWLOCK_PI` 默认关闭。开启时，等待 RT-Mutex Gate 的任务可以向实际 Gate 持有者捐赠优先级；写者进入 `DRAIN` 后虽仍持 Gate，却**不会向匿名活跃读者捐赠优先级**。加锁接口不可中断。

- **发布顺序**：rwlock PI 和 rwsem PI 共用的 `rwbase_pi_reopen()` 使用全序 `atomic_add_return()`，使快读者即使只读到前一读者更新的计数，也不丢失写者发布。针对性 LKMM 旧读查询从 `Sometimes 1 8` 变为 `Never 0 7`，两个读者成功并读到新值仍可达。
- **验证**：受控集成的五套配置通过；关闭时不导出或引用七个 rwlock PI 符号。普通与 Lockdep 镜像的 12 条混合 PI 链均通过。前期可靠性 suite 为 45/45、约 1.10 亿次成功加解锁；修复后针对性验证了 rwlock、rwsem 共享路径和四项启动失败清理，未重跑完整矩阵。历史 KASAN 在所执行范围内无报告。第二轮 **11 条 KCSAN 报告**保留（2 条原生 Mutex `on_cpu`、9 条 NO_HZ），不能记为零报告通过。
- **性能基线**：普通 x86-64/KVM 的历史无竞争读/写中位数（ns/加解锁对）：原生 **12.12 / 6.85**，PI **20.77 / 55.70**。修复后另作配对测量，未观察到稳定退化；各批绝对值不能直接横向比较。源码契约和测试入口见 [rwlock PI 测试](os-lock/rwlock-pi-tests.md)。弱序体系未做实机验证。

## 首版冻结基线实测

统一对照：WSL/KVM、4 vCPU、2 GiB、`kvm-clock`、`slab_nomerge`、无探针；原版、冻结版 000、冻结版 111 各三次独立启动。先按客体汇总，再取三次启动中位数。`111 原生` 与 `111 PI` 使用同一内核、选用不同锁对象。下表不把其它条件的专项成绩混入统一对照。

| 无竞争开销（ns/加解锁对） | 原版原生 | 000 原生 | 111 原生 | 111 PI |
|---|---:|---:|---:|---:|
| Mutex | 13.872 | 14.223 | 13.894 | 14.362 |
| rwsem 读 | 11.809 | 11.994 | 11.641 | 12.372 |
| rwsem 写 | 12.088 | 12.237 | 11.674 | 49.790 |
| rwlock 读 | 12.247 | 12.536 | 10.980 | 20.556 |
| rwlock 写 | 6.290 | 6.456 | 6.223 | 55.230 |

| 证据 | 结果与边界 |
|---|---|
| 实际 Slab | 7 种 cache × 5 个属性 × 9 客体，**315/315 一致**；`filp` 对象/槽仍为 256/256 B。只表示这七种 cache 未膨胀。 |
| Mutex 反转 | 有中优先级干扰任务 M 时，H 等锁 **35.047 → 5.005 ms**（111 原生 → PI）；无 M 约 5 ms。 |
| rwsem 反转 | 有 M 时，`WAIT_GATE` **14.032 → 2.010 ms**；`DRAIN` **14.037 → 14.045 ms**，未改善。 |
| rwlock 响应 | 有 M、跨 CPU 的 H 读/写 CPU 时间分别 **2176.799 → 20.113 µs**、**2233.457 → 22.474 µs**；相应墙钟响应并未同比下降。无锁依赖高任务响应 **2.182 → 0.000872 ms**；`DRAIN` 反例 **2.285 → 14.180 ms**。 |
| 写争用代价 | 同一 111 镜像，4R4W 吞吐（kops/s）rwsem **323.903 → 160.894**、rwlock **450.117 → 156.914**；不能以无竞争或读多场景代替写密集负载。 |
| 编译及异构链 | **19/19**：普通 SMP 8、调试 SMP 8、UP 3；001 独立可用。**72/72**：三锁六排列，每组两种部署、六套环境；1 vCPU 的两种部署均为同 CPU。 |
| sanitizer 终审 | Stage 2/3 KASAN 均 5/5、零运行期报告。Stage 2 严格 KCSAN 原报告 `BLOCKED`，原版对照复现遗留访问后按项终审。Stage 3 KCSAN 功能 5/5，打印六条已审计遗留访问（B3×2、N1×3、N2×1），用户接受后冻结；已打印新增 PI/未分类命中为 0，**不是零告警或无竞态证明**。 |

证据在交付结果目录（通常在仓库旁，不随 Git 源码发布）：`final-baseline-comparison/report.md`、`rwsem-pi-integrate-results/{report.md,sanitizers/report.md}`、`rwlock-pi-results/{report.md,sanitizers/report.md,sanitizers/freeze-verification.txt}`。表中时延、吞吐均为合成场景测量；原始用户态 `bench_sleep` 的默认 RT 限流记录也保留，不把它当作三锁接口性能或生产尾延迟证据。

## 独立研究分支（未并入交付内核）

| 分支 / 提交 | 已验证结论及不合入原因 |
|---|---|
| `feature/rwbase-fastpath` · `d501bda21` | herd7 7.58 的 **28 项 LKMM 检查**与人工生命周期审计；写快路径及写释放绕开额外 `wait_lock`，慢路径保留同步。稳定标尺重测的三启动中位数：无竞争 PI 写 rwsem **52 → 18 ns**、rwlock **58 → 25 ns**；rwlock 7R1W/4R4W 吞吐三轮均降，0R8W 与 rwsem 争用方向不一。未跑 sanitizer，保留独立分支。证据：`rwbase-fastpath-retest/report.md`。 |
| `experiment/rwsem-pi-dplus-complete` · `cec729830` | 路线 D+ K=2/4：快读不拿 gate，固定 RT-Mutex 槽让写者逐槽向读者捐赠；慢读和写者仍用 gate。K=4 的 4R0W **1387.7 kops/s**，约为路线 A（冻结版 gate）的 **99.5%**；有 M 时 2/4 读者反转由 A 的 **8.78/10.28 ms** 降到 **1.12/2.26 ms**。K=2/4 普通对象 **104/168 B**，混合负载无普遍收益；KCSAN 五条 `RTM-owner` 报告阻塞。证据：`rwsem-pi-dplus-complete-results/report.md`。 |
| `experiment/rwsem-pi-proxy-fast-design` · `bf6813dc6` | 设计分支的 `os-lock/dplus-lkmm/` 含 **15 项**模型，记录槽复用为何需要配对 acquire 以及 5.10 慢获取缺陷；不是生产实现或完整运行期验证。 |
| `experiment/rwsem-pi-multi-reader` · `c7fad0659` | 路线 C 的有界多目标 PI 离线验证，`os-lock/pi-model/report.md` 记录 **8,488 个结构状态**。结果受模型边界约束，不是内核实现；与 Stage 3 的 rwlock 选型同名但不是同一方案。 |

## 历史三锁基线构建（不含 RC14 增量）

依赖见 [基线指南](OS_LOCK_BASELINE.md)，需要 `busybox-static`、可读写的 `/dev/kvm`，路径不要有空白。不需要更换宿主内核或用 sudo 启动。建议在源码目录外新建构建目录：

```bash
build=$HOME/os-lock/build-demo-111
mkdir -p "$build"
cp OS_LOCK_BASELINE.config "$build/.config"
scripts/config --file "$build/.config" --set-str LOCALVERSION -demo-111 \
  -d LOCALVERSION_AUTO -e MUTEX_PI -e RWSEM_PI -e RWLOCK_PI
make O="$build" LOCALVERSION= olddefconfig
make O="$build" LOCALVERSION= -j6 bzImage modules_prepare
# 此 5.10 构建有时只生成 vmlinux.symvers；本配置使用内建内核和外置演示模块。
if [ ! -s "$build/Module.symvers" ]; then
  cp "$build/vmlinux.symvers" "$build/Module.symvers"
fi
./os-lock/run-pi-demo.sh "$build"                   # 编译外置模块并启动
./os-lock/run-pi-demo.sh "$build" --prepare-only    # 只编译打包
# 可加 --out /tmp/lock-demo-output（目录须不存在）；默认用独立临时目录
```

新打包的客体逐个运行 Mutex/rwsem/rwlock 功能、原生/PI 反转对照、六种三锁排列（4 vCPU 下 12 条链）、异构三锁链单 waiter 取消（4 组）及多 waiter 取消（4 组）；若开启了 `CONFIG_RWSEM_PI_SCHED_BOOST=y`，脚本还会自动编译 `/rwsem-test-dl` 并追加运行 8 组 Boost C 回归与 DRAIN 对照（含 `SCHED_FIFO` 负向边界 `suite=14`）；若开启了 `CONFIG_LOCK_PI_STATS=y`（默认关闭，不影响锁大小与快路径），脚本还会在开头清零并在结尾打印 `/proc/lock_pi_stats` 全局统计。成功时输出 `DEMO_PASS,...`、12 条 `RLP_CHAIN,...,PASS`、4 条 `RLP_CHAIN_CANCEL,...,PASS`、4 条 `RLP_CHAIN_MULTI_CANCEL,...,PASS`、`GUEST_EXIT=0` 及 `PI DEMO PASS`。`serial.log` 与镜像哈希留在脚本打印的输出目录。

检查真正的 x86 UP 配置时，在独立构建目录按上例配置，并在 `olddefconfig` 前额外执行 `scripts/config --file "$build/.config" -d SMP -e PREEMPT`。同一脚本会编译全部三个模块并使用 1 个 vCPU，链测试的两种布局此时都在同一 CPU 上运行。

统计文件中的 `pi_*` 汇总所有 RT-Mutex 使用者（包括 PI-futex），`rwbase_pi_*` 记录 PI 读写锁排空，`boost_c_*` 记录 rwsem 调度辅助。

### ARM64 交叉编译与 QEMU 弱序架构验证

依赖 `gcc-aarch64-linux-gnu` 与 `qemu-system-arm`（提供 `qemu-system-aarch64`），无需额外 ARM64 rootfs（脚本自动静态交叉编译极简 C `/init`）：

```bash
build_arm64=$HOME/os-lock/build-arm64-111-boost
mkdir -p "$build_arm64"
make O="$build_arm64" ARCH=arm64 CROSS_COMPILE=aarch64-linux-gnu- LOCALVERSION= defconfig
scripts/config --file "$build_arm64/.config" --set-str LOCALVERSION -arm64-111-boost \
  -d LOCALVERSION_AUTO -e PREEMPT -e RT_MUTEXES -e FUTEX -e FUTEX_PI \
  -e MODULES -e MODULE_UNLOAD -e MUTEX_PI -e RWSEM_PI -e RWSEM_PI_SCHED_BOOST -e RWLOCK_PI
make O="$build_arm64" ARCH=arm64 CROSS_COMPILE=aarch64-linux-gnu- LOCALVERSION= olddefconfig
make O="$build_arm64" ARCH=arm64 CROSS_COMPILE=aarch64-linux-gnu- LOCALVERSION= -j16 Image modules_prepare
./os-lock/run-pi-demo-arm64.sh "$build_arm64"
```

在 4 核 Cortex-A53 多线程 TCG（`-accel tcg,thread=multi`）下运行完整三锁功能、反转对照、12/12 跨锁 PI 链、4/4 单 waiter 取消、4/4 多 waiter 取消及 8 组 Boost C 回归（含 `SCHED_FIFO` 边界），结束打印 `ARM64 PI DEMO PASS (three locks + Boost C; 12/12 chains + 4/4 cancel + 4/4 multi-cancel)`。反汇编验证 `rwbase_pi_write_release` 在 ARM64 上生成 LSE `ldaddal` 与 LL/SC `stlxr + dmb ish` 全序屏障。

已有交付归档时可跳过编译：

```bash
pack=$HOME/os-lock/archive-preserved/demo-final-111
./os-lock/run-pi-demo.sh --prebuilt "$pack/bzImage" "$pack/initramfs.cpio.gz"
```

归档的约 17 MB 双文件包启动后验证三锁及对照套件，结束显示 `PI DEMO PASS (archived three-lock comparison)`。该 initramfs 固定执行原对照夹具，内核可在数秒内启动，但**完整套件实测约 104 秒（内核约 1.07 秒进入 `/init`），并不包含上述六排列用例**。也可用 `--prebuilt` 启动由本脚本生成的内核/ramfs 配对，届时仍检查 12 条链。不要混用不同版本的内核和模块。

基线复现另见 [OS_LOCK_BASELINE.md](OS_LOCK_BASELINE.md) 和 `./os-lock/run-baseline.sh [--prepare-only]`；该脚本会在仓库旁 `build-baseline/os-lock-tests/` 重建用户态基线夹具。若需要保全已封存基线，请仅只读复用镜像，或者在独立的基线环境重建。重建**真正原版**请使用 `3a323bc22` 或仅附文档和夹具、未改动内核源码的 `ffcb4adec`，不要把当前分支关掉三个开关后称作原版。
