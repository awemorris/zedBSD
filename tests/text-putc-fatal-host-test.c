/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test for text_putc_fatal(), the function that writes one character
 * of a panic report in src/drivers/platform/pc98/graphics/text.c.  The
 * function is cut out of the driver source by
 * tests/text-putc-fatal-host-test.sh (the file named by TEXT_PUTC_FATAL_BODY)
 * and compiled here against stand-ins for the lock and for what it calls.
 * It checks that:
 *   - a character is written once, with its low byte, through the
 *     byte-level writer;
 *   - the lock is given back exactly once when fatal_lock_try() took it,
 *     and the character is written while it is held;
 *   - the lock is not given back when it was not taken (this CPU already
 *     held it, or another CPU held it too long), and the character is
 *     still written;
 *   - fatal_lock_try() is asked for each character.
 *
 * Run through tests/text-putc-fatal-host-test.sh.
 */

#include <assert.h>
#include <stdio.h>

struct spinlock {
	int held;
};

static struct spinlock text_lock;

/* What the stand-ins saw. */
static int try_result;
static unsigned try_calls;
static unsigned put_calls;
static int put_last;
static int lock_held_at_put;
static unsigned unlock_calls;

static void
fatal_lock_try(int *locked)
{
	try_calls++;
	*locked = try_result;
	if (try_result)
		text_lock.held = 1;
}

static void
put_byte_locked(int byte)
{
	put_calls++;
	put_last = byte;
	lock_held_at_put = text_lock.held;
}

static void
spin_unlock(struct spinlock *lock)
{
	assert(lock == &text_lock && lock->held == 1);
	lock->held = 0;
	unlock_calls++;
}

#include TEXT_PUTC_FATAL_BODY

static void
reset(void)
{
	text_lock.held = 0;
	try_result = 1;
	try_calls = 0;
	put_calls = 0;
	put_last = 0;
	lock_held_at_put = 0;
	unlock_calls = 0;
}

int
main(void)
{
	/* The lock is taken: written under it, given back once. */
	reset();
	text_putc_fatal('a');
	assert(try_calls == 1 && put_calls == 1 && put_last == 'a');
	assert(lock_held_at_put == 1 && unlock_calls == 1 && text_lock.held == 0);

	/* The lock is not taken: still written, nothing is given back. */
	reset();
	try_result = 0;
	text_putc_fatal('b');
	assert(try_calls == 1 && put_calls == 1 && put_last == 'b');
	assert(lock_held_at_put == 0 && unlock_calls == 0);

	/* A byte of a UTF-8 sequence passes with its low byte only. */
	reset();
	text_putc_fatal(0x1e3);
	assert(put_calls == 1 && put_last == 0xe3);

	/* Every character asks again. */
	reset();
	text_putc_fatal('x');
	text_putc_fatal('y');
	assert(try_calls == 2 && put_calls == 2 && unlock_calls == 2);

	puts("text-putc-fatal-host-test: ok");
	return 0;
}
