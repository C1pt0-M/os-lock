// SPDX-License-Identifier: GPL-2.0-only
/* Exercise the six rwlock entry points, cache lifetime and allocation failure. */
#include <linux/module.h>
#include <linux/proc_fs.h>
#include <linux/seq_file.h>
#include <linux/slab.h>
#include <linux/kthread.h>
#include <linux/sched/signal.h>
#include <linux/sched/task.h>
#include <linux/completion.h>
#include <linux/delay.h>
#include <linux/rwlock_pi.h>
#include <linux/wait_bit.h>

#define NORMAL 12
#define SPARES 8
#define TRACKED (NORMAL + SPARES)
#define READERS (TRACKED + 2)
#define CANCEL READERS
#define LAST_WRITER (READERS + 1)
#define WORKERS (READERS + 2)
#define DEPTH 9

static DEFINE_PAIRED_RWLOCK(shared);
static struct rwlock_pi_pair nest[DEPTH];
static atomic_t live = ATOMIC_INIT(0);
static atomic_t errors = ATOMIC_INIT(0);
static unsigned int rounds = 1;
module_param(rounds, uint, 0444);

struct worker {
	struct task_struct *task;
	struct completion ready, drop, done;
	int rc;
};
static struct worker workers[WORKERS];

#define CHECK(c) do { if (!(c)) { \
	pr_err("EDGE_FAIL L%d %s\n", __LINE__, #c); return -EINVAL; \
} } while (0)
#define UNTIL(c) do { unsigned long end = jiffies + 4 * HZ; \
	while (!(c) && time_before(jiffies, end)) usleep_range(100, 300); \
	CHECK(c); } while (0)
#define WAIT(i, event) CHECK(wait_for_completion_timeout(&workers[i].event, 5 * HZ))
#define TASK(i) (workers[i].task)

static void verify_actor(bool ok)
{
	if (!ok)
		atomic_inc(&errors);
}

static int actor(void *arg)
{
	struct worker *t = arg;
	int i = t - workers;

	verify_actor(!current->paired_readers && !current->paired_fail_alloc &&
		     !current->paired_counted);
	if (i < READERS) {
		if (i >= NORMAL)
			current->paired_fail_alloc = true;
		read_lock(&shared.front);
		verify_actor(!current->paired_fail_alloc);
		verify_actor(current->paired_counted == (i >= TRACKED));
		if (i >= TRACKED) {
			/* A local count cannot justify underflow on another lock. */
			verify_actor(paired_mr_read_release(&nest[0]) == -EPERM);
			verify_actor(current->paired_counted == 1);
		}
		atomic_inc(&live);
		complete(&t->ready);
		wait_for_completion(&t->drop);
		atomic_dec(&live);
		read_unlock(&shared);
		verify_actor(!current->paired_counted);
		if (i >= NORMAL)
			verify_actor(!current->paired_readers);
	} else {
		sched_set_fifo(current);
		if (i == CANCEL)
			allow_signal(SIGKILL);
		complete(&t->ready);
		if (i == CANCEL)
			t->rc = paired_mr_write_interruptible(&shared);
		else
			write_lock(&shared);
		if (!t->rc) {
			verify_actor(!atomic_read(&live));
			write_unlock(&shared.front);
		}
		if (i == CANCEL)
			flush_signals(current);
	}
	verify_actor(current->prio == current->normal_prio && !current->mr_sources &&
		     !current->mr_notify && !current->pi_top_task && !current->pi_blocked_on);
	complete(&t->done);
	return 0;
}

static int start_worker(int i)
{
	struct worker *t = &workers[i];
	struct task_struct *p;

	p = kthread_create(actor, t, "edge-%d", i);
	CHECK(!IS_ERR(p));
	t->task = get_task_struct(p);
	kthread_bind(p, cpumask_local_spread(i, NUMA_NO_NODE));
	wake_up_process(p);
	WAIT(i, ready);
	return 0;
}

/* The task state alone is transient when a writer crosses from the
 * registered drain to the count. Check membership under the queue lock.
 */
static bool waiting(int id)
{
	wait_queue_head_t *q = __var_waitqueue(&shared.untracked);
	wait_queue_entry_t *entry;
	unsigned long flags;
	bool found = false;

	spin_lock_irqsave(&q->lock, flags);
	list_for_each_entry(entry, &q->head, entry) {
		if (entry->private == TASK(id)) {
			found = true;
			break;
		}
	}
	spin_unlock_irqrestore(&q->lock, flags);
	return found && mr3_closed(&shared.backend) &&
		!READ_ONCE(shared.backend.pending) && !READ_ONCE(TASK(id)->mr_notify) &&
		!completion_done(&workers[id].done);
}

static int mixed(void)
{
	int i;

	for (i = 0; i < READERS; i++)
		CHECK(!start_worker(i));
	CHECK(atomic_read(&shared.untracked) == 2 && atomic_read(&live) == READERS);
	/* This task holds no fallback read. Do not steal either count. */
	CHECK(paired_mr_read_release(&shared) == -EPERM);
	CHECK(atomic_read(&shared.untracked) == 2);
	CHECK(!start_worker(CANCEL));
	UNTIL(READ_ONCE(shared.backend.pending) == TRACKED && READ_ONCE(TASK(CANCEL)->mr_notify));
	for (i = 0; i < READERS; i++) {
		CHECK(READ_ONCE(TASK(i)->prio) == (i < TRACKED ? 49 : 120));
		CHECK(!!READ_ONCE(TASK(i)->mr_sources) == (i < TRACKED));
	}
	CHECK(!read_trylock(&shared));
	CHECK(paired_mr_write_release(&shared) == -EPERM);
	CHECK(paired_mr_read_release(&shared) == -EPERM);
	CHECK(atomic_read(&shared.untracked) == 2 && mr3_closed(&shared.backend));
	for (i = 0; i < TRACKED; i++) {
		complete(&workers[i].drop);
		WAIT(i, done);
	}
	UNTIL(waiting(CANCEL));
	CHECK(!send_sig(SIGKILL, TASK(CANCEL), 1));
	WAIT(CANCEL, done);
	CHECK(workers[CANCEL].rc == -EINTR && !mr3_closed(&shared.backend));
	CHECK(!write_trylock(&shared.front));
	CHECK(paired_mr_read_release(&shared) == -EPERM);
	CHECK(atomic_read(&shared.untracked) == 2);
	CHECK(read_trylock(&shared));
	read_unlock(&shared.front);
	CHECK(!start_worker(LAST_WRITER));
	UNTIL(waiting(LAST_WRITER));
	complete(&workers[TRACKED].drop);
	WAIT(TRACKED, done);
	CHECK(atomic_read(&shared.untracked) == 1 && !completion_done(&workers[LAST_WRITER].done));
	CHECK(!read_trylock(&shared.front));
	complete(&workers[TRACKED + 1].drop);
	WAIT(TRACKED + 1, done);
	WAIT(LAST_WRITER, done);
	CHECK(!atomic_read(&shared.untracked) && !atomic_read(&live));
	CHECK(!mr3_closed(&shared.backend) && !atomic_read(&shared.backend.writers));
	CHECK(write_trylock(&shared));
	write_unlock(&shared);
	return 0;
}

static int test_mixed(void)
{
	int i, ret;

	memset(workers, 0, sizeof(workers));
	for (i = 0; i < WORKERS; i++) {
		init_completion(&workers[i].ready);
		init_completion(&workers[i].drop);
		init_completion(&workers[i].done);
	}
	ret = mixed();
	for (i = 0; i < READERS; i++)
		complete_all(&workers[i].drop);
	for (i = 0; i < WORKERS; i++) {
		if (!TASK(i))
			continue;
		kthread_stop(TASK(i));
		put_task_struct(TASK(i));
	}
	CHECK(!atomic_read(&errors));
	return ret;
}

static int nested(void)
{
	int i, cpu = cpumask_first(cpu_online_mask);
	int last = cpumask_last(cpu_online_mask);
	struct paired_reader *cache;

	CHECK(!set_cpus_allowed_ptr(current, cpumask_of(cpu)));
	CHECK(raw_smp_processor_id() == cpu);
	for (i = 0; i < DEPTH; i++) {
		rwlock_init_paired(&nest[i]);
		if (i & 1)
			CHECK(read_trylock(&nest[i]));
		else
			read_lock(&nest[i].front);
		CHECK(!atomic_read(&nest[i].untracked));
	}
	current->paired_fail_alloc = true;
	CHECK(!read_trylock(&shared.front));
	CHECK(!current->paired_fail_alloc && !atomic_read(&shared.untracked));
	current->paired_fail_alloc = true;
	read_lock(&shared);
	CHECK(!current->paired_fail_alloc && !atomic_read(&shared.untracked));
	CHECK(!current->paired_counted);
	CHECK(!set_cpus_allowed_ptr(current, cpumask_of(last)));
	CHECK(raw_smp_processor_id() == last);
	/* Unlink a middle record first, then the borrowed head after migration. */
	CHECK(!paired_mr_read_release(&nest[4]));
	CHECK(paired_mr_read_release(&nest[4]) == -EPERM);
	read_unlock(&shared.front);
	CHECK(!atomic_read(&shared.untracked));
	for (i = 0; i < DEPTH; i++) {
		if (i == 4)
			continue;
		read_unlock(&nest[i]);
		CHECK(write_trylock(&nest[i].front));
		write_unlock(&nest[i]);
	}
	cache = current->paired_readers;
	CHECK(cache);
	current->paired_fail_alloc = true;
	CHECK(read_trylock(&shared));
	read_unlock(&shared);
	CHECK(current->paired_fail_alloc && cache == current->paired_readers);
	current->paired_fail_alloc = false;
	return 0;
}

/* Do not call void blocking acquisition with a corrupt front: there is
 * no safe error return for that API. The other paths can reject it.
 */
static int invalid_ops(void)
{
	struct rwlock_pi_pair *p = &nest[0];
	unsigned long cookie = p->front.paired.cookie;

	p->front.paired.cookie ^= 0x10UL;
	CHECK(!read_trylock(p) && !write_trylock(&p->front));
	CHECK(paired_mr_read_interruptible(p) == -EINVAL);
	CHECK(paired_mr_write_interruptible(p) == -EINVAL);
	CHECK(paired_mr_read_release(p) == -EINVAL);
	CHECK(paired_mr_write_release(p) == -EINVAL);
	p->front.paired.cookie = cookie;
	CHECK(paired_mr_read_release(p) == -EPERM);
	CHECK(paired_mr_write_release(p) == -EPERM);
	CHECK(!paired_mr_read_interruptible(p));
	CHECK(paired_mr_write_release(p) == -EPERM);
	CHECK(!paired_mr_read_release(p));
	CHECK(paired_mr_read_release(p) == -EPERM);
	CHECK(!paired_mr_write_interruptible(p));
	CHECK(paired_mr_read_release(p) == -EPERM);
	CHECK(!paired_mr_write_release(p));
	CHECK(paired_mr_write_release(p) == -EPERM);
	CHECK(!atomic_read(&p->untracked) && !current->paired_counted);
	return 0;
}

static int borrow_waiter(void *arg)
{
	struct worker *t = arg;

	allow_signal(SIGKILL);
	current->paired_fail_alloc = true;
	t->rc = paired_mr_read_interruptible(&shared);
	if (!t->rc)
		read_unlock(&shared);
	flush_signals(current);
	verify_actor(!current->paired_fail_alloc && !current->paired_readers &&
		     !current->paired_counted && !current->pi_blocked_on);
	return 0;
}

/* Force a borrowed record to wait at a closed gate, then cancel the
 * waiter. The immediately following mixed test must get all slots.
 */
static int cancel_borrow(void)
{
	struct worker waiter = { };
	struct task_struct *p;
	unsigned long end;
	bool queued;
	int ret;

	write_lock(&shared);
	p = kthread_create(borrow_waiter, &waiter, "edge-signal");
	if (IS_ERR(p)) {
		write_unlock(&shared);
		return PTR_ERR(p);
	}
	get_task_struct(p);
	wake_up_process(p);
	end = jiffies + 4 * HZ;
	do {
		queued = READ_ONCE(p->pi_blocked_on) &&
			 READ_ONCE(current->pi_top_task) == p;
		if (!queued)
			usleep_range(100, 300);
	} while (!queued && time_before(jiffies, end));
	ret = send_sig(SIGKILL, p, 1);
	if (!queued || ret)
		write_unlock(&shared);
	kthread_stop(p);
	put_task_struct(p);
	if (queued && !ret)
		write_unlock(&shared);
	CHECK(queued && !ret && waiter.rc == -EINTR);
	CHECK(!atomic_read(&shared.untracked) && !atomic_read(&errors));
	return 0;
}

/* Guest shell reads once, forks, then reads again after the child exits.
 * No pointer values or other tasks' state are exposed.
 */
static struct proc_dir_entry *cache_test;

static int cache_show(struct seq_file *m, void *v)
{
	struct paired_reader *before = current->paired_readers;

	read_lock(&shared);
	read_unlock(&shared);
	if (!current->paired_readers || (before && before != current->paired_readers))
		return -EIO;
	seq_printf(m, "%d %d %u %zu\n", task_pid_nr(current), task_ppid_nr(current),
		   !!before, ksize(current->paired_readers));
	return 0;
}

static int __init edge_start(void)
{
	cpumask_var_t saved;
	unsigned int i;
	int ret;

	if (!rounds || rounds > 100)
		return -EINVAL;
	if (!alloc_cpumask_var(&saved, GFP_KERNEL))
		return -ENOMEM;
	cpumask_copy(saved, current->cpus_ptr);
	for (i = 0; i < rounds; i++) {
		ret = nested();
		if (set_cpus_allowed_ptr(current, saved))
			ret = -EINVAL;
		if (ret)
			break;
		ret = invalid_ops();
		if (ret)
			break;
		ret = cancel_borrow();
		if (ret)
			break;
		ret = test_mixed();
		if (ret)
			break;
	}
	free_cpumask_var(saved);
	if (ret)
		return ret;
	cache_test = proc_create_single("pair_cache_test", 0400, NULL, cache_show);
	if (!cache_test)
		return -ENOMEM;
	pr_info("EDGE_PASS rounds=%u cpus=%u tracked=%d reserve=8 counted=2 depth=%d invalid=ok borrow_cancel=ok\n",
			rounds, num_online_cpus(), TRACKED, DEPTH);
	return ret;
}
static void __exit edge_end(void) { proc_remove(cache_test); }
module_init(edge_start);
module_exit(edge_end);
MODULE_LICENSE("GPL");
