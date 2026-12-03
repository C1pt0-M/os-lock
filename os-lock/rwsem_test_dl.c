/* Set the reader's policy through the guest's real sched_setattr syscall. */
#define _GNU_SOURCE
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/syscall.h>
#include <unistd.h>

int main(int argc, char **argv)
{
    struct {
        uint32_t size, policy;
        uint64_t flags;
        int32_t nice;
        uint32_t priority;
        uint64_t runtime, deadline, period;
    } attr = { .size = sizeof(attr), .policy = 6, .runtime = 2000000,
               .deadline = 20000000, .period = 20000000 };

    if (argc != 2)
        return 2;
    if (syscall(SYS_sched_setattr, atoi(argv[1]), &attr, 0) == 0)
        return 0;
    perror("sched_setattr(SCHED_DEADLINE)");
    return 1;
}
