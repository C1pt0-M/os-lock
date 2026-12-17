/* SPDX-License-Identifier: GPL-2.0 */
#ifndef _KERNEL_LOCKING_MR3_POLL_H
#define _KERNEL_LOCKING_MR3_POLL_H

/* Transient counts are tuning hints only. Never use them for admission. */
#define MR3_SMALL_CPUS 4
#define MR3_GATE_RETRIES 8192
#define MR3_WRITER_RETRIES 1024
#define MR3_READER_RETRIES 4096
#define MR3_LAST_RETRIES 1024
#define MR3_BUSY_RETRIES 128

static inline bool mr3_adaptive(unsigned int cpus)
{
	return cpus > 2 && cpus <= MR3_SMALL_CPUS;
}

static inline unsigned int mr3_gate_budget(unsigned int cpus, bool reader,
					    unsigned int writers,
					    unsigned int pending)
{
	/* Reserve room for the owner. A queued writer counts itself. */
	if (cpus <= 2 || writers >= cpus - 1)
		return 0;
	if (cpus > MR3_SMALL_CPUS)
		return MR3_GATE_RETRIES;
	if (!reader)
		return writers > 1 ? MR3_BUSY_RETRIES : MR3_WRITER_RETRIES;
	if (writers || pending > 1)
		return MR3_BUSY_RETRIES;
	return pending ? MR3_LAST_RETRIES : MR3_READER_RETRIES;
}

/* Once shortened, an in-flight poll never borrows a fresh budget. */
static inline unsigned int mr3_gate_cap(unsigned int left, unsigned int budget)
{
	return left < budget ? left : budget;
}

static inline unsigned int mr3_drain_budget(unsigned int cpus,
					     unsigned int pending)
{
	if (cpus < 2)
		return 0;
	if (cpus > MR3_SMALL_CPUS)
		return 512;
	return mr3_adaptive(cpus) && pending == 1 ? 512 : 128;
}
#endif
