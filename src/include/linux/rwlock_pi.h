/* SPDX-License-Identifier: GPL-2.0 */
#ifndef _LINUX_RWLOCK_PI_H
#define _LINUX_RWLOCK_PI_H

#include <linux/spinlock.h>

#ifdef CONFIG_RWLOCK_PI
#include <linux/rtmutex.h>

/* Task context only. No recursive readers, upgrades or CPU pinning. */
typedef struct {
	atomic_t readers;
	struct rt_mutex gate;
#ifdef CONFIG_DEBUG_LOCK_ALLOC
	struct lockdep_map dep_map;
#endif
} rwlock_pi_t;

#ifdef CONFIG_DEBUG_LOCK_ALLOC
#define __RWLOCK_PI_MAP(lockname) \
	.dep_map = { .name = #lockname, .wait_type_inner = LD_WAIT_SLEEP },
#else
#define __RWLOCK_PI_MAP(lockname)
#endif

#define __RWLOCK_PI_UNLOCKED(lockname) { \
	.readers = ATOMIC_INIT(-2147483647 - 1), \
	.gate = __RT_MUTEX_INITIALIZER_TAG(lockname.gate, RT_MUTEX_PI_TAG), \
	__RWLOCK_PI_MAP(lockname) \
}
#define DEFINE_RWLOCK_PI(name) rwlock_pi_t name = __RWLOCK_PI_UNLOCKED(name)

void __rwlock_init_pi(rwlock_pi_t *lock, const char *name,
		      struct lock_class_key *key);
#define rwlock_init_pi(lock) do { \
	static struct lock_class_key __key; \
	__rwlock_init_pi((lock), #lock, &__key); \
} while (0)

void pi_read_lock(rwlock_pi_t *lock);
void pi_write_lock(rwlock_pi_t *lock);
int pi_read_trylock(rwlock_pi_t *lock);
int pi_write_trylock(rwlock_pi_t *lock);
void pi_read_unlock(rwlock_pi_t *lock);
void pi_write_unlock(rwlock_pi_t *lock);
#else
typedef rwlock_t rwlock_pi_t;
#define __RWLOCK_PI_UNLOCKED(name) __RW_LOCK_UNLOCKED(name)
#define DEFINE_RWLOCK_PI(name) DEFINE_RWLOCK(name)
#define rwlock_init_pi(lock) rwlock_init(lock)
#define pi_read_lock(lock) read_lock(lock)
#define pi_write_lock(lock) write_lock(lock)
#define pi_read_trylock(lock) read_trylock(lock)
#define pi_write_trylock(lock) write_trylock(lock)
#define pi_read_unlock(lock) read_unlock(lock)
#define pi_write_unlock(lock) write_unlock(lock)
#endif

#ifdef CONFIG_RWLOCK_PI_PAIRED_MR
#include <linux/rwlock_mr3.h>
#endif

/*
 * Initialize before publication. Never copy a live pair or its front,
 * switch its mode, or reclaim it while any caller can reach it.
 * With dispatch disabled the front has native spin semantics.
 */
struct rwlock_pi_pair {
	rwlock_t front;
#ifdef CONFIG_RWLOCK_PI_PAIRED
#ifdef CONFIG_RWLOCK_PI_PAIRED_MR
	struct rwlock_mr3 backend;
	/* Only contended by readers exhausting every other source. */
	struct rt_mutex spill_lock;
	struct mr3_guard spill_guard;
#else
	rwlock_pi_t backend;
#endif
} __aligned(16);
#else
};
#endif

#ifdef CONFIG_RWLOCK_PI_PAIRED
#ifdef CONFIG_RWLOCK_PI_PAIRED_MR
void paired_mr_free_cache(struct task_struct *task);
int paired_mr_read_interruptible(struct rwlock_pi_pair *pair);
/* Caller keeps a zeroed guard alive until same-task guarded release. */
int paired_mr_read_guarded(struct rwlock_pi_pair *pair, struct mr3_guard *guard);
int paired_mr_release_guarded(struct rwlock_pi_pair *pair, struct mr3_guard *guard);
int paired_mr_read_release(struct rwlock_pi_pair *pair);
int paired_mr_write_release(struct rwlock_pi_pair *pair);
int paired_mr_write_interruptible(struct rwlock_pi_pair *pair);
#define __PAIR_SPILL(name) .spill_lock = __RT_MUTEX_INITIALIZER(name.spill_lock),
#define __PAIR_BACKEND(name) { .gate = __RT_MUTEX_INITIALIZER(name.gate), \
	.writers = ATOMIC_INIT(0), .admission = ATOMIC_LONG_INIT(0) }
#else
#define __PAIR_SPILL(name)
#define __PAIR_BACKEND(name) __RWLOCK_PI_UNLOCKED(name)
#endif
#define __RWLOCK_PAIR_INITIALIZER(name) {				\
	.front.paired.cookie = RWLOCK_PAIR_COOKIE(&(name).front),	\
	__PAIR_SPILL(name)					\
	.backend = __PAIR_BACKEND(name.backend),			\
}

void __rwlock_init_paired(struct rwlock_pi_pair *pair, const char *name,
			  struct lock_class_key *key);
#define rwlock_init_paired(p) do {					\
	static struct lock_class_key __key;				\
	BUILD_BUG_ON(!__same_type(*(p), struct rwlock_pi_pair));	\
	__rwlock_init_paired((p), #p, &__key);				\
} while (0)
#else
#define __RWLOCK_PAIR_INITIALIZER(name) { .front = __RW_LOCK_UNLOCKED(name.front) }
#define rwlock_init_paired(p) rwlock_init(&(p)->front)
#endif
#define DEFINE_PAIRED_RWLOCK(name) \
	struct rwlock_pi_pair name = __RWLOCK_PAIR_INITIALIZER(name)
#endif
