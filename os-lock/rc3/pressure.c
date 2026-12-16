// SPDX-License-Identifier: GPL-2.0-only
/* Run only in an isolated RC3 fault-injection guest. */
#include <linux/completion.h>
#include <linux/debug_locks.h>
#include <linux/delay.h>
#include <linux/kthread.h>
#include <linux/module.h>
#include <linux/rwlock_pi.h>
#include <linux/sched/signal.h>
#include <linux/sched/task.h>

#define POOL 8
#define PEERS 16
#define ROUNDS 32
static struct rwlock_pi_pair reserve[POOL], extra;
static DEFINE_PAIRED_RWLOCK(first);
static DEFINE_PAIRED_RWLOCK(second);
static DEFINE_PAIRED_RWLOCK(target);
static DEFINE_RT_MUTEX(downstream);
static atomic_t errors;

enum role { SLOT1, SLOT2, EXPLICIT, LOAN, DEEP, CHAIN, WRITER };

struct worker {
	struct task_struct *task;
	enum role role;
	struct completion ready, drop, done;
	int ret;
};

static struct worker peers[PEERS + 1], waiter, writer;

static bool clean(void)
{
	return !current->paired_fail_alloc && !current->paired_readers &&
	       !current->paired_spill[0].owner && !current->paired_spill[1].owner &&
	       !current->paired_deep && !current->mr_notify && !current->mr_sources &&
	       !current->pi_blocked_on && current->prio == current->normal_prio;
}

static void forced_read(struct rwlock_pi_pair *p)
{
	current->paired_fail_alloc = true;
	read_lock(p);
	if (current->paired_fail_alloc)
		atomic_inc(&errors);
}

static int work(void *data)
{
	struct worker *w = data;
	struct mr3_guard guard = {};
	enum role role = w->role;
	bool deep = role == DEEP || role == CHAIN;

	allow_signal(SIGKILL);
	if (role == WRITER || role == DEEP)
		sched_set_fifo(current);
	if (role == WRITER) {
		w->ret = paired_mr_write_interruptible(&target);
		if (!w->ret)
			write_unlock(&target);
		goto done;
	}
	if (role == SLOT2 || deep)
		forced_read(&first);
	if (deep)
		forced_read(&second);
	if (role == EXPLICIT) {
		w->ret = paired_mr_read_guarded(&target, &guard);
	} else if (role == SLOT1 || role == SLOT2) {
		forced_read(&target);
		w->ret = 0;
	} else {
		current->paired_fail_alloc = true;
		w->ret = paired_mr_read_interruptible(&target);
	}
	if (!w->ret) {
		if ((role == SLOT1 && current->paired_spill[0].owner != current) ||
		    (role == SLOT2 && current->paired_spill[1].owner != current) ||
		    (deep && current->paired_deep != 1) ||
		    (role == LOAN && !current->paired_readers) ||
		    (role == EXPLICIT &&
		     (paired_mr_read_guarded(&target, &guard) != -EBUSY ||
		      paired_mr_release_guarded(&second, &guard) != -EPERM)))
			atomic_inc(&errors);
		complete(&w->ready);
		if (role == CHAIN) {
			rt_mutex_lock(&downstream);
			rt_mutex_unlock(&downstream);
		}
		wait_for_completion(&w->drop);
		if (role == EXPLICIT) {
			if (paired_mr_release_guarded(&target, &guard) || guard.owner)
				atomic_inc(&errors);
		} else {
			read_unlock(&target);
		}
	}
	if (role == SLOT2 || deep)
		read_unlock(&first);
	if (deep)
		read_unlock(&second);
done:
	flush_signals(current);
	if (!clean())
		atomic_inc(&errors);
	complete_all(&w->done);
	return 0;
}

static bool start(struct worker *w, enum role role, int cpu)
{
	struct task_struct *p;

	init_completion(&w->ready);
	init_completion(&w->drop);
	init_completion(&w->done);
	w->role = role;
	p = kthread_create(work, w, "pressure-%d", role);
	if (IS_ERR(p))
		return false;
	w->task = get_task_struct(p);
	kthread_bind(p, cpu % num_online_cpus());
	wake_up_process(p);
	return true;
}

static void join(struct worker *w)
{
	if (!w->task)
		return;
	complete_all(&w->drop);
	wait_for_completion(&w->done);
	kthread_stop(w->task);
	put_task_struct(w->task);
	w->task = NULL;
}

static bool cancel(struct worker *w)
{
	if (send_sig(SIGKILL, w->task, 1) ||
	    !wait_for_completion_timeout(&w->done, 5 * HZ))
		return false;
	join(w);
	return w->ret == -EINTR;
}

static bool blocked(struct task_struct *p)
{
	unsigned long flags;
	bool queued;

	raw_spin_lock_irqsave(&p->pi_lock, flags);
	queued = !!p->pi_blocked_on;
	raw_spin_unlock_irqrestore(&p->pi_lock, flags);
	return queued;
}

static bool donated(struct task_struct *p, bool on)
{
	return READ_ONCE(p->prio) == (on ? 49 : 120) &&
	       !!READ_ONCE(p->mr_sources) == on;
}

static bool all_readers(bool on)
{
	int i;

	if (READ_ONCE(target.backend.pending) != (on ? PEERS + 2 : 0) ||
	    !donated(current, on))
		return false;
	for (i = 0; i <= PEERS; i++)
		if (!donated(peers[i].task, on))
			return false;
	return true;
}

#define CHECK(test) do { if (!(test)) { line = __LINE__; goto out; } } while (0)
#define UNTIL(test) do {                                \
	unsigned long end = jiffies + 5 * HZ;           \
	while (!(test) && time_before(jiffies, end))    \
		usleep_range(100, 300);                 \
	CHECK(test);                                    \
} while (0)

static int trial(int round)
{
	int i, held = 0, line = 0;
	bool writing = false, reading = false, fourth = false;
	bool one = false, two = false, downstream_held = false;

	CHECK(clean());
	while (held < POOL)
		forced_read(&reserve[held++]);
	CHECK(!current->paired_spill[0].owner);
	current->paired_fail_alloc = true;
	if (read_trylock(&target)) {
		read_unlock(&target);
		CHECK(false);
	}
	CHECK(!current->paired_fail_alloc);

	/* Interrupt a reader after reserving the per-lock guard. */
	write_lock(&target);
	writing = true;
	CHECK(start(&waiter, DEEP, 1));
	UNTIL(blocked(waiter.task) && rt_mutex_is_locked(&target.spill_lock));
	CHECK(cancel(&waiter));
	CHECK(!rt_mutex_is_locked(&target.spill_lock) && !target.spill_guard.owner);
	write_unlock(&target);
	writing = false;

	forced_read(&first);
	one = true;
	forced_read(&second);
	two = true;
	CHECK(current->paired_spill[0].owner == current &&
	      current->paired_spill[1].owner == current);
	forced_read(&target);
	reading = true;
	forced_read(&extra);
	fourth = true;
	CHECK(current->paired_deep == 2 && target.spill_guard.owner == current &&
	      extra.spill_guard.owner == current);

	/* A second deep reader waits for this guard and donates via rt_mutex. */
	CHECK(start(&waiter, DEEP, 1));
	UNTIL(blocked(waiter.task) && READ_ONCE(current->prio) == 49);
	CHECK(cancel(&waiter));
	CHECK(current->prio == 120 && !current->mr_sources);
	read_unlock(&extra);
	fourth = false;
	CHECK(current->paired_deep == 1);

	/* Hand the reserve to a blocked reader, then propagate a writer's
	 * donation through that reader to a different PI mutex owner.
	 */
	rt_mutex_lock(&downstream);
	downstream_held = true;
	CHECK(start(&waiter, CHAIN, 1));
	UNTIL(blocked(waiter.task));
	read_unlock(&target);
	reading = false;
	CHECK(wait_for_completion_timeout(&waiter.ready, 5 * HZ));
	UNTIL(blocked(waiter.task));
	CHECK(paired_mr_read_release(&target) == -EPERM);
	CHECK(start(&writer, WRITER, 2));
	UNTIL(READ_ONCE(target.backend.pending) == 1 &&
	      donated(waiter.task, true) && READ_ONCE(current->prio) == 49);
	if (!round)
		pr_info("RC3_CHAIN reader=%d downstream=%d\n",
			waiter.task->prio, current->prio);
	CHECK(cancel(&writer));
	UNTIL(donated(waiter.task, false) && READ_ONCE(current->prio) == 120);
	rt_mutex_unlock(&downstream);
	downstream_held = false;
	join(&waiter);
	CHECK(!rt_mutex_is_locked(&target.spill_lock));
	/* Queue ordinary blocking readers with task-private guards behind
	 * the gate, including peers eligible for batched handoff.
	 */
	write_lock(&target);
	writing = true;
	for (i = 0; i < PEERS; i++)
		CHECK(start(&peers[i], i % 3, i));
	for (i = 0; i < PEERS; i++)
		UNTIL(blocked(peers[i].task));
	write_unlock(&target);
	writing = false;
	for (i = 0; i < PEERS; i++)
		CHECK(wait_for_completion_timeout(&peers[i].ready, 5 * HZ));

	forced_read(&target);
	reading = true;
	CHECK(current->paired_deep == 1);
	read_unlock(&first);
	one = false;
	CHECK(paired_mr_read_release(&first) == -EPERM);
	/* Recycle one shared record, mixing all four storage paths. */
	read_unlock(&reserve[--held]);
	CHECK(start(&peers[PEERS], LOAN, 1));
	CHECK(wait_for_completion_timeout(&peers[PEERS].ready, 5 * HZ));
	CHECK(all_readers(false) && !atomic_read(&errors));
	CHECK(start(&writer, WRITER, 2));
	UNTIL(all_readers(true));
	if (!round)
		pr_info("RC3_DONATE pending=%u deep=%d loan=%d slot1=%d slot2=%d guarded=%d\n",
			target.backend.pending, current->prio, peers[PEERS].task->prio,
			peers[0].task->prio, peers[1].task->prio, peers[2].task->prio);
	CHECK(cancel(&writer));
	CHECK(all_readers(false) && !mr3_closed(&target.backend));
	if (write_trylock(&target)) {
		write_unlock(&target);
		CHECK(false);
	}

	CHECK(start(&writer, WRITER, 3));
	UNTIL(all_readers(true));
	for (i = 0; i <= PEERS; i++) {
		if (num_online_cpus() > 1)
			CHECK(!set_cpus_allowed_ptr(peers[i].task,
				cpumask_of((i + 1) % num_online_cpus())));
		join(&peers[i]);
		CHECK(!completion_done(&writer.done));
	}
	CHECK(target.backend.pending == 1 && donated(current, true));
	read_unlock(&target);
	reading = false;
	CHECK(wait_for_completion_timeout(&writer.done, 5 * HZ) && !writer.ret);
	join(&writer);
	CHECK(donated(current, false) && !current->paired_deep);
	CHECK(write_trylock(&target));
	write_unlock(&target);
out:
	if (downstream_held)
		rt_mutex_unlock(&downstream);
	if (writing)
		write_unlock(&target);
	if (fourth)
		read_unlock(&extra);
	if (reading)
		read_unlock(&target);
	if (two)
		read_unlock(&second);
	if (one)
		read_unlock(&first);
	while (held)
		read_unlock(&reserve[--held]);
	for (i = 0; i <= PEERS; i++)
		join(&peers[i]);
	join(&waiter);
	join(&writer);
	if (line || atomic_read(&errors) || !clean() || !READ_ONCE(debug_locks) ||
	    target.spill_guard.owner || rt_mutex_is_locked(&target.spill_lock) ||
	    atomic_read(&target.backend.writers) || target.backend.pending ||
	    atomic_long_read(&target.backend.admission) ||
	    rt_mutex_is_locked(&target.backend.gate)) {
		pr_err("PRESSURE_FAIL round=%d line=%d errors=%d\n",
		       round, line, atomic_read(&errors));
		return -EINVAL;
	}
	pr_info("PRESSURE,%d,PASS\n", round);
	return 0;
}

static int __init pressure_init(void)
{
	int i;

	pr_info("RC3_TEST cpus=%u pair=%zu task=%zu\n", num_online_cpus(),
		sizeof(target), sizeof(*current));
	rwlock_init_paired(&extra);
	for (i = 0; i < POOL; i++)
		rwlock_init_paired(&reserve[i]);
	for (i = 0; i < ROUNDS; i++)
		if (trial(i))
			return -EINVAL;
	return 0;
}

static void __exit pressure_exit(void) {}

module_init(pressure_init);
module_exit(pressure_exit);
MODULE_LICENSE("GPL");
