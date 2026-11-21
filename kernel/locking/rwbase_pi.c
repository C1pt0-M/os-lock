// SPDX-License-Identifier: GPL-2.0
#include <linux/sched.h>
#include <linux/sched/debug.h>
#include <linux/sched/signal.h>
#include <linux/sched/wake_q.h>
#include "rtmutex_common.h"
#include "rwbase_pi.h"

noinline int __sched rwbase_pi_read_slowlock(atomic_t *readers, struct rt_mutex *gate,
					  int state)
{
	int ret;

	raw_spin_lock_irq(&gate->wait_lock);
	ret = rt_mutex_lock_locked_nolockdep(gate, state);
	if (!ret)
		atomic_inc(readers);
	raw_spin_unlock_irq(&gate->wait_lock);
	if (!ret)
		rt_mutex_unlock_nolockdep(gate);
	return ret;
}

noinline void rwbase_pi_wake_writer(atomic_t *readers, struct rt_mutex *gate)
{
	unsigned long flags;
	DEFINE_WAKE_Q(wake_q);

	raw_spin_lock_irqsave(&gate->wait_lock, flags);
	/* A delayed old-cycle wake must recheck before taking an owner ref. */
	if (!atomic_read(readers))
		wake_q_add(&wake_q, rt_mutex_owner(gate));
	raw_spin_unlock_irqrestore(&gate->wait_lock, flags);
	wake_up_q(&wake_q);
}

static bool rwbase_pi_finish_drain(atomic_t *readers)
{
	if (atomic_read_acquire(readers))
		return false;
	atomic_set(readers, RWBASE_PI_WRITER_BIAS);
	return true;
}

noinline int __sched rwbase_pi_write_slowlock(atomic_t *readers, struct rt_mutex *gate,
					   int state)
{
	raw_spin_lock_irq(&gate->wait_lock);
	(void)atomic_sub_return(RWBASE_PI_READER_BIAS, readers);
	/* Readers may have left after the fast CAS failed: no state change needed. */
	if (rwbase_pi_finish_drain(readers)) {
		raw_spin_unlock_irq(&gate->wait_lock);
		return 0;
	}
	for (;;) {
		set_current_state(state);
		if (rwbase_pi_finish_drain(readers)) {
			__set_current_state(TASK_RUNNING);
			raw_spin_unlock_irq(&gate->wait_lock);
			return 0;
		}
		if (signal_pending_state(state, current))
			break;
		raw_spin_unlock_irq(&gate->wait_lock);
		schedule();
		raw_spin_lock_irq(&gate->wait_lock);
	}
	__set_current_state(TASK_RUNNING);
	/* Cancellation must preserve concurrent reader exits, unlike write release. */
	atomic_add_return_release(RWBASE_PI_READER_BIAS, readers);
	raw_spin_unlock_irq(&gate->wait_lock);
	rt_mutex_unlock_nolockdep(gate);
	return -EINTR;
}
