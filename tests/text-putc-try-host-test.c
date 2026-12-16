/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test for text_try_lock(), the bounded text_lock take of a character
 * the HAL printed, in src/drivers/generic/fb-text.c,
 * src/drivers/platform/pcat/graphics/text.c and
 * src/drivers/platform/pc98/graphics/text.c.  The function is cut out of
 * the driver source by tests/text-putc-try-host-test.sh (the file named by
 * TEXT_TRY_LOCK_BODY) and compiled here against a small stand-in lock, so
 * the code under test is the driver's own text.  It checks that:
 *   - a free lock is taken at the first try and the mark of a stuck lock is
 *     cleared;
 *   - a lock this CPU holds is reported as such, never passed to
 *     spin_trylock() (the real one traps on recursion), and sets no mark;
 *   - a lock another CPU keeps is tried to the limit only, and sets the
 *     mark, but unlike the fatal form it is tried again at the end of a
 *     line, so a lock that was freed is taken from then on;
 *   - while the mark is set the characters of the line do not try at all.
 *
 * Run through tests/text-putc-try-host-test.sh.
 */

#include <assert.h>
#include <stdio.h>

/*
 * The limit is the driver's own (passed in by the script), and must stay
 * long enough for a screen redraw or scroll that another CPU is in the
 * middle of: a tenth of the fatal stop's limit of 50000000 at least.
 */
#ifndef TEXT_TRY_LOCK_SPINS
#error "TEXT_TRY_LOCK_SPINS is passed in by tests/text-putc-try-host-test.sh"
#endif
#define TEXT_TRY_LOCK_SPINS_MIN	5000000U

/* What the function reports when this CPU holds the lock. */
#define TEXT_TRY_SELF		(-1)

/* Counts the pauses of the wait. */
static unsigned relax_calls;
#define atomic_spin_hint()	(relax_calls++)

typedef struct { volatile unsigned value; } atomic_uint_t;

struct spinlock {
	atomic_uint_t held;
	unsigned owner_cpu;
	unsigned owner_valid;
};

static struct spinlock text_lock;
static int text_try_skip;
static unsigned current_cpu;
static unsigned trylock_calls;

_Static_assert(TEXT_TRY_LOCK_SPINS >= TEXT_TRY_LOCK_SPINS_MIN,
	       "the limit is too short for a redraw of the screen");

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

#include TEXT_TRY_LOCK_BODY

static void
reset(void)
{
	text_lock.held.value = 0;
	text_lock.owner_cpu = 0;
	text_lock.owner_valid = 0;
	text_try_skip = 0;
	current_cpu = 1;
	trylock_calls = 0;
	relax_calls = 0;
}

int
main(void)
{
	int taken;

	/* Free: taken at the first try, no mark. */
	reset();
	taken = text_try_lock('a');
	assert(taken == 1 && text_lock.held.value == 1 && !text_try_skip);
	assert(trylock_calls == 1);

	/* Held by this CPU: left at once, never tried, no mark. */
	reset();
	text_lock.held.value = 1;
	text_lock.owner_cpu = 1;
	text_lock.owner_valid = 1;
	taken = text_try_lock('a');
	assert(taken == TEXT_TRY_SELF && !text_try_skip && trylock_calls == 0);
	taken = text_try_lock('\n');
	assert(taken == TEXT_TRY_SELF && !text_try_skip && trylock_calls == 0);

	/* An owner_cpu that matches but is not valid is another CPU's: tried to the limit. */
	reset();
	text_lock.held.value = 1;
	text_lock.owner_cpu = 1;
	text_lock.owner_valid = 0;
	taken = text_try_lock('a');
	assert(taken == 0 && text_try_skip && trylock_calls == TEXT_TRY_LOCK_SPINS);
	assert(relax_calls == TEXT_TRY_LOCK_SPINS);

	/* Held by another CPU for good: the limit is reached once, the mark is set. */
	reset();
	text_lock.held.value = 1;
	text_lock.owner_cpu = 2;
	text_lock.owner_valid = 1;
	taken = text_try_lock('a');
	assert(taken == 0 && text_try_skip && trylock_calls == TEXT_TRY_LOCK_SPINS);

	/* While the mark is set the rest of the line does not try, even when the lock is free. */
	text_lock.held.value = 0;
	trylock_calls = 0;
	taken = text_try_lock('b');
	assert(taken == 0 && trylock_calls == 0 && text_try_skip);

	/* The end of the line tries again, takes the lock and clears the mark: nothing is fixed. */
	taken = text_try_lock('\n');
	assert(taken == 1 && trylock_calls == 1 && !text_try_skip);
	text_lock.held.value = 0;
	taken = text_try_lock('c');
	assert(taken == 1 && !text_try_skip);

	/* The end of a line that finds the lock kept again gives up once more. */
	reset();
	text_try_skip = 1;
	text_lock.held.value = 1;
	text_lock.owner_cpu = 2;
	text_lock.owner_valid = 1;
	taken = text_try_lock('\n');
	assert(taken == 0 && text_try_skip && trylock_calls == TEXT_TRY_LOCK_SPINS);

	puts("text-putc-try-host-test: ok");
	return 0;
}
