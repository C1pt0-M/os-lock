// SPDX-License-Identifier: GPL-2.0-only
/* Stage real waiters behind a closed gate. Count grants only after teardown. */
#include <linux/module.h>
#include <linux/kthread.h>
#include <linux/sched/signal.h>
#include <linux/sched/task.h>
#include <linux/rwlock_pi.h>
#include <linux/completion.h>
#include <linux/delay.h>

#define ROUNDS 10

extern void mr3_batch_stats(unsigned int limit, u64 *values);
enum scenario { CAP, BARRIER, DONATE, OVERTAKE, CANCEL, SCENARIOS };
enum role { READER, WRITER, FIFO_WRITER, KILL_WRITER, KILL_READER };
static DEFINE_PAIRED_RWLOCK(lock);
static struct completion drop;
static atomic_t reads, live, errors, writes;
static struct actor {
	struct task_struct *task;
	struct completion done;
	enum role role;
	int rc;
} actors[10];

static int work(void *arg)
{
	struct actor *a = arg;

	if (a->role == FIFO_WRITER || a->role == KILL_WRITER)
		sched_set_fifo(current);
	if (a->role == KILL_READER || a->role == KILL_WRITER)
		allow_signal(SIGKILL);
	if (a->role == READER || a->role == KILL_READER) {
		if (a->role == READER)
			read_lock(&lock);
		else
			a->rc = paired_mr_read_interruptible(&lock);
		if (!a->rc) {
			atomic_inc(&live);
			atomic_inc(&reads);
			wait_for_completion(&drop);
			atomic_dec(&live);
			read_unlock(&lock);
		}
	} else {
		if (a->role == KILL_WRITER)
			a->rc = paired_mr_write_interruptible(&lock);
		else
			write_lock(&lock);
		if (!a->rc) {
			if (atomic_read(&live) ||
			    atomic_read(&reads) != (a->role == WRITER ? 3 : 0))
				atomic_inc(&errors);
			atomic_inc(&writes);
			write_unlock(&lock);
		}
	}
	flush_signals(current);
	if (current->prio != current->normal_prio || current->pi_blocked_on ||
	    current->paired_counted || current->mr_sources || current->mr_notify)
		atomic_inc(&errors);
	complete(&a->done);
	return 0;
}

static bool spawn(int id, enum role role)
{
	struct actor *a = &actors[id];
	struct task_struct *p;

	a->role = role;
	a->rc = 0;
	init_completion(&a->done);
	p = kthread_create(work, a, "batch-%d", id);
	if (IS_ERR(p))
		return false;
	a->task = get_task_struct(p);
	kthread_bind(p, id % num_online_cpus());
	wake_up_process(p);
	return true;
}

static bool queued(int id)
{
	struct task_struct *p = actors[id].task;
	unsigned long flags;
	bool blocked;

	raw_spin_lock_irqsave(&p->pi_lock, flags);
	blocked = !!p->pi_blocked_on;
	raw_spin_unlock_irqrestore(&p->pi_lock, flags);
	return blocked;
}

#define CHECK(test) do {				\
	if (!(test)) {					\
		line = __LINE__;			\
		goto out;				\
	}						\
} while (0)
#define UNTIL(test) do {				\
	unsigned long end = jiffies + 3 * HZ;		\
							\
	while (!(test) && time_before(jiffies, end))	\
		usleep_range(100, 300);			\
	CHECK(test);					\
} while (0)

static bool priority(int prio)
{
	int i;

	for (i = 0; i < 8; i++) {
		struct task_struct *p = actors[i].task;

		if (READ_ONCE(p->prio) != prio || queued(i) ||
		    !!READ_ONCE(p->mr_sources) != (prio == 49))
			return false;
	}
	return true;
}

static int trial(enum scenario mode, int round)
{
	int i, line = 0, nr = mode == CAP ? 10 : mode == DONATE ? 8 : 7;
	int readers = nr - (mode != CAP && mode != DONATE);
	int writers = mode == BARRIER || mode == OVERTAKE;
	bool held = true;
	u64 v[14] = { };

	init_completion(&drop);
	atomic_set(&reads, 0);
	atomic_set(&writes, 0);
	atomic_set(&live, 0);
	atomic_set(&errors, 0);
	write_lock(&lock);
	for (i = 0; i < nr; i++) {
		enum role role = READER;

		if (mode == BARRIER && i == 3)
			role = WRITER;
		if (mode == OVERTAKE && i == 6)
			role = FIFO_WRITER;
		if (mode == CANCEL && i == 3)
			role = KILL_READER;
		CHECK(spawn(i, role));
		UNTIL(queued(i));
	}
	if (mode == OVERTAKE)
		UNTIL(READ_ONCE(current->prio) == 49);
	if (mode == CANCEL) {
		CHECK(!send_sig(SIGKILL, actors[3].task, 1));
		UNTIL(completion_done(&actors[3].done));
		CHECK(actors[3].rc == -EINTR);
	}
	write_unlock(&lock);
	held = false;
	if (mode == BARRIER) {
		UNTIL(mr3_closed(&lock.backend) && READ_ONCE(lock.backend.pending) == 3 &&
		      atomic_read(&reads) == 3);
		CHECK(!atomic_read(&writes));
		for (i = 4; i < 7; i++)
			CHECK(queued(i));
	} else {
		UNTIL(atomic_read(&reads) == readers);
	}
	if (mode == DONATE) {
		CHECK(spawn(8, KILL_WRITER));
		UNTIL(READ_ONCE(lock.backend.pending) == 8 && priority(49));
		CHECK(!send_sig(SIGKILL, actors[8].task, 1));
		UNTIL(completion_done(&actors[8].done));
		CHECK(actors[8].rc == -EINTR && priority(120));
		CHECK(!mr3_closed(&lock.backend) && !lock.backend.pending);
	}
out:
	if (held)
		write_unlock(&lock);
	complete_all(&drop);
	for (i = 0; i < ARRAY_SIZE(actors); i++) {
		struct actor *a = &actors[i];

		if (!a->task)
			continue;
		wait_for_completion(&a->done);
		kthread_stop(a->task);
		put_task_struct(a->task);
		a->task = NULL;
	}
	mr3_batch_stats(7, v);
	if (line || atomic_read(&writes) != writers || atomic_read(&errors) ||
	    atomic_read(&reads) != readers || atomic_read(&live) ||
	    atomic_read(&lock.backend.writers) || atomic_read(&lock.untracked) ||
	    lock.backend.pending || mr3_closed(&lock.backend) ||
	    current->prio != current->normal_prio || v[0] || v[1] + v[2] != readers ||
	    (mode == CAP && (v[13] != 1 || v[7] != 1)) ||
	    (mode == DONATE && v[13] != 1) ||
	    (mode == BARRIER && v[8] != 2) ||
	    ((mode == OVERTAKE || mode == CANCEL) && v[11] != 1)) {
		pr_err("BOUND_FAIL mode=%d line=%d r=%d w=%d err=%d gate=%llu peer=%llu\n",
		       mode, line, atomic_read(&reads), atomic_read(&writes),
		       atomic_read(&errors), v[1], v[2]);
		return -EINVAL;
	}
	pr_info("BOUND,%d,%d,%llu,%llu\n", round, mode, v[1], v[2]);
	return 0;
}

static int __init bound_init(void)
{
	int i, j;

	for (i = 0; i < ROUNDS; i++)
		for (j = 0; j < SCENARIOS; j++)
			if (trial(j, i))
				return -EINVAL;
	pr_info("BOUND_PASS cpus=%u\n", num_online_cpus());
	return 0;
}

static void __exit bound_exit(void) {}
module_init(bound_init);
module_exit(bound_exit);
MODULE_LICENSE("GPL");
