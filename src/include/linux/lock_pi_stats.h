/* SPDX-License-Identifier: GPL-2.0 */
#ifndef _LINUX_LOCK_PI_STATS_H
#define _LINUX_LOCK_PI_STATS_H

#include <linux/types.h>

enum lock_pi_stat_id {
	LOCK_PI_STAT_BOOST,
	LOCK_PI_STAT_DEBOOST,
	LOCK_PI_STAT_CHAIN_WALK,
	LOCK_PI_STAT_CANCEL,
	LOCK_PI_STAT_RW_DRAIN,
	LOCK_PI_STAT_BOOST_C_ENQUEUE,
	LOCK_PI_STAT_BOOST_C_REWEIGHT_UP,
	LOCK_PI_STAT_BOOST_C_REWEIGHT_DOWN,
	LOCK_PI_STAT_BOOST_C_SLOT_FULL,
	LOCK_PI_STAT_NR
};

#ifdef CONFIG_LOCK_PI_STATS
void lock_pi_stats_inc(enum lock_pi_stat_id id);
void lock_pi_stats_record_chain_depth(unsigned int depth);
#else
static inline void lock_pi_stats_inc(enum lock_pi_stat_id id) { }
static inline void lock_pi_stats_record_chain_depth(unsigned int depth) { }
#endif

#endif /* _LINUX_LOCK_PI_STATS_H */
