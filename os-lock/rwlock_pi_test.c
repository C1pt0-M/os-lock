// SPDX-License-Identifier: GPL-2.0-only
#include <linux/module.h>
#include <linux/rwlock_pi.h>
#include <linux/rwsem.h>
#include <linux/mutex.h>
#include <linux/kthread.h>
#include <linux/completion.h>
#include <linux/delay.h>
#include <linux/ktime.h>
#include <linux/sched.h>
#include <linux/sched/cputime.h>
#include <linux/sched/signal.h>
#include <linux/sched/task.h>
#include <linux/fs.h>
#include <linux/mm_types.h>
#include <linux/hrtimer.h>
#include <linux/interrupt.h>
#include <linux/random.h>
#include <linux/slab.h>
#include <net/sock.h>

static int suite, kind = 1, negative, startup_fault;
static int startup_nr;
static unsigned int reliability_secs = 3, reliability_seed = 0x510274;
module_param(suite, int, 0444);
module_param(kind, int, 0444);
module_param(negative, int, 0444);
module_param(startup_fault, int, 0444);
module_param(reliability_secs, uint, 0444);
module_param(reliability_seed, uint, 0444);
static DEFINE_RWLOCK_PI(static_lock);
static struct {
	rwlock_pi_t lock;
} member = { .lock = __RWLOCK_PI_UNLOCKED(member.lock) };
struct test_lock {
	rwlock_t native;
	rwlock_pi_t pi;
};
static void init_lock(struct test_lock *l)
{
	rwlock_init(&l->native);
	rwlock_init_pi(&l->pi);
}
static void take(struct test_lock *l, bool write)
{
	if (kind) {
		if (write)
			pi_write_lock(&l->pi);
		else
			pi_read_lock(&l->pi);
	} else {
		if (write)
			write_lock(&l->native);
		else
			read_lock(&l->native);
	}
}
static void drop(struct test_lock *l, bool write)
{
	if (kind) {
		if (write)
			pi_write_unlock(&l->pi);
		else
			pi_read_unlock(&l->pi);
	} else {
		if (write)
			write_unlock(&l->native);
		else
			read_unlock(&l->native);
	}
}
static int attempt(struct test_lock *l, bool write)
{
	return kind ? (write ? pi_write_trylock(&l->pi) :
			       pi_read_trylock(&l->pi)) :
		      (write ? write_trylock(&l->native) :
			       read_trylock(&l->native));
}
static void busy(u64 ns)
{
	u64 start = ktime_get_ns();
	while (ktime_get_ns() - start < ns)
		cpu_relax();
}
static int check(const char *name, bool ok)
{
	pr_info("RLP_CASE,%s,%s\n", name, ok ? "PASS" : "FAIL");
	return ok ? 0 : -EINVAL;
}

static int inject_startup_fault(bool *skip_ready)
{
	if (!startup_fault)
		return 0;
	startup_nr++;
	if (startup_nr == startup_fault) {
		pr_info("RLP_STARTUP_FAULT,create,%d\n", startup_nr);
		return -ENOMEM;
	}
	*skip_ready = -startup_nr == startup_fault;
	if (*skip_ready)
		pr_info("RLP_STARTUP_FAULT,ready,%d\n", startup_nr);
	return 0;
}

struct worker {
	struct test_lock *lock;
	struct task_struct *task;
	struct completion ready, start, done, release;
	int cpu, priority, at_lock, after;
	bool write, probe, medium, high, hold, skip_ready, cancelled;
	int read_try, write_try;
	u64 wake_ns, request, acquired, finished, cpu_ns;
};
static int worker_fn(void *arg)
{
	struct worker *w = arg;
	u64 u0, k0, u1, k1;
	if (w->medium)
		sched_set_fifo_low(current);
	if (w->high)
		sched_set_fifo(current);
	w->priority = READ_ONCE(current->prio);
	if (!w->skip_ready)
		complete(&w->ready);
	wait_for_completion(&w->start);
	if (READ_ONCE(w->cancelled))
		return 0;
	task_cputime_adjusted(current, &u0, &k0);
	w->request = ktime_get_ns();
	if (w->probe) {
		w->read_try = attempt(w->lock, false);
		if (w->read_try)
			drop(w->lock, false);
		w->write_try = attempt(w->lock, true);
		if (w->write_try)
			drop(w->lock, true);
	} else if (w->medium)
		busy(12000000);
	else if (w->lock) {
		take(w->lock, w->write);
		w->acquired = ktime_get_ns();
		w->at_lock = READ_ONCE(current->prio);
		if (w->hold) {
			complete(&w->done);
			wait_for_completion(&w->release);
		}
		drop(w->lock, w->write);
		w->after = READ_ONCE(current->prio);
	}
	w->finished = ktime_get_ns();
	task_cputime_adjusted(current, &u1, &k1);
	w->cpu_ns = u1 - u0 + k1 - k0;
	complete(&w->done);
	return 0;
}
static void stop(struct worker *w)
{
	if (!w->task)
		return;
	WRITE_ONCE(w->cancelled, true);
	complete(&w->start);
	complete(&w->release);
	kthread_stop(w->task);
	put_task_struct(w->task);
	w->task = NULL;
}

static int spawn(struct worker *w, int cpu)
{
	struct task_struct *task;
	int ret = inject_startup_fault(&w->skip_ready);

	if (ret)
		return ret;
	init_completion(&w->ready);
	init_completion(&w->start);
	init_completion(&w->done);
	init_completion(&w->release);
	w->cpu = cpu;
	task = kthread_create(worker_fn, w, "rwlock_peer");
	if (IS_ERR(task))
		return PTR_ERR(task);
	w->task = task;
	get_task_struct(task);
	kthread_bind(task, cpu);
	wake_up_process(task);
	if (wait_for_completion_timeout(&w->ready, 2 * HZ))
		return 0;
	stop(w);
	return -ETIMEDOUT;
}
#ifdef CONFIG_RWLOCK_PI
static bool wait_blocked_state(struct task_struct *task, long state)
{
	unsigned long until = jiffies + 2 * HZ;
	do {
		/*
		 * A waiter can be preempted after setting its state
		 * but before propagating PI.
		 */
		bool blocked = smp_load_acquire(&task->state) == state;

		/* As in try_to_wake_up(), check on_rq before on_cpu. */
		blocked = blocked && !smp_load_acquire(&task->on_rq);
#ifdef CONFIG_SMP
		/* Pair with the peer's release of on_cpu at switch-out. */
		blocked = blocked && !smp_load_acquire(&task->on_cpu);
#endif
		if (blocked)
			return true;
		usleep_range(100, 200);
	} while (time_before(jiffies, until));
	return false;
}

static bool wait_blocked(struct task_struct *task)
{
	return wait_blocked_state(task, TASK_UNINTERRUPTIBLE);
}

#endif
static int functional(void)
{
	struct test_lock l;
	struct worker p = { .probe = true, .lock = &l };
	int ret, base = preempt_count(), other = cpumask_first(cpu_online_mask);
	bool ok;
	pi_read_lock(&static_lock);
	pi_read_unlock(&static_lock);
	pi_write_lock(&member.lock);
	pi_write_unlock(&member.lock);
	init_lock(&l);
	ret = check("initializers", preempt_count() == base);
	if (ret)
		return ret;
	ret = spawn(&p, other);
	if (ret)
		return ret;
	take(&l, false);
	complete(&p.start);
	/* Native holder cannot sleep: the remote probe must run elsewhere. */
	if (IS_ENABLED(CONFIG_RWLOCK_PI) && kind) {
		wait_for_completion(&p.done);
	} else {
		drop(&l, false);
		wait_for_completion(&p.done);
		take(&l, false);
	}
	drop(&l, false);
	stop(&p);
	ok = p.read_try &&
	     (IS_ENABLED(CONFIG_RWLOCK_PI) && kind ? !p.write_try : true);
	ret = check("read_try_and_writer_rollback", ok);
	if (ret)
		return ret;
	ok = attempt(&l, true);
	if (ok)
		drop(&l, true);
	ret = check("write_try_reuse", ok);
	if (ret)
		return ret;
#ifdef CONFIG_RWLOCK_PI
	if (kind) {
		struct worker r = { .lock = &l, .hold = true };
		int first = task_cpu(current),
		    target = num_online_cpus() > 1 ?
				     cpumask_next(first, cpu_online_mask) :
				     first;
		ret = spawn(&r, target);
		if (ret)
			return ret;
		take(&l, false);
		complete(&r.start);
		ok = wait_for_completion_timeout(&r.done, 2 * HZ) &&
		     atomic_read(&l.pi.readers) == (-2147483647 - 1) + 2;
		drop(&l, false);
		stop(&r);
		ret = check("parallel_readers", ok);
		if (ret)
			return ret;
		memset(&p, 0, sizeof(p));
		p.probe = true;
		p.lock = &l;
		ret = spawn(&p, target);
		if (ret)
			return ret;
		pi_write_lock(&l.pi);
		complete(&p.start);
		wait_for_completion(&p.done);
		ok = !p.read_try && !p.write_try;
		pi_write_unlock(&l.pi);
		stop(&p);
		ret = check("write_excludes_try", ok);
		if (ret)
			return ret;
		if (num_online_cpus() > 1) {
			cpumask_var_t saved;
			if (!alloc_cpumask_var(&saved, GFP_KERNEL))
				return -ENOMEM;
			cpumask_copy(saved, current->cpus_ptr);
			set_cpus_allowed_ptr(current, cpu_online_mask);
			pi_read_lock(&l.pi);
			first = task_cpu(current);
			target = cpumask_any_but(cpu_online_mask, first);
			set_cpus_allowed_ptr(current, cpumask_of(target));
			ok = task_cpu(current) == target && target != first &&
			     !in_atomic();
			pi_read_unlock(&l.pi);
			set_cpus_allowed_ptr(current, cpu_online_mask);
			pi_write_lock(&l.pi);
			first = task_cpu(current);
			target = cpumask_any_but(cpu_online_mask, first);
			set_cpus_allowed_ptr(current, cpumask_of(target));
			ok &= task_cpu(current) == target && !in_atomic();
			pi_write_unlock(&l.pi);
			set_cpus_allowed_ptr(current, saved);
			free_cpumask_var(saved);
			ret = check("migration_while_read_and_write_held", ok);
			if (ret)
				return ret;
		}
	}
#endif
	return check("context_balanced",
		     preempt_count() == base && !irqs_disabled());
}

struct load_shared {
	struct test_lock lock;
	struct completion start;
	atomic_t readers, writers;
	u64 start_ns, duration_ns, generation, inverse;
	bool verify_payload, mixed_try, long_readers, migrate;
	int nr;
};
struct load_worker {
	struct load_shared *s;
	struct task_struct *task;
	struct completion done;
	int id, cpu, peak, bad, migrations;
	u64 ops, maxwait, cpu_ns, try_ok, try_fail, drains;
};
static int load_fn(void *arg)
{
	struct load_worker *w = arg;
	struct load_shared *s = w->s;
	bool write = w->id >= s->nr;
	struct rnd_state rng;
	u64 u0, k0, u1, k1;

	if (s->mixed_try)
		prandom_seed_state(&rng, ((u64)reliability_seed << 32) | w->id);
	wait_for_completion(&s->start);
	task_cputime_adjusted(current, &u0, &k0);
	while (s->duration_ns ?
		       ktime_get_ns() - s->start_ns < s->duration_ns :
		       w->ops < 25000) {
		u64 requested;

		/* Leave chances to claim an idle Gate as well as contended ones. */
		if (s->mixed_try)
			usleep_range(25, 75);
		requested = ktime_get_ns();
		if (s->mixed_try && (prandom_u32_state(&rng) & 3)) {
			if (!attempt(&s->lock, write)) {
				w->try_fail++;
				cond_resched();
				continue;
			}
			w->try_ok++;
		} else {
			take(&s->lock, write);
		}
		w->maxwait = max(w->maxwait, ktime_get_ns() - requested);
		if (write) {
			if (atomic_inc_return(&s->writers) != 1 ||
			    atomic_read(&s->readers))
				w->bad++;
		} else {
			w->peak = max(w->peak, atomic_inc_return(&s->readers));
			if (atomic_read(&s->writers))
				w->bad++;
		}
		if (s->verify_payload) {
			if (s->inverse != ~s->generation)
				w->bad++;
			if (write)
				s->inverse = ~++s->generation;
		}
		if (s->migrate && !(w->ops & 255)) {
			int prev = task_cpu(current);
			int next = cpumask_any_but(cpu_online_mask, prev);

			if (!set_cpus_allowed_ptr(current, cpumask_of(next)) &&
			    task_cpu(current) == next)
				w->migrations++;
			else
				w->bad++;
		}
		if (s->long_readers && !write) {
			usleep_range(500, 1000);
#ifdef CONFIG_RWLOCK_PI
			if (atomic_read(&s->lock.pi.readers) > 0)
				w->drains++;
#endif
		} else {
			busy(2500);
		}
		if (write)
			atomic_dec(&s->writers);
		else
			atomic_dec(&s->readers);
		drop(&s->lock, write);
		w->ops++;
		cond_resched();
	}
	task_cputime_adjusted(current, &u1, &k1);
	w->cpu_ns = u1 - u0 + k1 - k0;
	complete(&w->done);
	return 0;
}
static int start_load_worker(struct load_shared *s, struct load_worker *w,
			     int id, int cpu)
{
	w->s = s;
	w->id = id;
	w->cpu = cpu;
	init_completion(&w->done);
	w->task = kthread_create(load_fn, w, "rlp_load/%d", id);
	if (IS_ERR(w->task))
		return PTR_ERR(w->task);
	get_task_struct(w->task);
	if (!s->migrate)
		kthread_bind(w->task, cpu);
	wake_up_process(w->task);
	return 0;
}

static int pressure_or_load(bool pressure)
{
	const int mixes[] = { 8, 7, 4, 0 };
	int mix;
	for (mix = 0; mix < (pressure ? 1 : 4); mix++) {
		struct load_shared s = {
			.duration_ns = pressure ? 20ULL * NSEC_PER_SEC : 0,
			.nr = pressure ? 4 : mixes[mix],
		};
		struct load_worker w[8] = {};
		int i, cpu = 0, n, bad = 0, peak = 0;
		u64 elapsed, total = 0, cpu_total = 0;
		init_lock(&s.lock);
		init_completion(&s.start);
		for (i = 0; i < 8; i++) {
			if (start_load_worker(&s, &w[i], i, cpu))
				break;
			cpu = cpumask_next(cpu, cpu_online_mask);
			if (cpu >= nr_cpu_ids)
				cpu = 0;
		}
		n = i;
		s.start_ns = ktime_get_ns();
		complete_all(&s.start);
		for (i = 0; i < n; i++)
			wait_for_completion(&w[i].done);
		elapsed = ktime_get_ns() - s.start_ns;
		for (i = 0; i < n; i++) {
			kthread_stop(w[i].task);
			put_task_struct(w[i].task);
			total += w[i].ops;
			cpu_total += w[i].cpu_ns;
			bad += w[i].bad + !w[i].ops;
			peak = max(peak, w[i].peak);
			pr_info("RLP_WORK,%d,%d,%d,%d,%llu,%llu,%llu,%d\n",
				kind, s.nr, i, w[i].cpu, w[i].ops, w[i].cpu_ns,
				w[i].maxwait, w[i].bad);
		}
		bad += atomic_read(&s.readers) != 0 ||
		       atomic_read(&s.writers) != 0 || n != 8;
		pr_info("RLP_LOAD,%d,%d,%d,%llu,%llu,%llu,%d,%d\n", kind,
			pressure, s.nr, elapsed, total, cpu_total, peak, bad);
		if (bad)
			return -EINVAL;
	}
	return 0;
}
#ifdef CONFIG_RWLOCK_PI
static int reliability(void)
{
	static const struct {
		const char *name;
		int nr, nw;
		bool long_readers, mixed_try, migrate;
	} cases[] = {
		{ "1r1w", 1, 1 }, { "4r4w", 4, 4 }, { "8r1w", 8, 1 },
		{ "1r8w", 1, 8 }, { "8r8w", 8, 8 }, { "writers", 0, 8 },
		{ "long_readers", 8, 1, .long_readers = true },
		{ "mixed_try", 8, 8, .mixed_try = true },
		{ "migration", 4, 4, .migrate = true },
	};
	int c;

	if (kind != 1 || num_online_cpus() < 2)
		return -EOPNOTSUPP;
	if (!reliability_secs || reliability_secs > 60)
		return -EINVAL;
	pr_info("RLP_R2_CONFIG,seed=%u,seconds=%u\n",
		reliability_seed, reliability_secs);
	for (c = 0; c < ARRAY_SIZE(cases); c++) {
		struct {
			struct load_shared s;
			struct load_worker w[16];
		} *run = kzalloc(sizeof(*run), GFP_KERNEL);
		struct load_shared *s;
		int cpu, n, i, idle, bad = 0, moved[2] = {};
		u64 try_ok[2] = {}, try_fail[2] = {}, drains = 0, writes = 0;
		bool read_ok, write_ok;

		if (!run)
			return -ENOMEM;
		s = &run->s;
		s->nr = cases[c].nr;
		s->duration_ns = (u64)reliability_secs * NSEC_PER_SEC;
		s->verify_payload = true;
		s->inverse = ~0ULL;
		s->long_readers = cases[c].long_readers;
		s->mixed_try = cases[c].mixed_try;
		s->migrate = cases[c].migrate;
		init_lock(&s->lock);
		idle = atomic_read(&s->lock.pi.readers);
		init_completion(&s->start);
		cpu = cpumask_first(cpu_online_mask);
		for (n = 0; n < s->nr + cases[c].nw; n++) {
			if (start_load_worker(s, &run->w[n], n, cpu))
				break;
			cpu = cpumask_next(cpu, cpu_online_mask);
			if (cpu >= nr_cpu_ids)
				cpu = cpumask_first(cpu_online_mask);
		}
		s->start_ns = ktime_get_ns();
		complete_all(&s->start);
		for (i = 0; i < n; i++) {
			struct load_worker *w = &run->w[i];
			bool write = i >= s->nr;

			wait_for_completion(&w->done);
			kthread_stop(w->task);
			put_task_struct(w->task);
			bad += w->bad + !w->ops;
			if (write)
				writes += w->ops;
			try_ok[write] += w->try_ok;
			try_fail[write] += w->try_fail;
			moved[write] += w->migrations;
			drains += w->drains;
			pr_info("RLP_R2_WORK,%s,%d,%d,%llu,%llu,%llu,%llu,%d,%llu,%d\n",
				cases[c].name, i, write, w->ops, w->maxwait,
				w->try_ok, w->try_fail, w->migrations, w->drains,
				w->bad);
		}
		bad += n != s->nr + cases[c].nw || atomic_read(&s->readers) ||
		       atomic_read(&s->writers) || s->generation != writes ||
		       s->inverse != ~s->generation;
		bad += s->mixed_try && (!try_ok[0] || !try_ok[1] ||
					!try_fail[0] || !try_fail[1]);
		bad += s->migrate && (!moved[0] || !moved[1]);
		bad += s->long_readers && !drains;
		if (!bad) {
			read_ok = attempt(&s->lock, false);
			if (read_ok)
				drop(&s->lock, false);
			write_ok = attempt(&s->lock, true);
			if (write_ok)
				drop(&s->lock, true);
			bad += !read_ok || !write_ok;
		}
		bad += atomic_read(&s->lock.pi.readers) != idle ||
		       (unsigned long)READ_ONCE(s->lock.pi.gate.owner) != RT_MUTEX_PI_TAG ||
		       !RB_EMPTY_ROOT(&s->lock.pi.gate.waiters.rb_root) ||
		       rb_first_cached(&s->lock.pi.gate.waiters) != NULL;
		pr_info("RLP_R2_CASE,%s,%d,%d,%llu,%d\n", cases[c].name,
			s->nr, cases[c].nw, ktime_get_ns() - s->start_ns, bad);
		kfree(run);
		if (bad)
			return -EINVAL;
	}
	return 0;
}
#endif

static int uncontended(void)
{
	struct test_lock l;
	int round, write, i;
	u64 start;
	init_lock(&l);
	for (round = 0; round <= 31; round++)
		for (write = 0; write < 2; write++) {
			start = ktime_get_ns();
			for (i = 0; i < 100000; i++) {
				take(&l, write);
				drop(&l, write);
			}
			start = ktime_get_ns() - start;
			if (round)
				pr_info("RLP_PAIR,%d,%d,%d,100000,%llu\n", kind,
					round, write, start);
		}
	return 0;
}
static void cpu_work(u64 ns)
{
	u64 u0, k0, u1, k1;
	task_cputime_adjusted(current, &u0, &k0);
	do {
		cpu_relax();
		task_cputime_adjusted(current, &u1, &k1);
	} while (u1 - u0 + k1 - k0 < ns);
}
static int inversion(void)
{
	int group, write, m, round;
	for (group = 0; group < 4; group++) {
		if (group == 1 && num_online_cpus() < 2)
			continue;
		for (write = 0; write < 2; write++) {
			if ((group == 2 && !write) || (group == 3 && write))
				continue;
			for (m = 0; m < 2; m++)
				for (round = 0; round < 6; round++) {
					struct test_lock l;
					struct worker h = { .write = write,
							    .high = true },
						      medium = { .medium =
									 true };
					int ret, base, boosted, after;
					bool owner_write = group != 2;
					u64 control, release, u0, k0, u1, k1;
					init_lock(&l);
					h.lock = group == 3 ? NULL : &l;
					ret = spawn(&h, group == 1 ? 1 : 0);
					if (ret)
						return ret;
					if (m) {
						ret = spawn(&medium, 0);
						if (ret) {
							stop(&h);
							return ret;
						}
					}
					base = READ_ONCE(current->prio);
					take(&l, owner_write);
					task_cputime_adjusted(current, &u0,
							      &k0);
					control = ktime_get_ns();
					complete(&h.start);
					if (m)
						complete(&medium.start);
					cpu_work(2000000);
					boosted = READ_ONCE(current->prio);
					release = ktime_get_ns();
					drop(&l, owner_write);
					after = READ_ONCE(current->prio);
					task_cputime_adjusted(current, &u1,
							      &k1);
					wait_for_completion(&h.done);
					if (m)
						wait_for_completion(
							&medium.done);
					stop(&h);
					if (m)
						stop(&medium);
					pr_info("RLP_INV,%d,%d,%d,%d,%d,%llu,%llu,%llu,%llu,%llu,%d,%d,%d\n",
						kind, group, write, m, round,
						h.finished - control,
						h.acquired ?
							h.acquired - h.request :
							0,
						h.cpu_ns, u1 - u0 + k1 - k0,
						release - control, base,
						boosted, after);
					if (after != base)
						return -EINVAL;
				}
		}
	}
	return 0;
}
#if defined(CONFIG_RWLOCK_PI) && defined(CONFIG_RWSEM_PI) &&                   \
	defined(CONFIG_MUTEX_PI)
struct chain {
	struct mutex mutex;
	struct rw_semaphore sem;
	rwlock_pi_t rw;
	int order[3];
};
static void chain_take(struct chain *s, int type)
{
	if (type == 0)
		mutex_lock(&s->mutex);
	else if (type == 1)
		down_write(&s->sem);
	else
		pi_write_lock(&s->rw);
}
static void chain_drop(struct chain *s, int type)
{
	if (type == 0)
		mutex_unlock(&s->mutex);
	else if (type == 1)
		up_write(&s->sem);
	else
		pi_write_unlock(&s->rw);
}
static int chain_take_killable(struct chain *s, int type)
{
	if (type == 0)
		return mutex_lock_killable(&s->mutex);
	if (type == 1)
		return down_write_killable(&s->sem);
	return -EOPNOTSUPP;
}
static struct rt_mutex *chain_rtm(struct chain *s, int type)
{
	if (type == 0)
		return &s->mutex.pi_lock;
	if (type == 1)
		return &s->sem.pi.gate;
	return &s->rw.gate;
}
struct chain_peer {
	struct chain *s;
	struct task_struct *task;
	struct completion ready, done;
	int level, cpu, base, boost, after_inner, after_outer, ret;
	int nice;
	bool skip_ready, killable, fifo_low;
};
static int chain_fn(void *arg)
{
	struct chain_peer *p = arg;
	int own = p->level;
	if (p->nice)
		sched_set_normal(current, p->nice);
	else if (own == 2 && !p->fifo_low)
		sched_set_fifo(current);
	else
		sched_set_fifo_low(current);
	if (p->killable)
		allow_signal(SIGKILL);
	p->base = READ_ONCE(current->prio);
	if (own < 2)
		chain_take(p->s, p->s->order[own + 1]);
	if (!p->skip_ready)
		complete(&p->ready);
	if (p->killable) {
		p->ret = chain_take_killable(p->s, p->s->order[own]);
		if (p->ret) {
			p->after_outer = READ_ONCE(current->prio);
			complete(&p->done);
			return 0;
		}
	} else {
		chain_take(p->s, p->s->order[own]);
	}
	p->boost = READ_ONCE(current->prio);
	chain_drop(p->s, p->s->order[own]);
	p->after_inner = READ_ONCE(current->prio);
	if (own < 2)
		chain_drop(p->s, p->s->order[own + 1]);
	p->after_outer = READ_ONCE(current->prio);
	complete(&p->done);
	return 0;
}
static int chains(void)
{
	const int orders[6][3] = { { 0, 1, 2 }, { 0, 2, 1 }, { 1, 0, 2 },
				   { 1, 2, 0 }, { 2, 0, 1 }, { 2, 1, 0 } };
	int n, placement;
	for (n = 0; n < 6; n++)
		for (placement = 0; placement < 2; placement++) {
			struct chain s;
			struct chain_peer p[3] = {};
			int i, base, boost, after, started = 0, ret = 0;
			bool ok = true;
			/* Each permutation has an independent class hierarchy. */
			static struct lock_class_key keys[6][3];
			__mutex_init_pi(&s.mutex, "rlp_chain_mutex",
					&keys[n][0]);
			__init_rwsem_pi(&s.sem, "rlp_chain_sem", &keys[n][1]);
			__rwlock_init_pi(&s.rw, "rlp_chain_rw", &keys[n][2]);
			memcpy(s.order, orders[n], sizeof(s.order));
			base = READ_ONCE(current->prio);
			chain_take(&s, s.order[0]);
			for (i = 0; i < 3; i++) {
				p[i].s = &s;
				p[i].level = i;
				p[i].cpu = placement && num_online_cpus() > 1 ?
						   1 :
						   0;
				ret = inject_startup_fault(&p[i].skip_ready);
				if (ret)
					break;
				init_completion(&p[i].ready);
				init_completion(&p[i].done);
				p[i].task = kthread_create(chain_fn, &p[i],
							   "rlp_chain/%d", i);
				if (IS_ERR(p[i].task)) {
					ret = PTR_ERR(p[i].task);
					break;
				}
				get_task_struct(p[i].task);
				kthread_bind(p[i].task, p[i].cpu);
				started++;
				wake_up_process(p[i].task);
				if (!wait_for_completion_timeout(&p[i].ready, 2 * HZ) ||
				    !wait_blocked(p[i].task)) {
					ret = -ETIMEDOUT;
					break;
				}
			}
			boost = READ_ONCE(current->prio);
			if (!ret)
				ok &= boost == 49 && READ_ONCE(p[0].task->prio) == 49 &&
				      READ_ONCE(p[1].task->prio) == 49;
			/* Unblock the chain before joining any task that can be on it. */
			chain_drop(&s, s.order[0]);
			after = READ_ONCE(current->prio);
			for (i = 0; i < started; i++) {
				ok &= wait_for_completion_timeout(&p[i].done,
								  2 * HZ) != 0;
				kthread_stop(p[i].task);
				put_task_struct(p[i].task);
			}
			mutex_destroy(&s.mutex);
			if (ret) {
				ok &= after == base;
				pr_info("RLP_CHAIN_CLEANUP,%d,%d,%d/%d,%s\n",
					ret, started, base, after, ok ? "PASS" : "FAIL");
				return ok ? ret : -EINVAL;
			}
			ok &= after == base && p[0].boost == 49 &&
			      p[1].boost == 49 && p[0].after_inner == 49 &&
			      p[1].after_inner == 49 &&
			      p[0].after_outer == p[0].base &&
			      p[1].after_outer == p[1].base;
			pr_info("RLP_CHAIN,%d,%d,root=%d/%d/%d,L1=%d/%d/%d/%d,L2=%d/%d/%d/%d,%s\n",
				n, placement, base, boost, after, p[0].base,
				p[0].boost, p[0].after_inner, p[0].after_outer,
				p[1].base, p[1].boost, p[1].after_inner,
				p[1].after_outer, ok ? "PASS" : "FAIL");
			if (!ok)
				return -EINVAL;
		}
	return 0;
}
static int chain_cancel(void)
{
	/*
	 * Two 3-lock heterogeneous orders with a killable top lock:
	 *   0: H --(mutex_lock_killable)--> L2 --(pi_write_lock)--> L1 --(down_write)--> root
	 *   1: H --(down_write_killable)--> L2 --(pi_write_lock)--> L1 --(mutex_lock)--> root
	 */
	const int orders[2][3] = { { 1, 2, 0 }, { 0, 2, 1 } };
	int n, placement;

	for (n = 0; n < 2; n++)
		for (placement = 0; placement < 2; placement++) {
			struct chain s;
			struct chain_peer p[3] = {};
			struct rt_mutex *top;
			int first = cpumask_first(cpu_online_mask);
			int next_cpu = first;
			int i, base, mid_l1 = -1, boost;
			int after_drop = -1, l1_boost = -1, l2_boost = -1;
			int after_cancel = -1, l1_cancel = -1, l2_cancel = -1, h_ret = 0;
			int started = 0, ret = 0, online = num_online_cpus();
			bool ok = true, rw_free = false, h_waited = false;
			static struct lock_class_key keys[2][3];

			__mutex_init_pi(&s.mutex, "rlp_cc_mutex", &keys[n][0]);
			__init_rwsem_pi(&s.sem, "rlp_cc_sem", &keys[n][1]);
			__rwlock_init_pi(&s.rw, "rlp_cc_rw", &keys[n][2]);
			memcpy(s.order, orders[n], sizeof(s.order));
			top = chain_rtm(&s, s.order[2]);
			base = READ_ONCE(current->prio);
			chain_take(&s, s.order[0]);
			for (i = 0; i < 3; i++) {
				p[i].s = &s;
				p[i].level = i;
				p[i].killable = (i == 2);
				if (placement && online > 1) {
					next_cpu = cpumask_next(next_cpu,
								cpu_online_mask);
					if (next_cpu >= nr_cpu_ids)
						next_cpu = cpumask_next(first,
									cpu_online_mask);
					p[i].cpu = next_cpu;
				} else {
					p[i].cpu = first;
				}
				init_completion(&p[i].ready);
				init_completion(&p[i].done);
				p[i].task = kthread_create(chain_fn, &p[i],
							   "rlp_cc/%d", i);
				if (IS_ERR(p[i].task)) {
					ret = PTR_ERR(p[i].task);
					break;
				}
				get_task_struct(p[i].task);
				kthread_bind(p[i].task, p[i].cpu);
				started++;
				wake_up_process(p[i].task);
				if (!wait_for_completion_timeout(&p[i].ready, 2 * HZ) ||
				    !wait_blocked_state(p[i].task,
							i == 2 ? TASK_KILLABLE :
								 TASK_UNINTERRUPTIBLE)) {
					ret = -ETIMEDOUT;
					break;
				}
				if (i == 0)
					mid_l1 = READ_ONCE(current->prio);
			}
			boost = READ_ONCE(current->prio);
			if (!ret) {
				l1_boost = READ_ONCE(p[0].task->prio);
				l2_boost = READ_ONCE(p[1].task->prio);
				ok &= mid_l1 == 98 && boost == 49 &&
				      l1_boost == 49 && l2_boost == 49 &&
				      READ_ONCE(p[2].task->pi_blocked_on) != NULL &&
				      READ_ONCE(p[1].task->pi_top_task) == p[2].task &&
				      !completion_done(&p[2].done);
				if (!send_sig(SIGKILL, p[2].task, 1) &&
				    wait_for_completion_timeout(&p[2].done, 2 * HZ) != 0)
					h_waited = true;
				if (h_waited) {
					h_ret = p[2].ret;
					ok &= (h_ret == -EINTR);
					if (h_ret == -EINTR) {
						after_cancel = READ_ONCE(current->prio);
						l1_cancel = READ_ONCE(p[0].task->prio);
						l2_cancel = READ_ONCE(p[1].task->prio);
						ok &= after_cancel == 98 &&
						      l1_cancel == 98 && l2_cancel == 98 &&
						      !READ_ONCE(p[2].task->pi_blocked_on) &&
						      !READ_ONCE(p[1].task->pi_top_task) &&
						      RB_EMPTY_ROOT(&p[1].task->pi_waiters.rb_root) &&
						      RB_EMPTY_ROOT(&top->waiters.rb_root) &&
						      rb_first_cached(&top->waiters) == NULL &&
						      ((unsigned long)READ_ONCE(top->owner) &
						       RT_MUTEX_HAS_WAITERS) == 0;
					}
				} else {
					ok = false;
				}
			} else if (started == 3 && !completion_done(&p[2].done)) {
				send_sig(SIGKILL, p[2].task, 1);
			}
			chain_drop(&s, s.order[0]);
			if (h_waited && h_ret == -EINTR)
				after_drop = READ_ONCE(current->prio);
			for (i = 0; i < started; i++) {
				if (!(i == 2 && h_waited))
					ok &= wait_for_completion_timeout(&p[i].done, 2 * HZ) != 0;
				kthread_stop(p[i].task);
				put_task_struct(p[i].task);
			}
			if (!ret) {
				rw_free = pi_write_trylock(&s.rw) != 0;
				if (rw_free)
					pi_write_unlock(&s.rw);
				ok &= after_drop == base &&
				      p[0].boost == 98 && p[1].boost == 98 &&
				      p[0].after_outer == p[0].base &&
				      p[1].after_outer == p[1].base &&
				      p[2].after_outer == p[2].base &&
				      !mutex_is_locked(&s.mutex) &&
				      !rwsem_is_locked(&s.sem) && rw_free;
			}
			mutex_destroy(&s.mutex);
			pr_info("RLP_CHAIN_CANCEL,%d,%d,root=%d/%d/%d/%d/%d,L1=%d/%d/%d/%d,L2=%d/%d/%d/%d,H_ret=%d,%s\n",
				n, placement, base, mid_l1, boost, after_cancel,
				after_drop, p[0].base, l1_boost, l1_cancel,
				p[0].after_outer, p[1].base, l2_boost, l2_cancel,
				p[1].after_outer, h_ret,
				(!ret && ok) ? "PASS" : "FAIL");
			if (ret || !ok)
				return ret ? ret : -EINVAL;
		}
	return 0;
}

static int chain_multi_waiter_cancel(void)
{
	enum { L1, L2, W_LOW, W_MID, W_TOP, NR_PEERS };
	static struct lock_class_key keys[2][3];
	static const int orders[2][3] = { { 1, 2, 0 }, { 0, 2, 1 } };
	static const int prio[NR_PEERS] = { 115, 115, 105, 98, 49 };
	static const struct {
		int victim, donor, expected;
	} cancel[] = {
		{ W_LOW, W_TOP, 49 }, { W_TOP, W_MID, 98 }, { W_MID, -1, 115 },
	};
	int n, placement;

	for (n = 0; n < 2; n++)
		for (placement = 0; placement < 2; placement++) {
			struct chain s;
			struct rt_mutex *top;
			struct chain_peer *p;
			int cpu = task_cpu(current), started = 0, i;
			int base = READ_ONCE(current->prio), after_drop;
			int setup[NR_PEERS] = { -1, -1, -1, -1, -1 };
			int deboost[3] = { -1, -1, -1 }, rets[3] = {};
			bool waited[NR_PEERS] = {}, rw_free;
			bool ok = current->policy == SCHED_NORMAL && base == 120 &&
				  task_nice(current) == 0;

			p = kcalloc(NR_PEERS, sizeof(*p), GFP_KERNEL);
			if (!p)
				return -ENOMEM;
			p[L1].nice = -5;
			p[L2].nice = -5;
			p[W_LOW].nice = -15;
			p[W_MID].fifo_low = true;
			__mutex_init_pi(&s.mutex, "rlp_mc_mutex", &keys[n][0]);
			__init_rwsem_pi(&s.sem, "rlp_mc_sem", &keys[n][1]);
			__rwlock_init_pi(&s.rw, "rlp_mc_rw", &keys[n][2]);
			memcpy(s.order, orders[n], sizeof(s.order));
			top = chain_rtm(&s, s.order[2]);
			chain_take(&s, s.order[0]);
			for (i = 0; ok && i < NR_PEERS; i++) {
				p[i].s = &s;
				p[i].level = min(i, 2);
				p[i].killable = i >= W_LOW;
				init_completion(&p[i].ready);
				init_completion(&p[i].done);
				p[i].task = kthread_create(chain_fn, &p[i], "rlp_mc/%d", i);
				if (IS_ERR(p[i].task)) {
					ok = false;
					break;
				}
				if (placement) {
					cpu = cpumask_next(cpu, cpu_online_mask);
					if (cpu >= nr_cpu_ids)
						cpu = cpumask_first(cpu_online_mask);
				}
				get_task_struct(p[i].task);
				kthread_bind(p[i].task, cpu);
				started++;
				wake_up_process(p[i].task);
				if (!wait_for_completion_timeout(&p[i].ready, 2 * HZ) ||
				    !wait_blocked_state(p[i].task, p[i].killable ?
							TASK_KILLABLE : TASK_UNINTERRUPTIBLE)) {
					ok = false;
					break;
				}
				setup[i] = READ_ONCE(current->prio);
				ok = p[i].base == prio[i] && setup[i] == prio[i] &&
				     READ_ONCE(p[L1].task->prio) == prio[i];
				if (i >= W_LOW)
					ok &= READ_ONCE(p[L2].task->prio) == prio[i] &&
					      READ_ONCE(p[L2].task->pi_top_task) == p[i].task &&
					      READ_ONCE(p[i].task->pi_blocked_on) != NULL;
			}

			for (i = 0; ok && i < ARRAY_SIZE(cancel); i++) {
				int v = cancel[i].victim, d = cancel[i].donor;
				unsigned long owner;

				if (send_sig(SIGKILL, p[v].task, 1) ||
				    !wait_for_completion_timeout(&p[v].done, 2 * HZ)) {
					ok = false;
					break;
				}
				waited[v] = true;
				rets[i] = p[v].ret;
				if (rets[i] != -EINTR) {
					ok = false;
					break;
				}
				deboost[i] = READ_ONCE(current->prio);
				owner = (unsigned long)READ_ONCE(top->owner);
				ok = !READ_ONCE(p[v].task->pi_blocked_on) &&
				     deboost[i] == cancel[i].expected &&
				     READ_ONCE(p[L1].task->prio) == cancel[i].expected &&
				     READ_ONCE(p[L2].task->prio) == cancel[i].expected;
				if (d >= 0) {
					ok &= READ_ONCE(p[L2].task->pi_top_task) == p[d].task &&
					      !RB_EMPTY_ROOT(&top->waiters.rb_root) &&
					      (owner & RT_MUTEX_HAS_WAITERS) != 0;
				} else {
					ok &= !READ_ONCE(p[L2].task->pi_top_task) &&
					      RB_EMPTY_ROOT(&p[L2].task->pi_waiters.rb_root) &&
					      RB_EMPTY_ROOT(&top->waiters.rb_root) &&
					      rb_first_cached(&top->waiters) == NULL &&
					      (owner & RT_MUTEX_HAS_WAITERS) == 0;
				}
			}
			for (i = W_LOW; i < started; i++)
				if (!waited[i] && !completion_done(&p[i].done))
					send_sig(SIGKILL, p[i].task, 1);
			chain_drop(&s, s.order[0]);
			for (i = 0; i < started; i++) {
				ok &= kthread_stop(p[i].task) == 0;
				put_task_struct(p[i].task);
			}
			after_drop = READ_ONCE(current->prio);
			rw_free = pi_write_trylock(&s.rw) != 0;
			if (rw_free)
				pi_write_unlock(&s.rw);
			ok &= after_drop == base && p[L1].boost == 115 &&
			      p[L1].after_outer == 115 && p[L2].boost == 115 &&
			      p[L2].after_outer == 115 && !mutex_is_locked(&s.mutex) &&
			      !rwsem_is_locked(&s.sem) && rw_free;
			mutex_destroy(&s.mutex);
			kfree(p);
			pr_info("RLP_CHAIN_MULTI_CANCEL,%d,%d,root=%d/%d/%d/%d/%d/%d/%d/%d/%d/%d,rets=%d/%d/%d,%s\n",
				n, placement, base, setup[L1], setup[L2], setup[W_LOW],
				setup[W_MID], setup[W_TOP], deboost[0], deboost[1],
				deboost[2], after_drop, rets[0], rets[1], rets[2],
				ok ? "PASS" : "FAIL");
			if (!ok)
				return -EINVAL;
		}
	return 0;
}
#else
static int chains(void)
{
	return check("chain_config_skipped", true);
}
static int chain_cancel(void)
{
	return check("chain_cancel_config_skipped", true);
}
static int chain_multi_waiter_cancel(void)
{
	return check("chain_multi_cancel_config_skipped", true);
}
#endif

#ifdef CONFIG_RWLOCK_PI
static int gate_cases(void)
{
	int cpu, write, m;
	for (cpu = 0; cpu < (num_online_cpus() > 1 ? 2 : 1); cpu++)
		for (write = 0; write < 2; write++)
			for (m = 0; m < 2; m++) {
				struct test_lock l;
				struct worker h = { .lock = &l,
						    .high = true,
						    .write = write },
					      medium = { .medium = true };
				int ret, base, held, after;
				bool ok;
				u64 release;
				init_lock(&l);
				ret = spawn(&h, cpu);
				if (ret)
					return ret;
				if (m) {
					ret = spawn(&medium, 0);
					if (ret) {
						stop(&h);
						return ret;
					}
				}
				base = READ_ONCE(current->prio);
				take(&l, true);
				complete(&h.start);
				ok = wait_blocked(h.task);
				held = READ_ONCE(current->prio);
				if (m)
					complete(&medium.start);
				busy(2000000);
				release = ktime_get_ns();
				drop(&l, true);
				after = READ_ONCE(current->prio);
				wait_for_completion(&h.done);
				if (m)
					wait_for_completion(&medium.done);
				stop(&h);
				if (m)
					stop(&medium);
				ok &= held == 49 && after == base &&
				      h.acquired >= release &&
				      (!m || medium.request >= release);
				pr_info("RLP_GATE,%d,%d,%d,%d/%d/%d,%s\n", cpu,
					write, m, base, held, after,
					ok ? "PASS" : "FAIL");
				if (!ok)
					return -EINVAL;
			}
	{
		struct test_lock l;
		struct worker w = { .lock = &l, .write = true, .high = true };
		struct worker p = { .lock = &l, .probe = true };
		int base = READ_ONCE(current->prio), ret;
		int target = num_online_cpus() > 1 ? 1 : 0;
		bool ok, closed;

		init_lock(&l);
		ret = spawn(&w, target);
		if (ret)
			return ret;
		ret = spawn(&p, target);
		if (ret) {
			stop(&w);
			return ret;
		}
		take(&l, false);
		complete(&w.start);
		ok = wait_blocked(w.task) &&
		     atomic_read(&l.pi.readers) == 1 &&
		     !READ_ONCE(w.task->pi_blocked_on) &&
		     READ_ONCE(current->prio) == base;
		complete(&p.start);
		closed = wait_for_completion_timeout(&p.done, 2 * HZ) &&
			 !p.read_try && !p.write_try;
		drop(&l, false);
		wait_for_completion(&w.done);
		stop(&w);
		stop(&p);
		ret = check("drain_no_reader_donation", ok);
		if (ret)
			return ret;
		return check("drain_excludes_new_trylocks", closed);
	}
}
static rwlock_pi_t irq_negative_lock;
static struct completion irq_negative_done;
static int irq_negative_r, irq_negative_w;
static enum hrtimer_restart irq_try_callback(struct hrtimer *timer)
{
	irq_negative_r = pi_read_trylock(&irq_negative_lock);
	irq_negative_w = pi_write_trylock(&irq_negative_lock);
	complete(&irq_negative_done);
	return HRTIMER_NORESTART;
}
static int misuse(void)
{
	rwlock_pi_t l;
	unsigned long flags;
	int r, w;
	rwlock_init_pi(&l);
	pr_info("RLP_NEGATIVE_BEGIN,%d\n", negative);
	switch (negative) {
	case 1:
		preempt_disable();
		r = pi_read_trylock(&l);
		w = pi_write_trylock(&l);
		preempt_enable();
		return check("atomic_try_no_effect",
			     !r && !w &&
				     atomic_read(&l.readers) ==
					     (-2147483647 - 1) &&
				     ((unsigned long)READ_ONCE(l.gate.owner) ==
				      RT_MUTEX_PI_TAG));
	case 2:
		preempt_disable();
		pi_read_lock(&l);
		break;
	case 3:
		local_irq_save(flags);
		pi_write_lock(&l);
		local_irq_restore(flags);
		break;
	case 4:
		set_current_state(TASK_INTERRUPTIBLE);
		pi_read_lock(&l);
		break;
	case 5:
		pi_read_lock(&l);
		pi_read_lock(&l);
		break;
	case 6:
		pi_write_unlock(&l);
		break;
	case 7:
		local_irq_save(flags);
		r = pi_read_trylock(&l);
		w = pi_write_trylock(&l);
		local_irq_restore(flags);
		return check("irqoff_try_no_effect",
			     !r && !w &&
				     atomic_read(&l.readers) ==
					     (-2147483647 - 1));
	case 8:
		set_current_state(TASK_INTERRUPTIBLE);
		r = pi_read_trylock(&l);
		w = pi_write_trylock(&l);
		__set_current_state(TASK_RUNNING);
		return check("state_try_no_effect",
			     !r && !w &&
				     atomic_read(&l.readers) ==
					     (-2147483647 - 1));
	case 9: {
		struct hrtimer timer;
		rwlock_init_pi(&irq_negative_lock);
		init_completion(&irq_negative_done);
		hrtimer_init(&timer, CLOCK_MONOTONIC, HRTIMER_MODE_REL);
		timer.function = irq_try_callback;
		hrtimer_start(&timer, ns_to_ktime(1000000), HRTIMER_MODE_REL);
		wait_for_completion(&irq_negative_done);
		hrtimer_cancel(&timer);
		return check("hardirq_try_no_effect",
			     !irq_negative_r && !irq_negative_w &&
				     atomic_read(&irq_negative_lock.readers) ==
					     (-2147483647 - 1));
	}
	case 10:
		local_bh_disable();
		r = pi_read_trylock(&l);
		w = pi_write_trylock(&l);
		local_bh_enable();
		return check("bh_disabled_try_no_effect",
			     !r && !w &&
				     atomic_read(&l.readers) ==
					     (-2147483647 - 1));
	default:
		return -EINVAL;
	}
	return check("failstop_not_reached", false);
}
#else
static int gate_cases(void)
{
	return 0;
}
static int misuse(void)
{
	return -EINVAL;
}
#endif
static int __init test_init(void)
{
	cpumask_var_t saved;
	int ret;
	if (!alloc_cpumask_var(&saved, GFP_KERNEL))
		return -ENOMEM;
	cpumask_copy(saved, current->cpus_ptr);
	set_cpus_allowed_ptr(current, cpumask_of(0));
	pr_info("RLP_CONFIG,%d,%d,%d,sizes=%zu/%zu/%zu,file=%zu,inode=%zu,mm=%zu\n",
		IS_ENABLED(CONFIG_MUTEX_PI), IS_ENABLED(CONFIG_RWSEM_PI),
		IS_ENABLED(CONFIG_RWLOCK_PI), sizeof(rwlock_t),
		sizeof(rwlock_pi_t), sizeof(struct rw_semaphore),
		sizeof(struct file), sizeof(struct inode),
		sizeof(struct mm_struct));
	switch (suite) {
	case 0:
		ret = functional();
		if (!ret && IS_ENABLED(CONFIG_RWLOCK_PI) && kind)
			ret = gate_cases();
		break;
	case 1:
		ret = chains();
		break;
	case 2:
		ret = pressure_or_load(true);
		break;
	case 3:
		ret = uncontended();
		if (!ret)
			ret = pressure_or_load(false);
		break;
	case 4:
		ret = inversion();
		break;
	case 5:
		ret = misuse();
		break;
	case 6:
		ret = 0;
		break;
#ifdef CONFIG_RWLOCK_PI
	case 7:
		ret = reliability();
		break;
#endif
	case 8:
		ret = chain_cancel();
		break;
	case 9:
		ret = chain_multi_waiter_cancel();
		break;
	default:
		ret = -EINVAL;
	}
	set_cpus_allowed_ptr(current, saved);
	free_cpumask_var(saved);
	pr_info("RLP_SUITE,%d,%s\n", suite, ret ? "FAIL" : "PASS");
	return ret;
}
static void __exit test_exit(void)
{
}
module_init(test_init);
module_exit(test_exit);
MODULE_LICENSE("GPL");
