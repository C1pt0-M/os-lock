// SPDX-License-Identifier: GPL-2.0-only
/* Reader/writer benchmark. All counters are private until join. */
#include <linux/module.h>
#include <linux/rwlock_pi.h>
#include <linux/kthread.h>
#include <linux/sched/task.h>
#include <linux/sched/cputime.h>
#include <linux/completion.h>
#include <linux/sort.h>
#include <linux/ktime.h>
#include <linux/slab.h>
#include <linux/mm.h>

#define N 8
#define OPS 5000
#define LIMIT 262144
#define WINDOW (400 * NSEC_PER_MSEC)
enum { SINGLE, DIRECT, PAIR, PATHS };
static const char * const names[] = { "single", "mr", "pair" };
static int order;
module_param(order, int, 0444);
static rwlock_pi_t single;
static struct rwlock_mr3 direct;
static DEFINE_PAIRED_RWLOCK(pair);
static struct completion start;
static unsigned int path, readers;
static u64 epoch, generation, inverse;
static atomic_t current_r, current_w;
static bool timed;

#ifdef DIAG
extern void mr3_experiment(unsigned int rb, unsigned int db, u64 *stats);
#endif

struct worker {
	struct task_struct *task;
	struct completion ready, done;
	u64 finish, cpu, switches, preempts;
	u64 *wait;
	unsigned int ops, bad;
} ____cacheline_aligned;
static struct worker workers[N];

static void take(bool write, struct mr3_guard *g)
{
	if (path == SINGLE) {
		if (write)
			pi_write_lock(&single);
		else
			pi_read_lock(&single);
	} else if (path == DIRECT) {
		if (write)
			mr3_write_lock(&direct);
		else
			mr3_read_lock(&direct, g);
	} else if (write) {
		write_lock(&pair);
	} else {
		read_lock(&pair);
	}
}

static void drop(bool write, struct mr3_guard *g)
{
	if (path == SINGLE) {
		if (write)
			pi_write_unlock(&single);
		else
			pi_read_unlock(&single);
	} else if (path == DIRECT) {
		if (write)
			mr3_write_unlock(&direct);
		else
			mr3_read_unlock(&direct, g);
	} else if (write) {
		write_unlock(&pair);
	} else {
		read_unlock(&pair);
	}
}

static int work(void *arg)
{
	struct worker *w = arg;
	struct mr3_guard g;
	bool write = w - workers >= readers;
	u64 u0, k0, u1, k1;
	unsigned long nv, ni;

	complete(&w->ready);
	wait_for_completion(&start);
	nv = current->nvcsw;
	ni = current->nivcsw;
	task_cputime_adjusted(current, &u0, &k0);
	while (timed ? ktime_get_ns() - epoch < WINDOW : w->ops < OPS) {
		u64 t, held;

		if (w->ops >= LIMIT) {
			w->bad++;
			break;
		}
		t = ktime_get_ns();
		take(write, &g);
		w->wait[w->ops] = ktime_get_ns() - t;
		if (write) {
			if (atomic_inc_return(&current_w) != 1 || atomic_read(&current_r))
				w->bad++;
		} else {
			atomic_inc(&current_r);
			if (atomic_read(&current_w))
				w->bad++;
		}
		if (inverse != ~generation)
			w->bad++;
		if (write)
			inverse = ~++generation;
		held = ktime_get_ns();
		while (ktime_get_ns() - held < 2500)
			cpu_relax();
		if (write)
			atomic_dec(&current_w);
		else
			atomic_dec(&current_r);
		drop(write, &g);
		w->ops++;
		cond_resched();
	}
	w->finish = ktime_get_ns() - epoch;
	w->switches = current->nvcsw - nv;
	w->preempts = current->nivcsw - ni;
	task_cputime_adjusted(current, &u1, &k1);
	w->cpu = u1 - u0 + k1 - k0;
	if (current->mr_sources || current->mr_notify || current->paired_counted ||
	    current->pi_blocked_on || current->prio != current->normal_prio)
		w->bad++;
	complete(&w->done);
	return 0;
}

static int compare(const void *a, const void *b)
{
	u64 x = *(const u64 *)a, y = *(const u64 *)b;

	return (x > y) - (x < y);
}

static int trial(const char *key, unsigned int rb, unsigned int db)
{
	int n, i, bad = 0;
	u64 writes = 0;
#ifdef DIAG
	u64 counters[9] = { };

	mr3_experiment(rb, db, counters);
	memset(counters, 0, sizeof(counters));
#endif
	generation = 0;
	inverse = ~0ULL;
	init_completion(&start);
	for (n = 0; n < N; n++) {
		struct worker *w = &workers[n];

		w->ops = w->bad = 0;
		init_completion(&w->ready);
		init_completion(&w->done);
		w->task = kthread_create(work, w, "mix-%d", n);
		if (IS_ERR(w->task))
			break;
		get_task_struct(w->task);
		kthread_bind(w->task, n % num_online_cpus());
		wake_up_process(w->task);
		wait_for_completion(&w->ready);
	}
	epoch = ktime_get_ns();
	complete_all(&start);
	for (i = 0; i < n; i++)
		wait_for_completion(&workers[i].done);
	for (i = 0; i < n; i++) {
		struct worker *w = &workers[i];

		kthread_stop(w->task);
		put_task_struct(w->task);
		bad += w->bad + !w->ops;
		if (i >= readers)
			writes += w->ops;
	}
	if (bad || n != N || generation != writes || inverse != ~generation ||
	    atomic_read(&current_r) || atomic_read(&current_w) ||
	    pair.backend.pending || direct.pending || atomic_read(&pair.untracked))
		return -EINVAL;
#ifdef DIAG
	mr3_experiment(256, 0, counters);
	pr_info("PROBE,%s,%u,%u,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu\n",
		key, rb, db, counters[0], counters[1], counters[2], counters[3],
		counters[4], counters[5], counters[6], counters[7], counters[8]);
#endif
	for (i = 0; i < N; i++) {
		struct worker *w = &workers[i];
		unsigned int count = w->ops;

		sort(w->wait, count, sizeof(u64), compare, NULL);
		pr_info("MIX,%s,%u,%u,%d,%u,%llu,%llu,%llu,%llu,%llu,%llu,%llu\n",
			key, readers, timed, i, count, w->finish, w->cpu, w->switches,
			w->preempts, w->wait[(count - 1) / 2],
			w->wait[count - 1 - count / 100], w->wait[count - 1]);
	}
	return 0;
}

static int __init mix_init(void)
{
	int i, ret = -ENOMEM;

	if (order < 0 || order >= PATHS || num_online_cpus() != 4)
		return -EINVAL;
	for (i = 0; i < N; ++i) {
		workers[i].wait = kvcalloc(LIMIT, sizeof(u64), GFP_KERNEL);
		if (!workers[i].wait)
			goto out;
	}
	rwlock_init_pi(&single);
	mr3_init(&direct);
	readers = 7;
	for (i = 0; i < PATHS; i++) {
		path = (order + i) % PATHS;
		timed = false;
		ret = trial(names[path], 256, 0);
		if (ret)
			goto out;
		timed = true;
		ret = trial(names[path], 256, 0);
		if (ret)
			goto out;
	}
#ifdef DIAG
	{
		static const struct {
			const char *key;
			unsigned int rb, db;
		} tests[] = {
			{ "queue", 0, 0 }, { "short", 16, 0 },
			{ "long", 1024, 0 }, { "dr16", 256, 16 },
			{ "dr64", 256, 64 }, { "dr256", 256, 256 },
		};

		path = PAIR;
		timed = false;
		for (i = 0; i < ARRAY_SIZE(tests); ++i) {
			int j = (i + 2 * order) % ARRAY_SIZE(tests);

			ret = trial(tests[j].key, tests[j].rb, tests[j].db);
			if (ret)
				goto out;
		}
	}
#endif
	pr_info("MIX_PASS order=%d\n", order);
out:
	for (i = 0; i < N; ++i)
		kvfree(workers[i].wait);
	return ret;
}
static void __exit mix_exit(void) { }
module_init(mix_init);
module_exit(mix_exit);
MODULE_LICENSE("GPL");
