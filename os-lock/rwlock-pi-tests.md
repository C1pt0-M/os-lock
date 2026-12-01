# Task-context PI rwlock acceptance fixtures

The feature is independent of MUTEX_PI and RWSEM_PI. CONFIG_RWLOCK_PI=y
requires RT_MUTEXES and PREEMPT_COUNT. Include linux/rwlock_pi.h; initialize
with rwlock_init_pi(), DEFINE_RWLOCK_PI(), or __RWLOCK_PI_UNLOCKED().
Only pi_read_lock, pi_write_lock, pi_read_trylock, pi_write_trylock,
pi_read_unlock and pi_write_unlock are supplied. No BH/IRQ variants exist.

PI calls require TASK_RUNNING sleepable task context, enabled interrupts,
and no preempt-disable or interrupt nesting. Migration is allowed. There
is no implicit CPU-local or RCU protection, recursive same-instance read,
upgrade or downgrade API. A successful acquisition is released by the same
task. Anonymous reader ownership is not tracked in non-Lockdep builds.
Blocking calls are uninterruptible: a pending signal does not cancel them.
A task queued on the RT-Mutex Gate may donate priority to its owner.
A writer holds that Gate during DRAIN but does not donate priority to the
active readers it is waiting for: their ownership is anonymous. This is
not PI for multiple concurrent holders. Writer reopen uses a fully ordered
counter update to publish the critical section even when a fast reader's
acquire observes an intervening reader RMW rather than reopen directly.
Keep the lock storage alive until all users have returned from their lock
operations, including unlock. In particular, the last reader can still be
running the writer-wakeup path after its count decrement.

Invalid-context try calls WARN and return zero without acquisition. Invalid
void acquisitions and write unlock by a non-owner WARN then BUG rather than
returning to an unprotected critical section. With Lockdep active, same
instance reacquisition is rejected before enqueueing. Run misuse tests in
separate guests; their expected warnings/BUGs are not positive-suite passes.

CONFIG_RWLOCK_PI=n aliases the type and six operations to native rwlock_t.
That fallback does not provide PI and its critical sections cannot sleep.
Callers that need PI or sleep while holding the lock must depend on
CONFIG_RWLOCK_PI. The enabled type is not a drop-in native rwlock replacement.
Three-sleeping-lock chain
tests only execute with MUTEX_PI, RWSEM_PI and RWLOCK_PI all enabled.

## Module parameters

Build rwlock_pi_test.ko against each exact guest kernel, never the host.
kind=0 selects native rwlock_t; kind=1 selects rwlock_pi_t (native fallback
when disabled). suite=0 runs functional, try rollback, migration, gate PI
and DRAIN-boundary checks. With an active reader and a writer in DRAIN,
a separate task verifies that both read and write trylock fail. suite=1
exercises all six three-type orderings with same/cross CPU placement and
root/two-middle priority restoration.
suite=2 runs eight workers, 4R4W for at least twenty seconds; suite=3 runs
31 measured rounds of 100,000 uncontended pairs and four throughput mixes
of 25,000 operations per worker. suite=4 runs four inversion/response
scenarios; native critical sections use fixed CPU busy work and never
sleep or wait for another task while holding the lock. suite=6 prints
type sizes for guest Slab comparison.

suite=7 is the second-round reliability suite (`kind=1`, at least two CPUs).
It runs 1R1W, 4R4W, 8R1W, 1R8W, 8R8W, writer-only handoff, long readers,
mixed trylock/blocking acquisition, and repeated migration while held.
`reliability_secs` is the duration per case (default 3, range 1–60);
`reliability_seed` sets the per-worker PRNG sequences for mixed trylock
(default `0x510274`). Scheduling is not deterministic. Each case allocates a
new lock object, checks exclusion and a payload written under the lock, joins
all workers, verifies that the lock is reusable and its Gate is idle, and frees
it. `RLP_R2_CASE` and `RLP_R2_WORK` report progress, wait time and failures;
the long-reader, mixed-try and migration cases require evidence that their
intended paths were exercised. Bound each guest run with a host timeout.

suite=5 negative=1/7/8/9/10 tests try failure under preempt-disable, IRQ-off,
non-RUNNING, hardirq and BH-disabled contexts respectively. negative=2/3/4
provokes void-acquire fail-stop under atomic/IRQ-off/non-RUNNING contexts;
negative=5 is a Lockdep-held recursive read; negative=6 is non-owner write
unlock. Each case needs its own guest.

For startup cleanup checks, a positive `startup_fault=N` injects `-ENOMEM`
at the Nth peer or chain creation. A negative `startup_fault=-N` makes that
worker omit its readiness notification, exercising the real two-second
wait timeout. With all three PI options enabled, use `suite=1` with `2` and
`-2` for partial-chain cleanup; `suite=0` with `6` or `-3` exercises peer
cleanup. Module insertion must fail, with no workers left behind; normal
insertion and removal must still succeed afterwards. Zero disables injection.

RLP_INV columns: kind, group, H_write, M_enabled, trial, control_wake_to_done_ns,
H_call_to_acquire_ns, H_cpu_ns, owner_cpu_ns, owner_wall_ns, owner_base_prio,
owner_before_unlock_prio, owner_after_unlock_prio. Group0 is same-CPU writer,
group1 cross-CPU writer, group2 reader-owner/writer-H DRAIN, group3 an
unrelated high-priority task. A zero call-to-acquire value in group3 means
no lock request, not zero scheduling delay.

The external results runner records full serial logs, exact commands,
matching configs/images/modules and SHA-256. Formal performance must run
only after all host compilation finishes. KernelAddressSanitizer and KCSAN
are deliberately deferred pending code/data acceptance.
