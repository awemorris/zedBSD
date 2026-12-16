/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test for the function that draws one character the HAL printed, in
 * each driver that has one: text_putc_try() of
 * src/drivers/platform/pcat/graphics/text.c and src/drivers/generic/fb-text.c,
 * and drv_pc98_text_putc_try() of src/drivers/platform/pc98/graphics/text.c.
 * The function is cut out of the driver source by
 * tests/text-putc-try-host-test.sh (the file named by TEXT_PUTC_TRY_BODY) and
 * compiled here against stand-ins for the lock and for what it calls, with
 * one of TEST_PCAT, TEST_FB or TEST_PC98 set.  It checks that:
 *   - a character that finds the lock is written with it, the lock is given
 *     back exactly once, and the result says drawn;
 *   - a character that does not find the lock is not written and the lock
 *     is not given back, and the result says skipped;
 *   - the PC/AT's serial line gets a skipped character all the same;
 *   - the generic framebuffer console draws nothing before it is published,
 *     and sends a character to the serial line without the lock when this
 *     processor holds it, and not when another does;
 *   - the end of a line is pushed out of the write-combining buffers on the
 *     PC/AT when it is drawn.
 *
 * Run through tests/text-putc-try-host-test.sh.
 */

#include <assert.h>
#include <stddef.h>
#include <stdio.h>

#define TEXT_TRY_SELF	(-1)
#define UNUSED		__attribute__((unused))

struct spinlock {
	int held;
};

static struct spinlock text_lock;

/* What the stand-ins saw. */
static int try_result;
static unsigned try_calls;
static unsigned putc_calls;
static int putc_last;
static unsigned unlock_calls;
static unsigned mirror_calls;
static int mirror_last;
static unsigned barrier_calls;
static unsigned serial_calls;
static int serial_last;
static int lock_held_at_putc;

static UNUSED int
text_try_lock(int character)
{
	(void)character;
	try_calls++;
	if (try_result == 1)
		text_lock.held = 1;
	return try_result;
}

static UNUSED void
putc_locked(int character)
{
	putc_calls++;
	putc_last = character;
	lock_held_at_putc = text_lock.held;
}

static UNUSED void
spin_unlock(struct spinlock *lock)
{
	assert(lock == &text_lock && lock->held == 1);
	lock->held = 0;
	unlock_calls++;
}

static UNUSED void
drv_pcat_serial_mirror(int character)
{
	mirror_calls++;
	mirror_last = character;
}

static UNUSED void
kern_io_write_barrier(void)
{
	barrier_calls++;
}

static UNUSED void
board_serial_write(int character)
{
	serial_calls++;
	serial_last = character;
}

struct drv_fb_text_board {
	void (*serial_write)(int character);
};

static const struct drv_fb_text_board board = { board_serial_write };
static UNUSED const struct drv_fb_text_board *text_board = &board;
static UNUSED int text_published = 1;

#ifdef TEST_PC98
static void
put_byte_locked(int character)
{
	putc_locked(character & 0xff);
}
#endif

#include TEXT_PUTC_TRY_BODY

#ifdef TEST_PC98
/* The PC-98's function returns nothing: it drew when it wrote under the lock. */
static int
call_pc98(int character)
{
	unsigned before;

	before = putc_calls;
	drv_pc98_text_putc_try(character);
	return putc_calls != before;
}
#define CALL(c)		call_pc98(c)
#else
#define CALL(c)		text_putc_try(c)
#endif

static void
reset(void)
{
	text_lock.held = 0;
	try_result = 1;
	try_calls = 0;
	putc_calls = 0;
	putc_last = 0;
	unlock_calls = 0;
	mirror_calls = 0;
	mirror_last = 0;
	barrier_calls = 0;
	serial_calls = 0;
	serial_last = 0;
	lock_held_at_putc = 0;
	text_published = 1;
	text_board = &board;
}

int
main(void)
{
	int drawn;

	/* The lock is found: written under it, given back once. */
	reset();
	drawn = CALL('a');
	assert(drawn == 1);
	assert(try_calls == 1 && putc_calls == 1 && putc_last == 'a');
	assert(lock_held_at_putc == 1 && unlock_calls == 1 && text_lock.held == 0);
	assert(mirror_calls == 0 && serial_calls == 0);
#ifdef TEST_PCAT
	assert(barrier_calls == 0);
#endif

#ifdef TEST_PCAT
	/* The end of a line is pushed out of the write-combining buffers. */
	reset();
	drawn = CALL('\n');
	assert(drawn == 1 && putc_calls == 1 && barrier_calls == 1 && unlock_calls == 1);
#endif

	/* Another CPU keeps the lock: nothing is written, nothing is given back. */
	reset();
	try_result = 0;
	drawn = CALL('b');
	assert(drawn == 0);
	assert(try_calls == 1 && putc_calls == 0 && unlock_calls == 0);
#ifdef TEST_PCAT
	assert(mirror_calls == 1 && mirror_last == 'b');
#else
	assert(mirror_calls == 0);
#endif
	assert(serial_calls == 0);

	/* This CPU holds the lock: nothing is written under it, nothing is given back. */
	reset();
	try_result = TEXT_TRY_SELF;
	drawn = CALL('c');
	assert(drawn == 0);
	assert(try_calls == 1 && putc_calls == 0 && unlock_calls == 0);
#ifdef TEST_PCAT
	assert(mirror_calls == 1 && mirror_last == 'c');
#endif
#ifdef TEST_FB
	/* The serial line, which needs no lock, still gets the character. */
	assert(serial_calls == 1 && serial_last == 'c');

	/* A board without a serial line has nothing to send it to. */
	reset();
	try_result = TEXT_TRY_SELF;
	text_board = NULL;
	drawn = CALL('d');
	assert(drawn == 0 && serial_calls == 0);

	/* Before the console is published the hardware layer draws, and this does not. */
	reset();
	text_published = 0;
	drawn = CALL('e');
	assert(drawn == 0 && try_calls == 0 && putc_calls == 0 && serial_calls == 0);
#endif

	puts("text-putc-try-wrapper-host-test: ok");
	return 0;
}
