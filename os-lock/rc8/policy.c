// SPDX-License-Identifier: GPL-2.0
#include <assert.h>
#include <stdbool.h>
#include <stdio.h>

#include "rwlock_mr3_poll.h"

int main(void)
{
	unsigned int n, writers, pending, left, cap, checks = 0;

	for (n = 1; n <= 8; n++) {
		for (writers = 0; writers <= 9; writers++) {
			for (pending = 0; pending <= 65; pending++) {
				unsigned int reader, writer;

				reader = mr3_gate_budget(n, true, writers, pending);
				writer = mr3_gate_budget(n, false, writers, pending);
				if (n <= 2 || writers + 1 >= n) {
					assert(!reader && !writer);
				} else if (n > 4) {
					assert(reader == 8192 && writer == 8192);
				} else {
					assert(writer == (writers > 1 ? 128 : 1024));
					if (writers || pending > 1)
						assert(reader == 128);
					else
						assert(reader == (pending ? 1024 : 4096));
				}
				checks++;
			}
		}
	}

	/* One wait sees a drain, a backlog, relief, then saturation. */
	left = mr3_gate_budget(4, true, 0, 0);
	cap = mr3_gate_budget(4, true, 0, 1);
	left = mr3_gate_cap(left - 64, cap);
	assert(left == 1024);
	left = mr3_gate_cap(left - 64, mr3_gate_budget(4, true, 1, 2));
	assert(left == 128);
	left = mr3_gate_cap(left - 64, mr3_gate_budget(4, true, 0, 0));
	assert(left == 64);
	left = mr3_gate_cap(left, mr3_gate_budget(4, true, 3, 0));
	assert(!left && !mr3_gate_cap(left, 8192));
	assert(mr3_drain_budget(1, 1) == 0);
	assert(mr3_drain_budget(2, 1) == 128);
	assert(mr3_drain_budget(3, 1) == 512);
	assert(mr3_drain_budget(4, 2) == 128);
	assert(mr3_drain_budget(8, 2) == 512);
	printf("PASS %u gate samples, shrinking budget and drain limits\n", checks);
	return 0;
}
