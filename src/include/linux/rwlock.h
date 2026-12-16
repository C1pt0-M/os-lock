#ifndef __LINUX_RWLOCK_H
#define __LINUX_RWLOCK_H

#ifndef __LINUX_SPINLOCK_H
# error "please don't include this file directly"
#endif

/*
 * rwlock related methods
 *
 * split out from spinlock.h
 *
 * portions Copyright 2005, Red Hat, Inc., Ingo Molnar
 * Released under the General Public License (GPL).
 */

#ifdef CONFIG_DEBUG_SPINLOCK
  extern void __rwlock_init(rwlock_t *lock, const char *name,
			    struct lock_class_key *key);
# define rwlock_init(lock)					\
do {								\
	static struct lock_class_key __key;			\
								\
	__rwlock_init((lock), #lock, &__key);			\
} while (0)
#else
# define rwlock_init(lock)					\
	do { *(lock) = __RW_LOCK_UNLOCKED(lock); } while (0)
#endif

#ifdef CONFIG_DEBUG_SPINLOCK
 extern void do_raw_read_lock(rwlock_t *lock) __acquires(lock);
#define do_raw_read_lock_flags(lock, flags) do_raw_read_lock(lock)
 extern int do_raw_read_trylock(rwlock_t *lock);
 extern void do_raw_read_unlock(rwlock_t *lock) __releases(lock);
 extern void do_raw_write_lock(rwlock_t *lock) __acquires(lock);
#define do_raw_write_lock_flags(lock, flags) do_raw_write_lock(lock)
 extern int do_raw_write_trylock(rwlock_t *lock);
 extern void do_raw_write_unlock(rwlock_t *lock) __releases(lock);
#else

#ifndef arch_read_lock_flags
# define arch_read_lock_flags(lock, flags)	arch_read_lock(lock)
#endif

#ifndef arch_write_lock_flags
# define arch_write_lock_flags(lock, flags)	arch_write_lock(lock)
#endif

# define do_raw_read_lock(rwlock)	do {__acquire(lock); arch_read_lock(&(rwlock)->raw_lock); } while (0)
# define do_raw_read_lock_flags(lock, flags) \
		do {__acquire(lock); arch_read_lock_flags(&(lock)->raw_lock, *(flags)); } while (0)
# define do_raw_read_trylock(rwlock)	arch_read_trylock(&(rwlock)->raw_lock)
# define do_raw_read_unlock(rwlock)	do {arch_read_unlock(&(rwlock)->raw_lock); __release(lock); } while (0)
# define do_raw_write_lock(rwlock)	do {__acquire(lock); arch_write_lock(&(rwlock)->raw_lock); } while (0)
# define do_raw_write_lock_flags(lock, flags) \
		do {__acquire(lock); arch_write_lock_flags(&(lock)->raw_lock, *(flags)); } while (0)
# define do_raw_write_trylock(rwlock)	arch_write_trylock(&(rwlock)->raw_lock)
# define do_raw_write_unlock(rwlock)	do {arch_write_unlock(&(rwlock)->raw_lock); __release(lock); } while (0)
#endif

/*
 * Define the various rw_lock methods.  Note we define these
 * regardless of whether CONFIG_SMP or CONFIG_PREEMPT are set. The various
 * methods are defined as nops in the case they are not required.
 */
/*
 * An explicit spin-only declaration is the proof used by the compiler.
 * A plain rwlock_t pointer can also name a pair front. Never infer a
 * native lock from its address, alignment or __builtin_object_size().
 */
struct rwlock_pi_pair;
typedef struct {
	rwlock_t base;
} rwlock_native_t;

#define DEFINE_NATIVE_RWLOCK(x) \
	rwlock_native_t x = { .base = __RW_LOCK_UNLOCKED(x.base) }
#define rwlock_init_native(p) rwlock_init(&(p)->base)

#define __rw_is_native(l) __same_type((l), rwlock_native_t *)
#define __rw_is_pair(l) __same_type((l), struct rwlock_pi_pair *)
/* Both wrapper types start with rwlock_t. Evaluate l exactly once. */
#define __rw_base(l) __builtin_choose_expr(__rw_is_native(l) || \
		__rw_is_pair(l), (rwlock_t *)(l), (l))

#ifdef CONFIG_RWLOCK_PI_PAIRED
/*
 * A live x86 qrwlock has wlocked == 0 or 0xff, even with waiters.
 * Treat every other value as untrusted until the address check succeeds.
 * Pairs are 16-byte aligned. Low nibble 0101 is two bits away from both
 * native encodings. The cookie is compared as an integer, never followed.
 */
#define RWLOCK_PAIR_COOKIE(l) ((unsigned long)(l) + 5UL)

static __always_inline bool rwlock_needs_validation(const rwlock_t *lock)
{
	u8 state = READ_ONCE(lock->raw_lock.wlocked);

	return (u8)(state + 1) > 1;
}

/* Only call on a non-native candidate. No backend access here. */
static __always_inline bool rwlock_pair_valid(const rwlock_t *lock)
{
	return !((unsigned long)lock & 15) &&
	       READ_ONCE(lock->paired.cookie) == RWLOCK_PAIR_COOKIE(lock);
}

void paired_read_lock(rwlock_t *lock) __acquires(lock);
void paired_write_lock(rwlock_t *lock) __acquires(lock);
int paired_read_trylock(rwlock_t *lock);
int paired_write_trylock(rwlock_t *lock);
void paired_read_unlock(rwlock_t *lock) __releases(lock);
void paired_write_unlock(rwlock_t *lock) __releases(lock);

/* Keep the original wrappers for debug instrumentation and lockbreak. */
#if defined(CONFIG_DEBUG_SPINLOCK) || defined(CONFIG_DEBUG_LOCK_ALLOC) || \
	defined(CONFIG_GENERIC_LOCKBREAK) || defined(CONFIG_LOCK_STAT)
#define __rw_plain(op, l) _raw_##op(l)
#else
#define __rw_plain(op, l) __raw_##op(l)
#endif

/* Known pairs still validate their entire cookie in paired_*(). */
#define __rw_select(l, op) ({						\
	rwlock_t *__rw_obj = __rw_base(l);				\
	if (__rw_is_native(l) && IS_ENABLED(CONFIG_DEBUG_SPINLOCK))	\
		BUG_ON(rwlock_needs_validation(__rw_obj));		\
	__rw_is_pair(l) || (!__rw_is_native(l) &&			\
		unlikely(rwlock_needs_validation(__rw_obj))) ?		\
		paired_##op(__rw_obj) : __rw_plain(op, __rw_obj);	\
})
#define __rw_native(l) ({						\
	rwlock_t *__native_obj = __rw_base(l);				\
	BUILD_BUG_ON(__rw_is_pair(l));					\
	if (!__rw_is_native(l) || IS_ENABLED(CONFIG_DEBUG_SPINLOCK))	\
		BUG_ON(rwlock_needs_validation(__native_obj));		\
	__native_obj;							\
})
#else
#define __rw_select(l, op) _raw_##op(__rw_base(l))
#define __rw_native(l) __builtin_choose_expr(__rw_is_native(l), (rwlock_t *)(l), (l))
#endif

#define read_trylock(lock)	__cond_lock(lock, __rw_select(lock, read_trylock))
#define write_trylock(lock)	__cond_lock(lock, __rw_select(lock, write_trylock))

#define write_lock(lock)	__rw_select(lock, write_lock)
#define read_lock(lock)		__rw_select(lock, read_lock)

#if defined(CONFIG_SMP) || defined(CONFIG_DEBUG_SPINLOCK)

#define read_lock_irqsave(lock, flags)			\
	do {						\
		typecheck(unsigned long, flags);	\
		flags = _raw_read_lock_irqsave(__rw_native(lock));	\
	} while (0)
#define write_lock_irqsave(lock, flags)			\
	do {						\
		typecheck(unsigned long, flags);	\
		flags = _raw_write_lock_irqsave(__rw_native(lock));	\
	} while (0)

#else

#define read_lock_irqsave(lock, flags)			\
	do {						\
		typecheck(unsigned long, flags);	\
		_raw_read_lock_irqsave(__rw_native(lock), flags);	\
	} while (0)
#define write_lock_irqsave(lock, flags)			\
	do {						\
		typecheck(unsigned long, flags);	\
		_raw_write_lock_irqsave(__rw_native(lock), flags);	\
	} while (0)

#endif

#define read_lock_irq(lock)		_raw_read_lock_irq(__rw_native(lock))
#define read_lock_bh(lock)		_raw_read_lock_bh(__rw_native(lock))
#define write_lock_irq(lock)		_raw_write_lock_irq(__rw_native(lock))
#define write_lock_bh(lock)		_raw_write_lock_bh(__rw_native(lock))
#define read_unlock(lock)		__rw_select(lock, read_unlock)
#define write_unlock(lock)		__rw_select(lock, write_unlock)
#define read_unlock_irq(lock)		_raw_read_unlock_irq(__rw_native(lock))
#define write_unlock_irq(lock)		_raw_write_unlock_irq(__rw_native(lock))

#define read_unlock_irqrestore(lock, flags)			\
	do {							\
		typecheck(unsigned long, flags);		\
		_raw_read_unlock_irqrestore(__rw_native(lock), flags);	\
	} while (0)
#define read_unlock_bh(lock)		_raw_read_unlock_bh(__rw_native(lock))

#define write_unlock_irqrestore(lock, flags)		\
	do {						\
		typecheck(unsigned long, flags);	\
		_raw_write_unlock_irqrestore(__rw_native(lock), flags);	\
	} while (0)
#define write_unlock_bh(lock)		_raw_write_unlock_bh(__rw_native(lock))

#define write_trylock_irqsave(lock, flags) \
({ \
	local_irq_save(flags); \
	__cond_lock(lock, _raw_write_trylock(__rw_native(lock))) ? \
	1 : ({ local_irq_restore(flags); 0; }); \
})

#endif /* __LINUX_RWLOCK_H */
