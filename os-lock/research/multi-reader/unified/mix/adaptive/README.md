# 以方案一为基线的自适应重试实验

[方案一](../short.diff) 保留为首选。这里的补丁只应用到临时副本，针对 B3 配对锁与显式 MR 共享的 mr3_retry_write。固定读者上限 16，普通写者先按原样最多尝试 256 次。原版 v7、独立 rwlock_pi_t、原生自旋锁和 RC1 均未改动。

## 两个独立补丁

[spread](spread.diff) 与 [feedback](feedback.diff) 分别在 short 之上应用。两者保持快速获取、读者登记、关闭和扫描、排空、直接提权及撤销的代码不变。

1. 只在普通写者用尽 256 次之后考虑多等一轮。入口已关闭、有写者通告、本 CPU 上有其他可运行任务或登记位少于两个时直接回到原路径。
2. 设登记位数为 h，额外上限为 16 × min(h − 1, 8)，最多增加 128 次。16 对齐原有持有者状态采样周期，128 是实验上限。取样后仍逐次检查写者通告、关闭状态、有效实时优先级和重调度请求，每 16 次再观察本地可运行任务与持有者状态。窗口不能续期。trylock、实时及可中断调用没有新增轮询。
3. feedback 额外在每 CPU 哈希桶内使用有符号字节。初值 0，符合条件就试探。命中后置 8，每次后续失败减 1。试探失败或连续失败 8 次后跳过 7 个符合条件的机会，再次试探。跳过期间仍走方案一原来的 256 次。计数仅约束额外尝试，不能用来判定谁持锁或准许进入。
4. 入口位图保留自上次成功写释放以来的 CPU 提示，读者离开时不清除，多 CPU 也可能共用一位。桶按锁地址哈希，冲突、迁移及抢占均可能影响反馈。读写反馈使用 READ_ONCE 和 WRITE_ONCE，允许丢样。它不保存任务指针。持锁仍依赖 rt_mutex_trylock 和原关闭协议。这些次数不是时间保证。额外轮询仍可能推迟普通写者入队，不能由此推断公平性。

## 从 Linux 项目根目录执行

需要 Bash、GNU patch、Python 3、静态 /bin/busybox、QEMU x86-64 和内核构建工具。选择仓库外、无空格的全新目录。需要先构建紧凑版。

```bash
lab=os-lock/research/multi-reader/unified
work=$(mktemp -d)
SPILL=0 JOBS=12 "$lab/build.sh" "$work/build"
"$lab/mix/adaptive/run.sh" "$work/build" "$work/logs"
```

若只需要固定方案一，构建紧凑版后把最后一行替换为以下两条。新镜像在 build/short 中。

```bash
"$lab/mix/prepare.sh" "$work/build" base
"$lab/mix/rebuild.sh" "$work/build" short
```

## 对照和校验

- pilot 仅供隔离诊断。每轮在相同内核轮换五种策略，short 固定，local 让本 CPU 有其他可运行任务的读者跳过 16 次轮询，spread 只按 CPU 提示延长写端，both 合并两种变化，shared 去掉延长期本地可运行任务检查。每策略分别运行每人 5000 次和 400 ms 两种负载。pilot.py 校验入口限额、拒绝原因、扩展预算、成功数和全部线程。预算是允许尝试的上限之和。
- phase 在 feedback 上加诊断计数，固定 8 vCPU、同一把锁，写者始终绑 CPU 7。packed 将七名读者依次放在 0、1、2、7、0、1、2，wide 依次放在 0 到 6。每次启动交替运行八个 400 ms 窗口，每窗口重新创建线程并重置统计，保留同一锁与写者桶的历史。cold 表示从零开始试探，warm 表示上一次成功带来的试探机会尚未用完，won 表示扩展期直接取得 gate。phase.py 校验计数守恒和工作线程进度。两种诊断内核的实验导出仅允许测试客体在线程退出后调用。
- compare.sh 用三个无诊断内核交叉启动，轮换先后顺序。各拓扑共用一份测试模块和 initrd，按 [mix 的计时规则](../README.md) 单独报告配对锁、显式 MR 和独立 PI。regress.sh 另跑原 suite 3，三种内核共用原 rc.ko。普通 4 vCPU 吞吐由 ../loads.py 带 --adaptive 参数校验。两份自适应补丁另各跑一轮整合回归和完整链路专项。layout.sh 实际编译三个对象并读取 mr3_tables 的符号大小。
- build.sh 生成 pilot、phase、spread 或 feedback。run.sh 最后保留 feedback 的构建目录以便跑回归。short 的镜像单独保存在 build/short。诊断镜像不能用于正式成绩。所有测试只在 QEMU 客体执行，无宿主安装。

[写者尾延迟实验](tail/README.md) 以原策略 A 为起点，单独比较登记提示门槛和延长时间检查。

[首轮重试实验](initial/README.md) 单独测量初始 256 次的命中分布和调度切出时间，并比较缩短预算与本地提前排队。

[写者通告与读者准入](admission/README.md) 在 A-128 上分开统计通告前轮询、通告后有限放行和经入口锁登记的读者。
