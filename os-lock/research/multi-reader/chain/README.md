# B3 与 MR v7 的跨锁链验证

这是独立的 x86-64 SMP 研究配置。RC1 的 core 和 mr 构建均不加载这里的 B3 补丁。先在临时副本应用 [MR v7](../mr-v7.diff)，再应用 [B3 v3](b3-on-mr.diff)。B3 的 Kconfig 插入上下文已适配 MR，未带入文件系统试点。五个 PI 选项均开启，Boost C 关闭。

## 两种读写锁分别做什么

- B3 让显式配对对象使用六个原有读写锁操作。完整 pair 直接选择 PI 路径，普通 `rwlock_t *` 要做状态检查，候选对象再核对与地址有关的标记。配对对象固定地址，禁止复制或移动。未配对的普通对象仍自旋。配对对象仅用于允许睡眠的任务上下文，不能走 IRQ、BH、raw 路径。
- MR 使用 `mr3_read_lock(&a, &guard)`，持锁期间由调用方保管 guard，同一任务解锁。在两把锁上同时持读锁需要两份 guard。B3 的后端仍为 `rwlock_pi_t`，本实验把两种锁用在同一条等待链的不同位置。
- 测试模块的 X 对完整 pair 调用 `write_lock`，R 对它的 `front` 调用 `read_lock`。其余两个 trylock 在释放后检查复用。构建检查模块对六个 `paired_*` 符号的引用。

## 可重复实验

从 Linux 目录运行，依赖与 [RC1](../../../CONTEST.md) 相同。另需 GNU nm、tar、patch。临时目录放在源码树外，使用独立的内核和模块。不要把模块装进宿主机。

```bash
lab=os-lock/research/multi-reader/chain
work=$(mktemp -d)
JOBS=8 "$lab/build.sh" "$work/build"
"$lab/run.sh" "$work/build"
python3 "$lab/check.py" "$work/build"
PI_ACCEL=tcg ./os-lock/run-pi-demo.sh --contest-mr "$work/build/kernel" --out "$work/matrix"
```

[测试模块](join_test.c) 逐步建立以下等待关系。左侧任务在等右侧任务，逗号分隔需要同时等待的读者。

```text
H  → WA → {RA, R}
     WB → {RB, R}
               R → X (B3 写锁) → Y (PI rwsem 写锁) → Z (PI mutex)
```

WA 初始是普通写者，已关闭 A 的新读者入口，还在等待原读者。H 是迟到的 FIFO 50 读者，促使 WA 继承 49。WB 是 B 的 FIFO 1 或 FIFO 50 写者，先于 WA 开始等待。R 的两份登记可同时收到不同或相同优先级的贡献。RA 只读 A，RB 只读 B。每个优先级组合验证以下三种结局。

1. 先取消 H，再取消 WB。R 和下游的优先级回到 WB 的值，然后恢复 120。取消 WA 后复查无残留。
2. 先取消 WB，再取消 H。R 和下游继续保持 49，直到 H 退出。两种顺序均在任务的 pi_lock 保护下逐项核对来源和数量。普通优先级 120 的 WA 仍等待读者时，pending 有值，实时来源为空。
3. 正常释放 RA、RB，检查两个 pending 均为 1，写者仍等待 R。释放 Z 后，整条链解开，两个写者和迟到读者都成功获锁。

[校验器](check.py) 对照 1 轮带栈的 4 vCPU 和 1、4、8 vCPU 各 20 轮的记录。每轮 6 例，核对 38 条阶段记录，带栈轮另核对 100 次调度器优先级变更。检查依赖当前 x86-64 配置的大小及函数栈，换编译器若发生内联需复核。仅验证受控无环依赖的功能，不推导任意依赖图的正确性或最坏时延。
