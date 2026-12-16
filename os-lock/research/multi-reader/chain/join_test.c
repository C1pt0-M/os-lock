// SPDX-License-Identifier: GPL-2.0-only
/* Two MR drains share R. R is blocked behind B3 -> rwsem -> mutex. */
#include <linux/module.h>
#include <linux/kthread.h>
#include <linux/sched/signal.h>
#include <linux/sched/task.h>
#include <linux/completion.h>
#include <linux/delay.h>
#include <linux/mutex.h>
#include <linux/rwsem.h>
#include <linux/rwlock_pi.h>
#include <linux/rwlock_mr3.h>

enum role { Z, Y, X, R, RA, RB, WB, WA, H, NR, RELEASE = NR };
static const char * const names[] = {"Z", "Y", "X", "R", "RA", "RB", "WB", "WA", "H", "release"};
static unsigned int rounds = 1;
module_param(rounds, uint, 0444);

struct peer {
	struct task_struct *p;
	struct completion ready, drop, done;
	int rc;
};
static struct peer peers[NR];
static struct rwlock_mr3 a, b;
static struct rwlock_pi_pair pair;
static struct rw_semaphore sem;
static struct mutex tail;
static atomic_t bad = ATOMIC_INIT(0);
static int wb_prio, first;
#define TASK(i) (peers[i].p)
#define P(i) READ_ONCE(TASK(i)->prio)
#define BLOCK(i) READ_ONCE(TASK(i)->pi_blocked_on)
#define TOP(i) READ_ONCE(TASK(i)->pi_top_task)
#define CHECK(cond) do { if (!(cond)) { \
	pr_err("JOIN_FAIL L%d %s\n", __LINE__, #cond); \
	return -EINVAL; } } while (0)
#define UNTIL(cond) do { unsigned long end = jiffies + 4 * HZ; \
	while (!(cond) && time_before(jiffies, end)) usleep_range(100, 300); \
	CHECK(cond); } while (0)
#define WAIT(i, evt) CHECK(wait_for_completion_timeout(&peers[i].evt, 5 * HZ))
#define START(i) do { CHECK(!start_peer(i)); WAIT(i, ready); } while (0)

static int actor(void *arg)
{
	struct peer *t = arg;
	int id = t - peers;
	struct mr3_guard ga, gb;
	struct rwlock_mr3 *lock;

	if (id >= WB)
		allow_signal(SIGKILL);
	if (id == H || (id == WB && wb_prio == 49))
		sched_set_fifo(current);
	else if (id == WB)
		sched_set_fifo_low(current);
	if (current->prio != (id == H ? 49 : id == WB ? wb_prio : 120))
		atomic_inc(&bad);
	switch (id) {
	case Z:
		mutex_lock(&tail);
		complete(&t->ready);
		wait_for_completion(&t->drop);
		mutex_unlock(&tail);
		break;
	case Y:
		down_write(&sem);
		complete(&t->ready);
		mutex_lock(&tail);
		mutex_unlock(&tail);
		up_write(&sem);
		break;
	case X:
		write_lock(&pair);
		complete(&t->ready);
		down_read(&sem);
		up_read(&sem);
		write_unlock(&pair);
		break;
	case R:
		mr3_read_lock(&a, &ga);
		mr3_read_lock(&b, &gb);
		complete(&t->ready);
		read_lock(&pair.front);
		read_unlock(&pair.front);
		mr3_read_unlock(&b, &gb);
		mr3_read_unlock(&a, &ga);
		break;
	case RA:
	case RB:
		lock = id == RA ? &a : &b;
		mr3_read_lock(lock, &ga);
		complete(&t->ready);
		wait_for_completion(&t->drop);
		mr3_read_unlock(lock, &ga);
		break;
	case WB:
	case WA:
		lock = id == WA ? &a : &b;
		complete(&t->ready);
		t->rc = mr3_write_lock_interruptible(lock);
		if (!t->rc)
			mr3_write_unlock(lock);
		break;
	case H:
		complete(&t->ready);
		t->rc = mr3_read_lock_interruptible(&a, &ga);
		if (!t->rc)
			mr3_read_unlock(&a, &ga);
		break;
	}
	if (id >= WB)
		flush_signals(current);
	if (current->prio != current->normal_prio || current->mr_sources ||
	    current->mr_notify || current->pi_blocked_on || current->pi_top_task)
		atomic_inc(&bad);
	complete(&t->done);
	return 0;
}

static int start_peer(int i)
{
	struct task_struct *p = kthread_create(actor, &peers[i], "pc-join-%s", names[i]);

	if (IS_ERR(p))
		return PTR_ERR(p);
	TASK(i) = get_task_struct(p);
	kthread_bind(p, cpumask_local_spread(i, NUMA_NO_NODE));
	wake_up_process(p);
	return 0;
}

/* -1 means absent. MR tracks normal writers as pending, without a PI source. */
static bool sources(int id, int pa, int pb)
{
	unsigned long flags;
	struct rw_mr_source *s;
	bool ok;

	if (pa >= MAX_RT_PRIO)
		pa = -1;
	if (pb >= MAX_RT_PRIO)
		pb = -1;
	if (pa < 0 || (pb >= 0 && pb < pa))
		swap(pa, pb);
	raw_spin_lock_irqsave(&TASK(id)->pi_lock, flags);
	s = TASK(id)->mr_sources;
	if (pa >= 0 && s && s->prio == pa) {
		s = s->next;
		pa = -1;
	}
	if (pb >= 0 && s && s->prio == pb) {
		s = s->next;
		pb = -1;
	}
	ok = pa < 0 && pb < 0 && !s;
	raw_spin_unlock_irqrestore(&TASK(id)->pi_lock, flags);
	return ok;
}

static bool draining(struct rwlock_mr3 *l, int id, int prio)
{
	if (prio < 0)
		return !mr3_closed(l) && !READ_ONCE(l->pending);
	return mr3_closed(l) && READ_ONCE(l->pending) == 2 &&
		READ_ONCE(TASK(id)->mr_notify) && P(id) == prio;
}

static bool reached(int pa, int pb)
{
	int ar = pa < 0 ? 120 : pa, br = pb < 0 ? 120 : pb;
	int best = min(ar, br);

	return draining(&a, WA, pa) && draining(&b, WB, pb) &&
		(pa != 49 || (BLOCK(H) && TOP(WA) == TASK(H))) &&
		(pa != 120 || !TOP(WA)) &&
		BLOCK(R) && TOP(X) == TASK(R) && BLOCK(X) && TOP(Y) == TASK(X) &&
		BLOCK(Y) && TOP(Z) == TASK(Y) &&
		P(RA) == ar && P(RB) == br && P(R) == best &&
		P(X) == best && P(Y) == best && P(Z) == best &&
		sources(R, pa, pb) && sources(RA, pa, -1) && sources(RB, pb, -1);
}

static int snapshot(const char *stage, int pa, int pb)
{
	UNTIL(reached(pa, pb));
	pr_info("JOIN %d %s %s A=%d B=%d RA=%d RB=%d R=%d X=%d Y=%d Z=%d\n",
		wb_prio, names[first], stage, pa < 0 ? -1 : P(WA), pb < 0 ? -1 : P(WB),
		P(RA), P(RB), P(R), P(X), P(Y), P(Z));
	return 0;
}

static int cancel_peer(int i)
{
	CHECK(!send_sig(SIGKILL, TASK(i), 1));
	WAIT(i, done);
	CHECK(peers[i].rc == -EINTR);
	return 0;
}

/* Neither writer may enter before R releases its own guard. */
static int handoff(void)
{
	int i;

	complete(&peers[RA].drop);
	complete(&peers[RB].drop);
	WAIT(RA, done);
	WAIT(RB, done);
	CHECK(READ_ONCE(a.pending) == 1 && READ_ONCE(b.pending) == 1);
	CHECK(mr3_closed(&a) && mr3_closed(&b));
	CHECK(!completion_done(&peers[WA].done) && !completion_done(&peers[WB].done));
	CHECK(BLOCK(H) && TOP(WA) == TASK(H) && P(WA) == 49);
	CHECK(P(R) == 49 && P(X) == 49 && P(Y) == 49 && P(Z) == 49);
	CHECK(sources(R, 49, wb_prio));
	complete(&peers[Z].drop);
	for (i = Z; i <= R; i++)
		WAIT(i, done);
	for (i = WB; i <= H; i++) {
		WAIT(i, done);
		CHECK(!peers[i].rc);
	}
	CHECK(!a.pending && !b.pending && !mr3_closed(&a) && !mr3_closed(&b));
	pr_info("JOIN %d release handoff pending=1,1 acquired=3\n", wb_prio);
	return 0;
}

static int exercise(void)
{
	int i;

	START(Z);
	START(Y);
	UNTIL(BLOCK(Y) && TOP(Z) == TASK(Y));
	START(X);
	UNTIL(BLOCK(X) && TOP(Y) == TASK(X));
	START(R);
	UNTIL(BLOCK(R) && TOP(X) == TASK(R));
	START(RA);
	START(RB);
	CHECK(!snapshot("base", -1, -1));
	START(WB);
	CHECK(!snapshot("writerB", -1, wb_prio));
	START(WA);
	CHECK(!snapshot("writerA", 120, wb_prio));
	START(H);
	CHECK(!snapshot("both", 49, wb_prio));
	if (first == RELEASE)
		return handoff();
	CHECK(!cancel_peer(first));
	CHECK(!snapshot("one", first == H ? 120 : 49, first == H ? wb_prio : -1));
	CHECK(!cancel_peer(first == H ? WB : H));
	CHECK(!snapshot("normal", 120, -1));
	CHECK(!cancel_peer(WA));
	CHECK(!snapshot("clean", -1, -1));
	for (i = Z; i <= RB; i++)
		complete(&peers[i].drop);
	for (i = Z; i <= RB; i++)
		WAIT(i, done);
	return 0;
}

static int run_once(void)
{
	int i, ret;

	memset(peers, 0, sizeof(peers));
	for (i = 0; i < NR; i++) {
		init_completion(&peers[i].ready);
		init_completion(&peers[i].drop);
		init_completion(&peers[i].done);
	}
	mr3_init(&a);
	mr3_init(&b);
	rwlock_init_paired(&pair);
	init_rwsem_pi(&sem);
	mutex_init_pi(&tail);
	ret = exercise();
	for (i = 0; i < NR; i++)
		complete_all(&peers[i].drop);
	for (i = 0; i < NR; i++) {
		if (!TASK(i))
			continue;
		kthread_stop(TASK(i));
		put_task_struct(TASK(i));
	}
	if (ret)
		return ret;
	CHECK(!atomic_read(&bad));
	CHECK(!atomic_read(&a.writers) && !atomic_read(&b.writers));
	CHECK(mr3_write_trylock(&a));
	mr3_write_unlock(&a);
	CHECK(mr3_write_trylock(&b));
	mr3_write_unlock(&b);
	CHECK(read_trylock(&pair));
	read_unlock(&pair);
	CHECK(write_trylock(&pair.front));
	write_unlock(&pair.front);
	CHECK(down_write_trylock(&sem));
	up_write(&sem);
	CHECK(mutex_trylock(&tail));
	mutex_unlock(&tail);
	return 0;
}

static int __init probe_start(void)
{
	static const int prios[] = { 98, 49 };
	static const int orders[] = { H, WB, RELEASE };
	unsigned int i, j, k;
	int ret;

	if (!rounds || rounds > 100)
		return -EINVAL;
	pr_info("JOIN_SIZE native=%zu backend=%zu pair=%zu mr=%zu guard=%zu\n",
		sizeof(rwlock_t), sizeof(rwlock_pi_t), sizeof(pair), sizeof(a),
		sizeof(struct mr3_guard));
	for (i = 0; i < rounds; i++)
		for (j = 0; j < ARRAY_SIZE(prios); j++)
			for (k = 0; k < ARRAY_SIZE(orders); k++) {
				wb_prio = prios[j];
				first = orders[k];
				ret = run_once();
				if (ret)
					return ret;
			}
	pr_info("JOIN_PASS rounds=%u cpus=%u\n", rounds, num_online_cpus());
	return 0;
}
static void __exit probe_end(void) {}
module_init(probe_start);
module_exit(probe_end);
MODULE_LICENSE("GPL");
