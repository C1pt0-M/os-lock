/* SPDX-License-Identifier: GPL-2.0 */
#ifndef _LINUX_RWLOCK_MR3_H
#define _LINUX_RWLOCK_MR3_H
#include <linux/sched.h>
#include <linux/rtmutex.h>
#include <linux/wait.h>
#ifdef CONFIG_RWLOCK_PI_MULTI
struct mr3_bucket;

struct rwlock_mr3 {
	struct rt_mutex gate;
	unsigned int pending;
	atomic_t writers;	/* blocking writers not yet closed or cancelled */
#ifdef CONFIG_DEBUG_LOCK_ALLOC
	u16 visits;	/* bucket visits in most recent gate-owned writer attempt */
#endif
	atomic_long_t admission;
};

#define MR3_CLOSED BIT(BITS_PER_LONG - 1)
#define MR3_SLOTS (BITS_PER_LONG - 1)

static inline bool mr3_closed(struct rwlock_mr3 *l)
{
	return atomic_long_read(&l->admission) & MR3_CLOSED;
}

struct mr3_link {
	struct list_head list;
	struct rwlock_mr3 *lock;
};

/* One stable, caller-owned guard per acquisition, through same-task unlock. */
struct mr3_guard {
	struct mr3_link link;
	struct task_struct *owner;
	struct rw_mr_source source;
	wait_queue_head_t *drain;	/* bucket-locked, NULL until enrolled */
};

void mr3_init(struct rwlock_mr3 *l);
void mr3_read_lock(struct rwlock_mr3 *l, struct mr3_guard *g);
int mr3_read_trylock(struct rwlock_mr3 *l, struct mr3_guard *g);
int mr3_read_lock_interruptible(struct rwlock_mr3 *l, struct mr3_guard *g);
void mr3_read_unlock(struct rwlock_mr3 *l, struct mr3_guard *g);
void mr3_write_lock(struct rwlock_mr3 *l);
int mr3_write_lock_interruptible(struct rwlock_mr3 *l);
int mr3_write_trylock(struct rwlock_mr3 *l);
void mr3_write_unlock(struct rwlock_mr3 *l);
unsigned int mr3_registry_bytes(void);
#endif
#endif
