/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The output lock of the i386 early consoles (PC/AT and PC-98).
 *
 * The consoles print before the kernel publishes its own, and a fatal
 * report (an NMI, a fault, a machine check, a fatal stop) may start on the
 * CPU that is in the middle of a print, or on a CPU while another one that
 * holds the lock has stopped for good.  So the lock records who holds it,
 * lets that CPU through again without waiting, and, once a fatal report
 * has started, waits for another CPU only for a bounded time.
 *
 * Nothing here uses the __atomic builtins.  A kernel for the plain i386
 * calls the HAL's atomic runtime for every one of them, and that runtime
 * serializes with a global guard once more than one CPU runs; a report that
 * started inside such a region on the same CPU would wait for itself.  The
 * lock word is taken with one inline exchange instruction instead, and every
 * other field is a plain volatile word that one CPU writes and any CPU
 * reads, which the processor orders in program order.
 *
 * Everything here is inline and touches only the lock it is given, so a
 * host test can include this file with I386_CONS_LOCK_TEST defined; that
 * build takes the CPU value and the spin hint from the test.
 */

#ifndef HAL_I386_CONS_LOCK_H
#define HAL_I386_CONS_LOCK_H

#if !defined(I386_CONS_LOCK_TEST)
#include "../fatal-guard.h"
#include "smp.h"
#endif

/*
 * The lock.  The word is taken and given by the holder only; the owner
 * field is written by the holder only; the two marks are written by any
 * CPU and never cleared.
 */
struct i386_cons_lock {
	volatile unsigned word;		/* 0 free, 1 held; taken only by an exchange */
	volatile unsigned owner;	/* the holder's value plus 1, 0 for none */
	volatile unsigned fatal;	/* sticky: a fatal report has started */
	volatile unsigned lockless;	/* sticky: a fatal wait ran out once */
};

/* The token bits of a caller that took the lock or went on without it. */
#define I386_CONS_TOKEN_INTERRUPTS 1U	/* the caller's interrupts were enabled */
#define I386_CONS_TOKEN_UNOWNED 2U	/* the lock was not taken, so it is not given */

/* The value of a CPU that cannot be told from another one. */
#define I386_CONS_OWNER_UNKNOWN (~0U)

/* How many spins a fatal report waits for another CPU's lock. */
#ifndef I386_CONS_FATAL_WAIT_SPINS
#define I386_CONS_FATAL_WAIT_SPINS (1U << 20)
#endif

#if defined(I386_CONS_LOCK_TEST)

/* The host test supplies the calling CPU's value and the spin hint. */
unsigned i386_cons_lock_test_self(void);
void i386_cons_lock_test_relax(void);

#define i386_cons_lock_try_(word_)					\
	(__atomic_exchange_n((word_), 1U, __ATOMIC_ACQUIRE) == 0U)
#define i386_cons_lock_relax_() i386_cons_lock_test_relax()

#else

#define i386_cons_lock_try_(word_) hal_atomic_uint_try_acquire(word_)
#define i386_cons_lock_relax_() hal_atomic_relax()

#endif

/*
 * Reports the calling CPU's value for the lock: its fatal-stop value plus
 * one, or I386_CONS_OWNER_UNKNOWN for a CPU that has none.  Reads no more
 * than the local APIC ID, so a report in an NMI can call it.
 */
static inline unsigned
i386_cons_lock_self(
	void)
{
#if defined(I386_CONS_LOCK_TEST)
	/* The test names the CPU. */
	return i386_cons_lock_test_self();
#else
	unsigned value;

	/* Reads the CPU's value without any check that can itself stop. */
	value = i386_smp_fatal_cpu_value();

	/* A CPU that has no value cannot be told from another one. */
	if (value >= HAL_FATAL_GUARD_CPU_UNKNOWN)
		return I386_CONS_OWNER_UNKNOWN;

	/* The value plus one, so that 0 stays "no holder". */
	return value + 1U;
#endif
}

/*
 * Takes the lock for the CPU whose value is self.
 *
 * Returns 1 when the CPU holds the lock now, and 0 when it does not: the
 * CPU holds it already (a report that came in on top of its own print), or
 * a fatal report has run out of patience for the CPU that holds it.  In
 * both cases the caller goes on without holding it and must not give it.
 * Without a fatal report the wait for another CPU has no bound.
 */
static inline int
i386_cons_lock_take(
	struct i386_cons_lock *lock,
	unsigned self)
{
	unsigned spins;

	/* Takes a free lock at once. */
	if (i386_cons_lock_try_(&lock->word)) {
		/* Names the holder before anything else is printed. */
		lock->owner = self;
		__asm__ volatile("" ::: "memory");
		return 1;
	}

	/* Waits for the holder to give the lock. */
	spins = 0;
	for (;;) {
		/* A CPU that holds the lock goes on without waiting for itself. */
		if (self != I386_CONS_OWNER_UNKNOWN && lock->owner == self)
			return 0;

		/* A fatal report does not wait for ever for another CPU. */
		if (lock->fatal != 0) {
			/* A wait that ran out once is not waited for again. */
			if (lock->lockless != 0)
				return 0;

			/* Gives up for good when the wait ran out. */
			if (++spins >= I386_CONS_FATAL_WAIT_SPINS) {
				lock->lockless = 1;
				__asm__ volatile("" ::: "memory");
				return 0;
			}
		}

		/* Lets the processor rest, then tries again. */
		i386_cons_lock_relax_();
		if (i386_cons_lock_try_(&lock->word)) {
			/* Names the holder before anything else is printed. */
			lock->owner = self;
			__asm__ volatile("" ::: "memory");
			return 1;
		}
	}
}

/*
 * Gives the lock when owned is nonzero, that is when i386_cons_lock_take()
 * returned 1; does nothing otherwise.  The processor orders the stores, so
 * a compiler barrier is enough to publish the output first.
 */
static inline void
i386_cons_lock_give(
	struct i386_cons_lock *lock,
	int owned)
{
	/* A caller that never held the lock has nothing to give. */
	if (!owned)
		return;

	/* Clears the holder, then frees the word. */
	lock->owner = 0;
	__asm__ volatile("" ::: "memory");
	lock->word = 0;
}

/*
 * Marks that a fatal report has started: from now on a wait for another
 * CPU's lock is bounded.  Never undone.
 */
static inline void
i386_cons_lock_fatal(
	struct i386_cons_lock *lock)
{
	/* Publishes the mark before the report prints. */
	lock->fatal = 1;
	__asm__ volatile("" ::: "memory");
}

/*
 * Gives up the lock a CPU that is about to stop for good may hold, so that
 * a CPU that still prints does not wait for it.  A CPU that does not hold
 * the lock changes nothing.
 */
static inline void
i386_cons_lock_abandon(
	struct i386_cons_lock *lock,
	unsigned self)
{
	/* Only the holder gives the lock up. */
	if (self == I386_CONS_OWNER_UNKNOWN || lock->owner != self)
		return;

	/* Clears the holder, then frees the word. */
	lock->owner = 0;
	__asm__ volatile("" ::: "memory");
	lock->word = 0;
}

#endif
