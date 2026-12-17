// SPDX-License-Identifier: GPL-2.0-only
/* Native and opt-in rwsem tests through the public API. */
#include <linux/completion.h>
#include <linux/cpu.h>
#include <linux/delay.h>
#include <linux/errno.h>
#include <linux/fs.h>
#include <linux/kthread.h>
#include <linux/ktime.h>
#include <linux/log2.h>
#include <linux/slab.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/rwsem.h>
#include <linux/sched/cputime.h>
#include <linux/sched/signal.h>
#include <linux/sched/task.h>
#include <linux/umh.h>

#define WAIT_TIME (2 * HZ)

static DECLARE_RWSEM(static_sem);
static DECLARE_RWSEM_PI(static_pi_sem);

struct peer {
	struct rw_semaphore *sem;
	struct mutex *mixed_mutex;
	struct task_struct *task;
	struct completion started, finished, release;
	bool write, fifo, probe, release_non_owner, medium;
	int state, ret, read_try, write_try, cpu, prio, tid;
	u64 request_ns, acquire_ns, release_ns;
#ifdef CONFIG_RWSEM_PI_SCHED_BOOST
	struct rw_semaphore *nested;
	unsigned long base_weight, final_weight;
	u64 work_ns, service_ns;
	int nice;
#endif
};

static void busy_ns(u64 duration)
{
	u64 start = ktime_get_ns();

	while (ktime_get_ns() - start < duration)
		cpu_relax();
}

static int peer_run(void *arg)
{
	struct peer *p = arg;

	if (p->medium)
		sched_set_fifo_low(current);
	else if (p->fifo)
		sched_set_fifo(current);
	if (p->state != TASK_UNINTERRUPTIBLE) {
		allow_signal(SIGUSR1);
		allow_signal(SIGKILL);
	}
	p->cpu = task_cpu(current);
	p->prio = READ_ONCE(current->prio);
	p->tid = task_pid_nr(current);
	/* The controller may test the same readiness more than once. */
	complete_all(&p->started);
	if (p->medium) {
		wait_for_completion(&p->release);
		p->request_ns = ktime_get_ns();
		busy_ns(12000000);
		p->release_ns = ktime_get_ns();
		complete(&p->finished);
		return 0;
	}
	if (p->probe) {
		p->read_try = down_read_trylock(p->sem);
		if (p->read_try)
			up_read(p->sem);
		p->write_try = down_write_trylock(p->sem);
		if (p->write_try)
			up_write(p->sem);
		complete(&p->finished);
		return 0;
	}
	if (p->release_non_owner) {
		up_read_non_owner(p->sem);
		complete(&p->finished);
		return 0;
	}

	p->request_ns = ktime_get_ns();
	if (p->mixed_mutex)
		mutex_lock(p->mixed_mutex);
	else if (p->write) {
		if (p->state == TASK_KILLABLE)
			p->ret = down_write_killable(p->sem);
		else
			down_write(p->sem);
	} else if (p->state == TASK_KILLABLE) {
		p->ret = down_read_killable(p->sem);
	} else if (p->state == TASK_INTERRUPTIBLE) {
		p->ret = down_read_interruptible(p->sem);
	} else {
		down_read(p->sem);
	}
	p->acquire_ns = ktime_get_ns();
	complete(&p->finished);
	if (!p->ret) {
		wait_for_completion(&p->release);
		p->release_ns = ktime_get_ns();
		if (p->mixed_mutex)
			mutex_unlock(p->mixed_mutex);
		else if (p->write)
			up_write(p->sem);
		else
			up_read(p->sem);
	}
	return 0;
}

static int start_worker(struct peer *p, int cpu, int (*fn)(void *))
{
	struct task_struct *task;

	init_completion(&p->started);
	init_completion(&p->finished);
	init_completion(&p->release);
	task = kthread_create(fn, p, "rwsem_test_peer");
	if (IS_ERR(task))
		return PTR_ERR(task);
	get_task_struct(task);
	p->task = task;
	kthread_bind(task, cpu);
	wake_up_process(task);
	return 0;
}

static int start_peer(struct peer *p, int cpu)
{
	return start_worker(p, cpu, peer_run);
}

static void stop_peer(struct peer *p)
{
	if (!p->task)
		return;
	complete(&p->release);
	kthread_stop(p->task);
	put_task_struct(p->task);
}

static bool blocked_on_sem(struct peer *p)
{
	unsigned long until = jiffies + WAIT_TIME;

	if (!wait_for_completion_timeout(&p->started, WAIT_TIME))
		return false;
	do {
		/*
		 * A waiter can be preempted after setting its state
		 * but before propagating PI.
		 */
		bool blocked = smp_load_acquire(&p->task->state) == p->state;

		/* As in try_to_wake_up(), check on_rq before on_cpu. */
		blocked = blocked && !smp_load_acquire(&p->task->on_rq);
#ifdef CONFIG_SMP
		/* Pair with the peer's release of on_cpu at switch-out. */
		blocked = blocked && !smp_load_acquire(&p->task->on_cpu);
#endif
		if (completion_done(&p->finished))
			return false;
		if (blocked)
			return true;
		usleep_range(100, 200);
	} while (time_before(jiffies, until));
	pr_err("RWT_BLOCK_TIMEOUT,state=%ld,expected=%d\n",
	       READ_ONCE(p->task->state), p->state);
	return false;
}

static int result(const char *name, bool pass)
{
	pr_info("RWT_CASE,%s,%s\n", name, pass ? "PASS" : "FAIL");
	return pass ? 0 : -EINVAL;
}

static int check_trylock(int cpu)
{
	struct peer w = { .sem = &static_sem, .probe = true };
	struct peer r = { .sem = &static_sem, .probe = true };
	bool pass;

	if (!down_read_trylock(&static_sem))
		return result("trylock", false);
	up_read(&static_sem);
	if (!down_write_trylock(&static_sem))
		return result("trylock", false);
	pass = !start_peer(&w, cpu) &&
		wait_for_completion_timeout(&w.finished, WAIT_TIME) &&
		!w.read_try && !w.write_try;
	up_write(&static_sem);
	stop_peer(&w);
	if (!pass)
		return result("trylock", false);

	down_read(&static_sem);
	pass = !start_peer(&r, cpu) &&
		wait_for_completion_timeout(&r.finished, WAIT_TIME) &&
		r.read_try == 1 && !r.write_try;
	up_read(&static_sem);
	stop_peer(&r);
	return result("trylock", pass && !rwsem_is_locked(&static_sem));
}

static int check_readers(int cpu)
{
	struct rw_semaphore sem;
	struct peer r = { .sem = &sem, .state = TASK_UNINTERRUPTIBLE };
	struct peer w = { .sem = &sem, .state = TASK_UNINTERRUPTIBLE, .write = true,
			  .fifo = true };
	int before, held, after, remote_held = 0;
	bool pass;

	init_rwsem(&sem);
	down_read(&sem);
	before = READ_ONCE(current->prio);
	pass = !start_peer(&r, cpu) &&
		wait_for_completion_timeout(&r.finished, WAIT_TIME) &&
		!start_peer(&w, cpu) && blocked_on_sem(&w);
	held = READ_ONCE(current->prio);
	if (pass)
		remote_held = READ_ONCE(r.task->prio);
	up_read(&sem);
	after = READ_ONCE(current->prio);
	/* The writer must still be queued after only the first reader exits. */
	if (pass)
		pass = blocked_on_sem(&w);
	stop_peer(&r);
	if (pass)
		pass = wait_for_completion_timeout(&w.finished, WAIT_TIME);
	stop_peer(&w);
	if (pass)
		pass = w.acquire_ns >= r.release_ns && w.prio < before;
	pr_info("RWT_PRIO,writer_vs_two_readers,H=%d,L=%d/%d/%d,R=%d/%d,cpus=%d/%d\n",
		w.prio, before, held, after, r.prio, remote_held, task_cpu(current), r.cpu);
	if (!pass)
		pr_err("RWT_READERS,reader_release_ns=%llu,writer_acquire_ns=%llu\n",
		       r.release_ns, w.acquire_ns);
	return result("parallel_readers", pass && held == before && after == before &&
		      remote_held == r.prio && r.cpu == cpu && !rwsem_is_locked(&sem));
}

static int check_writers(int cpu, bool pi)
{
	struct rw_semaphore sem;
	struct peer a = { .sem = &sem, .write = true, .state = TASK_UNINTERRUPTIBLE };
	struct peer b = { .sem = &sem, .write = true, .state = TASK_UNINTERRUPTIBLE };
	bool pass;

	if (pi)
		init_rwsem_pi(&sem);
	else
		init_rwsem(&sem);
	down_write(&sem);
	pass = !start_peer(&a, cpu) && blocked_on_sem(&a) &&
		!start_peer(&b, cpu) && blocked_on_sem(&b);
	downgrade_write(&sem);
	if (pass && pi)
		pass = rwsem_is_contended(&sem);
	if (pass)
		pass = blocked_on_sem(&a) && blocked_on_sem(&b);
	up_read(&sem);
	/* Do not assume the writer selected first. Allow either to leave. */
	if (a.task)
		complete(&a.release);
	if (b.task)
		complete(&b.release);
	if (pass) {
		pass = wait_for_completion_timeout(&a.finished, WAIT_TIME) &&
		       wait_for_completion_timeout(&b.finished, WAIT_TIME);
	}
	stop_peer(&a);
	stop_peer(&b);
	return result(pi ? "pi_downgrade_queued_writers" : "downgrade_and_writers", pass &&
		      (a.release_ns <= b.acquire_ns || b.release_ns <= a.acquire_ns) &&
		      !rwsem_is_locked(&sem));
}

static int check_signals(int cpu, bool write, int state, const char *name)
{
	struct rw_semaphore sem;
	struct peer p = { .sem = &sem, .write = write, .state = state };
	bool pass;

	init_rwsem(&sem);
	down_write(&sem);
	pass = !start_peer(&p, cpu) && blocked_on_sem(&p) &&
		!send_sig(SIGUSR1, p.task, 1);
	if (pass && state == TASK_KILLABLE) {
		pass = !wait_for_completion_timeout(&p.finished, msecs_to_jiffies(30)) &&
		       blocked_on_sem(&p) && !send_sig(SIGKILL, p.task, 1);
	}
	if (pass)
		pass = wait_for_completion_timeout(&p.finished, WAIT_TIME) && p.ret == -EINTR;
	up_write(&sem);
	stop_peer(&p);
	if (pass && down_write_trylock(&sem))
		up_write(&sem);
	else
		pass = false;
	return result(name, pass && !rwsem_is_locked(&sem));
}

static int check_non_owner(int cpu, struct rw_semaphore *sem, const char *name)
{
	struct peer w = { .sem = sem, .write = true, .state = TASK_UNINTERRUPTIBLE };
	struct peer release = { .sem = sem, .release_non_owner = true };
	bool pass;
#ifdef CONFIG_RWSEM_PI_SCHED_BOOST
	unsigned int slots = current->rwsem_boost_nr;
#endif

	down_read_non_owner(sem);
	pass = rwsem_is_locked(sem);
#ifdef CONFIG_RWSEM_PI_SCHED_BOOST
	pass &= current->rwsem_boost_nr == slots;
#endif
	pass = pass && !start_peer(&w, cpu) && blocked_on_sem(&w);
	if (!pass || start_peer(&release, cpu)) {
		up_read_non_owner(sem);
		pass = false;
	} else {
		pass = wait_for_completion_timeout(&release.finished, WAIT_TIME) &&
		       wait_for_completion_timeout(&w.finished, WAIT_TIME);
	}
	stop_peer(&release);
	stop_peer(&w);
	return result(name, pass && !rwsem_is_locked(sem));
}

static int check_no_pi(int cpu, bool write, const char *name)
{
	struct rw_semaphore sem;
	struct peer h = { .sem = &sem, .write = !write, .fifo = true,
			  .state = TASK_UNINTERRUPTIBLE };
	int before, held, after;
	u64 release_ns;
	bool pass;

	init_rwsem(&sem);
	if (write)
		down_write(&sem);
	else
		down_read(&sem);
	before = READ_ONCE(current->prio);
	pass = !start_peer(&h, cpu) && blocked_on_sem(&h);
	held = READ_ONCE(current->prio);
	/* Deliberately sleep while holding the semaphore; this is not CPU work. */
	msleep(10);
	pass &= !h.task || !completion_done(&h.finished);
	release_ns = ktime_get_ns();
	if (write)
		up_write(&sem);
	else
		up_read(&sem);
	after = READ_ONCE(current->prio);
	if (pass)
		pass = wait_for_completion_timeout(&h.finished, WAIT_TIME);
	stop_peer(&h);
	pr_info("RWT_WAIT,%s,H=%d,L=%d/%d/%d,wait_ns=%llu\n", name, h.prio,
		before, held, after, h.acquire_ns - h.request_ns);
	return result(name, pass && h.prio < before && held == before && after == before &&
		      h.acquire_ns >= release_ns && !rwsem_is_locked(&sem));
}

static int check_interference(int cpu, bool write, bool interfere, int round)
{
	struct rw_semaphore sem;
	struct peer h = { .sem = &sem, .write = !write, .fifo = true,
			  .state = TASK_UNINTERRUPTIBLE };
	struct peer m = { .state = TASK_UNINTERRUPTIBLE, .medium = true };
	int before, held, after;
	u64 owner_work, owner_release;
	bool pass = true;

	if (interfere) {
		if (start_peer(&m, cpu))
			return -ENOMEM;
		pass = wait_for_completion_timeout(&m.started, WAIT_TIME);
	}
	init_rwsem(&sem);
	if (write)
		down_write(&sem);
	else
		down_read(&sem);
	before = READ_ONCE(current->prio);
	pass = pass && !start_peer(&h, cpu) && blocked_on_sem(&h);
	held = READ_ONCE(current->prio);
	/* H is asleep on sem; waking FIFO M here preempts this runnable owner. */
	if (pass && interfere)
		complete(&m.release);
	owner_work = ktime_get_ns();
	busy_ns(2000000);
	owner_release = ktime_get_ns();
	if (write)
		up_write(&sem);
	else
		up_read(&sem);
	after = READ_ONCE(current->prio);
	if (pass)
		pass = wait_for_completion_timeout(&h.finished, WAIT_TIME);
	stop_peer(&h);
	stop_peer(&m);
	pass = pass && held == before && after == before && h.prio < before &&
	       h.request_ns <= owner_work && owner_release <= h.acquire_ns;
	if (interfere)
		pass = pass && h.prio < m.prio && m.prio < before &&
		       h.request_ns <= m.request_ns && m.release_ns <= owner_work;
	pr_info("RWT_INTERFERENCE,%s,%d,%d,H=%d,M=%d,L=%d/%d/%d,wait_ns=%llu,medium_ns=%llu,%s\n",
		write ? "reader_vs_writer" : "writer_vs_reader", round, interfere,
		h.prio, m.prio, before, held, after, h.acquire_ns - h.request_ns,
		m.release_ns - m.request_ns, pass ? "PASS" : "FAIL");
	return pass ? 0 : -EINVAL;
}

static bool real_pi_edge(struct peer *waiter, struct task_struct *owner)
{
	unsigned long flags;
	bool donated;

	if (!blocked_on_sem(waiter) || !READ_ONCE(waiter->task->pi_blocked_on))
		return false;
	raw_spin_lock_irqsave(&owner->pi_lock, flags);
	donated = owner->pi_top_task == waiter->task;
	raw_spin_unlock_irqrestore(&owner->pi_lock, flags);
	return donated;
}

#ifdef CONFIG_RWSEM_PI
static struct task_struct *gate_owner(struct rw_semaphore *sem)
{
	/* Mask both the gate's WAITERS bit and the backend tag. */
	unsigned long word = (unsigned long)READ_ONCE(sem->pi.gate.owner);

	return (struct task_struct *)(word & ~(RT_MUTEX_PI_TAG | 1UL));
}

static int check_pi_drain(int cpu)
{
	struct rw_semaphore sem;
	struct peer r = { .sem = &sem, .state = TASK_UNINTERRUPTIBLE };
	struct peer w = { .sem = &sem, .state = TASK_UNINTERRUPTIBLE,
			  .write = true, .fifo = true };
	struct peer newcomer = { .sem = &sem, .state = TASK_UNINTERRUPTIBLE };
	int base, reader_prio, owner_prio;
	bool parallel, drain, gate_wait, last, pass;

	init_rwsem_pi(&sem);
	down_read(&sem);
	base = READ_ONCE(current->prio);
	parallel = !start_peer(&r, cpu) &&
		   wait_for_completion_timeout(&r.finished, WAIT_TIME) &&
		   atomic_read(&sem.pi.readers) == RWSEM_PI_READER_BIAS + 2 &&
		   !rwsem_is_contended(&sem);
	drain = parallel && !start_peer(&w, cpu) && blocked_on_sem(&w) &&
		atomic_read(&sem.pi.readers) == 2 &&
		rwsem_is_contended(&sem) &&
		gate_owner(&sem) == w.task && !READ_ONCE(w.task->pi_blocked_on);
	reader_prio = parallel ? READ_ONCE(r.task->prio) : -1;
	owner_prio = READ_ONCE(current->prio);
	gate_wait = drain && !start_peer(&newcomer, cpu) && real_pi_edge(&newcomer, w.task);
	up_read(&sem);
	last = gate_wait && blocked_on_sem(&w) && atomic_read(&sem.pi.readers) == 1 &&
	       !completion_done(&newcomer.finished);
	stop_peer(&r);
	pass = last && wait_for_completion_timeout(&w.finished, WAIT_TIME) &&
	       atomic_read(&sem.pi.readers) == RWSEM_PI_WRITER_BIAS &&
	       !completion_done(&newcomer.finished);
	stop_peer(&w);
	pass = pass && wait_for_completion_timeout(&newcomer.finished, WAIT_TIME);
	stop_peer(&newcomer);
	pass = pass && w.acquire_ns >= r.release_ns && newcomer.acquire_ns >= w.release_ns &&
	       w.prio < base && owner_prio == base && reader_prio == r.prio &&
	       atomic_read(&sem.pi.readers) == RWSEM_PI_READER_BIAS &&
	       !rt_mutex_is_locked(&sem.pi.gate);
	pr_info("RWT_PI_DRAIN,parallel=%d,drain=%d,gate=%d,last=%d,H=%d,L=%d/%d,R=%d/%d,%s\n",
		parallel, drain, gate_wait, last, w.prio, base, owner_prio, r.prio,
		reader_prio, pass ? "PASS" : "FAIL");
	return pass ? 0 : -EINVAL;
}

static int check_pi_gate(int cpu, bool write, int state, const char *name)
{
	struct rw_semaphore sem;
	struct peer h = { .sem = &sem, .write = write, .fifo = true, .state = state };
	struct peer m = { .state = TASK_UNINTERRUPTIBLE, .medium = true };
	bool cancel = state != TASK_UNINTERRUPTIBLE;
	bool blocked, pass, ignored_usr1 = false, clean = false;
	unsigned long flags;
	int base, held, after;
	u64 release;

	if (!cancel) {
		if (start_peer(&m, task_cpu(current)))
			return -ENOMEM;
		if (!wait_for_completion_timeout(&m.started, WAIT_TIME)) {
			stop_peer(&m);
			return -ETIMEDOUT;
		}
	}
	init_rwsem_pi(&sem);
	down_write(&sem);
	base = READ_ONCE(current->prio);
	blocked = !rwsem_is_contended(&sem) &&
		  !start_peer(&h, cpu) && real_pi_edge(&h, current) &&
		  rwsem_is_contended(&sem);
	held = READ_ONCE(current->prio);
	pass = blocked;
	if (pass && cancel) {
		pass = !send_sig(SIGUSR1, h.task, 1);
		if (pass && state == TASK_KILLABLE) {
			ignored_usr1 = !wait_for_completion_timeout(&h.finished, msecs_to_jiffies(30)) &&
				       real_pi_edge(&h, current) && READ_ONCE(current->prio) == held;
			pass = ignored_usr1 && !send_sig(SIGKILL, h.task, 1);
		}
		pass = pass && wait_for_completion_timeout(&h.finished, WAIT_TIME) && h.ret == -EINTR;
		raw_spin_lock_irqsave(&current->pi_lock, flags);
		clean = RB_EMPTY_ROOT(&current->pi_waiters.rb_root) && !current->pi_top_task;
		raw_spin_unlock_irqrestore(&current->pi_lock, flags);
		pass = pass && clean && !READ_ONCE(h.task->pi_blocked_on) &&
		       atomic_read(&sem.pi.readers) == RWSEM_PI_WRITER_BIAS &&
		       !rwsem_is_contended(&sem) &&
		       gate_owner(&sem) == current && READ_ONCE(current->prio) == base;
	}
	if (pass && !cancel) {
		complete(&m.release);
		busy_ns(2000000);
	}
	release = ktime_get_ns();
	up_write(&sem);
	after = READ_ONCE(current->prio);
	if (!cancel)
		pass = pass && wait_for_completion_timeout(&h.finished, WAIT_TIME) &&
		       wait_for_completion_timeout(&m.finished, WAIT_TIME) &&
		       h.acquire_ns >= release && !h.ret && h.prio < m.prio &&
		       m.prio < base && m.cpu == task_cpu(current) && m.request_ns >= release;
	stop_peer(&h);
	stop_peer(&m);
	pass = pass && held == h.prio && held < base && after == base &&
	       atomic_read(&sem.pi.readers) == RWSEM_PI_READER_BIAS &&
	       !rt_mutex_is_locked(&sem.pi.gate);
	pr_info("RWT_PI_GATE,%s,cpus=%d/%d,H=%d,L=%d/%d/%d,blocked=%d,ret=%d,ignored_usr1=%d,clean=%d,M=%d,M_after_release=%d,%s\n",
		name, task_cpu(current), h.cpu, h.prio, base, held, after, blocked,
		h.ret, ignored_usr1, clean, m.prio, !cancel && m.request_ns >= release,
		pass ? "PASS" : "FAIL");
	return pass ? 0 : -EINVAL;
}

static int check_pi_drain_cancel(int cpu)
{
	struct rw_semaphore sem;
	struct peer w = { .sem = &sem, .state = TASK_KILLABLE, .write = true, .fifo = true };
	struct peer r = { .sem = &sem, .state = TASK_UNINTERRUPTIBLE };
	bool drain, ignored_usr1 = false, restored = false, pass;
	int base, held;

	init_rwsem_pi(&sem);
	down_read(&sem);
	base = READ_ONCE(current->prio);
	drain = !start_peer(&w, cpu) && blocked_on_sem(&w) &&
		atomic_read(&sem.pi.readers) == 1 && gate_owner(&sem) == w.task &&
		!READ_ONCE(w.task->pi_blocked_on);
	held = READ_ONCE(current->prio);
	if (drain && !send_sig(SIGUSR1, w.task, 1))
		ignored_usr1 = !wait_for_completion_timeout(&w.finished, msecs_to_jiffies(30)) &&
			       blocked_on_sem(&w) && atomic_read(&sem.pi.readers) == 1;
	if (ignored_usr1 && !send_sig(SIGKILL, w.task, 1))
		restored = wait_for_completion_timeout(&w.finished, WAIT_TIME) && w.ret == -EINTR &&
			   atomic_read(&sem.pi.readers) == RWSEM_PI_READER_BIAS + 1 &&
			   !rt_mutex_is_locked(&sem.pi.gate) && !READ_ONCE(w.task->pi_blocked_on);
	/* A new reader can enter before the original reader releases. */
	pass = restored && !start_peer(&r, cpu) &&
	       wait_for_completion_timeout(&r.finished, WAIT_TIME) &&
	       atomic_read(&sem.pi.readers) == RWSEM_PI_READER_BIAS + 2;
	up_read(&sem);
	stop_peer(&w);
	stop_peer(&r);
	pass = pass && w.prio < base && held == base &&
	       atomic_read(&sem.pi.readers) == RWSEM_PI_READER_BIAS;
	pr_info("RWT_PI_CANCEL,drain=%d,ignored_usr1=%d,restored=%d,L=%d/%d,H=%d,ret=%d,%s\n",
		drain, ignored_usr1, restored, base, held, w.prio, w.ret, pass ? "PASS" : "FAIL");
	return pass ? 0 : -EINVAL;
}

static int check_pi_downgrade(int cpu)
{
	struct rw_semaphore sem;
	struct peer w = { .sem = &sem, .state = TASK_UNINTERRUPTIBLE, .write = true };
	struct peer probe = { .sem = &sem, .probe = true };
	struct peer reader = { .sem = &sem, .probe = true };
	bool pass;

	init_rwsem_pi(&sem);
	if (!down_write_trylock(&sem))
		return result("rtbase_downgrade", false);
	pass = !start_peer(&probe, cpu) && wait_for_completion_timeout(&probe.finished, WAIT_TIME) &&
	       !probe.read_try && !probe.write_try;
	downgrade_write(&sem);
	pass = pass && atomic_read(&sem.pi.readers) == RWSEM_PI_READER_BIAS + 1 &&
	       !start_peer(&reader, cpu) && wait_for_completion_timeout(&reader.finished, WAIT_TIME) &&
	       reader.read_try && !reader.write_try &&
	       atomic_read(&sem.pi.readers) == RWSEM_PI_READER_BIAS + 1;
	pass = pass && !start_peer(&w, cpu) && blocked_on_sem(&w) &&
	       atomic_read(&sem.pi.readers) == 1 && gate_owner(&sem) == w.task;
	up_read(&sem);
	pass = pass && wait_for_completion_timeout(&w.finished, WAIT_TIME);
	stop_peer(&w);
	stop_peer(&reader);
	stop_peer(&probe);
	pass = pass && atomic_read(&sem.pi.readers) == RWSEM_PI_READER_BIAS &&
	       !rt_mutex_is_locked(&sem.pi.gate);
	return result("rtbase_downgrade", pass);
}

struct mixed_chain {
	struct mutex mutex;
	struct rw_semaphore rwsem;
	struct peer low;
	bool rwsem_at_root;
	int at_handoff, after_root, after_outer;
};

static int mixed_chain_low(void *arg)
{
	struct peer *low = arg;
	struct mixed_chain *s = container_of(low, struct mixed_chain, low);

	sched_set_fifo_low(current);
	low->prio = READ_ONCE(current->prio);
	low->cpu = task_cpu(current);
	if (s->rwsem_at_root)
		mutex_lock(&s->mutex);
	else
		down_write(&s->rwsem);
	complete_all(&low->started);
	if (s->rwsem_at_root)
		down_write(&s->rwsem);
	else
		mutex_lock(&s->mutex);
	s->at_handoff = READ_ONCE(current->prio);
	if (s->rwsem_at_root)
		up_write(&s->rwsem);
	else
		mutex_unlock(&s->mutex);
	s->after_root = READ_ONCE(current->prio);
	low->release_ns = ktime_get_ns();
	if (s->rwsem_at_root)
		mutex_unlock(&s->mutex);
	else
		up_write(&s->rwsem);
	s->after_outer = READ_ONCE(current->prio);
	complete(&low->finished);
	return 0;
}

static int check_mixed_chain(int cpu, bool rwsem_at_root)
{
	struct mixed_chain s = { .low.state = TASK_UNINTERRUPTIBLE, .rwsem_at_root = rwsem_at_root };
	struct peer h = { .fifo = true, .state = TASK_UNINTERRUPTIBLE };
	bool lx, hl, lx_again, pass;
	int base, middle, high, after;

	/* The two independent hierarchies use distinct lockdep classes. */
	if (rwsem_at_root) {
		mutex_init_pi(&s.mutex);
		init_rwsem_pi(&s.rwsem);
		h.mixed_mutex = &s.mutex;
		down_write(&s.rwsem);
	} else {
		mutex_init_pi(&s.mutex);
		init_rwsem_pi(&s.rwsem);
		h.sem = &s.rwsem;
		mutex_lock(&s.mutex);
	}
	base = READ_ONCE(current->prio);
	lx = !start_worker(&s.low, cpu, mixed_chain_low) && real_pi_edge(&s.low, current);
	middle = READ_ONCE(current->prio);
	hl = lx && !start_peer(&h, cpu) && real_pi_edge(&h, s.low.task);
	lx_again = hl && real_pi_edge(&s.low, current);
	high = READ_ONCE(current->prio);
	pass = lx_again && READ_ONCE(s.low.task->prio) == h.prio;
	if (rwsem_at_root)
		up_write(&s.rwsem);
	else
		mutex_unlock(&s.mutex);
	after = READ_ONCE(current->prio);
	pass = pass && wait_for_completion_timeout(&s.low.finished, WAIT_TIME) &&
	       wait_for_completion_timeout(&h.finished, WAIT_TIME);
	stop_peer(&h);
	stop_peer(&s.low);
	pass = pass && h.cpu == cpu && s.low.cpu == cpu && h.prio < s.low.prio &&
	       s.low.prio < base && middle == s.low.prio && high == h.prio && after == base &&
	       s.at_handoff == h.prio && s.after_root == h.prio && s.after_outer == s.low.prio &&
	       s.low.release_ns <= h.acquire_ns && !mutex_is_locked(&s.mutex) &&
	       !rt_mutex_is_locked(&s.rwsem.pi.gate);
	pr_info("RWT_MIXED_CHAIN,%d,cpus=%d/%d/%d,X=%d/%d/%d/%d,L=%d/%d/%d/%d,H=%d,edges=%d/%d/%d,%s\n",
		rwsem_at_root, task_cpu(current), s.low.cpu, h.cpu, base, middle, high, after,
		s.low.prio, s.at_handoff, s.after_root, s.after_outer, h.prio, lx, hl, lx_again,
		pass ? "PASS" : "FAIL");
	mutex_destroy(&s.mutex);
	return pass ? 0 : -EINVAL;
}

#endif /* CONFIG_RWSEM_PI */

static int suite;
static int readers = -1, writers = -1;
static bool pi_mode, boost_mode;
#ifdef CONFIG_RWSEM_PI_SCHED_BOOST
static int rounds = 5;
static bool dense_rq, mixed_hold;
module_param(dense_rq, bool, 0444);
module_param(mixed_hold, bool, 0444);
module_param(rounds, int, 0444);
#endif
module_param(suite, int, 0444);
module_param(readers, int, 0444);
module_param(pi_mode, bool, 0444);
module_param(writers, int, 0444);
module_param(boost_mode, bool, 0444);
MODULE_PARM_DESC(suite, "0=functional, 1=pressure, 2=throughput, 3=interference, 4=mixed chain, 5=uncontended");
MODULE_PARM_DESC(pi_mode, "Use init_rwsem_pi in performance suites");
MODULE_PARM_DESC(readers, "Suite 2 reader count (-1 runs the full sequence)");

static void init_comparison_sem(struct rw_semaphore *sem)
{
#ifdef CONFIG_RWSEM_PI_SCHED_BOOST
	if (boost_mode) {
		init_rwsem_pi_boost(sem);
		return;
	}
#endif
	if (pi_mode)
		init_rwsem_pi(sem);
	else
		init_rwsem(sem);
}

#define LOAD_WORKERS 8
#define LOAD_OPS 25000
#define PRESSURE_NS (20ULL * NSEC_PER_SEC)
struct comparison_load {
	struct rw_semaphore sem;
	struct completion start;
	atomic_t readers, writers;
	u64 start_ns;
};
struct comparison_worker {
	struct comparison_load *load;
	struct task_struct *task;
	struct completion done;
	bool write;
	int cpu, peak, bad;
	u64 ops, max_wait, finish_ns, cpu_ns, wait_ns, hold_ns;
	u32 wait_hist[32];
};

static int comparison_worker(void *arg)
{
	struct comparison_worker *p = arg;
	struct comparison_load *s = p->load;
	bool pressure = suite == 1;
	u64 u0, k0, u1, k1, requested, acquired;

	wait_for_completion(&s->start);
	task_cputime_adjusted(current, &u0, &k0);
	while (!kthread_should_stop()) {
		requested = ktime_get_ns();
		if (pressure ? requested - s->start_ns >= PRESSURE_NS : p->ops >= LOAD_OPS)
			break;
		if (p->write)
			down_write(&s->sem);
		else
			down_read(&s->sem);
		acquired = ktime_get_ns();
		if (pressure) {
			if (p->write) {
				if (atomic_inc_return(&s->writers) != 1 || atomic_read(&s->readers))
					p->bad++;
			} else {
				p->peak = max(p->peak, atomic_inc_return(&s->readers));
				if (atomic_read(&s->writers))
					p->bad++;
			}
		}
		if (pressure && !(p->ops % 128))
			usleep_range(100, 200);
		else
			busy_ns(2500);
		if (writers >= 0) {
			u64 wait = acquired - requested;

			p->wait_ns += wait;
			if (p->write)
				p->wait_hist[min(31, ilog2(wait | 1))]++;
			else
				p->hold_ns += ktime_get_ns() - acquired;
		}
		if (p->write) {
			if (pressure)
				atomic_dec(&s->writers);
			up_write(&s->sem);
		} else {
			if (pressure)
				atomic_dec(&s->readers);
			up_read(&s->sem);
		}
		p->max_wait = max(p->max_wait, acquired - requested);
		p->ops++;
		cond_resched();
	}
	p->finish_ns = ktime_get_ns();
	task_cputime_adjusted(current, &u1, &k1);
	p->cpu_ns = u1 - u0 + k1 - k0;
	complete(&p->done);
	return 0;
}

static int comparison_load(int nr_readers)
{
	struct comparison_load s = { };
	struct comparison_worker *workers;
	int i, n, cpu = cpumask_first(cpu_online_mask), peak = 0, errors = 0;
	int count = writers < 0 ? LOAD_WORKERS : nr_readers + writers;
	u64 end = 0;

	workers = kcalloc(count, sizeof(*workers), GFP_KERNEL);
	if (!workers)
		return -ENOMEM;
	init_completion(&s.start);
	init_comparison_sem(&s.sem);
	for (i = 0; i < count; i++) {
		struct comparison_worker *p = &workers[i];

		p->load = &s;
		p->write = i >= nr_readers;
		p->cpu = cpu;
		init_completion(&p->done);
		p->task = kthread_create(comparison_worker, p, "rwcompare/%d", i);
		if (IS_ERR(p->task))
			break;
		get_task_struct(p->task);
		kthread_bind(p->task, cpu);
		wake_up_process(p->task);
		cpu = cpumask_next(cpu, cpu_online_mask);
		if (cpu >= nr_cpu_ids)
			cpu = cpumask_first(cpu_online_mask);
	}
	n = i;
	s.start_ns = ktime_get_ns();
	complete_all(&s.start);
	for (i = 0; i < n; i++) {
		struct comparison_worker *p = &workers[i];

		if (n == count)
			wait_for_completion(&p->done);
		kthread_stop(p->task);
		put_task_struct(p->task);
		end = max(end, p->finish_ns);
		peak = max(peak, p->peak);
		errors += p->bad + !p->ops;
		pr_info("RWC_WORK,%d,%d,%d,%d,%d,%llu,%llu,%llu,%d\n", pi_mode, nr_readers,
			i, p->cpu, p->write, p->ops, p->max_wait, p->cpu_ns, p->bad);
		if (writers >= 0) {
			int b;

			pr_info("RWT_BOOST_LOAD_WORK,%d,%d,%d,%d,%d,%llu,%llu,%llu\n",
				boost_mode, nr_readers, writers, i, p->write,
				p->ops, p->wait_ns, p->hold_ns);
			if (p->write)
				for (b = 0; b < ARRAY_SIZE(p->wait_hist); b++)
					if (p->wait_hist[b])
						pr_info("RWT_BOOST_HIST,%d,%d,%d,%d,%u\n",
							boost_mode, nr_readers, writers, b, p->wait_hist[b]);
		}
	}
	kfree(workers);
	if (n != count)
		return -ENOMEM;
	errors += atomic_read(&s.readers) != 0 || atomic_read(&s.writers) != 0;
	errors += suite == 1 && num_online_cpus() > 1 &&
		  peak < 2;
	pr_info("RWC_LOAD,%d,%d,%llu,%d,%d\n", pi_mode, nr_readers, end - s.start_ns, peak, errors);
	return errors ? -EINVAL : 0;
}

static int comparison_interference(int cpu, bool write, bool interfere, int round)
{
	struct rw_semaphore sem;
	struct peer h = { .write = !write, .fifo = true, .state = TASK_UNINTERRUPTIBLE };
	struct peer m = { .state = TASK_UNINTERRUPTIBLE, .medium = true };
	bool gate, drain;
	int base, boosted, after;
	u64 medium_ready, release;
	bool pass = true;

	init_comparison_sem(&sem);
	h.sem = &sem;
	gate = rwsem_uses_pi(&sem) && write;
	drain = rwsem_uses_pi(&sem) && !write;
	if (interfere) {
		if (start_peer(&m, cpu))
			return -ENOMEM;
		pass = wait_for_completion_timeout(&m.started, WAIT_TIME);
	}
	if (write)
		down_write(&sem);
	else
		down_read(&sem);
	base = READ_ONCE(current->prio);
	pass = pass && !start_peer(&h, cpu) &&
	       (gate ? real_pi_edge(&h, current) : blocked_on_sem(&h));
#ifdef CONFIG_RWSEM_PI
	if (drain)
		pass = pass && atomic_read(&sem.pi.readers) == 1 &&
		       gate_owner(&sem) == h.task && !READ_ONCE(h.task->pi_blocked_on);
#endif
	boosted = READ_ONCE(current->prio);
	medium_ready = ktime_get_ns();
	if (interfere)
		complete(&m.release);
	busy_ns(2000000);
	release = ktime_get_ns();
	if (write)
		up_write(&sem);
	else
		up_read(&sem);
	after = READ_ONCE(current->prio);
	pass = pass && wait_for_completion_timeout(&h.finished, WAIT_TIME) &&
	       (!interfere || wait_for_completion_timeout(&m.finished, WAIT_TIME));
	stop_peer(&h);
	stop_peer(&m);
	pass = pass && h.prio < base && boosted == (gate ? h.prio : base) &&
	       after == base && h.request_ns <= release && release <= h.acquire_ns;
	if (interfere)
		pass = pass && h.prio < m.prio && m.prio < base &&
		       (gate ? h.acquire_ns <= m.request_ns : m.release_ns <= release);
	pr_info("RWC_LATENCY,%d,%d,%d,%d,%s,%d,%d,%d,%d,%d,%d,%d,%llu,%llu,%llu,%llu,%llu,%s\n",
		pi_mode, round, write, interfere, gate ? "WAIT_GATE" : (drain ? "DRAIN" : "NATIVE"),
		task_pid_nr(current), h.tid, m.tid, h.prio, base, boosted, after, h.request_ns, h.acquire_ns,
		medium_ready, m.request_ns, m.release_ns, pass ? "PASS" : "FAIL");
	return pass ? 0 : -EINVAL;
}

static int check_initializers(void)
{
	struct rw_semaphore tagged, plain;
	bool pass;

	init_rwsem_pi(&tagged);
	init_rwsem(&plain);
	pass = rwsem_uses_pi(&tagged) == IS_ENABLED(CONFIG_RWSEM_PI) &&
	       rwsem_uses_pi(&static_pi_sem) == IS_ENABLED(CONFIG_RWSEM_PI) &&
	       !rwsem_uses_pi(&plain) && !rwsem_uses_pi(&static_sem) &&
	       !rwsem_is_locked(&static_pi_sem) && !rwsem_is_contended(&static_pi_sem);
	down_write(&static_pi_sem);
	pass &= rwsem_is_locked(&static_pi_sem);
	downgrade_write(&static_pi_sem);
	up_read(&static_pi_sem);
	pass &= !rwsem_is_locked(&static_pi_sem) && !rwsem_is_contended(&static_pi_sem);
	return result("initializers", pass);
}

static int check_nested(void)
{
	struct rw_semaphore sem[2];
	struct mutex nest;
	bool pass = true;
	int i;

	for (i = 0; i < ARRAY_SIZE(sem); i++)
		init_rwsem_pi(&sem[i]);
	down_read_nested(&sem[0], 0);
	if (!down_read_killable_nested(&sem[1], 1))
		up_read(&sem[1]);
	else
		pass = false;
	up_read(&sem[0]);
	down_write_nested(&sem[0], 0);
	if (!down_write_killable_nested(&sem[1], 1))
		up_write(&sem[1]);
	else
		pass = false;
	up_write(&sem[0]);
	mutex_init(&nest);
	mutex_lock(&nest);
	down_write_nest_lock(&sem[0], &nest);
	down_write_nest_lock(&sem[1], &nest);
	up_write(&sem[1]);
	up_write(&sem[0]);
	mutex_unlock(&nest);
	mutex_destroy(&nest);
	return result("nested", pass && !rwsem_is_locked(&sem[0]) && !rwsem_is_locked(&sem[1]));
}

static int uncontended(void)
{
	struct rw_semaphore sem;
	const int pairs = 100000;
	int round, write, i;
	unsigned long flags;
	u64 elapsed;

	init_comparison_sem(&sem);
	for (round = 0; round <= 31; round++) {
		for (write = 0; write < 2; write++) {
			/* Do not disable preemption: down_*() is a sleeping API. */
			elapsed = ktime_get_ns();
			if (write) {
				for (i = 0; i < pairs; i++) {
					down_write(&sem);
					up_write(&sem);
				}
			} else {
				for (i = 0; i < pairs; i++) {
					down_read(&sem);
					up_read(&sem);
				}
			}
			elapsed = ktime_get_ns() - elapsed;
			if (round)
				pr_info("RWC_PAIR,%d,%d,%d,%d,%llu\n", pi_mode, round, write, pairs, elapsed);
		}
	}
	local_irq_save(flags);
	/* A task-context trylock must preserve its incoming interrupt state. */
	i = down_write_trylock(&sem);
	if (i)
		up_write(&sem);
	write = irqs_disabled();
	local_irq_restore(flags);
	return result("uncontended", i && write && !rwsem_is_locked(&sem));
}

#ifdef CONFIG_RWSEM_PI
static int check_pi_helpers(void)
{
	struct rw_semaphore sem;
	const struct { int count; unsigned long gate_owner; bool locked, contended; } states[] = {
		{ RWSEM_PI_READER_BIAS, RT_MUTEX_PI_TAG, false, false },
		{ RWSEM_PI_READER_BIAS + 2, RT_MUTEX_PI_TAG, true, false },
		{ RWSEM_PI_READER_BIAS + 1, RT_MUTEX_PI_TAG | RT_MUTEX_HAS_WAITERS, true, true },
		{ 2, RT_MUTEX_PI_TAG, true, true },
		{ 0, RT_MUTEX_PI_TAG, true, false },
		{ 0, RT_MUTEX_PI_TAG | RT_MUTEX_HAS_WAITERS, true, true },
		{ RWSEM_PI_WRITER_BIAS, RT_MUTEX_PI_TAG, true, false },
		{ RWSEM_PI_WRITER_BIAS, RT_MUTEX_PI_TAG | RT_MUTEX_HAS_WAITERS, true, true },
	};
	bool pass = true;
	int i;

	init_rwsem_pi(&sem);
	/* Private fixture: includes DRAIN(0), which is transient on real locks. */
	for (i = 0; i < ARRAY_SIZE(states); i++) {
		atomic_set(&sem.pi.readers, states[i].count);
		WRITE_ONCE(sem.pi.gate.owner, (struct task_struct *)states[i].gate_owner);
		pass &= rwsem_is_locked(&sem) == states[i].locked &&
			rwsem_is_contended(&sem) == states[i].contended;
		pr_info("RWT_PI_STATE,%d,%d,%lu,%d,%d\n", i, states[i].count,
			states[i].gate_owner, rwsem_is_locked(&sem),
			rwsem_is_contended(&sem));
	}
	return result("pi_helpers", pass);
}

static int check_interruptible_reader_during_drain(int cpu)
{
	struct rw_semaphore sem;
	struct peer w = { .sem = &sem, .write = true, .state = TASK_KILLABLE };
	struct peer r = { .sem = &sem, .fifo = true, .state = TASK_INTERRUPTIBLE };
	bool drain, wait_gate, canceled = false, finished = false, pass;
	int base = READ_ONCE(current->prio);

	init_rwsem_pi(&sem);
	down_read(&sem);
	drain = !start_peer(&w, cpu) && blocked_on_sem(&w) &&
		gate_owner(&sem) == w.task && atomic_read(&sem.pi.readers) == 1 &&
		!READ_ONCE(w.task->pi_blocked_on);
	wait_gate = drain && !start_peer(&r, cpu) && real_pi_edge(&r, w.task) &&
		    READ_ONCE(w.task->prio) == r.prio && READ_ONCE(current->prio) == base;
	if (wait_gate && !send_sig(SIGUSR1, r.task, 1)) {
		canceled = wait_for_completion_timeout(&r.finished, WAIT_TIME) &&
			   r.ret == -EINTR && !READ_ONCE(r.task->pi_blocked_on) &&
			   !READ_ONCE(w.task->pi_top_task) && READ_ONCE(w.task->prio) == w.prio &&
			   gate_owner(&sem) == w.task && atomic_read(&sem.pi.readers) == 1 &&
			   !completion_done(&w.finished);
	}
	up_read(&sem);
	if (w.task)
		finished = wait_for_completion_timeout(&w.finished, WAIT_TIME) && !w.ret;
	stop_peer(&w);
	stop_peer(&r);
	pass = wait_gate && canceled && finished && !rwsem_is_locked(&sem) && !gate_owner(&sem);
	return result("interruptible_reader_during_drain", pass);
}
#endif

#ifdef CONFIG_RWSEM_PI_SCHED_BOOST
static int boost_reader(void *arg)
{
	struct peer *p = arg;

	set_user_nice(current, 19);
	p->base_weight = READ_ONCE(current->se.load.weight);
	if (p->mixed_mutex)
		mutex_lock(p->mixed_mutex);
	down_read(p->sem);
	if (p->nested)
		down_read(p->nested);
	complete(&p->started);
	while (!completion_done(&p->release))
		cond_resched();
	if (p->work_ns) {
		u64 u0, k0, u, k;

		p->acquire_ns = ktime_get_ns();
		task_cputime_adjusted(current, &u0, &k0);
		do {
			busy_ns(50000);
			cond_resched();
			task_cputime_adjusted(current, &u, &k);
		} while (u - u0 + k - k0 < p->work_ns);
		p->service_ns = u - u0 + k - k0;
	}
	p->release_ns = ktime_get_ns();
	if (p->nested)
		up_read(p->nested);
	up_read(p->sem);
	p->final_weight = READ_ONCE(current->se.load.weight);
	if (p->mixed_mutex)
		mutex_unlock(p->mixed_mutex);
	complete(&p->finished);
	return 0;
}

static int boost_waiter(void *arg)
{
	struct peer *p = arg;

	allow_signal(SIGKILL);
	if (p->fifo)
		sched_set_fifo(current);
	else
		set_user_nice(current, p->nice);
	if (p->sem && p->mixed_mutex)
		mutex_lock(p->mixed_mutex);
	p->prio = READ_ONCE(current->prio);
	complete_all(&p->started);
	if (p->sem) {
		p->request_ns = ktime_get_ns();
		p->ret = down_write_killable(p->sem);
		p->acquire_ns = ktime_get_ns();
		if (!p->ret)
			up_write(p->sem);
		if (p->mixed_mutex)
			mutex_unlock(p->mixed_mutex);
	} else {
		p->ret = mutex_lock_killable(p->mixed_mutex);
		if (!p->ret)
			mutex_unlock(p->mixed_mutex);
	}
	complete(&p->finished);
	return 0;
}

static bool boost_weight(struct peer *p, unsigned long nice_weight)
{
	unsigned long until = jiffies + WAIT_TIME;
	unsigned long expected = p->base_weight / 15 * nice_weight;

	do {
		if (READ_ONCE(p->task->se.load.weight) == expected)
			return true;
		usleep_range(1000, 2000);
	} while (time_before(jiffies, until));
	pr_info("RWT_BOOST_WEIGHT,expected=%lu,actual=%lu,prio=%d\n", expected,
		READ_ONCE(p->task->se.load.weight), READ_ONCE(p->task->prio));
	return false;
}

static bool boost_cancel(struct peer *p)
{
	return !send_sig(SIGKILL, p->task, 1) &&
	       wait_for_completion_timeout(&p->finished, WAIT_TIME) && p->ret == -EINTR;
}

static int check_boost(int cpu, int mode)
{
	static struct rw_semaphore sem, nested;
	static struct mutex m;
	struct peer r = { .sem = &sem }, s = { .sem = &sem };
	struct peer w = { .sem = &sem, .state = TASK_KILLABLE, .nice = -10 };
	struct peer h = { .mixed_mutex = &m, .state = TASK_KILLABLE, .fifo = true };
	int first = task_cpu(current), other = cpumask_next(cpu, cpu_online_mask);
	bool ok = false;

	if (mode != 2 && other >= nr_cpu_ids)
		return -EOPNOTSUPP;
	init_rwsem_pi_boost(&sem);
	init_rwsem_pi_boost(&nested);
	mutex_init_pi(&m);
	if (mode == 0)
		w.mixed_mutex = &m;
	if (mode == 1 || mode == 3)
		r.mixed_mutex = &m;
	if (mode == 2) {
		r.nested = &nested;
		h.sem = &nested;
		h.mixed_mutex = NULL;
		h.fifo = false;
		h.nice = -5;
		w.nice = 0;
	}
	if (start_worker(&r, cpu, boost_reader) ||
	    !wait_for_completion_timeout(&r.started, WAIT_TIME))
		goto out;
	if (mode != 2 && (start_worker(&s, other, boost_reader) ||
	    !wait_for_completion_timeout(&s.started, WAIT_TIME)))
		goto out;
	if (start_worker(&w, first, boost_waiter) || !blocked_on_sem(&w) ||
	    rcu_access_pointer(sem.pi.drainer) != w.task ||
	    !boost_weight(&r, mode == 2 ? 1024 : 9548) ||
	    (s.task && !boost_weight(&s, 9548)))
		goto out;
	if (mode == 4) {
		char pid[16];
		char *argv[] = { "/rwsem-test-dl", pid, NULL };
		char *envp[] = { NULL };
		bool entered;

		snprintf(pid, sizeof(pid), "%d", task_pid_nr(r.task));
		if (set_cpus_allowed_ptr(r.task, cpu_online_mask) ||
		    call_usermodehelper(argv[0], argv, envp, UMH_WAIT_PROC))
			goto out;
		entered = READ_ONCE(r.task->policy) == SCHED_DEADLINE && boost_weight(&r, 15);
		sched_set_normal(r.task, 19);
		ok = entered && boost_weight(&r, 9548) && boost_cancel(&w) &&
		     boost_weight(&r, 15) && boost_weight(&s, 15);
		goto out;
	}
	if (start_worker(&h, first, boost_waiter) || !blocked_on_sem(&h))
		goto out;
	if (mode == 2) {
		if (rcu_access_pointer(nested.pi.drainer) != h.task ||
		    !boost_weight(&r, 3121) || !boost_cancel(&h) ||
		    !boost_weight(&r, 1024))
			goto out;
	} else {
		struct task_struct *target = mode == 0 ? w.task : r.task;

		if (READ_ONCE(target->prio) != h.prio || h.prio >= 100 ||
		    !boost_weight(&r, mode == 0 ? 88761 : 15) ||
		    !boost_weight(&s, mode == 0 ? 88761 : 9548))
			goto out;
		if (mode == 1 && (!boost_cancel(&w) || !boost_weight(&s, 15)))
			goto out;
		if (!boost_cancel(&h) || READ_ONCE(target->prio) < 100 ||
		    !boost_weight(&r, mode == 1 ? 15 : 9548) ||
		    !boost_weight(&s, mode == 1 ? 15 : 9548))
			goto out;
	}
	if (mode != 1) {
		if (!boost_cancel(&w))
			goto out;
	}
	if (!boost_weight(&r, 15) || (s.task && !boost_weight(&s, 15)))
		goto out;
	/* In mode 0, make the same lock enter another drain before reader exit. */
	if (mode == 0) {
		stop_peer(&w);
		w.task = NULL;
		w.nice = -5;
		if (start_worker(&w, first, boost_waiter) || !blocked_on_sem(&w) ||
		    !boost_weight(&r, 3121) || !boost_weight(&s, 3121))
			goto out;
	}
	ok = true;
out:
	if (h.task && !completion_done(&h.finished))
		send_sig(SIGKILL, h.task, 1);
	if (!ok && w.task && !completion_done(&w.finished))
		send_sig(SIGKILL, w.task, 1);
	stop_peer(&r);
	stop_peer(&s);
	stop_peer(&w);
	stop_peer(&h);
	mutex_destroy(&m);
	ok &= r.base_weight == r.final_weight && s.base_weight == s.final_weight &&
	      !rwsem_is_locked(&sem) && !rwsem_is_locked(&nested) &&
	      !rcu_access_pointer(sem.pi.drainer) && !rcu_access_pointer(nested.pi.drainer);
	pr_info("RWT_BOOST,%d,%d,%d,%d,%s\n", mode, cpu, other, w.ret,
		ok ? "PASS" : "FAIL");
	return ok ? 0 : -EINVAL;
}
static int boost_hog(void *arg)
{
	struct peer *p = arg;

	complete(&p->started);
	while (!kthread_should_stop()) {
		busy_ns(50000);
		cond_resched();
	}
	return 0;
}

static int boost_inversion(int cpu, int count, int round)
{
	static struct rw_semaphore sem;
	struct peer w = { .sem = &sem, .state = TASK_KILLABLE, .nice = -10 };
	struct peer *r, *hog;
	u64 gate = 0, go = 0, last = 0, launch = 0, service = 0;
	unsigned long until;
	bool ok = false;
	int i;

	r = kcalloc(count * 2, sizeof(*r), GFP_KERNEL);
	if (!r)
		return -ENOMEM;
	hog = r + count;
	init_comparison_sem(&sem);
	for (i = 0; i < count; i++) {
		r[i].sem = &sem;
		r[i].work_ns = mixed_hold ? (i % 4 + 1) * 1000000ULL : 2500000;
		if (start_worker(&r[i], cpu, boost_reader) ||
		    !wait_for_completion_timeout(&r[i].started, WAIT_TIME))
			goto out;
		if ((!dense_rq || !i) && (start_worker(&hog[i], cpu, boost_hog) ||
		    !wait_for_completion_timeout(&hog[i].started, WAIT_TIME)))
			goto out;
		if (!dense_rq)
			cpu = cpumask_next(cpu, cpu_online_mask);
	}
	if (start_worker(&w, task_cpu(current), boost_waiter) || !blocked_on_sem(&w) ||
	    atomic_read(&sem.pi.readers) != count || gate_owner(&sem) != w.task)
		goto out;
	gate = ktime_get_ns();
	until = jiffies + WAIT_TIME;
	do {
		for (i = 0; i < count; i++)
			if (READ_ONCE(r[i].task->se.load.weight) !=
			    r[i].base_weight / 15 * (boost_mode ? 9548 : 15))
				break;
		if (i == count)
			break;
		usleep_range(100, 200);
	} while (time_before(jiffies, until));
	if (i != count)
		goto out;
	go = ktime_get_ns();
	for (i = 0; i < count; i++)
		complete(&r[i].release);
	ok = wait_for_completion_timeout(&w.finished, 8 * HZ) && !w.ret;
out:
	for (i = 0; i < count; i++) {
		stop_peer(&hog[i]);
		stop_peer(&r[i]);
		ok &= r[i].base_weight == r[i].final_weight;
		if (r[i].release_ns > last) {
			last = r[i].release_ns;
			launch = r[i].acquire_ns;
		}
		service += r[i].service_ns;
	}
	stop_peer(&w);
	kfree(r);
	ok &= !rwsem_is_locked(&sem);
	pr_info("RWT_SCALE_DRAIN,%d,%d,%d,%d,%d,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%s\n",
		boost_mode, dense_rq, mixed_hold, count, round,
		ok ? gate - w.request_ns : 0, ok ? go - gate : 0,
		ok ? w.acquire_ns - w.request_ns : 0, ok ? w.acquire_ns - go : 0,
		ok ? launch - go : 0, ok ? last - launch : 0, service,
		ok ? "PASS" : "FAIL");
	return ok ? 0 : -EINVAL;
}
static int boost_migrate(int cpu, int round)
{
	struct rw_semaphore sem;
	struct peer r = { .sem = &sem };
	struct peer w = { .sem = &sem, .state = TASK_KILLABLE, .nice = -10 };
	int other = cpumask_last(cpu_online_mask), ret;
	u64 start, elapsed = 0, visible = 0;
	bool ok = false;

	if (other == cpu)
		return -EOPNOTSUPP;
	init_comparison_sem(&sem);
	if (start_worker(&r, cpu, boost_reader) ||
	    !wait_for_completion_timeout(&r.started, WAIT_TIME) ||
	    start_worker(&w, task_cpu(current), boost_waiter) || !blocked_on_sem(&w) ||
	    atomic_read(&sem.pi.readers) != 1 || gate_owner(&sem) != w.task ||
	    !boost_weight(&r, boost_mode ? 9548 : 15))
		goto out;
	start = ktime_get_ns();
	ret = set_cpus_allowed_ptr(r.task, cpumask_of(other));
	elapsed = ktime_get_ns() - start;
	ok = !ret && task_cpu(r.task) == other &&
	     boost_weight(&r, boost_mode ? 9548 : 15);
	visible = ktime_get_ns() - start;
out:
	stop_peer(&r);
	stop_peer(&w);
	ok &= r.base_weight == r.final_weight && !w.ret && !rwsem_is_locked(&sem);
	pr_info("RWT_SCALE_MIGRATE,%d,%d,%d,%d,%llu,%llu,%s\n", boost_mode, round,
		cpu, other, elapsed, visible, ok ? "PASS" : "FAIL");
	return ok ? 0 : -EINVAL;
}

static int boost_sampling(int cpu, int count)
{
	struct rw_semaphore sem;
	struct peer w = { .sem = &sem, .state = TASK_KILLABLE, .nice = -10 };
	struct peer *r;
	bool dense = suite == 11;
	u64 elapsed = 0;
	int i, err = -EINVAL;

	r = kcalloc(count, sizeof(*r), GFP_KERNEL);
	if (!r)
		return -ENOMEM;
	init_comparison_sem(&sem);
	for (i = 0; i < count; i++) {
		r[i].sem = &sem;
		if (start_worker(&r[i], cpu, boost_reader) ||
		    !wait_for_completion_timeout(&r[i].started, WAIT_TIME))
			goto out;
		if (!dense)
			cpu = cpumask_next(cpu, cpu_online_mask);
	}
	if (dense) {
		if (start_worker(&w, task_cpu(current), boost_waiter) || !blocked_on_sem(&w) ||
		    atomic_read(&sem.pi.readers) != count || gate_owner(&sem) != w.task)
			goto out;
		for (i = 0; i < count; i++)
			if (!boost_weight(&r[i], 9548))
				goto out;
		elapsed = ktime_get_ns() - w.request_ns;
		if (!boost_cancel(&w))
			goto out;
		for (i = 0; i < count; i++)
			if (!boost_weight(&r[i], 15))
				goto out;
	}
	if (!dense)
		msleep(300);
	err = 0;
out:
	for (i = 0; i < count; i++) {
		stop_peer(&r[i]);
		if (r[i].base_weight != r[i].final_weight)
			err = -EINVAL;
	}
	stop_peer(&w);
	kfree(r);
	if (rwsem_is_locked(&sem))
		err = -EINVAL;
	if (dense)
		pr_info("RWT_FAST_DENSE,%d,%llu,%s\n", count, elapsed, err ? "FAIL" : "PASS");
	return err;
}

struct slot_check {
	struct peer reader;
	struct completion dropped, exit;
	struct rw_semaphore sem[5];
};

static int slot_reader(void *arg)
{
	struct peer *p = arg;
	struct slot_check *s = container_of(p, struct slot_check, reader);
	int i;

	set_user_nice(current, 19);
	p->base_weight = READ_ONCE(current->se.load.weight);
	for (i = 0; i < ARRAY_SIZE(s->sem); i++)
		down_read(&s->sem[i]);
	complete(&p->started);
	while (!completion_done(&p->release))
		cond_resched();
	up_read(&s->sem[0]);
	complete(&s->dropped);
	while (!completion_done(&s->exit))
		cond_resched();
	for (i = ARRAY_SIZE(s->sem) - 1; i > 0; i--)
		up_read(&s->sem[i]);
	p->final_weight = READ_ONCE(current->se.load.weight);
	return 0;
}

static int check_boost_slots(int cpu)
{
	static struct slot_check s;
	struct peer fifth = { .sem = &s.sem[4], .nice = -10, .state = TASK_KILLABLE };
	struct peer first = { .sem = &s.sem[0], .nice = -5, .state = TASK_KILLABLE };
	int i;
	bool ok = false;

	s.reader.task = NULL;
	init_completion(&s.dropped);
	init_completion(&s.exit);
	init_rwsem_pi_boost(&s.sem[0]);
	init_rwsem_pi_boost(&s.sem[1]);
	init_rwsem_pi_boost(&s.sem[2]);
	init_rwsem_pi_boost(&s.sem[3]);
	init_rwsem_pi_boost(&s.sem[4]);
	if (start_worker(&s.reader, cpu, slot_reader) ||
	    !wait_for_completion_timeout(&s.reader.started, WAIT_TIME) ||
	    start_worker(&fifth, task_cpu(current), boost_waiter) || !blocked_on_sem(&fifth) ||
	    rcu_access_pointer(s.sem[4].pi.drainer) != fifth.task ||
	    start_worker(&first, task_cpu(current), boost_waiter) || !blocked_on_sem(&first) ||
	    rcu_access_pointer(s.sem[0].pi.drainer) != first.task ||
	    !boost_weight(&s.reader, 3121) || !boost_cancel(&first))
		goto out;
	complete(&s.reader.release);
	if (!wait_for_completion_timeout(&s.dropped, WAIT_TIME))
		goto out;
	/* Freeing a slot does not register an existing fifth hold. */
	msleep(30);
	ok = !rcu_access_pointer(s.sem[0].pi.drainer) &&
	     rcu_access_pointer(s.sem[4].pi.drainer) == fifth.task &&
	     READ_ONCE(s.reader.task->se.load.weight) == s.reader.base_weight;
out:
	complete(&s.exit);
	stop_peer(&s.reader);
	stop_peer(&first);
	stop_peer(&fifth);
	ok &= s.reader.base_weight == s.reader.final_weight && !fifth.ret;
	for (i = 0; i < ARRAY_SIZE(s.sem); i++)
		ok &= !rwsem_is_locked(&s.sem[i]) && !rcu_access_pointer(s.sem[i].pi.drainer);
	return result("boost_slots_four_of_five", ok);
}

static int check_boost_fifo_boundary(int cpu)
{
	static struct rw_semaphore sem;
	struct peer r = { .sem = &sem, .work_ns = 4000000 };
	struct peer m = { .state = TASK_UNINTERRUPTIBLE, .medium = true };
	struct peer w = { .sem = &sem, .state = TASK_KILLABLE, .fifo = true };
	int first = task_cpu(current), boosted_prio = -1;
	unsigned long boosted_weight = 0;
	u64 go = 0;
	bool ok = false;

	if (cpu == first)
		return -EOPNOTSUPP;
	init_rwsem_pi_boost(&sem);
	if (start_worker(&r, cpu, boost_reader) ||
	    !wait_for_completion_timeout(&r.started, WAIT_TIME))
		goto out;
	if (start_peer(&m, cpu) ||
	    !wait_for_completion_timeout(&m.started, WAIT_TIME))
		goto out;
	if (start_worker(&w, first, boost_waiter) || !blocked_on_sem(&w) ||
	    atomic_read(&sem.pi.readers) != 1 ||
	    rcu_access_pointer(sem.pi.drainer) != w.task ||
	    !boost_weight(&r, 88761))
		goto out;
	boosted_prio = READ_ONCE(r.task->prio);
	boosted_weight = READ_ONCE(r.task->se.load.weight);
	if (boosted_prio < 100 || READ_ONCE(r.task->policy) != SCHED_NORMAL ||
	    m.prio >= 100 || w.prio >= m.prio)
		goto out;
	go = ktime_get_ns();
	complete(&m.release);
	complete(&r.release);
	if (!wait_for_completion_timeout(&m.finished, WAIT_TIME) ||
	    !wait_for_completion_timeout(&r.finished, WAIT_TIME) ||
	    !wait_for_completion_timeout(&w.finished, WAIT_TIME))
		goto out;
	ok = !w.ret &&
	     m.request_ns >= go &&
	     m.release_ns > m.request_ns &&
	     m.release_ns - m.request_ns >= 12000000 &&
	     r.release_ns >= m.release_ns &&
	     w.acquire_ns >= r.release_ns &&
	     w.acquire_ns - go >= 12000000;
out:
	if (!ok && w.task && !completion_done(&w.finished))
		send_sig(SIGKILL, w.task, 1);
	stop_peer(&m);
	stop_peer(&r);
	stop_peer(&w);
	ok &= r.base_weight == r.final_weight &&
	      !rwsem_is_locked(&sem) && !rcu_access_pointer(sem.pi.drainer);
	pr_info("RWT_BOOST_FIFO_BOUNDARY,%d,%d,%d,%lu,%lu,%llu,%llu,%llu,%s\n",
		cpu, boosted_prio, m.prio, boosted_weight, r.final_weight,
		m.release_ns > m.request_ns ? m.release_ns - m.request_ns : 0,
		go && r.release_ns > go ? r.release_ns - go : 0,
		go && w.acquire_ns > go ? w.acquire_ns - go : 0,
		ok ? "PASS" : "FAIL");
	return result("boost_fifo_boundary", ok);
}

#endif

static int __init rwsem_pi_test_init(void)
{
	int first = cpumask_first(cpu_online_mask);
	int cpu = num_online_cpus() > 1 ? cpumask_next(first, cpu_online_mask) : first;
	cpumask_var_t original;
	int err, round, i;

	if (!alloc_cpumask_var(&original, GFP_KERNEL))
		return -ENOMEM;
	cpumask_copy(original, current->cpus_ptr);
	err = set_cpus_allowed_ptr(current, cpumask_of(first));
	if (err)
		goto restore;
	pr_info("RWT_CONFIG,%d,%d,%zu\n", IS_ENABLED(CONFIG_MUTEX_PI),
		IS_ENABLED(CONFIG_RWSEM_PI), sizeof(struct rw_semaphore));
	pr_info("RWT_SIZE,%zu,%zu,%zu,%zu\n", sizeof(struct rw_semaphore),
		sizeof(struct inode), sizeof(struct mm_struct), sizeof(struct file));
	switch (suite) {
	case 0:
		break;
	case 1:
		err = comparison_load(4);
		goto restore;
	case 2: {
		const int mixes[] = {8, 7, 4, 0};

		err = -EINVAL;
		if (writers != -1) {
			if (readers > 0 && readers <= 16 && writers >= 0 && writers <= 17 - readers)
				err = comparison_load(readers);
			goto restore;
		}
		for (i = 0; i < ARRAY_SIZE(mixes); i++) {
			if (readers != -1 && readers != mixes[i])
				continue;
			err = comparison_load(mixes[i]);
			if (err)
				break;
		}
		goto restore;
	}
	case 3:
		for (round = 1; round <= 12 && !err; round++) {
			for (i = 0; i < 4 && !err; i++) {
				int mode = (round + i) % 4;

				err = comparison_interference(first, mode / 2, mode % 2, round);
			}
		}
		goto restore;
	case 4:
#ifdef CONFIG_RWSEM_PI
		if (IS_ENABLED(CONFIG_MUTEX_PI)) {
			for (round = 0; round < 6 && !err; round++) {
				int target = round % 2 ? cpu : first;

				err = check_mixed_chain(target, false);
				if (!err)
					err = check_mixed_chain(target, true);
			}
			goto restore;
		}
#endif
		err = -EOPNOTSUPP;
		goto restore;
	case 5:
		err = uncontended();
		goto restore;
#ifdef CONFIG_RWSEM_PI_SCHED_BOOST
	case 6:
		for (i = 0; i < 4 && !err; i++)
			err = check_boost(cpu, i);
		goto restore;
	case 7:
		if (!pi_mode || readers < 1 || readers > 16 ||
		    (!dense_rq && readers >= num_online_cpus()) ||
		    rounds < 1 || rounds > 100) {
			err = -EINVAL;
			goto restore;
		}
		for (i = 0; i < rounds && !err; i++)
			err = boost_inversion(cpu, readers, i);
		goto restore;
	case 8:
		if (!pi_mode) {
			err = -EINVAL;
			goto restore;
		}
		if (rounds < 1 || rounds > 100) {
			err = -EINVAL;
			goto restore;
		}
		for (i = 0; i < rounds && !err; i++)
			err = boost_migrate(cpu, i);
		goto restore;
	case 9:
		if (!pi_mode || readers < 1 || readers >= num_online_cpus())
			err = -EINVAL;
		else
			err = boost_sampling(cpu, readers);
		goto restore;
	case 11:
		err = pi_mode && boost_mode && readers > 0 && readers <= 16 ?
			boost_sampling(cpu, readers) : -EINVAL;
		goto restore;
	case 12:
		err = check_boost(cpu, 4);
		goto restore;
	case 13:
		err = check_boost_slots(cpu);
		goto restore;
	case 14:
		err = check_boost_fifo_boundary(cpu);
		goto restore;
#endif
	default:
		err = -EINVAL;
		goto restore;
	}
	err = check_initializers();
	if (!err)
		err = check_nested();
#ifdef CONFIG_RWSEM_PI
	if (!err)
		err = check_pi_helpers();
	if (!err)
		err = check_pi_drain(cpu);
	for (round = 0; round < 2 && !err; round++) {
		int target = round ? cpu : first;

		err = check_pi_gate(target, false, TASK_UNINTERRUPTIBLE, "reader_vs_writer");
		if (!err)
			err = check_pi_gate(target, true, TASK_UNINTERRUPTIBLE, "writer_vs_writer");
	}
	if (!err)
		err = check_pi_gate(cpu, false, TASK_INTERRUPTIBLE, "read_interruptible");
	if (!err)
		err = check_pi_gate(cpu, false, TASK_KILLABLE, "read_killable");
	if (!err)
		err = check_pi_gate(cpu, true, TASK_KILLABLE, "write_killable");
	if (!err)
		err = check_pi_drain_cancel(cpu);
	if (!err)
		err = check_interruptible_reader_during_drain(cpu);
	if (!err)
		err = check_pi_downgrade(cpu);
	if (!err)
		err = check_writers(cpu, true);
	if (!err)
		err = check_non_owner(cpu, &static_pi_sem, "pi_non_owner");
#ifdef CONFIG_RWSEM_PI_SCHED_BOOST
	if (!err) {
		struct rw_semaphore sem;

		init_rwsem_pi_boost(&sem);
		err = check_non_owner(cpu, &sem, "boost_non_owner");
	}
#endif
#endif
	if (!err)
		err = check_trylock(cpu);
	if (!err)
		err = check_readers(cpu);
	if (!err)
		err = check_writers(cpu, false);
	if (!err)
		err = check_signals(cpu, false, TASK_INTERRUPTIBLE, "read_interruptible");
	if (!err)
		err = check_signals(cpu, false, TASK_KILLABLE, "read_killable");
	if (!err)
		err = check_signals(cpu, true, TASK_KILLABLE, "write_killable");
	if (!err)
		err = check_non_owner(cpu, &static_sem, "non_owner");
	if (!err)
		err = check_no_pi(cpu, true, "reader_vs_sleeping_writer");
	if (!err)
		err = check_no_pi(cpu, false, "writer_vs_sleeping_reader");
	for (round = 0; round < 6 && !err; round++) {
		for (i = 0; i < 4 && !err; i++) {
			int mode = (round + i) % 4;

			err = check_interference(first, mode / 2, mode % 2, round + 1);
		}
	}
restore:
	set_cpus_allowed_ptr(current, original);
	free_cpumask_var(original);
	return err;
}
static void __exit rwsem_pi_test_exit(void) { }
module_init(rwsem_pi_test_init);
module_exit(rwsem_pi_test_exit);
MODULE_LICENSE("GPL");
