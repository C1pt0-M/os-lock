// SPDX-License-Identifier: GPL-2.0-only
/* Compare four sleeping readers under the same runnable FIFO interference. */
#include <linux/module.h>
#include <linux/rwlock_pi.h>
#include <linux/kthread.h>
#include <linux/sched/task.h>
#include <linux/completion.h>
#include <linux/ktime.h>

enum { READERS = 4, MEDIUM = READERS, WRITER, TOTAL };
enum path { SINGLE, EXPLICIT, PAIR, FRONT, PATHS };
static const char * const name[] = { "single", "mr", "pair", "front" };
static unsigned int rounds = 12;
module_param(rounds, uint, 0444);

struct actor {
	struct task_struct *task;
	struct completion ready, done;
	int before, running, after;
};
static struct actor peer[TOTAL];
static struct completion go;
static rwlock_pi_t single;
static struct rwlock_mr3 mr;
static DEFINE_PAIRED_RWLOCK(pair);
static enum path path;
static bool interfere;
static u64 requested, acquired, medium_end;
static atomic_t live, violations;

static void busy(u64 ns)
{
	u64 start = ktime_get_ns();

	while (ktime_get_ns() - start < ns)
		cpu_relax();
}

/* Exercise ordinary rwlock_t pointer dispatch across a function boundary. */
static noinline void generic_take(rwlock_t *l, bool write)
{
	if (write)
		write_lock(l);
	else
		read_lock(l);
}

static noinline void generic_drop(rwlock_t *l, bool write)
{
	if (write)
		write_unlock(l);
	else
		read_unlock(l);
}

static void take(bool write, struct mr3_guard *g)
{
	switch (path) {
	case SINGLE:
		if (write)
			pi_write_lock(&single);
		else
			pi_read_lock(&single);
		break;
	case EXPLICIT:
		if (write)
			mr3_write_lock(&mr);
		else
			mr3_read_lock(&mr, g);
		break;
	case PAIR:
		if (write)
			write_lock(&pair);
		else
			read_lock(&pair);
		break;
	case FRONT:
		generic_take(&pair.front, write);
		break;
	default:
		break;
	}
}

static void drop(bool write, struct mr3_guard *g)
{
	switch (path) {
	case SINGLE:
		if (write)
			pi_write_unlock(&single);
		else
			pi_read_unlock(&single);
		break;
	case EXPLICIT:
		if (write)
			mr3_write_unlock(&mr);
		else
			mr3_read_unlock(&mr, g);
		break;
	case PAIR:
		if (write)
			write_unlock(&pair);
		else
			read_unlock(&pair);
		break;
	case FRONT:
		generic_drop(&pair.front, write);
		break;
	default:
		break;
	}
}

static int run_peer(void *arg)
{
	struct actor *p = arg;
	struct mr3_guard g = { };
	int id = p - peer;

	if (id == WRITER) {
		sched_set_fifo(current);
		complete(&p->ready);
		requested = ktime_get_ns();
		take(true, &g);
		acquired = ktime_get_ns();
		if (atomic_read(&live) || current->prio != 49)
			atomic_inc(&violations);
		drop(true, &g);
	} else if (id == MEDIUM) {
		sched_set_fifo_low(current);
		complete(&p->ready);
		wait_for_completion(&go);
		if (current->prio != 98)
			atomic_inc(&violations);
		if (interfere)
			busy(12000000);
		medium_end = ktime_get_ns();
	} else {
		p->before = current->prio;
		take(false, &g);
		atomic_inc(&live);
		complete(&p->ready);
		wait_for_completion(&go);
		p->running = current->prio;
		busy(250000);
		atomic_dec(&live);
		drop(false, &g);
		p->after = current->prio;
		if (p->before != 120 || p->after != 120 ||
		    p->running != (path == SINGLE ? 120 : 49) ||
		    current->mr_sources || current->paired_counted)
			atomic_inc(&violations);
	}
	if (current->mr_notify || current->pi_blocked_on || current->pi_top_task)
		atomic_inc(&violations);
	complete(&p->done);
	return 0;
}

static int trial(unsigned int round)
{
	struct rwlock_mr3 *backend = path == EXPLICIT ? &mr : &pair.backend;
	int n = 0, i, boosted = 0, ret = 0;
	u64 released;

	atomic_set(&live, 0);
	atomic_set(&violations, 0);
	init_completion(&go);
	requested = acquired = medium_end = 0;
	for (i = 0; i < TOTAL; ++i) {
		struct actor *p = &peer[i];

		init_completion(&p->ready);
		init_completion(&p->done);
		p->task = kthread_create(run_peer, p, "eval-%d", i);
		if (IS_ERR(p->task)) {
			ret = PTR_ERR(p->task);
			break;
		}
		get_task_struct(p->task);
		kthread_bind(p->task, 0);
		n++;
		wake_up_process(p->task);
		if (!wait_for_completion_timeout(&p->ready, 2 * HZ)) {
			ret = -ETIMEDOUT;
			break;
		}
	}
	/* All peers and this controller share CPU 0. The FIFO writer
	 * must have blocked on drain for this normal task to run again.
	 */
	if (!ret) {
		if (atomic_read(&live) != READERS || completion_done(&peer[WRITER].done))
			ret = -EINVAL;
		if (path == SINGLE) {
			if (atomic_read(&single.readers) != READERS)
				ret = -EINVAL;
		} else if (!mr3_closed(backend) || READ_ONCE(backend->pending) != READERS ||
			   !READ_ONCE(peer[WRITER].task->mr_notify)) {
			ret = -EINVAL;
		}
		for (i = 0; i < READERS; ++i) {
			struct task_struct *t = peer[i].task;

			if (READ_ONCE(t->prio) == 49 && READ_ONCE(t->mr_sources))
				boosted++;
		}
		if (boosted != (path == SINGLE ? 0 : READERS))
			ret = -EINVAL;
	}
	/* Publish all five runnable peers before allowing preemption. */
	preempt_disable();
	released = ktime_get_ns();
	complete_all(&go);
	preempt_enable();
	for (i = 0; i < n; ++i) {
		wait_for_completion(&peer[i].done);
		kthread_stop(peer[i].task);
		put_task_struct(peer[i].task);
	}
	if (ret || atomic_read(&violations) || atomic_read(&live) ||
	    !requested || requested > released || acquired <= released ||
	    medium_end <= released || (interfere && ((medium_end < acquired) != (path == SINGLE))))
		return ret ? ret : -EINVAL;
	pr_info("FOUR,%u,%s,%d,%d,%llu,%llu,%d\n", round, name[path], interfere,
		boosted, acquired - requested, acquired - released, medium_end < acquired);
	return 0;
}

static int __init four_init(void)
{
	cpumask_var_t saved;
	int r, j, m, ret;

	if (!rounds || rounds > 100 || !cpu_online(0))
		return -EINVAL;
	if (!alloc_cpumask_var(&saved, GFP_KERNEL))
		return -ENOMEM;
	cpumask_copy(saved, current->cpus_ptr);
	ret = set_cpus_allowed_ptr(current, cpumask_of(0));
	if (ret)
		goto out;
	rwlock_init_pi(&single);
	mr3_init(&mr);
	for (r = 0; r < rounds; r++) {
		for (j = 0; j < PATHS; j++) {
			path = (r + j) % PATHS;
			for (m = 0; m < 2; m++) {
				interfere = (r + m) & 1;
				ret = trial(r);
				if (ret)
					goto restore;
			}
		}
	}
	pr_info("FOUR_PASS rounds=%u\n", rounds);
restore:
	if (set_cpus_allowed_ptr(current, saved))
		ret = -EINVAL;
out:
	free_cpumask_var(saved);
	return ret;
}
static void __exit four_exit(void) { }
module_init(four_init);
module_exit(four_exit);
MODULE_LICENSE("GPL");
