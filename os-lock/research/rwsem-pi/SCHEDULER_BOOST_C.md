# Scheduler Boost C：配置、使用与限制

**实验性、默认关闭。** C 不改变任何 `p->prio`，不提升调度类，也不是完整的 RT/DL 多读者优先级继承。Gate 的真实 PI 始终是基础机制。

## 配置与 API

应用[补丁](patches/scheduler-boost-c.patch)后，`CONFIG_RWSEM_PI_SCHED_BOOST` 依赖 `RWSEM_PI && SMP`，默认 `n`。`RWSEM_PI` 依赖 `RT_MUTEXES`；Boost 不选择 `MUTEX_PI` 或 `RWLOCK_PI`。打开编译开关只提供能力，普通 `init_rwsem()` 和 Gate-only `init_rwsem_pi()` / `DECLARE_RWSEM_PI()` 不会自动转换。

只在已验证、明确选用 C 的对象初始化处调用 `init_rwsem_pi_boost()`。它是运行时初始化宏，有独立 Lockdep key；没有静态 Boost initializer。Boost 关时该宏不可用，需要显式选择回退。以下示例用于独立试验，**本发布不新增任何实际调用点**：

```c
#include <linux/rwsem.h>

/* 初始化一次，并在对象发布之前执行。 */
static void example_init(struct rw_semaphore *sem)
{
#ifdef CONFIG_RWSEM_PI_SCHED_BOOST
	init_rwsem_pi_boost(sem);
#else
	init_rwsem_pi(sem);
#endif
}

static void example_read(struct rw_semaphore *sem)
{
	down_read(sem);
	/* protected work */
	up_read(sem);
}
```

前提：可睡眠任务上下文、IRQ 开启、同任务取放。历史研究补丁禁止 non-owner 读。当前集成树允许成对使用 `down_read_non_owner()` 和 `up_read_non_owner()` 转交读锁，这些读者仅参与排空；Boost C 只跟踪同任务取放的读锁。IRQ/BH trylock、递归和读升级仍受限制。初始化后不切换锁型；所有相关调用返回后才能回收。取消、trylock、`downgrade_write()` 和 Lockdep 继续遵循原 PI rwsem 接口。

## 四槽、迁移与权重恢复

- **四槽属于任务。** 成功取读先登记到任务槽，再延迟到调度路径进入 rq holder 列表。第五把锁仍正常取得，但不参与 Boost；槽腾出后也不会补登已持有的第五把。一个对象可以有多于四个 reader，测试已覆盖 16 holder。多锁同时排空时只采最强有效需求。
- **跨 rq 不做推送。** 每个 rq 独立读取同一个 DRAIN writer 的实时优先级。晚到 Mutex PI 或撤销在下次有效采样时反映。迁移时旧 rq 出队恢复基础权重、清登记；目标 rq 入队重新计算。非 fair 不保留 C 的权重；RT/DL 返回 fair 时按仍活跃或已经撤销的 demand 重新计算。
- **释放时恢复。** 没被提升的普通读对不主动取调度锁。已提升 reader 先注销该槽，在 `pi_lock → rq` 下按其它仍持有的锁重算，再真正释放读锁。writer 获锁或取消时清除发布，其它 reader 在本地调度路径看到撤销。没有硬实时的刷新或撤销上界。

## 何时有用

适合有证据表明高优先级 writer 反复等一个或多个**已持读锁、仍 runnable 的低优先级 fair reader**的负载。C 改善的是被抢占后续跑；在同一 rq 竞争的 reader 仍要共享 CPU。仅当目标尾延迟收益超过普通读代价，并且 owner 与生命周期契约可验证，才应考虑启用。

短读热点、主要同优先级、竞争不严重、深嵌套无法证明容量、I/O 或其他不可运行等待占主导，以及需要 RT/DL reader 继承的负载不适用。开启编译选项有布局和空调度 hook 成本，即使没有选 C 的对象；候选 x86-64 非 Lockdep `rw_semaphore` 测得 40→56 B。tick 每 rq 最多检查 8 个 holder，每人至多 4 槽；不承诺 `NO_HZ_FULL` 的实时收敛上界。Btrfs 保持原生。数据见 [RESULTS.md](RESULTS.md)，同步与生命周期依据见 [DESIGN.md](DESIGN.md)。
