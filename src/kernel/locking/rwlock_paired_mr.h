/* SPDX-License-Identifier: GPL-2.0-only */
/* Included by rwlock_pi.c for the paired MR backend. */
#include <linux/slab.h>
#include <linux/wait_bit.h>

/*
 * Only current manipulates the chain. Other tasks see guard through
 * MR's bucket lock, never next. Keep one idle node iff the list is
 * otherwise empty. A reader may migrate and unlock in arbitrary order.
 */
struct paired_reader {
	struct mr3_guard guard;
	struct paired_reader *next;
};

/*
 * Global emergency storage, not a per-lock reader limit. Borrow only on
 * a failed blocking allocation and never put a borrowed node in a cache.
 * The bit serializes reuse after full MR unlink, including cancellation.
 */
static struct paired_reader pair_reserve[8] __aligned(64);
static unsigned long pair_reserve_map;

static bool pair_borrowed(struct paired_reader *r)
{
	return (unsigned long)r - (unsigned long)pair_reserve < sizeof(pair_reserve);
}

void paired_mr_free_cache(struct task_struct *task)
{
	struct paired_reader *r = task->paired_readers;

	/* An active guard is not an idle allocation. A reserve slot is
	 * never heap memory. Neither may be passed to kfree here.
	 */
	if (WARN_ON_ONCE(task->paired_counted ||
			 (r && (pair_borrowed(r) || r->guard.owner || r->next))))
		return;
	kfree(r);
}

static noinline struct paired_reader *pair_borrow(void)
{
	unsigned int i;

	BUILD_BUG_ON(sizeof(struct paired_reader) != 64);
	BUILD_BUG_ON(ARRAY_SIZE(pair_reserve) > BITS_PER_LONG);
	for (i = 0; i < ARRAY_SIZE(pair_reserve); i++)
		if (!test_and_set_bit_lock(i, &pair_reserve_map))
			return &pair_reserve[i];
	return NULL;
}

/* An invalid blocking lock cannot report failure. Returning would let
 * the caller enter a critical section without exclusion. Restrict this
 * assertion to the two void acquisition operations.
 */
static struct rwlock_pi_pair *pair_require(rwlock_t *l)
{
	BUG_ON(!rwlock_pair_valid(l));
	return container_of(l, struct rwlock_pi_pair, front);
}

static struct paired_reader *pair_get_reader(void)
{
	struct paired_reader *r = current->paired_readers;

	if (r && !r->guard.owner) {
		current->paired_readers = NULL;
		return r;
	}
#ifdef CONFIG_RWLOCK_PI_PAIRED_MR_TEST
	if (unlikely(current->paired_fail_alloc)) {
		current->paired_fail_alloc = false;
		return NULL;
	}
#endif
	/* No reclaim or waiting for another task to release a record. */
	return kmalloc(sizeof(*r), GFP_NOWAIT | __GFP_NOWARN);
}

static void pair_put_reader(struct paired_reader *r)
{
	if (unlikely(pair_borrowed(r))) {
		clear_bit_unlock(r - pair_reserve, &pair_reserve_map);
		return;
	}
	if (current->paired_readers) {
		kfree(r);
		return;
	}
	r->guard.owner = NULL;
	r->next = NULL;
	current->paired_readers = r;
}

/*
 * Low memory: serialize admission with the gate instead of touching
 * the bitmap. A gate owner never admits us after closing. A writer
 * keeps the gate until both registered and counted readers have left.
 * These exceptional readers retain exclusion but get no direct PI.
 */
static int pair_counted_read(struct rwlock_pi_pair *p, bool interruptible)
{
	if (interruptible) {
		int ret = rt_mutex_lock_interruptible(&p->backend.gate);

		if (ret)
			return ret;
	} else {
		rt_mutex_lock(&p->backend.gate);
	}
	current->paired_counted++;
	atomic_inc(&p->untracked);
	rt_mutex_unlock(&p->backend.gate);
	return 0;
}

enum pair_mode { PAIR_BLOCK, PAIR_SIGNAL, PAIR_TRY };

/* Use errno convention internally, including for the try path. */
static int pair_read(struct rwlock_pi_pair *p, enum pair_mode mode)
{
	struct paired_reader *r;
	int ret = 0;

	pi_require_context();
	r = pair_get_reader();
	if (!r) {
		if (mode == PAIR_TRY)
			return -EBUSY;
		r = pair_borrow();
		if (!r)
			return pair_counted_read(p, mode == PAIR_SIGNAL);
	}
	if (mode == PAIR_TRY)
		ret = mr3_read_trylock(&p->backend, &r->guard) ? 0 : -EBUSY;
	else if (mode == PAIR_SIGNAL)
		ret = mr3_read_lock_interruptible(&p->backend, &r->guard);
	else
		mr3_read_lock(&p->backend, &r->guard);

	if (ret) {
		pair_put_reader(r);
		return ret;
	}
	r->next = current->paired_readers;
	current->paired_readers = r;
	return 0;
}

void paired_read_lock(rwlock_t *l)
{
	struct rwlock_pi_pair *p = pair_require(l);
	struct paired_reader *r = current->paired_readers;

	/* MR validates context and publishes owner. On a warm, single
	 * acquisition the task and next pointers need no updates.
	 */
	if (likely(r && !r->guard.owner)) {
		mr3_read_lock(&p->backend, &r->guard);
		return;
	}
	pair_read(p, PAIR_BLOCK);
}
EXPORT_SYMBOL(paired_read_lock);

int paired_mr_read_interruptible(struct rwlock_pi_pair *p)
{
	if (!p || !rwlock_pair_valid(&p->front))
		return -EINVAL;
	if (pi_invalid_context())
		return -EWOULDBLOCK;
	return pair_read(p, PAIR_SIGNAL);
}
EXPORT_SYMBOL_GPL(paired_mr_read_interruptible);

int paired_read_trylock(rwlock_t *l)
{
	return rwlock_pair_valid(l) && !pi_invalid_context() &&
	       !pair_read(container_of(l, struct rwlock_pi_pair, front), PAIR_TRY);
}
EXPORT_SYMBOL(paired_read_trylock);

static int pair_release_read(struct rwlock_pi_pair *p)
{
	struct paired_reader **link = &current->paired_readers, *r;
	atomic_t *count = &p->untracked;
	int left;

	if (pi_invalid_context())
		return -EWOULDBLOCK;
	r = *link;
	while (r && r->guard.owner) {
		if (r->guard.link.lock == &p->backend) {
			if (unlikely(r->guard.owner != current ||
				     r->guard.source.bucket_cpu >= nr_cpu_ids))
				return -EPERM;
			*link = r->next;
			mr3_read_unlock(&p->backend, &r->guard);
			pair_put_reader(r);
			return 0;
		}
		link = &r->next;
		r = *link;
	}

	/*
	 * A task with no fallback reads must never consume somebody
	 * else's count. The last-resort counter is not an owner list.
	 * Never touch the object after dropping the last reference.
	 */
	if (!current->paired_counted)
		return -EPERM;
	left = atomic_dec_if_positive(count);
	if (left < 0)
		return -EPERM;
	current->paired_counted--;
	if (!left)
		wake_up_var(count);
	return 0;
}

int paired_mr_read_release(struct rwlock_pi_pair *p)
{
	if (!p || !rwlock_pair_valid(&p->front))
		return -EINVAL;
	return pair_release_read(p);
}
EXPORT_SYMBOL_GPL(paired_mr_read_release);

void paired_read_unlock(rwlock_t *l)
{
	struct paired_reader *r;
	struct rwlock_pi_pair *p;

	if (WARN_ON_ONCE(!rwlock_pair_valid(l)))
		return;
	p = container_of(l, struct rwlock_pi_pair, front);
	r = current->paired_readers;
	/* The MR fast path checks context before touching the bucket.
	 * The slow path validates it before making any list changes.
	 */
	if (likely(r && r->guard.owner == current && !r->next &&
		   r->guard.link.lock == &p->backend && !pair_borrowed(r))) {
		mr3_read_unlock(&p->backend, &r->guard);
		return;
	}
	WARN_ON_ONCE(pair_release_read(p));
}
EXPORT_SYMBOL(paired_read_unlock);

static int pair_write(struct rwlock_pi_pair *p, enum pair_mode mode)
{
	atomic_t *count = &p->untracked;
	int ret;

	if (mode == PAIR_TRY) {
		if (!mr3_write_trylock(&p->backend))
			return -EBUSY;
	} else if (mode == PAIR_SIGNAL) {
		ret = mr3_write_lock_interruptible(&p->backend);
		if (ret)
			return ret;
	} else {
		mr3_write_lock(&p->backend);
	}

	if (likely(!atomic_read_acquire(count)))
		return 0;
	if (mode == PAIR_BLOCK) {
		wait_var_event(count, !atomic_read_acquire(count));
		return 0;
	}
	if (mode == PAIR_SIGNAL) {
		if (!wait_var_event_interruptible(count, !atomic_read_acquire(count)))
			return 0;
		ret = -EINTR;
	} else {
		ret = -EBUSY;
	}
	mr3_write_unlock(&p->backend);
	return ret;
}

void paired_write_lock(rwlock_t *l)
{
	pair_write(pair_require(l), PAIR_BLOCK);
}
EXPORT_SYMBOL(paired_write_lock);

int paired_mr_write_interruptible(struct rwlock_pi_pair *p)
{
	if (!p || !rwlock_pair_valid(&p->front))
		return -EINVAL;
	if (pi_invalid_context())
		return -EWOULDBLOCK;
	return pair_write(p, PAIR_SIGNAL);
}
EXPORT_SYMBOL_GPL(paired_mr_write_interruptible);

int paired_write_trylock(rwlock_t *l)
{
	return rwlock_pair_valid(l) && !pi_invalid_context() &&
	       !pair_write(container_of(l, struct rwlock_pi_pair, front), PAIR_TRY);
}
EXPORT_SYMBOL(paired_write_trylock);

static int pair_release_write(struct rwlock_pi_pair *p)
{
	if (pi_invalid_context())
		return -EWOULDBLOCK;
	if (!mr3_closed(&p->backend) || rt_mutex_owner(&p->backend.gate) != current)
		return -EPERM;
	mr3_write_unlock(&p->backend);
	return 0;
}

int paired_mr_write_release(struct rwlock_pi_pair *p)
{
	if (!p || !rwlock_pair_valid(&p->front))
		return -EINVAL;
	return pair_release_write(p);
}
EXPORT_SYMBOL_GPL(paired_mr_write_release);

void paired_write_unlock(rwlock_t *l)
{
	if (WARN_ON_ONCE(!rwlock_pair_valid(l)))
		return;
	WARN_ON_ONCE(pair_release_write(container_of(l, struct rwlock_pi_pair, front)));
}
EXPORT_SYMBOL(paired_write_unlock);
