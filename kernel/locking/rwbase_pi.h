/* SPDX-License-Identifier: GPL-2.0 */
#ifndef _KERNEL_LOCKING_RWBASE_PI_H
#define _KERNEL_LOCKING_RWBASE_PI_H
#include <linux/atomic.h>
#include <linux/rtmutex.h>
#include "rtmutex_common.h"
#define RWBASE_PI_READER_BIAS (-2147483647 - 1)
#define RWBASE_PI_WRITER_BIAS (1 << 30)

int rwbase_pi_read_slowlock(atomic_t *readers, struct rt_mutex *gate, int state);
void rwbase_pi_wake_writer(atomic_t *readers, struct rt_mutex *gate);
int rwbase_pi_write_slowlock(atomic_t *readers, struct rt_mutex *gate, int state);

static inline bool rwbase_pi_read_trylock(atomic_t *readers, struct rt_mutex *gate)
{
	int count = atomic_read(readers);

	while (count < 0) {
		if (likely(atomic_try_cmpxchg_acquire(readers, &count, count + 1)))
			return true;
	}
	return false;
}

static inline int rwbase_pi_read_lock(atomic_t *readers, struct rt_mutex *gate,
				      int state)
{
	if (likely(rwbase_pi_read_trylock(readers, gate)))
		return 0;
	return rwbase_pi_read_slowlock(readers, gate, state);
}

static inline void rwbase_pi_read_unlock(atomic_t *readers, struct rt_mutex *gate)
{
	/* Publish this reader, including the last exit observed by a writer. */
	if (unlikely(atomic_dec_and_test(readers)))
		rwbase_pi_wake_writer(readers, gate);
}

static inline int rwbase_pi_write_lock(atomic_t *readers, struct rt_mutex *gate,
				       int state)
{
	int bias = RWBASE_PI_READER_BIAS;
	int ret = rt_mutex_lock_nolockdep(gate, state);

	if (ret)
		return ret;
	if (likely(atomic_try_cmpxchg_acquire(readers, &bias,
					    RWBASE_PI_WRITER_BIAS)))
		return 0;
	return rwbase_pi_write_slowlock(readers, gate, state);
}

static inline bool rwbase_pi_write_trylock(atomic_t *readers, struct rt_mutex *gate)
{
	int bias = RWBASE_PI_READER_BIAS;

	if (!rt_mutex_trylock_nolockdep(gate))
		return false;
	if (atomic_try_cmpxchg_acquire(readers, &bias, RWBASE_PI_WRITER_BIAS))
		return true;
	/* Failed acquisition must not close admission or change reader count. */
	rt_mutex_unlock_nolockdep(gate);
	return false;
}

static inline void rwbase_pi_write_release(atomic_t *readers, struct rt_mutex *gate,
					   bool downgrade)
{
	/* finish_drain and last-reader wake still serialize on wait_lock. */
	atomic_set_release(readers, RWBASE_PI_READER_BIAS + downgrade);
	rt_mutex_unlock_nolockdep(gate);
}
#endif
