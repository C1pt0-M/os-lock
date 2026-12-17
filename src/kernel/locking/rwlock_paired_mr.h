/* SPDX-License-Identifier: GPL-2.0-only */
/* Included by rwlock_pi.c for the paired MR backend. */
#include <linux/slab.h>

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
/*
 * Bank 0 is the original eight-entry reserve. Only tasks already using
 * both private guards may borrow from banks 1..8. Keep a single array
 * so the fast unlock can still identify all loans with one range test.
 */
#define PAIR_BANK_SIZE 8
#define PAIR_DEEP_BANKS 8

struct pair_bank {
	unsigned long used;
} ____cacheline_aligned_in_smp;

static struct pair_bank pair_banks[1 + PAIR_DEEP_BANKS];
static struct paired_reader
	pair_reserve[PAIR_BANK_SIZE * (1 + PAIR_DEEP_BANKS)] __aligned(64);

static bool pair_borrowed(struct paired_reader *r)
{
	return (unsigned long)r - (unsigned long)pair_reserve < sizeof(pair_reserve);
}

void paired_mr_free_cache(struct task_struct *task)
{
	struct paired_reader *r = task->paired_readers;
	unsigned int i;

	/* An active guard is not an idle allocation. A reserve slot is
	 * never heap memory. Neither may be passed to kfree here.
	 */
	for (i = 0; i < ARRAY_SIZE(task->paired_spill); i++)
		WARN_ON_ONCE(task->paired_spill[i].owner);
	if (WARN_ON_ONCE(task->paired_deep ||
			 (r && (pair_borrowed(r) || r->guard.owner || r->next))))
		return;
	kfree(r);
}

static struct paired_reader *pair_claim(unsigned int bank)
{
	unsigned long *used = &pair_banks[bank].used;
	unsigned long candidates = ~READ_ONCE(*used) & GENMASK(PAIR_BANK_SIZE - 1, 0);

	BUILD_BUG_ON(sizeof(struct paired_reader) != 64);
	BUILD_BUG_ON(PAIR_BANK_SIZE > BITS_PER_LONG);
	/* The snapshot is only a hint. Claim with acquire ordering and
	 * try each candidate at most once, even during concurrent churn.
	 */
	while (candidates) {
		unsigned int bit = __ffs(candidates);

		if (!test_and_set_bit_lock(bit, used))
			return &pair_reserve[bank * PAIR_BANK_SIZE + bit];
		candidates &= candidates - 1;
	}
	return NULL;
}

static noinline struct paired_reader *pair_borrow(void)
{
	struct paired_reader *r = pair_claim(0);
	unsigned int i, start;

	if (r)
		return r;
	for (i = 0; i < ARRAY_SIZE(current->paired_spill); i++)
		if (!current->paired_spill[i].owner)
			return NULL;

	/* CPU is a placement hint only. Return to the original bank by
	 * address, including after migration or interrupted admission.
	 */
	start = raw_smp_processor_id() % PAIR_DEEP_BANKS;
	for (i = 0; i < PAIR_DEEP_BANKS; i++) {
		r = pair_claim(1 + (start + i) % PAIR_DEEP_BANKS);
		if (r)
			return r;
	}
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
		unsigned int index = r - pair_reserve;

		clear_bit_unlock(index % PAIR_BANK_SIZE,
				 &pair_banks[index / PAIR_BANK_SIZE].used);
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
 * No memory allocation or global wait here. After all banks miss, a deep
 * reader reserves the pair's own guard before MR admission. No writer or ordinary reader ever
 * takes spill_lock. It is held across the read, never across a bucket lock
 * acquisition in the reverse direction. The owner inherits via rt_mutex
 * and the actual reader via MR, even when both queues are occupied.
 */
static noinline int pair_spill_read(struct rwlock_pi_pair *p, bool interruptible)
{
	struct mr3_guard *g;
	unsigned int i;
	int ret;

	for (i = 0; i < ARRAY_SIZE(current->paired_spill); i++) {
		g = &current->paired_spill[i];
		if (!g->owner) {
			if (interruptible)
				return mr3_read_lock_interruptible(&p->backend, g);
			mr3_read_lock(&p->backend, g);
			return 0;
		}
	}

	g = &p->spill_guard;
	if (interruptible) {
		ret = rt_mutex_lock_interruptible(&p->spill_lock);
		if (ret)
			return ret;
		ret = mr3_read_lock_interruptible(&p->backend, g);
		if (ret) {
			rt_mutex_unlock(&p->spill_lock);
			return ret;
		}
	} else {
		rt_mutex_lock(&p->spill_lock);
		mr3_read_lock(&p->backend, g);
	}
	current->paired_deep++;
	return 0;
}

/* An explicitly supplied guard bypasses even the per-pair reserve. */
int paired_mr_read_guarded(struct rwlock_pi_pair *p, struct mr3_guard *g)
{
	if (!p || !g || !rwlock_pair_valid(&p->front))
		return -EINVAL;
	if (pi_invalid_context())
		return -EWOULDBLOCK;
	if (g->owner)
		return -EBUSY;
	return mr3_read_lock_interruptible(&p->backend, g);
}
EXPORT_SYMBOL_GPL(paired_mr_read_guarded);

int paired_mr_release_guarded(struct rwlock_pi_pair *p, struct mr3_guard *g)
{
	if (!p || !g || !rwlock_pair_valid(&p->front))
		return -EINVAL;
	if (pi_invalid_context())
		return -EWOULDBLOCK;
	if (g->owner != current || g->link.lock != &p->backend ||
	    g->source.bucket_cpu >= nr_cpu_ids)
		return -EPERM;
	mr3_read_unlock(&p->backend, g);
	return 0;
}
EXPORT_SYMBOL_GPL(paired_mr_release_guarded);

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
			return pair_spill_read(p, mode == PAIR_SIGNAL);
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
	unsigned int i;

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

	for (i = 0; i < ARRAY_SIZE(current->paired_spill); i++) {
		struct mr3_guard *g = &current->paired_spill[i];

		if (g->owner && g->link.lock == &p->backend)
			return paired_mr_release_guarded(p, g);
	}

	/* Verify ownership before touching the shared guard. Do not let a
	 * read on a different pair authorize release of this one.
	 */
	if (!current->paired_deep || rt_mutex_owner(&p->spill_lock) != current)
		return -EPERM;
	if (paired_mr_release_guarded(p, &p->spill_guard))
		return -EPERM;
	current->paired_deep--;
	rt_mutex_unlock(&p->spill_lock);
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

void paired_write_lock(rwlock_t *l)
{
	mr3_write_lock(&pair_require(l)->backend);
}
EXPORT_SYMBOL(paired_write_lock);

int paired_mr_write_interruptible(struct rwlock_pi_pair *p)
{
	if (!p || !rwlock_pair_valid(&p->front))
		return -EINVAL;
	if (pi_invalid_context())
		return -EWOULDBLOCK;
	return mr3_write_lock_interruptible(&p->backend);
}
EXPORT_SYMBOL_GPL(paired_mr_write_interruptible);

int paired_write_trylock(rwlock_t *l)
{
	return rwlock_pair_valid(l) && !pi_invalid_context() &&
	       mr3_write_trylock(&container_of(l, struct rwlock_pi_pair, front)->backend);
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
