/* SPDX-License-Identifier: GPL-2.0 */
#ifndef _LOCKING_RWLOCK_MR_COMMON_H
#define _LOCKING_RWLOCK_MR_COMMON_H
static __always_inline bool mr_bad_context(void)
{
	return in_atomic() || in_interrupt() || irqs_disabled() ||
	       READ_ONCE(current->state) != TASK_RUNNING;
}

static void mr_context(void)
{
	BUG_ON(mr_bad_context());
}

/* state or bucket -> holder's pi_lock -> rq. MAX_PRIO means unlinked. */
static bool mr_set(struct task_struct *p, struct rw_mr_source *s, int prio)
{
	struct rw_mr_source **pos;
	int old;
	bool changed;

	if (!p || s->prio == prio)
		return false;
	raw_spin_lock(&p->pi_lock);
	old = p->prio;
	if (s->prio != MAX_PRIO) {
		pos = &p->mr_sources;
		while (*pos && *pos != s)
			pos = &(*pos)->next;
		BUG_ON(!*pos);
		*pos = s->next;
		s->next = NULL;
	}
	s->prio = prio;
	if (prio != MAX_PRIO) {
		pos = &p->mr_sources;
		while (*pos && (*pos)->prio <= prio)
			pos = &(*pos)->next;
		s->next = *pos;
		*pos = s;
	}
	rt_mutex_mr_recompute(p);
	changed = old != p->prio;
	raw_spin_unlock(&p->pi_lock);
	return changed;
}

/*
 * One stack notification per sleep. A priority change before arming is
 * caught by the comparison under pi_lock. After arming, the scheduler
 * clears mr_notify under the same lock and queues exactly one callback.
 * Check the cleared pointer even if priority already changed back.
 */
struct mr_notice {
	struct irq_work work;
	wait_queue_head_t *queue;
};

static void mr_notify(struct irq_work *work)
{
	struct mr_notice *notice = container_of(work, struct mr_notice, work);

	wake_up_all(notice->queue);
}

#endif
