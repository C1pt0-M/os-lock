// SPDX-License-Identifier: GPL-2.0
/* Host-side word transitions. Count annotations independently of the value. */
#include <assert.h>
#include <stdbool.h>
#include <stdio.h>

struct task_struct { int dummy; };
struct rt_mutex { struct task_struct *owner; };
struct rt_mutex_waiter { struct task_struct *task; };
struct wake_q_head { struct task_struct *next; };

static struct task_struct donor;
static struct rt_mutex_waiter first_waiter = { &donor };
static bool queued;
static unsigned int reads, writes;

#define RT_MUTEX_HAS_WAITERS 1UL
#define READ_ONCE(x) (reads++, (x))
#define WRITE_ONCE(x, v) (writes++, (x) = (v))
#define __sched
#define raw_spin_lock(p) ((void)0)
#define raw_spin_unlock(p) ((void)0)
#define lockdep_assert_held(p) ((void)0)
#define debug_rt_mutex_unlock(p) ((void)0)
#define rt_mutex_top_waiter(l) (&first_waiter)
#define rt_mutex_has_waiters(l) queued
#define rt_mutex_dequeue_pi(t, w) ((void)0)
#define rt_mutex_adjust_prio(t) ((void)0)
#define preempt_disable() ((void)0)
#define wake_q_add(q, t) ((q)->next = (t))

#include "owner.h"

static void check(struct rt_mutex *lock, unsigned long expected, unsigned int n)
{
	assert((unsigned long)lock->owner == expected);
	assert(reads == n && writes == 1);
	reads = writes = 0;
}

int main(void)
{
	struct rt_mutex lock;
	struct wake_q_head q = { NULL };
	unsigned long ptr, tag, word;
	unsigned int cases = 0;

	for (ptr = 0; ptr <= 0x10000; ptr += 16) {
		for (tag = 0; tag <= RT_MUTEX_PI_TAG; tag += 8) {
			word = ptr | tag;
			lock.owner = (struct task_struct *)word;
			mark_rt_mutex_waiters(&lock);
			check(&lock, word | RT_MUTEX_HAS_WAITERS, 1);
			mark_rt_mutex_waiters(&lock);
			check(&lock, word | RT_MUTEX_HAS_WAITERS, 1);
			clear_rt_mutex_waiters(&lock);
			check(&lock, word, 1);
			if (ptr) {
				lock.owner = (struct task_struct *)(word | RT_MUTEX_HAS_WAITERS);
				q.next = NULL;
				mark_wakeup_next_waiter(&q, &lock);
				check(&lock, tag | RT_MUTEX_HAS_WAITERS, 1);
				assert(q.next == &donor);
			}
			cases++;
		}
	}
	/* Futexes do not carry the enclosing mutex/rwsem tag. */
	lock.owner = &donor;
	queued = false;
	q.next = NULL;
	assert(!__rt_mutex_futex_unlock(&lock, &q));
	check(&lock, 0, 0);
	assert(!q.next);
	printf("PASS owner word tag=%lu cases=%u\n", RT_MUTEX_PI_TAG, cases);
}
