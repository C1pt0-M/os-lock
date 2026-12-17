// SPDX-License-Identifier: GPL-2.0-only
/* Exercise one live lock across load changes without a barrier at transitions. */
#include <linux/module.h>
#include <linux/completion.h>
#include <linux/delay.h>
#include <linux/kthread.h>
#include <linux/ktime.h>
#include <linux/rwlock_pi.h>
#include <linux/sched/task.h>

#define WORKERS 8
#define ROUNDS 4
#define INTERVAL_NS (100 * NSEC_PER_MSEC)

static const unsigned int readers[] = { 7, 6, 4, 2, 4, 7 };
#define PHASES (ROUNDS * ARRAY_SIZE(readers))

static DEFINE_PAIRED_RWLOCK(gate);
static DECLARE_COMPLETION(start);
static atomic_t active_r, active_w;
static u64 epoch, value, inverse = ~0ULL;

struct worker {
	struct task_struct *task;
	struct completion ready, done;
	unsigned int count[PHASES];
	bool bad;
};

static struct worker workers[WORKERS];

static bool is_writer(unsigned int id, unsigned int phase)
{
	/* Rotate roles so every worker switches between read and write. */
	return (id + phase) % WORKERS >= readers[phase % ARRAY_SIZE(readers)];
}

static int run(void *arg)
{
	struct worker *w = arg;
	unsigned int id = w - workers;

	complete(&w->ready);
	wait_for_completion(&start);
	for (;;) {
		u64 phase = div_u64(ktime_get_ns() - epoch, INTERVAL_NS);
		bool write;

		if (phase >= PHASES)
			break;
		write = is_writer(id, phase);
		if (write) {
			write_lock(&gate);
			if (atomic_inc_return(&active_w) != 1 || atomic_read(&active_r))
				w->bad = true;
		} else {
			read_lock(&gate);
			atomic_inc(&active_r);
			if (atomic_read(&active_w))
				w->bad = true;
		}
		if (inverse != ~value)
			w->bad = true;
		udelay(2);
		if (write) {
			inverse = ~++value;
			atomic_dec(&active_w);
			write_unlock(&gate);
		} else {
			atomic_dec(&active_r);
			read_unlock(&gate);
		}
		w->count[phase]++;
		cond_resched();
	}
	/*
	 * One idle reader may be cached. A release without an active
	 * read must fail, including on the reserve and spill paths.
	 */
	if (paired_mr_read_release(&gate) != -EPERM ||
	    current->pi_blocked_on || current->mr_sources || current->mr_notify ||
	    current->paired_deep || current->paired_spill[0].owner ||
	    current->paired_spill[1].owner || current->prio != current->normal_prio)
		w->bad = true;
	complete(&w->done);
	return 0;
}

static int __init phases_init(void)
{
	unsigned int n, i, p;
	u64 writes = 0;
	bool bad = false;

	for (n = 0; n < WORKERS; n++) {
		struct worker *w = &workers[n];

		init_completion(&w->ready);
		init_completion(&w->done);
		w->task = kthread_create(run, w, "mr-phase-%u", n);
		if (IS_ERR(w->task))
			break;
		get_task_struct(w->task);
		kthread_bind(w->task, n % num_online_cpus());
		wake_up_process(w->task);
		wait_for_completion(&w->ready);
	}
	epoch = ktime_get_ns();
	complete_all(&start);
	for (i = 0; i < n; i++) {
		wait_for_completion(&workers[i].done);
		kthread_stop(workers[i].task);
		put_task_struct(workers[i].task);
		if (workers[i].bad) {
			pr_err("RC8_BAD_STATE worker=%u\n", i);
			bad = true;
		}
	}
	if (n != WORKERS)
		return -ENOMEM;
	for (p = 0; p < PHASES; p++) {
		unsigned int r = 0, w = 0;

		for (i = 0; i < n; i++) {
			unsigned int count = workers[i].count[p];

			if (!count) {
				pr_err("RC8_MISSED worker=%u phase=%u\n", i, p);
				bad = true;
			}
			if (is_writer(i, p))
				w += count;
			else
				r += count;
		}
		writes += w;
		pr_info("RC8_PHASE,%u,%u,%u,%u\n", p, readers[p % ARRAY_SIZE(readers)], r, w);
	}
	if (bad || value != writes || inverse != ~value ||
	    atomic_read(&active_r) || atomic_read(&active_w) ||
	    gate.backend.pending || atomic_read(&gate.backend.writers) ||
	    mr3_closed(&gate.backend) || rt_mutex_is_locked(&gate.backend.gate) ||
	    rt_mutex_is_locked(&gate.spill_lock) || gate.spill_guard.owner) {
		pr_err("RC8_FAILED bad=%d value=%llu writes=%llu r=%d w=%d pending=%u writers=%d closed=%d gate=%d spill=%d guard=%d\n",
		       bad, value, writes, atomic_read(&active_r), atomic_read(&active_w),
		       gate.backend.pending, atomic_read(&gate.backend.writers),
		       mr3_closed(&gate.backend), rt_mutex_is_locked(&gate.backend.gate),
		       rt_mutex_is_locked(&gate.spill_lock), !!gate.spill_guard.owner);
		return -EIO;
	}
	pr_info("RC8_PHASE_PASS cpus=%u\n", num_online_cpus());
	return 0;
}

static void __exit phases_exit(void) { }
module_init(phases_init);
module_exit(phases_exit);
MODULE_LICENSE("GPL");
