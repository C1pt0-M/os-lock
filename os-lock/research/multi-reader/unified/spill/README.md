# 应急池耗尽后的多读者优先级传递

[紧凑版](../README.md) 在没有空闲缓存、堆分配失败且 8 条共享记录全部借出时，只能给读锁人数加一。写者仍会等待这些读者离开，但缺少锁与具体任务之间的关联。即使可以枚举全系统的 PID，也无法从人数反推出谁持有这把锁。等待池中记录归还还可能引入另一条依赖，尤其是持有其他锁的嵌套读者。

## 每个任务保证一条额外记录

[内核增量补丁](task-guard.diff) 应用在 paired-mr.diff 之后。启用 `CONFIG_RWLOCK_PI_PAIRED_SPILL` 后，阻塞读和可中断读依次尝试任务缓存、非阻塞堆分配、共享应急池和任务自己的 `paired_spill`。最后一条记录使用原有 MR 登记、扫描、提权、撤销和解锁协议。其他读者不能借走本任务的记录。写者可以同时找到多个耗尽共享池后进入的读者。读 trylock 在取不到常规记录时仍返回失败。

解锁时沿用常规记录查找，再按任务和锁地址匹配专属记录，最后才考虑计数。专属记录不放进堆缓存或共享池。fork 清掉子任务的专属记录，任务销毁时检查是否泄漏。可中断加锁在登记前退出时不会占用记录。原有 MR 的同任务解锁、可睡眠上下文、禁止同锁递归和升级等限制继续生效。原生自旋锁没有切换后端。

## 嵌套使用

当同一任务仍拿着用专属记录登记的 A 锁，又对 B 锁同时遇到分配失败和池耗尽，普通接口会退回计数。此时仍有互斥保证，B 的等待者无法直接给这个读者提权。计数路径也仍然无法识别所有错锁释放。

已知可能深度嵌套的调用点可以提前提供记录。以下是一个单次获取示例。每个同时持有的锁都要有独立记录。

```c
#include <linux/rwlock_pi.h>

static DEFINE_PAIRED_RWLOCK(entries);

static int visit_entries(void)
{
	struct mr3_guard g = { };
	int ret;

	ret = paired_mr_read_guarded(&entries, &g);
	if (ret)
		return ret;
	/* Read the protected data here. */
	return paired_mr_release_guarded(&entries, &g);
}
```

该入口可中断，直接使用调用者的记录，不经过分配或应急池。记录首次使用前清零，从申请开始到配对释放完成必须保持有效和地址稳定，不允许共享或复制。加锁失败时不能进入临界区，成功后所有退出路径必须由当前任务用同一把锁和同一条记录调用配套释放函数。不要混用普通 read_unlock。栈上记录仍需计入内核栈预算。

## 空间代价与适用范围

在 Linux 5.10.274 x86-64 SMP 实验配置上，guard 为 56 B，受对齐影响，task_struct 从 7040 B 增至 7104 B。每千个任务按结构体大小合计增加 62.5 KiB，所有任务都会承担，包括不使用配对锁的任务。实际页分配和 slab 成本需另测。普通 rwlock_t 仍为 8 B，配对对象 64 B，共享池 512 B 加 8 B 位图。开关默认关闭，改变任务布局后需重编内核和所有模块。

## 复现

从 linux-5.10 根目录运行。构建程序会在临时副本应用补丁。仅在 QEMU 内运行故障注入。

```bash
lab=os-lock/research/multi-reader/unified
work=$(mktemp -d)
SPILL=1 JOBS=8 "$lab/build.sh" "$work/build"
"$lab/run.sh" "$work/build"
python3 "$lab/check.py" "$work/build" --spill
"$lab/layout.sh" "$work/build"
PI_ACCEL=tcg ./os-lock/run-pi-demo.sh --contest-mr "$work/build/kernel" --out "$work/regression"
```

- [边界测试](edge.diff) 用每任务一次的分配故障注入，分别验证 22 人单次失败、专属记录已占用、调用者自备记录和 64 人同时放行。检查实际优先级、任务的 MR 来源、登记人数、计数人数、取消恢复、再次提权及最后一个读者交接。负对照保留两名无法直接提权的计数读者。
- [链路测试](chain.diff) 先在八把无关锁上占满共享池。共享读者 R 用专属记录持有 A，用自备记录持有 B 并等待第三把配对锁。高优先级读者 H 经写者 WA 把优先级传给 R 和另一名读者 RA，再经 R 传到第三把锁的写者 X、rwsem 写者 Y、mutex 持有者 Z。另一个写者 WB 在 B 上贡献独立优先级。检查两种 WB 优先级与三种解除顺序。
- [检查器](../check.py) 核对每轮四组快照和六组链路，并检查采样启动的 101 个调度事件及栈。当前编译器将 pair_read 的专属记录分支编为尾跳转，WA 事件检查 actor 和 mr3_read_slow。R 先释放 A 时还要检查 paired_mr_release_guarded 和保留的 B 捐赠。不同工具链的内联和尾调用可能改变采样栈。

两批 QEMU TCG 实验均观察到单次失败 22/22、嵌套普通接口 20/22、嵌套自备记录 22/22、同时失败 64/64。每批 61 轮。故障注入只控制读记录分配，不能代表整机内存耗尽、无限嵌套或最坏时延保证。
