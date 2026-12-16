// SPDX-License-Identifier: GPL-2.0-only
/* Uncontended warm-cache comparison. No preemption or IRQ masking. */
#include <linux/module.h>
#include <linux/rwlock_pi.h>
#include <linux/ktime.h>
#include <linux/sched.h>

static DEFINE_PAIRED_RWLOCK(paired);
static struct rwlock_mr3 explicit;
static DEFINE_RWLOCK_PI(single);
static DEFINE_RWLOCK(native);

enum path { RAW_RW, SINGLE_PI, DIRECT_MR, PAIR, FRONT, PATHS };
static const char * const name[] = { "native", "single_pi", "mr", "pair", "front" };

#define RUN_LOOP(acquire, release) do { \
	for (i = 0; i < count; i++) { acquire; barrier(); release; } \
} while (0)

static noinline u64 measure(int mode, int count)
{
	struct mr3_guard g;
	int i;
	u64 start = ktime_get_ns();

	switch (mode) {
	case RAW_RW:
		RUN_LOOP(read_lock(&native), read_unlock(&native));
		break;
	case SINGLE_PI:
		RUN_LOOP(pi_read_lock(&single), pi_read_unlock(&single));
		break;
	case DIRECT_MR:
		RUN_LOOP(mr3_read_lock(&explicit, &g), mr3_read_unlock(&explicit, &g));
		break;
	case PAIR:
		RUN_LOOP(read_lock(&paired), read_unlock(&paired));
		break;
	case FRONT:
		RUN_LOOP(read_lock(&paired.front), read_unlock(&paired.front));
		break;
	}
	return ktime_get_ns() - start;
}

static int __init cost_start(void)
{
	u64 times[PATHS];
	int i, j, mode;

	if (set_cpus_allowed_ptr(current, cpumask_of(cpumask_first(cpu_online_mask))))
		return -EINVAL;
	mr3_init(&explicit);
	for (i = 0; i < PATHS; i++)
		measure(i, 1000);
	if (!current->paired_readers)
		return -ENOMEM;
#ifdef CONFIG_RWLOCK_PI_PAIRED_MR_TEST
	/* A cache miss would consume this flag, invalidating the sample. */
	current->paired_fail_alloc = true;
#endif
	for (i = 0; i < 15; i++) {
		for (j = 0; j < PATHS; j++) {
			mode = (i + j) % PATHS;
			times[mode] = measure(mode, 12000);
			cond_resched();
		}
		for (j = 0; j < PATHS; j++)
			pr_info("READ_COST %d %s 12000 %llu\n", i, name[j], times[j]);
	}
#ifdef CONFIG_RWLOCK_PI_PAIRED_MR_TEST
	if (!current->paired_fail_alloc)
		return -EINVAL;
	current->paired_fail_alloc = false;
#endif
	pr_info("COST_PASS rounds=15\n");
	return 0;
}

static void __exit cost_end(void) {}
module_init(cost_start);
module_exit(cost_end);
MODULE_LICENSE("GPL");
