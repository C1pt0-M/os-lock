# rwsem PI 两层设计

## 1. Gate PI：锁语义和真实 PI

基线的 [`rwsem.c`](../../../kernel/locking/rwsem.c) 按初始化类型分派原生或 PI 路径。PI 路径以 [`rwbase_pi.c`](../../../kernel/locking/rwbase_pi.c) 维护读计数，并用 RT-Mutex 作为准入 Gate。reader 可在开放阶段走计数快路径；writer 拿到 Gate 后关闭读准入，等待已有 reader 排空，再进入独占区。末个 reader 释放推进 writer；写释放、降级和取消按既有规则重新开放，保留全序 reopen 与 Lockdep 行为。

RT-Mutex 对 **Gate owner** 实行真实优先级继承，包括持写锁的 writer，也包括占有 Gate、正在排空 reader 的 writer。它不能把优先级逐个捐赠给只由读计数表示的并行 reader。所有 reader 尚未退出时，即使 writer 已经继承优先级，也不能使被抢占的 reader 续跑。普通 rwsem 和未选 C 的 PI 对象保留各自原有路径。

## 2. Boost C：排空阶段的 fair 调度辅助

1. **按需发布。** 只有选用 C 的对象在 writer 实际等待排空时才发布可空的 RCU `drainer` 指针；获得写锁或因信号取消前清除，trylock 不发布。采样端在 RCU 读侧读取活的 `writer->prio`，因此后续 Mutex PI 捐赠及撤销会在后续采样中反映出来，不把首次观察到的优先级当作永久快照。
2. **延迟登记。** reader 成功取读、trylock 或写降读后，仅在本任务的四槽中记录对象；普通读对不主动获取 `pi_lock` 或 rq 锁。本地 tick/切出或非运行 fair 任务入队时再把它登记到相应 rq。各 rq 独立读取需求，不遍历全系统 holder，也不为传播 demand 向远端发送 IPI。
3. **同一任务取最强需求。** fair 调度比较任务的基础 nice 权重和所有已跟踪锁上的活跃 demand，只按最强者重加权，不叠加。`reweight_task()` 维护既有 CFS/PELT 记账，不修改任务的 `p->prio`、`normal_prio`、策略或调度类。RT/DL 级的需求至多映射到 nice −20 权重，不传递 RT/DL 优先级或预算；`SCHED_IDLE` 不参与。
4. **撤销和迁移。** 已提权 reader 放锁前同步摘槽、按剩余需求重算，再执行真正的读解锁。迁移或离开 fair 时旧 rq 出队先移除登记、恢复基础权重；回到 fair 或进入目标 rq 后再按当前需求采样。writer 撤销发布后，各 rq 通过本地路径收敛，不保证跨 rq 同时生效。

## 3. 使用与同步边界

- 每任务同时跟踪四把 C 锁，不是每把锁最多四个 reader；第五把锁仍按 Gate 取得和释放，只是不跟踪，空出槽后不会补登该持有。跨 rq 的 reader 可以各自占用一个槽。
- 只用于可睡眠任务上下文、IRQ 开启、同一任务获取和释放。研究补丁禁止 non-owner、递归、读升级以及 IRQ/BH trylock。当前集成树允许成对转交的 non-owner 读锁走匿名计数路径，仅同任务取放的读锁会登记到 Boost。任务只在本地 IRQ 关闭时写自己的槽；rq 锁下仅在本 CPU、或目标不运行且不能启动时采样。fork 不继承有效登记。
- writer 指针的 RCU 保护仅覆盖采样所需的任务存活期；**不保护信号量对象**。持有读锁及调用方的生命周期协议保证对象有效，初始化后不可切换类型，须等所有相关 API 调用返回才回收或重用。
- rq 采样不回取 Gate 的 `wait_lock`，避开反向锁序。已提权 reader 撤销使用 `pi_lock → rq`，释放这些锁后才进入真实读释放。每 rq 每 tick 最多轮转 8 个 holder、每人 4 槽；无任意负载或 `NO_HZ_FULL` 下的实时收敛保证。

C **不是 RT/DL 多读者 PI**。它只缓解 fair reader 已可运行却得不到 CPU 的部分，不改变准入、DRAIN/reopen 或 Gate 的真实 PI；I/O、其他锁依赖和进度可见性仍由原接口与系统行为决定。配置与 API 见 [SCHEDULER_BOOST_C.md](SCHEDULER_BOOST_C.md)。
