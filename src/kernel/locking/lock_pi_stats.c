// SPDX-License-Identifier: GPL-2.0
/*
 * Lightweight runtime observability counters for opt-in PI locks and
 * rwsem scheduler boost, exposed via /proc/lock_pi_stats.
 */
#include <linux/atomic.h>
#include <linux/cpumask.h>
#include <linux/init.h>
#include <linux/lock_pi_stats.h>
#include <linux/percpu.h>
#include <linux/proc_fs.h>
#include <linux/seq_file.h>
#include <linux/uaccess.h>

struct lock_pi_cpu_stats {
	unsigned long cnt[LOCK_PI_STAT_NR];
};

static DEFINE_PER_CPU(struct lock_pi_cpu_stats, lock_pi_cpu_stats);
static atomic_t lock_pi_max_chain_depth = ATOMIC_INIT(0);

static const char * const lock_pi_stat_names[LOCK_PI_STAT_NR] = {
	[LOCK_PI_STAT_BOOST]			= "pi_boost",
	[LOCK_PI_STAT_DEBOOST]			= "pi_deboost",
	[LOCK_PI_STAT_CHAIN_WALK]		= "pi_chain_walk",
	[LOCK_PI_STAT_CANCEL]			= "pi_waiter_cancel",
	[LOCK_PI_STAT_RW_DRAIN]			= "rwbase_pi_drain_sleep",
	[LOCK_PI_STAT_BOOST_C_ENQUEUE]		= "boost_c_lazy_enqueue",
	[LOCK_PI_STAT_BOOST_C_REWEIGHT_UP]	= "boost_c_reweight_up",
	[LOCK_PI_STAT_BOOST_C_REWEIGHT_DOWN]	= "boost_c_reweight_down",
	[LOCK_PI_STAT_BOOST_C_SLOT_FULL]	= "boost_c_slot_full",
};

void lock_pi_stats_inc(enum lock_pi_stat_id id)
{
	if ((unsigned int)id < LOCK_PI_STAT_NR)
		this_cpu_inc(lock_pi_cpu_stats.cnt[id]);
}

void lock_pi_stats_record_chain_depth(unsigned int depth)
{
	int cur = atomic_read(&lock_pi_max_chain_depth);

	while ((int)depth > cur) {
		if (atomic_try_cmpxchg(&lock_pi_max_chain_depth, &cur, (int)depth))
			break;
	}
}

static int lock_pi_stats_show(struct seq_file *m, void *v)
{
	int i, cpu;

	seq_puts(m, "# pi_*: all RT-Mutex users, including PI futexes (write 0 to reset)\n"
		    "# rwbase_pi_*: opt-in rwsem/rwlock; boost_c_*: rwsem scheduler boost\n");
	for (i = 0; i < LOCK_PI_STAT_NR; i++) {
		u64 sum = 0;

		for_each_possible_cpu(cpu)
			sum += READ_ONCE(per_cpu(lock_pi_cpu_stats.cnt[i], cpu));
		seq_printf(m, "%-24s %llu\n", lock_pi_stat_names[i], sum);
	}
	seq_printf(m, "%-24s %d\n", "pi_max_chain_depth",
		   atomic_read(&lock_pi_max_chain_depth));
	return 0;
}

static int lock_pi_stats_open(struct inode *inode, struct file *file)
{
	return single_open(file, lock_pi_stats_show, NULL);
}

static ssize_t lock_pi_stats_write(struct file *file, const char __user *ubuf,
				   size_t count, loff_t *ppos)
{
	char buf[8];
	size_t len = min(count, sizeof(buf) - 1);
	int cpu, i;

	if (copy_from_user(buf, ubuf, len))
		return -EFAULT;
	buf[len] = '\0';
	if (buf[0] != '0')
		return -EINVAL;

	for_each_possible_cpu(cpu) {
		struct lock_pi_cpu_stats *s = per_cpu_ptr(&lock_pi_cpu_stats, cpu);

		for (i = 0; i < LOCK_PI_STAT_NR; i++)
			WRITE_ONCE(s->cnt[i], 0);
	}
	atomic_set(&lock_pi_max_chain_depth, 0);
	return count;
}

static const struct proc_ops lock_pi_stats_proc_ops = {
	.proc_open	= lock_pi_stats_open,
	.proc_read	= seq_read,
	.proc_write	= lock_pi_stats_write,
	.proc_lseek	= seq_lseek,
	.proc_release	= single_release,
};

static int __init lock_pi_stats_init(void)
{
	if (!proc_create("lock_pi_stats", 0644, NULL, &lock_pi_stats_proc_ops))
		pr_warn("lock_pi_stats: failed to create /proc/lock_pi_stats\n");
	return 0;
}
late_initcall(lock_pi_stats_init);
