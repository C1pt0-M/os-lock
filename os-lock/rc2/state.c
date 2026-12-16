// SPDX-License-Identifier: GPL-2.0-only
/* Run last. A previous lockdep splat can disable further checking. */
#include <linux/module.h>
#include <linux/debug_locks.h>
#include <linux/rwlock_pi.h>
#include <linux/utsname.h>

static int __init state_init(void)
{
	if (IS_ENABLED(CONFIG_PROVE_LOCKING) && !READ_ONCE(debug_locks))
		return -EINVAL;
	if (current->mr_sources || current->mr_notify || current->paired_counted ||
	    current->pi_blocked_on || current->prio != current->normal_prio)
		return -EINVAL;
	pr_info("RC2_STATE,%s,%d,%d,%d,%u\n", init_utsname()->release,
		IS_ENABLED(CONFIG_PROVE_LOCKING), IS_ENABLED(CONFIG_DEBUG_RT_MUTEXES),
		IS_ENABLED(CONFIG_DEBUG_ATOMIC_SLEEP), num_online_cpus());
	return 0;
}

static void __exit state_exit(void) {}

module_init(state_init);
module_exit(state_exit);
MODULE_LICENSE("GPL");
