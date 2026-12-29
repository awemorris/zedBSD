/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Spinlocks and sleeping mutexes.
 *
 * A spinlock records its owning CPU so that recursive acquisition and a
 * release by another CPU trap immediately.  A mutex is a spinlock-guarded
 * ownership flag whose waiters sleep on a wait queue; mutex_wait() lets the
 * holder sleep on a condition while temporarily yielding the mutex.
 *
 * A release wakes a waiter but does not give it the mutex, so a thread that
 * takes the mutex again at once can beat the woken one without limit.  A
 * mutex marked with mutex_set_fair() guards against that: once a woken
 * waiter finds it taken again after waiting 10 ms or more, each release
 * hands the mutex to the waiter at the head (the heir), which no other
 * thread can take, until an heir had waited less than that or nobody else
 * waits.  Otherwise a mutex behaves as if the mark did not exist.
 *
 * Until a second CPU starts (lock_cpus_start()), no other CPU can touch a
 * lock, and the words are read and written with plain accesses: a spinlock
 * is only ever taken with interrupts disabled, which alone excludes the
 * interrupt handlers and the preemption of the holder, and a mutex's
 * locked word is changed with interrupts disabled for the change.  The
 * words keep the same values as with the atomic accesses, so a lock held
 * when the other CPUs start is released the usual way.  On a port without
 * native atomics every atomic access is a call into a serialized region of
 * the HAL, several of them for each lock and release.  A build with
 * KERN_LOCK_DEBUG traps when a spinlock is taken or released with
 * interrupts enabled while only one CPU runs, which the plain accesses
 * rely on.
 */

#include <kern/lock.h>
#include <kern/clock.h>
#include <kern/sched.h>
#include <kern/waitq.h>
#include <kern/signal.h>
#include <kern/thread.h>

#include <uapi/errno.h>
#include <hal/hal.h>

/*
 * How many times a thread that finds a mutex held looks at it again,
 * relaxing the CPU between looks, before it sleeps.  A holder on another
 * CPU usually lets go within this, and the waiter is spared a sleep, a
 * wakeup and the interrupt that sends it.
 */
#define MUTEX_SPIN_LIMIT 256U

/*
 * How many failed attempts of spin_lock() pass between two looks of the
 * lockup detector (a power of two).  A wait of fewer attempts, which is
 * nearly every wait, is not shown to it and costs nothing more.
 */
#define SPIN_LOCKUP_LOOK 65536U

/*
 * How long, in milliseconds, a waiter for a fair mutex must have waited, and
 * lost it again after a wakeup, before releases hand the mutex over.
 */
#define MUTEX_FAIR_WAIT_MS 10U

/*
 * The states of a mutex's locked word: free, held, and held with a
 * thread that may be asleep for it (whose release must wake one).
 *
 * MUTEX_HANDOFF is a mutex that mutex_wait() let go of while its guard
 * was held: it has no owner, but only a thread that holds the guard may
 * take it, so nobody takes it until the yielding thread is asleep on its
 * condition and has dropped the guard.  The compare-and-swap of the fast
 * path does not see it as free.
 *
 * A release that hands a fair mutex over leaves it in this state as well,
 * with the heir recorded; then only the heir may take it.
 */
#define MUTEX_FREE      0U
#define MUTEX_HELD      1U
#define MUTEX_CONTENDED 2U
#define MUTEX_HANDOFF   3U

/*
 * Nonzero while only the boot CPU (CPU 0) runs; cleared before the
 * others start, and never set again.  A uniprocessor build (HAL_CPU_UP)
 * has only CPU 0, and the value is a constant.
 */
#if defined(HAL_CPU_UP)
#define lock_one_cpu 1
#else
static int lock_one_cpu = 1;
#endif

static int mutex_take_free(struct mutex *mutex);
static unsigned mutex_exchange(struct mutex *mutex, unsigned next, int release);
static struct thread *mutex_owner(struct mutex *mutex);
static void mutex_set_owner(struct mutex *mutex, struct thread *owner);
static int mutex_spin_take(struct mutex *mutex);
static void mutex_sleep_take(struct mutex *mutex, unsigned flags, int *error);
static void mutex_sleep_give_up(struct mutex *mutex);
static void mutex_hand_over(struct mutex *mutex);
static int mutex_waited_long(uint64_t start);
static int mutex_starved(struct mutex *mutex);
static void mutex_set_starved(struct mutex *mutex, unsigned starved);
static void mutex_check_owner(struct mutex *mutex, struct thread *thread);
static int mutex_take_handoff(struct mutex *mutex);

/*
 * Makes the locks use atomic accesses from now on: called by the boot CPU
 * before any other CPU starts.
 */
void
lock_cpus_start(
	void)
{
#if !defined(HAL_CPU_UP)
	/* Lets the next lock and release see the change before another CPU runs. */
	lock_one_cpu = 0;
	__asm__ volatile("" : : : "memory");
#endif
}

/*
 * Initializes an unlocked spinlock.
 */
void
spin_init(
	struct spinlock *lock,
	enum lock_rank rank,
	const char *name)
{
	/* Starts unlocked with no recorded owner. */
	lock->held.value = 0;
	lock->rank = rank;
	lock->name = name;
	lock->owner_cpu = 0;
	lock->owner_valid = 0;
}

/*
 * Acquires a spinlock without waiting.
 *
 * Recursive acquisition by the owning CPU is a fatal programming error and
 * traps instead of deadlocking.
 */
int
spin_trylock(
	struct spinlock *lock)
{
	unsigned cpu;
	unsigned held;
	unsigned owner_valid;
	int acquired;

	/*
	 * With one CPU, plain accesses: the caller has interrupts disabled,
	 * so nothing else runs between the look and the take, and a held
	 * lock is held by this CPU, which traps as a recursive acquisition.
	 */
	if (lock_one_cpu) {
#if defined(KERN_LOCK_DEBUG)
		/* Traps on a caller that left interrupts enabled. */
		if (hal_irq_disable()) {
			hal_irq_enable();
			__builtin_trap();
		}
#endif
		__asm__ volatile("" : : : "memory");
		if (lock->held.value != 0) {
			if (lock->owner_valid && lock->owner_cpu == 0)
				__builtin_trap();
			return 0;
		}
		lock->held.value = 1;
		lock->owner_cpu = 0;
		lock->owner_valid = 1;
		__asm__ volatile("" : : : "memory");
		return 1;
	}

	/*
	 * Traps on a recursive acquisition by the owning CPU, and reports a
	 * lock held by another CPU without the exchange, which would take
	 * the line away from the holder on every spin.
	 *
	 * The owner is read with an acquire on owner_valid, which the owner
	 * publishes with a release after it writes owner_cpu.  Two plain
	 * loads may be satisfied in either order on a weakly ordered CPU
	 * (arm64): a CPU that held the lock just before another one could
	 * then see the new owner's owner_valid with its own old owner_cpu and
	 * trap on an acquisition that is not recursive (ws208-p007).
	 */
	cpu = hal_cpu_current();
	held = atomic_load_acquire(&lock->held);
	if (held != 0) {
		owner_valid = atomic_raw_load_acquire(&lock->owner_valid);
		if (owner_valid && lock->owner_cpu == cpu)
			__builtin_trap();
		return 0;
	}

	/* Reports a lock taken by another CPU since the load. */
	acquired = atomic_try_acquire_zero(&lock->held);
	if (!acquired)
		return 0;

	/* Records this CPU as the owner. */
	lock->owner_cpu = cpu;
	atomic_raw_store_release(&lock->owner_valid, 1U);

	/* Succeeded: this CPU holds the lock. */
	return 1;
}

/*
 * Spins until the spinlock is acquired.
 *
 * It does not disable interrupts or preemption.  A thread uses it only where
 * interrupts are already disabled; elsewhere spin_lock_irqsave() is used,
 * since a holder preempted by the clock tick may resume on another CPU, and
 * its release there traps.
 */
void
spin_lock(
	struct spinlock *lock)
{
	unsigned failures;
	int acquired;
	int noted;

	/*
	 * Retries the acquisition while relaxing the CPU between attempts.
	 * Every SPIN_LOCKUP_LOOK failed attempts, the wait is shown to the
	 * lockup detector, which reports a wait that does not end.
	 */
	failures = 0U;
	noted = 0;
	for (;;) {
		acquired = spin_trylock(lock);
		if (acquired)
			break;
		hal_atomic_relax();

		/* Tells the lockup detector of a wait that has gone on. */
		failures++;
		if ((failures & (SPIN_LOCKUP_LOOK - 1U)) == 0U) {
			sched_lockup_spinning(lock);
			noted = 1;
		}
	}

	/* Tells the lockup detector that the wait it was told of ended. */
	if (noted)
		sched_lockup_spun();
}

/*
 * Releases a spinlock held by the current CPU.
 *
 * Releasing a lock that is not held, or is held by another CPU, traps.
 */
void
spin_unlock(
	struct spinlock *lock)
{
	unsigned cpu;
	unsigned held;

	/* With one CPU, plain accesses under the caller's disabled interrupts. */
	if (lock_one_cpu) {
#if defined(KERN_LOCK_DEBUG)
		/* Traps on a caller that left interrupts enabled. */
		if (hal_irq_disable()) {
			hal_irq_enable();
			__builtin_trap();
		}
#endif
		__asm__ volatile("" : : : "memory");
		if (lock->held.value == 0 ||
		    !lock->owner_valid ||
		    lock->owner_cpu != 0)
			__builtin_trap();
		lock->owner_valid = 0;
		lock->held.value = 0;
		__asm__ volatile("" : : : "memory");
		return;
	}

	/* Traps unless this CPU is the recorded owner. */
	cpu = hal_cpu_current();
	held = atomic_load_acquire(&lock->held);
	if (held == 0 ||
	    !lock->owner_valid ||
	    lock->owner_cpu != cpu)
		__builtin_trap();

	/* Clears the owner before publishing the release. */
	atomic_raw_store_release(&lock->owner_valid, 0U);
	atomic_store_release(&lock->held, 0);
}

/*
 * Disables interrupts and acquires a spinlock.
 *
 * The returned value tells spin_unlock_irqrestore() whether interrupts were
 * enabled before the call.
 */
unsigned long
spin_lock_irqsave(
	struct spinlock *lock)
{
	unsigned long enabled;
	bool was_enabled;

	/* Disables interrupts and remembers whether they were enabled. */
	enabled = 0UL;
	was_enabled = hal_irq_disable();
	if (was_enabled)
		enabled = 1UL;

	/* Acquires the lock with interrupts off. */
	spin_lock(lock);

	/* Reports the previous interrupt state. */
	return enabled;
}

/*
 * Releases a spinlock and restores the previous interrupt state.
 */
void
spin_unlock_irqrestore(
	struct spinlock *lock,
	unsigned long enabled)
{
	/* Releases the lock before interrupts can come in again. */
	spin_unlock(lock);

	/* Re-enables interrupts only when they were enabled before. */
	if (enabled != 0)
		hal_irq_enable();
}

/*
 * Initializes an unlocked mutex.
 */
int
mutex_init(
	struct mutex *mutex,
	enum lock_rank rank,
	const char *name)
{
	/* Rejects a missing mutex. */
	if (mutex == NULL)
		return EINVAL;

	/* Starts unlocked with an empty waiter queue. */
	spin_init(&mutex->guard, rank, name);
	mutex->owner = NULL;
	mutex->locked = MUTEX_FREE;
	mutex->fair = 0U;
	mutex->starved = 0U;
	mutex->heir = NULL;
	waitq_init(&mutex->waiters, name);

	/* Reports the initialized mutex. */
	return 0;
}

/*
 * Marks a mutex as one that hands itself over to a starved waiter.
 *
 * Called after mutex_init() and before any thread uses the mutex, so the
 * mark is read without the guard.
 */
void
mutex_set_fair(
	struct mutex *mutex)
{
	/* Ignores a missing mutex. */
	if (mutex == NULL)
		return;

	/* Lets a waiter that keeps losing be handed the mutex. */
	mutex->fair = 1U;
}

/*
 * Acquires a mutex without sleeping.
 *
 * A thread that already owns the mutex traps.
 */
int
mutex_trylock(
	struct mutex *mutex)
{
	struct thread *thread;
	struct thread *owner;
	unsigned locked;
	int acquired;
	int guarded;
	bool enabled;

	/* Reports failure without a mutex or a current thread. */
	thread = thread_current();
	if (mutex == NULL || thread == NULL)
		return 0;

	/* Traps on a recursive acquisition. */
	owner = mutex_owner(mutex);
	if (owner == thread)
		__builtin_trap();

	/* Takes ownership only while the mutex is free. */
	acquired = mutex_take_free(mutex);

	/*
	 * A mutex that a condition sleeper let go of is free as well, but
	 * only under its guard.  The guard is only tried, so that a trylock
	 * never waits; a busy guard reports the mutex as held.
	 */
	locked = MUTEX_HELD;
	if (!acquired) {
		if (lock_one_cpu)
			locked = *(volatile unsigned *)&mutex->locked;
		else
			locked = __atomic_load_n(&mutex->locked, __ATOMIC_RELAXED);
	}
	if (locked == MUTEX_HANDOFF) {
		enabled = hal_irq_disable();
		guarded = spin_trylock(&mutex->guard);
		if (guarded) {
			acquired = mutex_take_handoff(mutex);
			spin_unlock(&mutex->guard);
		}
		if (enabled)
			hal_irq_enable();
	}

	/* Records the owner of an acquired mutex. */
	if (acquired)
		mutex_set_owner(mutex, thread);

	/* Reports whether the mutex was acquired. */
	return acquired;
}

/*
 * Tests whether the current thread owns a mutex.
 */
int
mutex_owned(
	struct mutex *mutex)
{
	struct thread *thread;
	struct thread *owner;
	int owned;

	/* Reports no ownership without a mutex or a current thread. */
	thread = thread_current();
	if (mutex == NULL || thread == NULL)
		return 0;

	/*
	 * Samples the owner without the guard.  Only the owner sets and
	 * clears the field, so a thread that reads itself owns the mutex,
	 * and a thread that reads anything else does not.  Assertions call
	 * this on hot paths.
	 */
	owner = mutex_owner(mutex);

	/* Reports whether the sampled owner is the caller. */
	owned = 0;
	if (owner == thread)
		owned = 1;

	/* Returns the sampled ownership. */
	return owned;
}

/*
 * Acquires a mutex, sleeping interruptibly while it is held.
 *
 * A free mutex is taken with one compare-and-swap.  A held one is looked
 * at a little longer, then the thread marks it contended under the
 * guard and sleeps until the holder's release wakes it.  A pending
 * signal, stop, or termination request ends the wait with EINTR and
 * leaves the mutex untouched.
 */
int
mutex_lock_interruptible(
	struct mutex *mutex)
{
	struct thread *thread;
	struct thread *owner;
	unsigned long irq;
	int acquired;
	int error;

	/* Rejects a missing mutex or current thread. */
	thread = thread_current();
	if (mutex == NULL || thread == NULL)
		return EINVAL;

	/* Traps on a recursive acquisition. */
	owner = mutex_owner(mutex);
	if (owner == thread)
		__builtin_trap();

	/* Takes a free mutex, or one that its holder lets go of soon. */
	acquired = mutex_spin_take(mutex);
	if (acquired) {
		mutex_set_owner(mutex, thread);
		return 0;
	}

	/*
	 * Marks the mutex contended, which makes the holder's release wake
	 * a sleeper, and sleeps until the release; an interruption gives up.
	 */
	irq = spin_lock_irqsave(&mutex->guard);

	/* Sleeps until the mutex is taken, or an interruption gives up. */
	mutex_sleep_take(mutex, WAITQ_INTERRUPTIBLE, &error);

	/* Leaves the guard; the mutex, when taken, stays held. */
	spin_unlock_irqrestore(&mutex->guard, irq);

	/* Reports an interrupted wait, which left the mutex untouched. */
	if (error == EINTR)
		return EINTR;

	/* Takes ownership. */
	mutex_set_owner(mutex, thread);

	/* Succeeded: the caller holds the mutex. */
	return 0;
}

/*
 * Acquires a mutex, sleeping uninterruptibly while it is held.
 *
 * It takes the mutex the way mutex_lock_interruptible() does, but nothing
 * ends the sleep except the release.  Retrying the interruptible form
 * instead would never sleep while a signal, stop, or termination request
 * is pending, and would spin on the CPU the holder needs to let go.
 */
void
mutex_lock(
	struct mutex *mutex)
{
	struct thread *thread;
	struct thread *owner;
	unsigned long irq;
	int acquired;
	int error;

	/* Gives up without a mutex or a current thread, which has no owner to record. */
	thread = thread_current();
	if (mutex == NULL || thread == NULL)
		return;

	/* Traps on a recursive acquisition. */
	owner = mutex_owner(mutex);
	if (owner == thread)
		__builtin_trap();

	/* Takes a free mutex, or one that its holder lets go of soon. */
	acquired = mutex_spin_take(mutex);
	if (acquired) {
		mutex_set_owner(mutex, thread);
		return;
	}

	/*
	 * Marks the mutex contended, which makes the holder's release wake
	 * a sleeper, and sleeps until the release lets this thread take it.
	 */
	irq = spin_lock_irqsave(&mutex->guard);

	/* Sleeps until the mutex is taken; no request ends this sleep. */
	mutex_sleep_take(mutex, 0, &error);

	/* Leaves the guard, holding the mutex. */
	spin_unlock_irqrestore(&mutex->guard, irq);

	/* Takes ownership. */
	mutex_set_owner(mutex, thread);
}

/*
 * Releases a mutex owned by the current thread and wakes one waiter
 * when a thread may be asleep for it.
 *
 * Releasing a mutex that is not held by the current thread traps.
 */
void
mutex_unlock(
	struct mutex *mutex)
{
	struct thread *thread;
	unsigned long irq;
	unsigned previous;

	/* Traps on a missing mutex. */
	if (mutex == NULL)
		__builtin_trap();

	/* Traps unless the current thread owns the mutex. */
	thread = thread_current();
	mutex_check_owner(mutex, thread);

	/* A starved mutex is handed to the waiter at the head, under the guard. */
	if (mutex_starved(mutex)) {
		mutex_set_owner(mutex, NULL);
		irq = spin_lock_irqsave(&mutex->guard);

		/* Gives the mutex to a waiter, or frees it when none is left. */
		mutex_hand_over(mutex);

		/* Leaves the guard; the heir takes the mutex under it. */
		spin_unlock_irqrestore(&mutex->guard, irq);
		return;
	}

	/*
	 * Releases ownership.  The exchange tells whether a thread may be
	 * asleep for the mutex (MUTEX_CONTENDED).
	 */
	mutex_set_owner(mutex, NULL);
	previous = mutex_exchange(mutex, MUTEX_FREE, 1);

	/* A contended mutex hands the release to one sleeper. */
	if (previous == MUTEX_CONTENDED) {
		irq = spin_lock_irqsave(&mutex->guard);

		/* Wakes one thread asleep for the mutex. */
		waitq_wake_one(&mutex->waiters);

		/* Leaves the guard. */
		spin_unlock_irqrestore(&mutex->guard, irq);
	}
}

/*
 * Sleeps on a condition while yielding an owned mutex.
 *
 * The mutex is released before the sleep and reacquired afterwards, so the
 * caller holds it again whatever the condition wait reported.  The threads
 * that wake the condition hold the mutex, which is what keeps the
 * condition's queue in order.  So the thread joins the queue while it still
 * owns the mutex, and lets it go only under the guard, in the handoff state
 * that no thread can take without the guard; the scheduler marks the
 * thread asleep before it drops the guard.  A waker that takes the mutex
 * then always finds the thread on the queue and asleep, and a wakeup is
 * never lost between the release and the sleep.  A sequence that already
 * moved past observed, or a pending interruption, returns at once with the
 * mutex held throughout.
 */
int
mutex_wait(
	struct mutex *mutex,
	struct wait_queue *condition,
	uint64_t observed,
	uint64_t deadline,
	unsigned flags)
{
	struct wait_token token;
	struct thread *thread;
	uint64_t generation;
	unsigned long irq;
	unsigned previous;
	int reacquired;
	int error;

	/* Rejects a missing mutex, condition, or current thread. */
	thread = thread_current();
	if (mutex == NULL || condition == NULL || thread == NULL)
		return EINVAL;

	/* Traps unless the current thread owns the mutex. */
	mutex_check_owner(mutex, thread);

	/* Joins the condition's queue while the mutex keeps its wakers out. */
	error = waitq_enter(condition, &token, observed, flags, &generation);
	if (error != 0)
		return error;

	/*
	 * Yields the mutex in the handoff state, waking one sleeper, which
	 * takes it once the guard is dropped.
	 */
	irq = spin_lock_irqsave(&mutex->guard);
	mutex_set_owner(mutex, NULL);
	if (mutex_starved(mutex) && mutex->waiters.head != NULL) {
		/* A starved mutex goes to the waiter at the head instead. */
		mutex_hand_over(mutex);
	} else {
		previous = mutex_exchange(mutex, MUTEX_HANDOFF, 1);
		if (previous == MUTEX_CONTENDED)
			waitq_wake_one(&mutex->waiters);
	}

	/*
	 * Sleeps on the condition; the scheduler publishes the sleep before
	 * it drops the guard.  An interruptible sleep that an interrupt
	 * already refused returns with the guard never dropped.
	 */
	if ((flags & WAITQ_INTERRUPTIBLE) != 0)
		(void)sched_sleep_locked_interruptible(deadline, &mutex->guard, generation);
	else
		sched_sleep_locked(deadline, &mutex->guard);

	/* Reacquiring the mutex is not itself an interruptible operation. */
	mutex_sleep_take(mutex, 0, &reacquired);

	/* Leaves the guard, holding the mutex again. */
	spin_unlock_irqrestore(&mutex->guard, irq);

	/* Takes ownership back. */
	mutex_set_owner(mutex, thread);

	/* Leaves the condition's queue under the mutex and learns why the sleep ended. */
	error = waitq_leave(condition, &token, observed, deadline, flags);

	/* Reports why the condition wait failed. */
	if (error != 0)
		return error;

	/* Succeeded: the condition wait ended and the caller holds the mutex. */
	return 0;
}

/*
 * Takes a free mutex with one compare-and-swap; reports whether it did.
 */
static int
mutex_take_free(
	struct mutex *mutex)
{
	unsigned expected;
	bool enabled;
	int taken;

	/* With one CPU, the look and the change run with interrupts disabled. */
	if (lock_one_cpu) {
		enabled = hal_irq_disable();
		taken = 0;
		if (mutex->locked == MUTEX_FREE) {
			mutex->locked = MUTEX_HELD;
			taken = 1;
		}
		if (enabled)
			hal_irq_enable();
		return taken;
	}

	/* Free becomes held, and nothing else does. */
	expected = MUTEX_FREE;
	taken = __atomic_compare_exchange_n(&mutex->locked,
					    &expected,
					    MUTEX_HELD,
					    0,
					    __ATOMIC_ACQUIRE,
					    __ATOMIC_RELAXED);

	/* Reports the take. */
	return taken;
}

/*
 * Looks at a held mutex up to MUTEX_SPIN_LIMIT more times, relaxing the
 * CPU between looks, and takes it when it is free.  Reports whether it
 * did.  With one CPU the holder cannot run while this thread looks, so
 * one look decides.
 */
static int
mutex_spin_take(
	struct mutex *mutex)
{
	unsigned spins;
	unsigned limit;
	unsigned cpus;
	unsigned locked;
	int acquired;

	/*
	 * Looks again only when another CPU may be running the holder; on
	 * a single CPU the holder is off the CPU until this thread sleeps.
	 */
	limit = MUTEX_SPIN_LIMIT;
	if (lock_one_cpu) {
		limit = 0;
	} else {
		cpus = hal_cpu_count();
		if (cpus <= 1)
			limit = 0;
	}

	/* Takes the mutex as soon as a look finds it free. */
	spins = 0;
	for (;;) {
		if (lock_one_cpu)
			locked = *(volatile unsigned *)&mutex->locked;
		else
			locked = __atomic_load_n(&mutex->locked, __ATOMIC_RELAXED);
		if (locked == MUTEX_FREE) {
			acquired = mutex_take_free(mutex);
			if (acquired)
				return 1;
		}

		/* A handoff is taken only under the guard, in the sleep path. */
		if (locked == MUTEX_HANDOFF)
			break;

		/* Stops looking once the looks are used up. */
		if (spins == limit)
			break;

		/* Lets the holder's CPU have the line before the next look. */
		hal_atomic_relax();
		spins++;
	}

	/* The mutex stayed held. */
	return 0;
}

/*
 * Takes a mutex under its guard, sleeping on its waiters until a release
 * lets it: the locked word is exchanged for MUTEX_CONTENDED, which makes
 * the next release wake a sleeper, and an exchange that finds it free
 * takes it.  A mutex with an heir is left alone by every other thread.  With
 * WAITQ_INTERRUPTIBLE in flags, an interruption gives up with *error set to
 * EINTR and the mutex not taken, unless the mutex was handed to this thread;
 * otherwise *error is 0.  The caller holds the guard.
 */
static void
mutex_sleep_take(
	struct mutex *mutex,
	unsigned flags,
	int *error)
{
	struct thread *thread;
	uint64_t sequence;
	uint64_t start;
	unsigned previous;
	int slept;
	int started;
	int woken;

	thread = thread_current();

	/* Sleeps until the mutex is taken. */
	*error = 0;
	start = 0;
	started = 0;
	woken = 0;
	for (;;) {
		sequence = waitq_sequence(&mutex->waiters);

		/* Takes the mutex that a release handed to this thread. */
		if (mutex->heir == thread) {
			mutex->heir = NULL;
			(void)mutex_exchange(mutex, MUTEX_CONTENDED, 0);

			/* Ends the hand-overs when nobody waits or this wait was short. */
			if (mutex->waiters.head == NULL || !mutex_waited_long(start))
				mutex_set_starved(mutex, 0U);
			break;
		}

		/*
		 * Without an heir, a free mutex is taken by the exchange.  With
		 * one, the word is the heir's and is not touched.
		 */
		if (mutex->heir == NULL) {
			previous = mutex_exchange(mutex, MUTEX_CONTENDED, 0);
			if (previous == MUTEX_FREE)
				break;

			/*
			 * A mutex that a condition sleeper let go of is free to
			 * the guard holder.  It stays contended: the sleeper may
			 * have left other threads asleep for it.
			 */
			if (previous == MUTEX_HANDOFF)
				break;
		}

		/* A waiter woken to find the mutex gone, after 10 ms, is starved. */
		if (woken && mutex->fair && mutex_waited_long(start))
			mutex_set_starved(mutex, 1U);

		/* Stamps the start of the wait before the first sleep. */
		if (mutex->fair && !started) {
			start = clock_ticks();
			started = 1;
		}

		/* Sleeps until a release wakes this thread, or an interruption ends the wait. */
		slept = waitq_sleep(&mutex->waiters, &mutex->guard, sequence, 0, flags);

		/* Notes a sleep that a wakeup ended, not one that was refused. */
		woken = 0;
		if (slept == 0 && waitq_sequence(&mutex->waiters) != sequence)
			woken = 1;

		/* A thread handed the mutex takes it even when it was interrupted. */
		if (mutex->heir == thread)
			continue;

		/* Gives up the wait on an interruption, when it may be interrupted. */
		if (slept == EINTR && (flags & WAITQ_INTERRUPTIBLE) != 0) {
			mutex_sleep_give_up(mutex);
			*error = EINTR;
			return;
		}
	}
}

/*
 * Releases a starved mutex under its guard: the waiter at the head becomes
 * the heir and is woken, or, when nobody waits any more, the mutex is free.
 * The owner is already cleared.  The caller holds the guard.
 */
static void
mutex_hand_over(
	struct mutex *mutex)
{
	/* Nobody waits any more: the mutex is free again. */
	if (mutex->waiters.head == NULL) {
		mutex_set_starved(mutex, 0U);
		(void)mutex_exchange(mutex, MUTEX_FREE, 1);
		return;
	}

	/*
	 * The heir looks at the mutex only once it has the guard, so the wakeup
	 * and the word may be written in either order.
	 */
	mutex->heir = waitq_wake_head(&mutex->waiters);
	(void)mutex_exchange(mutex, MUTEX_HANDOFF, 1);
}

/*
 * Passes the wakeup on when an interrupted thread leaves a mutex's
 * waiters, so that a waiter left asleep is not stranded.
 *
 * A release wakes the waiter at the head, and that waiter can still end its
 * wait with EINTR (a termination or stop request is checked after the
 * wakeup), taking the release's wakeup with it.  The mutex may then be free,
 * or held by a thread that took it free and whose release wakes nobody, with
 * other threads still asleep.  Waking one of them lets it take the mutex or
 * mark it contended again.  The caller holds the guard.
 */
static void
mutex_sleep_give_up(
	struct mutex *mutex)
{
	/* An heir takes the mutex and wakes the next sleeper when it lets go. */
	if (mutex->heir != NULL)
		return;

	/* Leaves the mutex alone when nobody else is asleep for it. */
	if (mutex->waiters.head == NULL)
		return;

	/* Wakes the next sleeper, which looks at the mutex again. */
	waitq_wake_one(&mutex->waiters);
}

/*
 * Takes a mutex that a condition sleeper let go of in the handoff state,
 * and reports whether it did.  It is left contended, since threads may
 * still be asleep for it.  The caller holds the guard.
 */
static int
mutex_take_handoff(
	struct mutex *mutex)
{
	unsigned locked;

	/* A mutex handed to an heir is not for the taking. */
	if (mutex->heir != NULL)
		return 0;

	/* Leaves a mutex in any other state alone. */
	if (lock_one_cpu)
		locked = *(volatile unsigned *)&mutex->locked;
	else
		locked = __atomic_load_n(&mutex->locked, __ATOMIC_ACQUIRE);
	if (locked != MUTEX_HANDOFF)
		return 0;

	/* Only a guard holder changes a handoff, so a plain exchange takes it. */
	(void)mutex_exchange(mutex, MUTEX_CONTENDED, 0);

	/* Succeeded: the caller now holds the mutex. */
	return 1;
}

/*
 * Tests whether a waiter that began waiting at start has waited long enough
 * to be starved.
 */
static int
mutex_waited_long(
	uint64_t start)
{
	uint64_t now;
	uint64_t waited;

	/* Measures the wait on the clock the start was read from. */
	now = clock_ticks();
	waited = 0;
	if (now > start)
		waited = kern_ticks_to_ms(now - start);

	/* Reports whether the wait reached the limit. */
	if (waited >= MUTEX_FAIR_WAIT_MS)
		return 1;
	return 0;
}

/*
 * Reads whether releases of a mutex hand it over.  The holder reads this
 * without the guard; a change it misses is seen by its next release.
 */
static int
mutex_starved(
	struct mutex *mutex)
{
	unsigned starved;

	/* With one CPU, one aligned load sees a whole value. */
	if (lock_one_cpu)
		starved = *(volatile unsigned *)&mutex->starved;
	else
		starved = __atomic_load_n(&mutex->starved, __ATOMIC_RELAXED);

	/* Reports the mark. */
	return starved != 0U;
}

/*
 * Writes whether releases of a mutex hand it over.  The caller holds the
 * guard.
 */
static void
mutex_set_starved(
	struct mutex *mutex,
	unsigned starved)
{
	/* With one CPU, one aligned store writes a whole value. */
	if (lock_one_cpu) {
		*(volatile unsigned *)&mutex->starved = starved;
		return;
	}

	/* Writes the mark atomically. */
	__atomic_store_n(&mutex->starved, starved, __ATOMIC_RELAXED);
}

/*
 * Traps unless a thread owns a mutex: the mutex must be held and its
 * owner must be the thread.
 */
static void
mutex_check_owner(
	struct mutex *mutex,
	struct thread *thread)
{
	struct thread *owner;
	unsigned locked;

	/* Traps on a mutex that is not held. */
	if (lock_one_cpu)
		locked = *(volatile unsigned *)&mutex->locked;
	else
		locked = __atomic_load_n(&mutex->locked, __ATOMIC_RELAXED);
	if (locked == MUTEX_FREE)
		__builtin_trap();

	/* Traps on a mutex another thread holds. */
	owner = mutex_owner(mutex);
	if (owner != thread)
		__builtin_trap();
}

/*
 * Exchanges a mutex's locked word, with release ordering when release is
 * nonzero and acquire ordering otherwise, and returns the old value.
 */
static unsigned
mutex_exchange(
	struct mutex *mutex,
	unsigned next,
	int release)
{
	unsigned previous;
	bool enabled;

	/* With one CPU, the look and the change run with interrupts disabled. */
	if (lock_one_cpu) {
		enabled = hal_irq_disable();
		previous = mutex->locked;
		mutex->locked = next;
		if (enabled)
			hal_irq_enable();
		return previous;
	}

	/* Exchanges the word atomically. */
	if (release)
		previous = __atomic_exchange_n(&mutex->locked, next, __ATOMIC_RELEASE);
	else
		previous = __atomic_exchange_n(&mutex->locked, next, __ATOMIC_ACQUIRE);
	return previous;
}

/*
 * Reads a mutex's owner without the guard.
 */
static struct thread *
mutex_owner(
	struct mutex *mutex)
{
	/* With one CPU, one aligned load sees a whole value. */
	if (lock_one_cpu)
		return *(struct thread *volatile *)&mutex->owner;

	/* Reads the owner atomically. */
	return __atomic_load_n(&mutex->owner, __ATOMIC_ACQUIRE);
}

/*
 * Writes a mutex's owner.
 */
static void
mutex_set_owner(
	struct mutex *mutex,
	struct thread *owner)
{
	/* With one CPU, one aligned store writes a whole value. */
	if (lock_one_cpu) {
		*(struct thread *volatile *)&mutex->owner = owner;
		return;
	}

	/* Writes the owner atomically. */
	__atomic_store_n(&mutex->owner, owner, __ATOMIC_RELAXED);
}

#define RWLOCK_WRITER		0x80000000U
#define RWLOCK_WRITER_WAITERS	0x40000000U
#define RWLOCK_READER_MASK	0x3fffffffU

/* Reads a rwlock's writer without the guard. */
static struct thread *
rwlock_writer_owner(
	struct rwlock *lock)
{
	if (lock_one_cpu)
		return *(struct thread *volatile *)&lock->writer;

	return __atomic_load_n(&lock->writer, __ATOMIC_ACQUIRE);
}

/* Writes a rwlock's writer. */
static void
rwlock_set_writer(
	struct rwlock *lock,
	struct thread *writer)
{
	if (lock_one_cpu) {
		*(struct thread *volatile *)&lock->writer = writer;
		return;
	}

	__atomic_store_n(&lock->writer, writer, __ATOMIC_RELAXED);
}

/* Initializes an unlocked read-write lock. */
int
rwlock_init(
	struct rwlock *lock,
	enum lock_rank rank,
	const char *name)
{
	if (lock == NULL)
		return EINVAL;

	spin_init(&lock->guard, rank, name);
	lock->writer = NULL;
	waitq_init(&lock->readers, name);
	waitq_init(&lock->writers, name);
	lock->state = 0U;
	lock->writer_waiters = 0U;
	return 0;
}

/* Acquires a read-write lock for shared reading. */
void
rwlock_rlock(
	struct rwlock *lock)
{
	struct thread *thread;
	unsigned long irq;
	uint64_t observed;
	unsigned cur;

	thread = thread_current();
	if (lock == NULL || thread == NULL)
		return;

	if (rwlock_writer_owner(lock) == thread)
		__builtin_trap();

	cur = atomic_raw_load_relaxed(&lock->state);
	if ((cur & (RWLOCK_WRITER | RWLOCK_WRITER_WAITERS)) == 0U &&
	    cur < RWLOCK_READER_MASK) {
		if (atomic_raw_compare_exchange(&lock->state, &cur, cur + 1U))
			return;
	}

	irq = spin_lock_irqsave(&lock->guard);

	for (;;) {
		cur = atomic_raw_load_relaxed(&lock->state);
		if ((cur & (RWLOCK_WRITER | RWLOCK_WRITER_WAITERS)) == 0U &&
		    cur < RWLOCK_READER_MASK) {
			if (atomic_raw_compare_exchange(&lock->state, &cur, cur + 1U))
				break;
			continue;
		}

		observed = waitq_sequence(&lock->readers);
		cur = atomic_raw_load_relaxed(&lock->state);
		if ((cur & (RWLOCK_WRITER | RWLOCK_WRITER_WAITERS)) == 0U &&
		    cur < RWLOCK_READER_MASK)
			continue;
		(void)waitq_sleep(&lock->readers, &lock->guard, observed, 0, 0);
	}

	spin_unlock_irqrestore(&lock->guard, irq);
}

/* Releases a shared read lock. */
void
rwlock_runlock(
	struct rwlock *lock)
{
	unsigned long irq;
	unsigned cur;

	if (lock == NULL)
		__builtin_trap();

	for (;;) {
		cur = atomic_raw_load_relaxed(&lock->state);
		if ((cur & RWLOCK_READER_MASK) == 0U)
			__builtin_trap();
		if (cur == (1U | RWLOCK_WRITER_WAITERS))
			break;
		if (atomic_raw_compare_exchange(&lock->state, &cur, cur - 1U))
			return;
	}

	irq = spin_lock_irqsave(&lock->guard);

	for (;;) {
		cur = atomic_raw_load_relaxed(&lock->state);
		if ((cur & RWLOCK_READER_MASK) == 0U)
			__builtin_trap();
		if (atomic_raw_compare_exchange(&lock->state, &cur, cur - 1U)) {
			if (((cur - 1U) & RWLOCK_READER_MASK) == 0U &&
			    lock->writer_waiters > 0U)
				waitq_wake_one(&lock->writers);
			break;
		}
	}

	spin_unlock_irqrestore(&lock->guard, irq);
}

/* Acquires a read-write lock for exclusive writing. */
void
rwlock_wlock(
	struct rwlock *lock)
{
	struct thread *thread;
	unsigned long irq;
	uint64_t observed;
	unsigned cur;
	unsigned next;

	thread = thread_current();
	if (lock == NULL || thread == NULL)
		return;

	if (rwlock_writer_owner(lock) == thread)
		__builtin_trap();

	cur = 0U;
	if (atomic_raw_compare_exchange(&lock->state, &cur, RWLOCK_WRITER)) {
		rwlock_set_writer(lock, thread);
		return;
	}

	irq = spin_lock_irqsave(&lock->guard);
	lock->writer_waiters++;

	for (;;) {
		cur = atomic_raw_load_relaxed(&lock->state);
		if ((cur & (RWLOCK_WRITER | RWLOCK_READER_MASK)) == 0U) {
			next = RWLOCK_WRITER;
			if (lock->writer_waiters > 1U)
				next |= RWLOCK_WRITER_WAITERS;
			if (atomic_raw_compare_exchange(&lock->state, &cur, next)) {
				lock->writer_waiters--;
				break;
			}
			continue;
		}

		if ((cur & RWLOCK_WRITER_WAITERS) == 0U) {
			if (!atomic_raw_compare_exchange(&lock->state, &cur,
			    cur | RWLOCK_WRITER_WAITERS))
				continue;
		}

		observed = waitq_sequence(&lock->writers);
		cur = atomic_raw_load_relaxed(&lock->state);
		if ((cur & (RWLOCK_WRITER | RWLOCK_READER_MASK)) == 0U)
			continue;
		(void)waitq_sleep(&lock->writers, &lock->guard, observed, 0, 0);
	}

	spin_unlock_irqrestore(&lock->guard, irq);
	rwlock_set_writer(lock, thread);
}

/* Releases an exclusive write lock. */
void
rwlock_wunlock(
	struct rwlock *lock)
{
	struct thread *thread;
	unsigned long irq;
	unsigned cur;
	unsigned next;

	if (lock == NULL)
		__builtin_trap();

	thread = thread_current();
	if (thread == NULL || rwlock_writer_owner(lock) != thread)
		__builtin_trap();

	rwlock_set_writer(lock, NULL);

	irq = spin_lock_irqsave(&lock->guard);

	for (;;) {
		cur = atomic_raw_load_relaxed(&lock->state);
		if ((cur & RWLOCK_WRITER) == 0U)
			__builtin_trap();
		next = (lock->writer_waiters > 0U) ? RWLOCK_WRITER_WAITERS : 0U;
		if (atomic_raw_compare_exchange(&lock->state, &cur, next))
			break;
	}

	if (lock->writer_waiters > 0U)
		waitq_wake_one(&lock->writers);
	else
		waitq_wake_all(&lock->readers);

	spin_unlock_irqrestore(&lock->guard, irq);
}

/* Tests whether the current thread holds the write lock. */
int
rwlock_wowned(
	struct rwlock *lock)
{
	struct thread *thread;

	thread = thread_current();
	if (lock == NULL || thread == NULL)
		return 0;

	return rwlock_writer_owner(lock) == thread ? 1 : 0;
}
