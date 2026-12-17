// SPDX-License-Identifier: GPL-2.0
#include <assert.h>
#include <stdbool.h>
#include <stdio.h>

#include "rwlock_mr3_poll.h"

struct rwlock_mr3 { unsigned int pending, writers; };
static struct rwlock_mr3 lock;
static struct task { int prio; } task;
static unsigned int steps, event_at, online, checks;
static bool other, resched;

enum event { NONE, EMPTY, ONE_LEFT, LOCAL, WRITER, BACKLOG, FULL, SHRINK, PRIO, RESCHED, OFFLINE };
static enum event event;

static void change(void)
{
	switch (event) {
	case EMPTY: lock.pending = 0; break;
	case ONE_LEFT: lock.pending = 1; break;
	case LOCAL: other = true; break;
	case WRITER: lock.writers = 1; break;
	case BACKLOG: lock.writers = 2; break;
	case FULL: lock.writers = online - 1; break;
	case SHRINK: online = 6; break;
	case PRIO: task.prio = 49; break;
	case RESCHED: resched = true; break;
	case OFFLINE: online = 4; break;
	case NONE: break;
	}
}

static void cpu_relax(void)
{
	assert(++steps <= 2048);
	if (steps == event_at)
		change();
}

#define current (&task)
#define READ_ONCE(x) (x)
#define atomic_read(x) (*(x))
#define need_resched() resched
#define single_task_running() (!other)
#define num_online_cpus() online
#include "drain.h"

static void check(unsigned int cpus, unsigned int pending,
		  enum event what, unsigned int when, unsigned int expected)
{
	lock.pending = pending;
	lock.writers = what == BACKLOG;
	if (what == FULL)
		lock.writers = cpus - 2;
	if (what == SHRINK)
		lock.writers = 5;
	task.prio = 120;
	online = cpus;
	other = resched = false;
	steps = 0;
	event = what;
	event_at = when;
	if (!when)
		change();
	mr3_poll_drain(&lock, 120, cpus);
	assert(steps == expected);
	checks++;
}

int main(void)
{
	unsigned int n, p, i, next, cap;

	for (n = 1; n <= 16; n++)
		for (p = 0; p <= 65; p++) {
			cap = mr3_drain_budget(n, p);
#ifdef MR3_DRAIN_EXTRA
			if (p && p < n && n > 4)
#else
			if (p == 1 && n > 4)
#endif
				cap = 2048;
			check(n, p, NONE, 0, p ? cap : 0);
		}

	for (i = 0; i <= 2048; i++) {
		next = (i + 31) & ~31U;
		check(8, 1, EMPTY, i, i);
		check(8, 1, PRIO, i, i);
		check(8, 1, RESCHED, i, i);
		check(8, 1, LOCAL, i, next);
#ifdef MR3_DRAIN_RESERVED_CPUS
		check(8, 1, WRITER, i, 2048);
		check(8, 1, BACKLOG, i, 2048);
		check(8, 1, SHRINK, i, next < 512 ? 512 : next);
		for (n = 5; n <= 16; n++) {
			check(n, 1, FULL, i, next < 512 ? 512 : next);
			check(n, 2, FULL, i, 512);
		}
#elif defined(MR3_DRAIN_PEERS)
		check(8, 1, WRITER, i, 2048);
		check(8, 1, BACKLOG, i, next < 512 ? 512 : next);
#else
		check(8, 1, WRITER, i, next < 512 ? 512 : next);
#endif
		check(8, 1, OFFLINE, i, next < 512 ? 512 : next);
#ifdef MR3_DRAIN_EXTRA
		check(8, 2, ONE_LEFT, i, 2048);
		check(8, 8, ONE_LEFT, i, i <= 512 ? 2048 : 512);
		check(8, 7, WRITER, i, next < 512 ? 512 : next);
		check(8, 7, BACKLOG, i, 512);
		check(8, 7, OFFLINE, i, next < 512 ? 512 : next);
		check(8, 7, EMPTY, i, i);
		check(8, 7, LOCAL, i, next);
		check(8, 7, PRIO, i, i);
		check(8, 7, RESCHED, i, i);
#else
		check(8, 2, ONE_LEFT, i, i <= 512 ? 2048 : 512);
#endif
	}
	printf("PASS %u drain limits, exits and contention changes\n", checks);
	return 0;
}
