/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of what the framebuffer console of
 * src/drivers/generic/fb-text.c sends to a board's serial line.
 * tests/fb-text-line-host-test.sh cuts out of the driver the functions that
 * write the line (text_line_write(), text_draw(), line_putc(),
 * putc_locked(), text_putc() and text_putc_fatal(), in the file named by
 * TEXT_LINE_BODY) and compiles them here against stand-ins for the lock,
 * the grid and the board.  It checks that:
 *   - terminal output reaches the line byte for byte, once, and drawing it
 *     sends nothing more;
 *   - a newline of the kernel's own, a panic's included, gets one carriage
 *     return;
 *   - before the console is published nothing is sent here, and drawing
 *     goes to the hardware layer's console;
 *   - a console without a serial line sends nothing and still draws.
 *
 * Run through tests/fb-text-line-host-test.sh.
 */

#include <stddef.h>
#include <stdio.h>
#include <string.h>

/* The lock stand-in: whether it is held. */
struct spinlock {
	int held;
};

/* The board stand-in, with the members the driver's table has. */
struct drv_fb_text_board {
	void (*serial_write)(int character);
};

/* The driver's lock, publication mark and board, as the cut functions see them. */
static struct spinlock text_lock;
static int text_published;
static const struct drv_fb_text_board *text_board;

/* What reached the line, the grid and the hardware layer's console, in order. */
static unsigned char line_bytes[64];
static unsigned line_count;
static unsigned char grid_bytes[64];
static unsigned grid_count;
static unsigned early_count;

/* The number of checks that failed. */
static unsigned test_failures;

static void board_serial_write(int character);
static unsigned long spin_lock_irqsave(struct spinlock *lock);
static void spin_unlock_irqrestore(struct spinlock *lock, unsigned long irq);
static void spin_unlock(struct spinlock *lock);
static void fatal_lock_try(int *locked);
static void screen_putc_locked(int character);
static void kern_console_early_putc(int character);
static void line_putc(int character);
static void putc_locked(int character);
static void test_reset(void);
static void test_expect(int condition, const char *what);
static void test_expect_bytes(const unsigned char *bytes, unsigned count, const char *expected, size_t length, const char *what);

#include TEXT_LINE_BODY

/* The board with a serial line, and one without. */
static const struct drv_fb_text_board line_board = { board_serial_write };
static const struct drv_fb_text_board screen_board = { NULL };

/*
 * Runs every check and reports the outcome.
 */
int
main(
	void)
{
	static const char sent[] = "a\033[1D\r\n\0\n";
	size_t length;
	size_t index;
	int line_only;

	/* Terminal output reaches the line as it is, and the console still has a screen. */
	length = sizeof(sent) - 1U;
	test_reset();
	line_only = text_line_write(sent, length);
	test_expect(line_only == 0, "line_write reports that the screen is left to draw");
	test_expect_bytes(line_bytes, line_count, sent, length, "the line has the bytes as they are");
	test_expect(text_lock.held == 0, "the lock is given back");

	/* Drawing the same bytes adds nothing to the line and puts each on the grid. */
	for (index = 0; index < length; index++)
		text_draw((unsigned char)sent[index]);
	test_expect_bytes(line_bytes, line_count, sent, length, "drawing sends nothing to the line");
	test_expect_bytes(grid_bytes, grid_count, sent, length, "drawing puts each byte on the grid");
	test_expect(early_count == 0U, "the hardware layer's console is not used");

	/* A newline of the kernel's own gets one carriage return, a panic's too. */
	test_reset();
	text_putc('h');
	text_putc('\n');
	text_putc_fatal('i');
	text_putc_fatal('\n');
	test_expect_bytes(line_bytes, line_count, "h\r\ni\r\n", 6, "the kernel's newlines are CR LF on the line");
	test_expect_bytes(grid_bytes, grid_count, "h\ni\n", 4, "the grid gets the characters without the added returns");

	/* Before the console is published, only the hardware layer's console gets the characters. */
	test_reset();
	text_published = 0;
	line_only = text_line_write("x\n", 2);
	text_draw('x');
	text_draw('\n');
	test_expect(line_only == 0 && line_count == 0U, "nothing is sent to the line before the console is published");
	test_expect(grid_count == 0U && early_count == 2U, "the hardware layer's console gets each character once");

	/* A board without a serial line, and a console without a board, send nothing and draw. */
	test_reset();
	text_board = &screen_board;
	line_only = text_line_write("y\n", 2);
	text_draw('y');
	text_putc('\n');
	test_expect(line_only == 0 && line_count == 0U, "a board without a line sends nothing");
	test_expect_bytes(grid_bytes, grid_count, "y\n", 2, "a board without a line still draws");
	text_board = NULL;
	line_only = text_line_write("z", 1);
	text_putc('z');
	test_expect(line_only == 0 && line_count == 0U && grid_count == 3U, "a console without a board sends nothing and draws");

	/* Reports a failed check. */
	if (test_failures != 0U) {
		printf("fb-text-line-host-test: FAIL %u checks\n", test_failures);
		return 1;
	}

	/* Reports that every check held. */
	printf("fb-text-line-host-test: ok\n");
	return 0;
}

/* Stands for the board's send function: records the byte. */
static void
board_serial_write(
	int character)
{
	if (line_count < sizeof(line_bytes))
		line_bytes[line_count] = (unsigned char)character;
	line_count++;
}

/* Stands for taking the lock. */
static unsigned long
spin_lock_irqsave(
	struct spinlock *lock)
{
	test_expect(lock->held == 0, "the lock is not taken twice");
	lock->held = 1;

	/* No interrupt state to keep on the host. */
	return 0;
}

/* Stands for giving the lock back. */
static void
spin_unlock_irqrestore(
	struct spinlock *lock,
	unsigned long irq)
{
	(void)irq;
	spin_unlock(lock);
}

/* Stands for giving back a lock taken by the fatal path. */
static void
spin_unlock(
	struct spinlock *lock)
{
	test_expect(lock->held == 1, "a held lock is given back");
	lock->held = 0;
}

/* Stands for the fatal path's bounded take, which finds the lock free. */
static void
fatal_lock_try(
	int *locked)
{
	text_lock.held = 1;
	*locked = 1;
}

/* Stands for drawing on the grid: records the character. */
static void
screen_putc_locked(
	int character)
{
	if (grid_count < sizeof(grid_bytes))
		grid_bytes[grid_count] = (unsigned char)character;
	grid_count++;
}

/* Stands for the hardware layer's console. */
static void
kern_console_early_putc(
	int character)
{
	(void)character;
	early_count++;
}

/* Starts a case: a published console with a serial line and nothing recorded. */
static void
test_reset(
	void)
{
	text_lock.held = 0;
	text_published = 1;
	text_board = &line_board;
	line_count = 0;
	grid_count = 0;
	early_count = 0;
}

/* Reports a failed check and counts it. */
static void
test_expect(
	int condition,
	const char *what)
{
	/* A check that holds needs no report. */
	if (condition)
		return;

	/* Names the failed check. */
	printf("FAIL: %s\n", what);
	test_failures++;
}

/* Checks that exactly the expected bytes were recorded. */
static void
test_expect_bytes(
	const unsigned char *bytes,
	unsigned count,
	const char *expected,
	size_t length,
	const char *what)
{
	int same;

	/* The count first, so that the comparison stays inside what was recorded. */
	same = 0;
	if (count == length && memcmp(bytes, expected, length) == 0)
		same = 1;
	test_expect(same, what);
}
