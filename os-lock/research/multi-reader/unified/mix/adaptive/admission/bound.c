// SPDX-License-Identifier: GPL-2.0-only
/* Hold the open gate to isolate the interval before a queued writer closes. */
#include <linux/module.h>
#include <linux/kthread.h>
#include <linux/sched/signal.h>
#include <linux/sched/task.h>
#include <linux/rwlock_pi.h>
#include <linux/completion.h>
#include <linux/delay.h>

#define PASSES 8
#define RACERS 16
#define ROUNDS 10

enum scenario { LIMIT, REVOKE, REALTIME, DRAIN, RACE, SCENARIOS };
enum role { WRITER, FIFO_WRITER, INTERRUPTIBLE, READER, REPEAT, HOLD, RACER };
static DEFINE_PAIRED_RWLOCK(lock);
static struct completion go, drop;
static atomic_t reads, live, errors, writes;
static struct actor {
	struct task_struct *task;
	struct completion done;
	enum role role;
	int rc;
} actors[RACERS + 1];

static int work(void *arg)
{
	struct actor *a = arg;
	int i;

	if (a->role >= READER) {
		if (a->role == RACER)
			wait_for_completion(&go);
		for (i = 0; i < (a->role == REPEAT ? PASSES + 1 : 1); i++) {
			read_lock(&lock);
			atomic_inc(&live);
			atomic_inc(&reads);
			if (a->role == HOLD)
				wait_for_completion(&drop);
			atomic_dec(&live);
			read_unlock(&lock);
		}
	} else {
		if (a->role == FIFO_WRITER)
			sched_set_fifo(current);
		if (a->role == INTERRUPTIBLE) {
			allow_signal(SIGKILL);
			a->rc = paired_mr_write_interruptible(&lock);
			flush_signals(current);
		} else {
			write_lock(&lock);
		}
		if (!a->rc) {
			if (atomic_read(&live))
				atomic_inc(&errors);
			atomic_inc(&writes);
			write_unlock(&lock);
		}
	}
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
	p = kthread_create(work, a, "admit-%d", id);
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

static int settled(void)
{
	int i, count = 0;

	for (i = 1; i <= RACERS; i++)
		if (completion_done(&actors[i].done) || queued(i))
			count++;
	return count;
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

static int trial(enum scenario mode, int round)
{
	int i, line = 0, during = -1;
	bool held = true;

	init_completion(&go);
	init_completion(&drop);
	atomic_set(&reads, 0);
	atomic_set(&writes, 0);
	atomic_set(&live, 0);
	atomic_set(&errors, 0);
	rt_mutex_lock(&lock.backend.gate);
	CHECK(spawn(0, mode == REALTIME ? FIFO_WRITER : WRITER));
	UNTIL(queued(0));
	CHECK(atomic_read(&lock.backend.writers) == (mode == REALTIME ? 1 : -PASSES));
	if (read_trylock(&lock)) {
		read_unlock(&lock);
		line = __LINE__;
		goto out;
	}
	if (mode == REVOKE) {
		CHECK(spawn(2, INTERRUPTIBLE));
		UNTIL(queued(2));
		CHECK(atomic_read(&lock.backend.writers) == 2);
		CHECK(!send_sig(SIGKILL, actors[2].task, 1));
		UNTIL(completion_done(&actors[2].done));
		CHECK(actors[2].rc == -EINTR);
		CHECK(atomic_read(&lock.backend.writers) == 1);
	}
	if (mode == DRAIN) {
		CHECK(spawn(1, HOLD));
		UNTIL(atomic_read(&reads) == 1);
		CHECK(atomic_read(&lock.backend.writers) == 1 - PASSES);
		rt_mutex_unlock(&lock.backend.gate);
		held = false;
		UNTIL(mr3_closed(&lock.backend) && READ_ONCE(lock.backend.pending) == 1);
		CHECK(!atomic_read(&writes) && !atomic_read(&lock.backend.writers));
	} else if (mode == RACE) {
		for (i = 1; i <= RACERS; i++)
			CHECK(spawn(i, RACER));
		complete_all(&go);
		UNTIL(settled() == RACERS);
		CHECK(atomic_read(&reads) <= PASSES);
	} else {
		CHECK(spawn(1, mode == LIMIT ? REPEAT : READER));
		UNTIL(queued(1));
		CHECK(atomic_read(&reads) == (mode == LIMIT ? PASSES : 0));
		CHECK(atomic_read(&lock.backend.writers) == 1);
	}
	during = atomic_read(&reads);
out:
	if (held)
		rt_mutex_unlock(&lock.backend.gate);
	complete_all(&go);
	complete_all(&drop);
	for (i = 0; i <= RACERS; i++) {
		struct actor *a = &actors[i];

		if (!a->task)
			continue;
		wait_for_completion(&a->done);
		kthread_stop(a->task);
		put_task_struct(a->task);
		a->task = NULL;
	}
	if (line || atomic_read(&writes) != 1 || atomic_read(&errors) ||
	    atomic_read(&live) || atomic_read(&lock.backend.writers) ||
	    lock.backend.pending || mr3_closed(&lock.backend) ||
	    atomic_read(&lock.untracked) ||
	    atomic_read(&reads) != (mode == LIMIT ? PASSES + 1 : mode == RACE ? RACERS : 1)) {
		pr_err("BOUND_FAIL mode=%d line=%d\n", mode, line);
		return -EINVAL;
	}
	pr_info("BOUND,%d,%d,%d\n", round, mode, during);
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
