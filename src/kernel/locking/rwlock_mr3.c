// SPDX-License-Identifier: GPL-2.0
/* Per-CPU hashed registry. Only first touches update the shared bitmap. */
#include <linux/module.h>
#include <linux/init.h>
#include <linux/irq_work.h>
#include <linux/hash.h>
#include <linux/percpu.h>
#include <linux/rwlock_mr3.h>
#include <linux/sched/rt.h>
#include <linux/sched/stat.h>
#include <linux/sched/task.h>
#include <linux/sched/debug.h>
#include "rtmutex_common.h"
#include "rwlock_mr_common.h"

#define MR3_BITS 3
#define MR3_BATCH 8
/* Before enqueue a reader can still join an open read phase. */
#define MR3_READ_RETRIES 16
#define MR3_SOLO_RETRIES 128
#define MR3_GRANT_LIMIT 8
#define MR3_WRITE_RETRIES 256

struct mr3_bucket {
	raw_spinlock_t guard;
	struct list_head readers;
	unsigned long bit;	/* immutable CPU hint, in bucket padding */
	unsigned int cpu;
} ____cacheline_aligned_in_smp;

struct mr3_table {
	struct mr3_bucket buckets[1 << MR3_BITS];
};

static DEFINE_PER_CPU_ALIGNED(struct mr3_table, mr3_tables);

static int __init mr3_setup(void)
{
	int cpu, i;

	for_each_possible_cpu(cpu) {
		struct mr3_table *t = per_cpu_ptr(&mr3_tables, cpu);

		for (i = 0; i < ARRAY_SIZE(t->buckets); i++) {
			raw_spin_lock_init(&t->buckets[i].guard);
			INIT_LIST_HEAD(&t->buckets[i].readers);
			t->buckets[i].bit = BIT(cpu % MR3_SLOTS);
			t->buckets[i].cpu = cpu;
		}
	}
	return 0;
}
early_initcall(mr3_setup);

unsigned int mr3_registry_bytes(void)
{
	return sizeof(struct mr3_table);
}
EXPORT_SYMBOL_GPL(mr3_registry_bytes);

void mr3_init(struct rwlock_mr3 *l)
{
	rt_mutex_init(&l->gate);
	atomic_set(&l->writers, 0);
	l->pending = 0;
	atomic_long_set(&l->admission, 0);
#ifdef CONFIG_DEBUG_LOCK_ALLOC
	l->visits = 0;
#endif
}
EXPORT_SYMBOL_GPL(mr3_init);

static struct mr3_bucket *mr3_bucket_at(struct rwlock_mr3 *l, int cpu)
{
	return &per_cpu_ptr(&mr3_tables, cpu)->buckets[hash_ptr(l, MR3_BITS)];
}

/*
 * One word combines the closed flag with conservative CPU hints.
 * First touch must serialize with the writer's xchg. A separate test
 * and set would let a writer miss an in-flight registration.
 *
 * Once set, a bit is sticky until a successful writer. A reader seeing
 * it under the bucket lock can skip the RMW: a closing writer must take
 * that bucket before entering its critical section. Reopen on failure
 * restores the whole snapshot, including buckets not yet examined.
 */
static __always_inline bool mr3_publish(struct rwlock_mr3 *l, unsigned long bit)
{
	unsigned long flags = atomic_long_read_acquire(&l->admission);

	if (unlikely(flags & MR3_CLOSED))
		return false;
	if (likely(flags & bit))
		return true;

	/*
	 * A losing OR may mark a closed word. It cannot admit a reader.
	 * Reopen overwrites such marks; the real snapshot lives on stack.
	 */
	flags = atomic_long_fetch_or_acquire(bit, &l->admission);
	return !(flags & MR3_CLOSED);
}

static __always_inline void mr3_link_reader(struct rwlock_mr3 *l,
					    struct mr3_guard *g,
					    struct mr3_bucket *b,
					    struct task_struct *task)
{
	g->owner = task;
	g->link.lock = l;
	g->source.bucket_cpu = b->cpu;
	g->drain = NULL;
	list_add(&g->link.list, &b->readers);
}

/* Register on the leader's bucket. Never wait on a busy bucket with
 * the rt_mutex queue locked. The follower uses the stored bucket CPU.
 */
bool mr3_register_peer(struct rwlock_mr3 *l, struct mr3_guard *g,
		       struct task_struct *task)
{
	struct mr3_bucket *b = mr3_bucket_at(l, raw_smp_processor_id());
	bool ok;

	lockdep_assert_held(&l->gate.wait_lock);
	if (!raw_spin_trylock(&b->guard))
		return false;
	ok = mr3_publish(l, b->bit);
	if (ok)
		mr3_link_reader(l, g, b, task);
	raw_spin_unlock(&b->guard);
	return ok;
}

static __always_inline bool mr3_admit(struct rwlock_mr3 *l,
				      struct mr3_guard *g, bool gate)
{
	struct mr3_bucket *b;
	bool ok;

	/*
	 * CPU selection is a locality hint, not a pin. Every possible
	 * CPU's static buckets survive hotplug and allow remote access.
	 * Migration before locking is safe: publish the selected bucket's
	 * bit, and keep that same bucket until unlock.
	 */
	b = &raw_cpu_ptr(&mr3_tables)->buckets[hash_ptr(l, MR3_BITS)];
	raw_spin_lock(&b->guard);
	/*
	 * A reader handing the gate to another reader must not force
	 * unrelated readers to queue too. Defer to the PI queue only for
	 * announced writers. A reader already awarded the gate can proceed.
	 *
	 * This counter is a fairness hint, never exclusion. A racing
	 * announcement can be missed. Even then mr3_publish() serializes
	 * admission with the writer's close under the bucket protocol.
	 */
	ok = (gate || !atomic_read(&l->writers)) && mr3_publish(l, b->bit);
	BUG_ON(gate && !ok);
	if (ok)
		mr3_link_reader(l, g, b, current);
	raw_spin_unlock(&b->guard);
	return ok;
}

/*
 * No bucket lock is held while polling. Check effective priority and
 * rescheduling on every pass. Periodically stop for a sleeping owner,
 * including a writer parked in drain. The sample is only a hint: RCU
 * protects the task and we never keep its address across iterations.
 * With two announced writers, prefer joining the PI queue right away.
 */
static __always_inline bool mr3_retry(struct rwlock_mr3 *l, unsigned int left)
{
#ifdef CONFIG_SMP
	if (!left || need_resched() || rt_prio(READ_ONCE(current->prio)))
		return false;
	if (!(left & 15)) {
		struct task_struct *owner;
		bool running;

		rcu_read_lock();
		owner = rt_mutex_owner(&l->gate);
		running = !owner || READ_ONCE(owner->on_cpu);
		rcu_read_unlock();
		if (!running)
			return false;
	}
	return true;
#else
	return false;
#endif
}

static bool mr3_retry_read(struct rwlock_mr3 *l, struct mr3_guard *g)
{
	unsigned int cpus = num_online_cpus();
	unsigned int i;

	if (cpus < 2 || atomic_read(&l->writers))
		return false;
	/* Never extend a wait behind an announced writer. The bucket
	 * admission check remains authoritative after each open sample.
	 * During drain, join the PI queue sooner for the batch wake.
	 */
	i = MR3_READ_RETRIES;
	if (cpus <= MR3_SMALL_CPUS && single_task_running() &&
	    (cpus == 2 || !READ_ONCE(l->pending)))
		i = MR3_SOLO_RETRIES;
	for (; mr3_retry(l, i); i--) {
		if (i > MR3_READ_RETRIES && !(i & 15) && !single_task_running())
			break;
		if (atomic_read(&l->writers))
			break;
		if (!mr3_closed(l) && mr3_admit(l, g, false))
			return true;
		cpu_relax();
	}
	return false;
}

/* Share the infrequent gate path without duplicating it in each caller. */
static noinline int mr3_read_slow(struct rwlock_mr3 *l, struct mr3_guard *g,
				 bool interruptible)
{
	int ret;

	if (!interruptible && mr3_retry_read(l, g))
		return 0;
	if (interruptible) {
		ret = rt_mutex_lock_interruptible(&l->gate);
		if (ret)
			return ret;
	} else if (rt_prio(READ_ONCE(current->prio))) {
		rt_mutex_lock(&l->gate);
	} else if (!rt_mutex_mr_enter(&l->gate, g)) {
		return 0;
	}
	mr3_admit(l, g, true);
	if (!interruptible && !rt_prio(READ_ONCE(current->prio)))
		rt_mutex_mr_grant(l, MR3_GRANT_LIMIT - 1);
	rt_mutex_unlock(&l->gate);
	return 0;
}

void mr3_read_lock(struct rwlock_mr3 *l, struct mr3_guard *g)
{
	mr_context();
	if (unlikely(!mr3_admit(l, g, false)))
		mr3_read_slow(l, g, false);
}
EXPORT_SYMBOL_GPL(mr3_read_lock);

int mr3_read_lock_interruptible(struct rwlock_mr3 *l, struct mr3_guard *g)
{
	mr_context();
	if (likely(mr3_admit(l, g, false)))
		return 0;
	return mr3_read_slow(l, g, true);
}
EXPORT_SYMBOL_GPL(mr3_read_lock_interruptible);

int mr3_read_trylock(struct rwlock_mr3 *l, struct mr3_guard *g)
{
	mr_context();
	return mr3_admit(l, g, false);
}
EXPORT_SYMBOL_GPL(mr3_read_trylock);

/*
 * Only enrolled readers hold a pointer to the gate owner's stack queue.
 * Under the bucket lock, drop the pointer before decrementing pending.
 * The writer synchronizes with the last wake under q->lock. Do not touch
 * the queue or the lock object after releasing q->lock.
 */
static void mr3_unenroll(struct rwlock_mr3 *l, struct mr3_guard *g)
{
	wait_queue_head_t *q = g->drain;

	g->drain = NULL;
	spin_lock(&q->lock);
	BUG_ON(!l->pending);
	WRITE_ONCE(l->pending, l->pending - 1);
	if (!l->pending)
		wake_up_locked(q);
	spin_unlock(&q->lock);
}

void mr3_read_unlock(struct rwlock_mr3 *l, struct mr3_guard *g)
{
	struct mr3_bucket *b;

	if (WARN_ON_ONCE(mr_bad_context() || g->owner != current ||
			 g->link.lock != l || g->source.bucket_cpu >= nr_cpu_ids))
		return;
	b = mr3_bucket_at(l, g->source.bucket_cpu);
	raw_spin_lock(&b->guard);
	list_del(&g->link.list);
	if (unlikely(g->drain)) {
		local_irq_disable();
		mr_set(current, &g->source, MAX_PRIO);
		mr3_unenroll(l, g);
		local_irq_enable();
	}
	g->owner = NULL;
	raw_spin_unlock(&b->guard);
}
EXPORT_SYMBOL_GPL(mr3_read_unlock);

enum mr3_op { MR3_UPDATE, MR3_CANCEL, MR3_PROBE };

/*
 * A stack cursor survives while the bucket is dropped for chain walks.
 * It is not a guard (lock == NULL). Other locks may insert at the head
 * or delete anywhere; no pointer to an unpinned reader escapes the bucket.
 * Process at most MR3_BATCH real records per pass, skipping other cursors.
 */
static bool mr3_visit(struct rwlock_mr3 *l, struct mr3_bucket *b,
		      int prio, enum mr3_op op, wait_queue_head_t *q)
{
	struct mr3_link cursor = { .lock = NULL };
	struct task_struct *targets[MR3_BATCH];
	bool done, found = false;

	/* The empty case still synchronizes with admission and release.
	 * There is no PI work or IRQ-side user of the bucket itself.
	 */
	raw_spin_lock(&b->guard);
	if (list_empty(&b->readers)) {
		raw_spin_unlock(&b->guard);
		return false;
	}
	local_irq_disable();
	list_add(&cursor.list, &b->readers);
	do {
		struct list_head *pos = cursor.list.next;
		int n = 0, left = MR3_BATCH, i;

		while (pos != &b->readers && left) {
			struct mr3_link *link = list_entry(pos, struct mr3_link, list);
			struct mr3_guard *g;

			pos = pos->next;
			if (!link->lock)
				continue;
			left--;
			if (link->lock != l)
				continue;
			found = true;
			if (op == MR3_PROBE)
				break;

			g = container_of(link, struct mr3_guard, link);
			if (!g->drain) {
				/* No PI source is live until the first update. */
				if (op == MR3_CANCEL)
					continue;
				g->source.prio = MAX_PRIO;
				g->source.next = NULL;
				spin_lock(&q->lock);
				WRITE_ONCE(l->pending, l->pending + 1);
				spin_unlock(&q->lock);
				g->drain = q;
			}
			if (mr_set(g->owner, &g->source, prio))
				targets[n++] = get_task_struct(g->owner);
			if (op == MR3_CANCEL)
				mr3_unenroll(l, g);
		}
		done = pos == &b->readers || (op == MR3_PROBE && found);
		list_del(&cursor.list);
		if (!done)
			list_add_tail(&cursor.list, pos);
		raw_spin_unlock_irq(&b->guard);

		for (i = 0; i < n; i++) {
			rt_mutex_adjust_pi(targets[i]);
			put_task_struct(targets[i]);
		}
		if (!done)
			raw_spin_lock_irq(&b->guard);
	} while (!done);
	return found;
}

/*
 * A bit indexes a residue class, never a CPU online mask. A migrated
 * reader can still be linked on a CPU that went offline. Visit all
 * possible aliases. Drop a class from later passes only if empty.
 */
static bool mr3_scan(struct rwlock_mr3 *l, int prio, enum mr3_op op,
		     unsigned long *candidates, wait_queue_head_t *q)
{
	unsigned long left = *candidates, live = 0;

	if (op == MR3_CANCEL || prio < 0 || prio >= MAX_RT_PRIO)
		prio = MAX_PRIO;
	while (left) {
		unsigned int bit = __ffs(left), cpu;

		left &= left - 1;
		for (cpu = bit; cpu < nr_cpu_ids; cpu += MR3_SLOTS) {
			if (!cpu_possible(cpu))
				continue;
#ifdef CONFIG_DEBUG_LOCK_ALLOC
			WRITE_ONCE(l->visits, l->visits + 1);
#endif
			if (!mr3_visit(l, mr3_bucket_at(l, cpu), prio, op, q))
				continue;
			if (op == MR3_PROBE)
				return true;
			live |= BIT(bit);
		}
	}
	*candidates = live;
	return live != 0;
}

static int mr3_wait(struct rwlock_mr3 *l, int sampled, bool interruptible,
		    wait_queue_head_t *q)
{
	struct mr_notice notice = { .queue = q };
	int ret = 0;

	init_irq_work(&notice.work, mr_notify);
	raw_spin_lock_irq(&current->pi_lock);
	if (current->prio != sampled) {
		raw_spin_unlock_irq(&current->pi_lock);
		return 0;
	}
	WRITE_ONCE(current->mr_notify, &notice.work);
	raw_spin_unlock_irq(&current->pi_lock);
	if (interruptible)
		ret = wait_event_interruptible(*q,
				!READ_ONCE(l->pending) || !READ_ONCE(current->mr_notify));
	else
		wait_event(*q,
			   !READ_ONCE(l->pending) || !READ_ONCE(current->mr_notify));
	raw_spin_lock_irq(&current->pi_lock);
	WRITE_ONCE(current->mr_notify, NULL);
	raw_spin_unlock_irq(&current->pi_lock);
	irq_work_sync(&notice.work);
	return ret;
}

static unsigned long mr3_close(struct rwlock_mr3 *l)
{
#ifdef CONFIG_DEBUG_LOCK_ALLOC
	WRITE_ONCE(l->visits, 0);
#endif
	return atomic_long_xchg(&l->admission, MR3_CLOSED);
}

static void mr3_open(struct rwlock_mr3 *l, unsigned long hints)
{
	atomic_long_set_release(&l->admission, hints);
	rt_mutex_unlock(&l->gate);
}

/* Serialize with an enrolled reader finishing its last wake. */
static bool mr3_empty(struct rwlock_mr3 *l, wait_queue_head_t *q)
{
	bool empty;

	spin_lock_irq(&q->lock);
	empty = !l->pending;
	spin_unlock_irq(&q->lock);
	return empty;
}

/*
 * After close, pending can only fall once the first scan is complete.
 * The owner has dropped its announcement. If no other writer has
 * announced, allow more than one reader to finish within the same
 * interval, provided the owner and readers could run concurrently.
 * With peers, extend only for the last reader. Leave room for both
 * the owner and that reader. Never refill the budget on progress.
 * Neither loop authorizes entry. The caller still joins the last wake.
 */
#define MR3_DRAIN_EXTRA 1536
#define MR3_DRAIN_RESERVED_CPUS 2

static void mr3_poll_drain(struct rwlock_mr3 *l, int prio, unsigned int cpus)
{
	unsigned int left = mr3_drain_budget(cpus, READ_ONCE(l->pending));

	while (left && READ_ONCE(l->pending)) {
		if (need_resched() || READ_ONCE(current->prio) != prio ||
		    (!(left & 31) && !single_task_running()))
			return;
		cpu_relax();
		left--;
	}

	if (left || cpus <= MR3_SMALL_CPUS)
		return;
	for (left = MR3_DRAIN_EXTRA; left && READ_ONCE(l->pending); left--) {
		if (need_resched() || READ_ONCE(current->prio) != prio)
			break;
		if (!(left & 31)) {
			unsigned int pending = READ_ONCE(l->pending);
			unsigned int peers = atomic_read(&l->writers);

			cpus = num_online_cpus();
			if (cpus <= MR3_SMALL_CPUS || pending >= cpus ||
			    peers > cpus - MR3_DRAIN_RESERVED_CPUS ||
			    (peers && pending > 1) ||
			    !single_task_running())
				break;
		}
		cpu_relax();
	}
}

/*
 * One queue per drain, never published on an empty snapshot. A scan
 * returning no match acquired every remaining bucket, so all previously
 * enrolled guards have completed unenroll. Otherwise pair with the final
 * reader through mr3_empty(). mr3_wait() joins the IRQ work before return.
 */
static int mr3_drain_slow(struct rwlock_mr3 *l, bool interruptible,
			  unsigned long snapshot)
{
	DECLARE_WAIT_QUEUE_HEAD_ONSTACK(changed);
	unsigned long candidates = snapshot;
	bool can_poll = !interruptible;

	while (candidates) {
		int prio = READ_ONCE(current->prio);

		if (!mr3_scan(l, prio, MR3_UPDATE, &candidates, &changed) ||
		    mr3_empty(l, &changed))
			break;

		/*
		 * Readers are already enrolled. A short drain can finish
		 * without putting the writer to sleep. Never renew the
		 * budget on a priority rescan. Only mr3_empty() can confirm
		 * the final wake has finished using the stack queue.
		 */
		if (can_poll && !rt_prio(prio) && single_task_running() &&
		    atomic_read(&l->writers) + 1 < num_online_cpus()) {
			mr3_poll_drain(l, prio, num_online_cpus());
			if (mr3_empty(l, &changed))
				break;
		}
		can_poll = false;
		if (mr3_wait(l, prio, interruptible, &changed)) {
			mr3_scan(l, MAX_PRIO, MR3_CANCEL, &candidates,
				 &changed);
			BUG_ON(!mr3_empty(l, &changed));
			mr3_open(l, snapshot);
			return -EINTR;
		}
		/* No new readers can enter. No full rescan on final wake. */
		if (mr3_empty(l, &changed))
			break;
	}
	return 0;
}

static bool mr3_retry_write(struct rwlock_mr3 *l)
{
	unsigned int i;

	if (!MR3_WRITE_RETRIES || num_online_cpus() < 2 ||
	    atomic_read(&l->writers) >= 2)
		return false;
	for (i = MR3_WRITE_RETRIES; mr3_retry(l, i); i--) {
		if (atomic_read(&l->writers) != 1)
			break;
		if (!rt_mutex_is_locked(&l->gate) && rt_mutex_trylock(&l->gate))
			return true;
		cpu_relax();
	}
	return false;
}

/*
 * Announce before retry so fast readers see a contended writer even
 * before it queues. Only the sole announced writer may retry. Drop
 * exactly our reference after close or on interrupted gate acquisition.
 * A racing reader that beat close is still covered by the snapshot.
 */
static int mr3_write_acquire(struct rwlock_mr3 *l, bool interruptible)
{
	unsigned long snapshot;
	int ret;

	mr_context();
	if (likely(!rt_mutex_is_locked(&l->gate) && rt_mutex_trylock(&l->gate))) {
		snapshot = mr3_close(l);
		goto drain;
	}

	atomic_inc(&l->writers);
	if (interruptible) {
		ret = rt_mutex_lock_interruptible(&l->gate);
		if (ret) {
			atomic_dec(&l->writers);
			return ret;
		}
	} else if (!mr3_retry_write(l)) {
		if (rt_prio(READ_ONCE(current->prio)))
			rt_mutex_lock(&l->gate);
		else
			/* A NULL guard is a writer, never a batch follower. */
			rt_mutex_mr_enter(&l->gate, NULL);
	}
	snapshot = mr3_close(l);
	atomic_dec(&l->writers);
drain:
	return snapshot ? mr3_drain_slow(l, interruptible, snapshot) : 0;
}

void mr3_write_lock(struct rwlock_mr3 *l)
{
	mr3_write_acquire(l, false);
}
EXPORT_SYMBOL_GPL(mr3_write_lock);

int mr3_write_lock_interruptible(struct rwlock_mr3 *l)
{
	return mr3_write_acquire(l, true);
}
EXPORT_SYMBOL_GPL(mr3_write_lock_interruptible);

int mr3_write_trylock(struct rwlock_mr3 *l)
{
	unsigned long snapshot, candidates;

	mr_context();
	if (!rt_mutex_trylock(&l->gate))
		return 0;
	snapshot = mr3_close(l);
	candidates = snapshot;
	if (!mr3_scan(l, MAX_PRIO, MR3_PROBE, &candidates, NULL))
		return 1;
	mr3_open(l, snapshot);
	return 0;
}
EXPORT_SYMBOL_GPL(mr3_write_trylock);

void mr3_write_unlock(struct rwlock_mr3 *l)
{
	mr_context();
	BUG_ON(rt_mutex_owner(&l->gate) != current);

	/*
	 * Publish the completed write while we still own the gate. Grant
	 * only the contiguous eligible reader prefix, with the same total
	 * bound as a reader-led batch. A writer, RT or interruptible waiter
	 * stops the grant. No grants on aborted drains or failed trylocks.
	 * Followers observe registration via gate.wait_lock. A following
	 * writer must acquire the gate and drain every published guard.
	 */
	atomic_long_set_release(&l->admission, 0);
	if (!rt_prio(READ_ONCE(current->prio)))
		rt_mutex_mr_grant(l, MR3_GRANT_LIMIT);
	rt_mutex_unlock(&l->gate);
}
EXPORT_SYMBOL_GPL(mr3_write_unlock);
