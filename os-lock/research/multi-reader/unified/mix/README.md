# 7 读 1 写的吞吐与写者进度

本目录在 [紧凑版 B3 + MR](../README.md) 上隔离研究入口重试。两个可独立应用的实验补丁都修改 kernel/locking/rwlock_mr3.c，因此同时影响配对锁和显式 MR。独立 rwlock_pi_t、原生 rwlock_t 和 RC1 保持原状。仅限在临时构建目录和 QEMU 客体使用。

| 版本 | 普通读者重试上限 | 普通写者重试上限 | 目的 |
| --- | ---: | ---: | --- |
| base | 256 | 256 | 原版 MR v7 |
| [short](short.diff) | 16 | 256 | 只降低多个读者一起轮询的代价 |
| [candidate](candidate.diff) | 16 | 256 或 384 | 在入口开放且无已通告写者时，允许多等一会再加入写队 |

candidate 取样后若发现关闭或写者通告，将剩余次数压回至多 256。两个版本沿用原检查，每次查看有效优先级和 need_resched，周期性检查持有者是否在 CPU 上。实时任务及可中断入口跳过轮询。重试成功仍需走原来的登记或获取 gate 协议。等待队列、读者扫描、提权、撤销以及应急池不变。计数是上限，不能换算成固定时延。两个补丁互斥，都从 base 出发。

## 在 Linux 项目根目录复现

需要 Bash、GNU patch、Python 3、内核构建工具、静态 /bin/busybox 和 qemu-system-x86_64。请使用仓库外全新路径，避免同时跑其他计时负载。以下命令不安装内核。

```bash
lab=os-lock/research/multi-reader/unified
work=$(mktemp -d)
b=$work/build
SPILL=0 JOBS=12 "$lab/build.sh" "$b"
"$lab/mix/run.sh" "$b" --diagnose
"$lab/mix/regress.sh" "$b" "$work/eval"
"$lab/run.sh" "$b"
"$lab/boot.sh" "$b/short/bzImage" "$b/probe.gz" "$work/special-short"
"$lab/mix/eight.sh" "$b" "$work"
"$lab/mix/loads.sh" "$b" "$work/loads"
```

- run.sh 只接收刚构建的紧凑版。它缓存原始源码和三个镜像，最后构建目录中生效的是 candidate。省略 --diagnose 可跳过诊断内核及九次启动。重复正常对照可以用 mix/compare.sh BUILD NEW_LOG_DIR。三种内核轮换先后，每次启动轮换 single、mr、pair 三条路径。各目录内 run0 到 run2 必须齐全。
- regress.sh 原样运行 [整合测试](../eval/README.md)，给 short 和 candidate 使用同一份测试模块和初始内存盘。两份补丁不改变导出、结构布局或配置。其后两条命令复核两个版本的双来源链、调度调用栈、故障注入和场景矩阵。eight.sh 用同一份模块比较三内核，只把模块的在线 CPU 数检查从 4 改为 8，每线程绑定一个虚拟 CPU。loads.sh 使用 regress.sh 生成的 rc.ko，仅运行原始 suite 3 的 kind=2，在三内核间交叉比较四种读写组合。
- 只取建议的 short 补丁时，在刚构建的紧凑版上顺序运行 mix/prepare.sh BUILD base 和 mix/rebuild.sh BUILD short 即可。不要在诊断内核上做性能验收。诊断导出只用于隔离实验，调用前要求所有线程都已退出。

## 指标与诊断控制

[mix.c](mix.c) 有七名读者和一名写者，均为普通内核线程。每个线程就绪后等待公共起点，按编号对 CPU 数取模绑核，每次持锁忙等 2500 ns。每轮核对互斥、数据及其按位取反、写入总数、线程退出时的提权状态与未排空计数。加锁前后取时间戳，逐线程保存样本，全部结束后排序。新测试含额外采样和一致性检查，绝对值与原 suite 3 分开看。

- fixed 每线程 5000 次，共 40000 次。firstR% 是第一个读者完成时刻占总时长的比例。Wfinish% 对应写者。固定次数允许部分线程先退出，不能据其写入数判断持续竞争下的写者进度。
- window 以同一 400 ms 截止时刻停止发起新操作，已开始的操作照常完成。两种模式的总吞吐均取总次数除以从起点到最后线程结束的时间。另报每秒写入数、写入次数、进展最少的读线程操作数、每次操作的总 CPU 时间、每千次操作的主动切换数。
- P99 使用逐线程最近秩。worstRP99_us 是七个读线程 P99 的最大值。每一列先按启动计算，再跨三次取中位数。检查程序同时保留三轮总吞吐。小样本的 P99 可能就是最大值，特别是 window 下写入极少的 single。
- diag 中 PROBE 的两个控制量依次为读者重试和写者排空前的额外轮询次数。queue、short、long 只改读侧，dr16、dr64、dr256 只改排空轮询。screen 和 tune 中第二项改为写者在获取 gate 前的重试上限，257 专指只有入口关闭才重试 256 次的对照。screen.diff 在 diagnose.diff 之上应用，两个模块补丁分别独立作用于 mix.c。
- 计数依次为慢读入口、读走 gate、写通告、扫描、访问桶、登记到排空队列、发现仍需排空、调用等待函数、额外轮询成功。走 gate 或调用等待函数不一定真的睡眠。计数发生在每 CPU 的诊断内核中，不能与无计数版本混合求中位数。

[check.py](check.py) 对日志的轮换顺序、在线 CPU 数、样本和计数进行校验。保留 diag、screen、tune 的目录名，8 vCPU 组放在 eight 下。吞吐不设硬门槛。TCG 的调度、cpu_relax 和缓存同步代价有别于真机，不能据此给出硬件性能承诺。

[自适应重试实验](adaptive/README.md) 以方案一 short 为保留基线，独立比较两种普通写者策略。

[读者批量交接实验](batch/README.md) 在固定 short 基础上测量连续队首读者共同入场的收益。单独使用 KVM，未加入参赛构建。
