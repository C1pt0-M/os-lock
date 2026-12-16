// SPDX-License-Identifier: GPL-2.0-only
/* Deterministic contention tests. Only sleepable, explicitly opted-in locks. */
#include <linux/completion.h>
#include <linux/delay.h>
#include <linux/kthread.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/rwlock_pi.h>
#include <linux/rwsem.h>
#include <linux/sched/signal.h>
#include <linux/sched/task.h>
#ifdef CONFIG_RWLOCK_PI_MULTI
#include <linux/rwlock_mr3.h>
#endif

#if defined(CONFIG_MUTEX_PI) && defined(CONFIG_RWSEM_PI) && defined(CONFIG_RWLOCK_PI)
enum backend { MUTEX_PI, SEM_PI, RW_PI, MULTI_PI };
enum { READERS = 4, REQUEST = READERS, LATE, NWORKERS };
static const char * const names[] = { "mutex", "rwsem", "rwlock_pi", "mr" };
static unsigned int rounds = 3;
module_param(rounds, uint, 0444);

struct worker {
	struct task_struct *task;
	struct completion acquired, release, done;
	bool write, interruptible;
	int prio, ret;
#ifdef CONFIG_RWLOCK_PI_MULTI
	struct mr3_guard guard;
#endif
};

static struct {
	enum backend kind;
	struct mutex m;
	struct rw_semaphore sem;
	rwlock_pi_t rw;
#ifdef CONFIG_RWLOCK_PI_MULTI
	struct rwlock_mr3 mr;
#endif
	struct worker workers[NWORKERS];
	atomic_t readers, writers, errors;
} s;

#define TASK(i) (s.workers[i].task)
#define PRIO(i) READ_ONCE(TASK(i)->prio)
#define BLOCKED(i) READ_ONCE(TASK(i)->pi_blocked_on)
#define HELD(i) completion_done(&s.workers[i].acquired)
#define CHECK(x) do { if (!(x)) { \
	pr_err("MATRIX_FAIL,%s,%d,%s\n", names[s.kind], __LINE__, #x); \
	return -EINVAL; } } while (0)
#define UNTIL(x) do { unsigned long end = jiffies + 5 * HZ; \
	while (!(x) && time_before(jiffies, end)) usleep_range(100, 300); \
	CHECK(x); } while (0)
#define WAIT(i, event) CHECK(wait_for_completion_timeout(&s.workers[i].event, 5 * HZ))
#define DROP(i) complete(&s.workers[i].release)

static int take(struct worker *w)
{
	switch (s.kind) {
	case MUTEX_PI:
		mutex_lock(&s.m);
		break;
	case SEM_PI:
		if (w->interruptible)
			return down_write_killable(&s.sem);
		if (w->write)
			down_write(&s.sem);
		else
			down_read(&s.sem);
		break;
	case RW_PI:
		if (w->write)
			pi_write_lock(&s.rw);
		else
			pi_read_lock(&s.rw);
		break;
#ifdef CONFIG_RWLOCK_PI_MULTI
	case MULTI_PI:
		if (w->interruptible)
			return mr3_write_lock_interruptible(&s.mr);
		if (w->write)
			mr3_write_lock(&s.mr);
		else
			mr3_read_lock(&s.mr, &w->guard);
		break;
#endif
	default:
		return -EINVAL;
	}
	return 0;
}

static void drop(struct worker *w)
{
	switch (s.kind) {
	case MUTEX_PI:
		mutex_unlock(&s.m);
		break;
	case SEM_PI:
		if (w->write)
			up_write(&s.sem);
		else
			up_read(&s.sem);
		break;
	case RW_PI:
		if (w->write)
			pi_write_unlock(&s.rw);
		else
			pi_read_unlock(&s.rw);
		break;
#ifdef CONFIG_RWLOCK_PI_MULTI
	case MULTI_PI:
		if (w->write)
			mr3_write_unlock(&s.mr);
		else
			mr3_read_unlock(&s.mr, &w->guard);
		break;
#endif
	default:
		BUG();
	}
}

static int worker_fn(void *arg)
{
	struct worker *w = arg;

	if (w->prio == 49)
		sched_set_fifo(current);
	if (w->prio == 98)
		sched_set_fifo_low(current);
	if (current->prio != w->prio)
		atomic_inc(&s.errors);
	if (w->interruptible)
		allow_signal(SIGKILL);
	w->ret = take(w);
	if (!w->ret) {
		if (w->write) {
			if (atomic_inc_return(&s.writers) != 1 || atomic_read(&s.readers))
				atomic_inc(&s.errors);
		} else {
			atomic_inc(&s.readers);
			if (atomic_read(&s.writers))
				atomic_inc(&s.errors);
		}
		complete(&w->acquired);
		wait_for_completion(&w->release);
		atomic_dec(w->write ? &s.writers : &s.readers);
		drop(w);
	}
	if (w->interruptible)
		flush_signals(current);
	if (current->prio != w->prio || current->pi_blocked_on || current->pi_top_task)
		atomic_inc(&s.errors);
#ifdef CONFIG_RWLOCK_PI_MULTI
	if (current->mr_sources || current->mr_notify)
		atomic_inc(&s.errors);
#endif
	complete(&w->done);
	return 0;
}

static int start(int i, bool write, int prio, bool interruptible)
{
	struct worker *w = &s.workers[i];
	struct task_struct *p;
	int cpu = cpumask_first(cpu_online_mask);

	w->write = write;
	w->prio = prio;
	w->interruptible = interruptible;
	p = kthread_create(worker_fn, w, "pi-matrix/%d", i);
	if (IS_ERR(p))
		return PTR_ERR(p);
	w->task = get_task_struct(p);
	/* Rotate over online CPUs, including non-contiguous CPU masks. */
	while (i-- > 0) {
		cpu = cpumask_next(cpu, cpu_online_mask);
		if (cpu >= nr_cpu_ids)
			cpu = cpumask_first(cpu_online_mask);
	}
	kthread_bind(p, cpu);
	wake_up_process(p);
	return 0;
}

enum scenario { WRITE_READ, WRITE_WRITE, LOWER, EQUAL, READ_READ,
		READ_WRITE, MANY_WRITE, LATE_READ, CANCEL, CASES };
static const char * const cases[] = {
	"write_read", "write_write", "lower_waiter", "equal_waiter",
	"read_read", "read_write", "many_write", "late_reader", "cancel_writer"
};

static bool draining(int n)
{
#ifdef CONFIG_RWLOCK_PI_MULTI
	if (s.kind == MULTI_PI)
		return mr3_closed(&s.mr) && READ_ONCE(s.mr.pending) == n &&
		       READ_ONCE(TASK(REQUEST)->mr_notify);
#endif
	return atomic_read(s.kind == SEM_PI ? &s.sem.pi.readers : &s.rw.readers) == n;
}

static bool reader_prios(int n, int donated)
{
	int i;

	for (i = 0; i < n; i++) {
		int expected = s.workers[i].prio;

		if (s.kind == MULTI_PI)
			expected = min(expected, donated);
		if (PRIO(i) != expected)
			return false;
	}
	return true;
}

static int exercise(enum scenario c, int *observed)
{
	bool owner_write = c < READ_READ;
	bool read = c == WRITE_READ || c == READ_READ;
	int first = c == LOWER || c == EQUAL ? 49 : 120;
	int request = c == LOWER ? 98 : c == LATE_READ ? 120 : 49;
	int n = c >= MANY_WRITE ? READERS : 1;
	int i;

	for (i = 0; i < n; i++) {
		CHECK(!start(i, owner_write, i == 1 ? 98 : first, false));
		WAIT(i, acquired);
	}
	CHECK(!start(REQUEST, !read, request, c == CANCEL));
	if (owner_write) {
		UNTIL(BLOCKED(REQUEST) && READ_ONCE(TASK(0)->pi_top_task) == TASK(REQUEST)
		      && PRIO(0) == min(first, request));
	} else if (read) {
		WAIT(REQUEST, acquired);
		CHECK(atomic_read(&s.readers) == 2 && PRIO(0) == first);
	} else {
		UNTIL(draining(n) && reader_prios(n, request));
		if (c == LATE_READ) {
			CHECK(!start(LATE, false, 49, false));
			UNTIL(BLOCKED(LATE) && PRIO(REQUEST) == 49 &&
			      draining(n) && reader_prios(n, 49));
			CHECK(!HELD(LATE));
		}
	}
	*observed = PRIO(0);
	if (!read || owner_write)
		CHECK(!HELD(REQUEST));
	if (c == CANCEL) {
		CHECK(!send_sig(SIGKILL, TASK(REQUEST), 1));
		WAIT(REQUEST, done);
		CHECK(s.workers[REQUEST].ret == -EINTR && !HELD(REQUEST));
		CHECK(reader_prios(n, 120));
		/* Cancellation must reopen admission while all old readers remain. */
		CHECK(!start(LATE, false, 120, false));
		WAIT(LATE, acquired);
		DROP(LATE);
		WAIT(LATE, done);
	}
	for (i = n - 1; i >= 0; i--) {
		if (!read && !owner_write)
			CHECK(!HELD(REQUEST));
		DROP(i);
		WAIT(i, done);
	}
	if (c != CANCEL) {
		if (!read || owner_write)
			WAIT(REQUEST, acquired);
		if (c == LATE_READ)
			CHECK(!HELD(LATE));
		DROP(REQUEST);
		WAIT(REQUEST, done);
		if (c == LATE_READ) {
			WAIT(LATE, acquired);
			DROP(LATE);
			WAIT(LATE, done);
		}
	}
	return 0;
}

static int trial(enum scenario c, unsigned int round)
{
	int i, ret, prio = -1;

	memset(s.workers, 0, sizeof(s.workers));
	for (i = 0; i < NWORKERS; i++) {
		init_completion(&s.workers[i].acquired);
		init_completion(&s.workers[i].release);
		init_completion(&s.workers[i].done);
	}
	ret = exercise(c, &prio);
	for (i = 0; i < NWORKERS; i++)
		complete_all(&s.workers[i].release);
	for (i = 0; i < NWORKERS; i++) {
		if (TASK(i)) {
			kthread_stop(TASK(i));
			put_task_struct(TASK(i));
		}
	}
	if (ret)
		return ret;
	CHECK(!atomic_read(&s.readers) && !atomic_read(&s.writers) && !atomic_read(&s.errors));
	pr_info("PI_CASE,%s,%s,%u,owner=%d,PASS\n", names[s.kind], cases[c], round, prio);
	return 0;
}

static int __init matrix_init(void)
{
	unsigned int r;
	int c, ret, count = 0;

	if (!rounds || rounds > 100)
		return -EINVAL;
	mutex_init_pi(&s.m);
	init_rwsem_pi(&s.sem);
	rwlock_init_pi(&s.rw);
#ifdef CONFIG_RWLOCK_PI_MULTI
	mr3_init(&s.mr);
#endif
	for (r = 1; r <= rounds; r++) {
		for (s.kind = MUTEX_PI; s.kind <= MULTI_PI; s.kind++) {
			if (s.kind == MULTI_PI && !IS_ENABLED(CONFIG_RWLOCK_PI_MULTI))
				continue;
			for (c = 0; c < CASES; c++) {
				if (s.kind == MUTEX_PI && (c == WRITE_READ || c >= READ_READ))
					continue;
				if (s.kind == RW_PI && c == CANCEL)
					continue;
				ret = trial(c, r);
				if (ret)
					return ret;
				count++;
			}
		}
	}
	pr_info("PI_MATRIX_PASS,rounds=%u,cases=%d,mr=%d\n",
		rounds, count, IS_ENABLED(CONFIG_RWLOCK_PI_MULTI));
	return 0;
}
static void __exit matrix_exit(void) { }
module_init(matrix_init);
module_exit(matrix_exit);
#else
#error "pi_matrix needs MUTEX_PI, RWSEM_PI and RWLOCK_PI"
#endif
MODULE_LICENSE("GPL");
