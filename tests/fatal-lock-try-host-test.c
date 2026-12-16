/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test for fatal_lock_try(), the bounded text_lock take of a panic
 * report in src/drivers/generic/fb-text.c,
 * src/drivers/platform/pcat/graphics/text.c and
 * src/drivers/platform/pc98/graphics/text.c.  The function is cut out of
 * the driver source by tests/fatal-lock-try-host-test.sh (the file named by
 * FATAL_LOCK_TRY_BODY) and compiled here against a small stand-in lock, so
 * the code under test is the driver's own text.  It checks the three ways
 * out of the loop: the lock is taken, this CPU already holds it, and the
 * limit is reached (which sets text_fatal_lockless, after which no further
 * call tries), plus that a held-by-self lock never reaches spin_trylock().
 *
 * Run through tests/fatal-lock-try-host-test.sh.
 */

#include <assert.h>
#include <stdio.h>

#define TEXT_FATAL_LOCK_SPINS	1000U

typedef struct { volatile unsigned value; } atomic_uint_t;

struct spinlock {
	atomic_uint_t held;
	unsigned owner_cpu;
	unsigned owner_valid;
};

static struct spinlock text_lock;
static int text_fatal_lockless;
static unsigned current_cpu;
static unsigned trylock_calls;

static unsigned
kern_cpu_current(void)
{
	return current_cpu;
}

static unsigned
atomic_load_acquire(atomic_uint_t *a)
{
	return a->value;
}

static unsigned
atomic_raw_load_acquire(const volatile unsigned *v)
{
	return *v;
}

/* Like the real one: a held lock is not taken, and a recursive take traps. */
static int
spin_trylock(struct spinlock *lock)
{
	trylock_calls++;
	if (lock->held.value != 0) {
		assert(!(lock->owner_valid && lock->owner_cpu == current_cpu));
		return 0;
	}
	lock->held.value = 1;
	lock->owner_cpu = current_cpu;
	lock->owner_valid = 1;
	return 1;
}

#include FATAL_LOCK_TRY_BODY

static void
reset(void)
{
	text_lock.held.value = 0;
	text_lock.owner_cpu = 0;
	text_lock.owner_valid = 0;
	text_fatal_lockless = 0;
	current_cpu = 1;
	trylock_calls = 0;
}

int
main(void)
{
	int locked;

	/* Free: taken at the first try, no flag. */
	reset();
	locked = -1;
	fatal_lock_try(&locked);
	assert(locked == 1 && text_lock.held.value == 1 && !text_fatal_lockless);
	assert(trylock_calls == 1);

	/* Held by this CPU: left at once, without the lock, no flag, never tried. */
	reset();
	text_lock.held.value = 1;
	text_lock.owner_cpu = 1;
	text_lock.owner_valid = 1;
	locked = -1;
	fatal_lock_try(&locked);
	assert(locked == 0 && !text_fatal_lockless && trylock_calls == 0);

	/* An owner_cpu that matches but is not valid is another CPU's: tried to the limit. */
	reset();
	text_lock.held.value = 1;
	text_lock.owner_cpu = 1;
	text_lock.owner_valid = 0;
	locked = -1;
	fatal_lock_try(&locked);
	assert(locked == 0 && text_fatal_lockless && trylock_calls == TEXT_FATAL_LOCK_SPINS);

	/* Held by another CPU for good: the limit is reached once, the flag is set. */
	reset();
	text_lock.held.value = 1;
	text_lock.owner_cpu = 2;
	text_lock.owner_valid = 1;
	locked = -1;
	fatal_lock_try(&locked);
	assert(locked == 0 && text_fatal_lockless && trylock_calls == TEXT_FATAL_LOCK_SPINS);

	/* After the flag, a later call returns at once, even if the lock is free now. */
	text_lock.held.value = 0;
	trylock_calls = 0;
	locked = -1;
	fatal_lock_try(&locked);
	assert(locked == 0 && trylock_calls == 0);

	puts("fatal-lock-try-host-test: ok");
	return 0;
}
