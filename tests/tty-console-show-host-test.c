/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Checks how a virtual console's output reaches its screen.
 *
 * The functions of the terminal driver are included as they are built (the
 * script beside this file cuts them out).  The screen is replaced by one
 * that records each character it is given and each control sequence, and
 * that may, at one chosen character, let an "interrupt handler" run, which
 * echoes a text; it may do so only while the console's lock is free, as an
 * interrupt comes only while interrupts are on.
 *
 * What the cases check:
 *   - a thread's output is drawn without the lock held, whatever its
 *     length, and a lone echo is drawn at once with the cursor after it;
 *   - an echo that comes at any character of a write is drawn once, after
 *     the write, and does not break the write's escape sequence;
 *   - switching consoles draws the history of the new one once, in order,
 *     with an echo that comes meanwhile after it, also when the history is
 *     full;
 *   - output of a console that is not on the screen is kept and not drawn;
 *   - the serial line gets each byte once, in order: drawing a history again
 *     repeats nothing on it, and what a console wrote while it was not shown
 *     goes out when it is shown; only a console that is the line alone sends
 *     its whole history again;
 *   - of the control bytes only those that move the cursor reach the screen,
 *     and an escape the console does not know shows nothing.
 */

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "kern/tty/tty-csi.h"

#define TTY_VT_COUNT	4U
#define TTY_VT_HISTORY	8192U

/* What a control sequence is recorded as on the screen. */
#define COMMAND_MARK	'#'

#define kern_memcpy	memcpy
#define kern_memmove	memmove

/* One terminal; the functions under test use only its place in the array. */
struct tty {
	int unused;
};

/* The two kinds of lock, which count their holders. */
struct spinlock {
	unsigned held;
};
struct mutex {
	unsigned held;
};

static struct tty console_ttys[TTY_VT_COUNT];
static struct spinlock console_output_lock;
static struct mutex console_show_mutex;
static unsigned active_vt;
static size_t console_unshown;
static struct tty_csi_parser console_escape[TTY_VT_COUNT];
static struct tty_csi_attribute console_attribute[TTY_VT_COUNT];
static unsigned console_attribute_marked[TTY_VT_COUNT];
static char vt_history[TTY_VT_COUNT][TTY_VT_HISTORY];
static size_t vt_history_used[TTY_VT_COUNT];
static size_t vt_history_unsent[TTY_VT_COUNT];

/* What the screen was given since the last case began, and how much. */
static char screen[TTY_VT_HISTORY * 3U];
static size_t screen_used;

/* What the serial line was given since the last case began, and how much. */
static char line[TTY_VT_HISTORY * 3U];
static size_t line_used;

/* Whether the serial line is the whole console, with no screen beside it. */
static int line_alone;

/* After how many characters the cursor was shown last. */
static size_t cursor_shown;

/* How many characters were drawn with the lock held. */
static size_t locked_drawn;

/* The echo that comes at the character with this number, or none (NULL). */
static const char *echo_text;
static size_t echo_at;

static int tty_render_is_text(unsigned char byte);
static void tty_render_control(unsigned vt, unsigned char byte);
static void tty_echo(struct tty *tty, const char *bytes, size_t length, int echo);
static void tty_render(unsigned vt, const char *bytes, size_t length, int to_line);
static void tty_show_pending(void);
int tty_vt_activate(unsigned vt);

/* Stops the test with the line of a condition that does not hold. */
static void
check(
	int condition,
	int line)
{
	if (condition)
		return;

	printf("tty-console-show-host-test: FAIL (line %d)\n", line);
	exit(1);
}

/* Takes the console's lock, which nothing may hold already. */
static unsigned long
spin_lock_irqsave(
	struct spinlock *lock)
{
	check(lock->held == 0U, __LINE__);
	lock->held = 1U;
	return 1UL;
}

/* Gives the console's lock back. */
static void
spin_unlock_irqrestore(
	struct spinlock *lock,
	unsigned long irq)
{
	check(lock->held == 1U && irq == 1UL, __LINE__);
	lock->held = 0U;
}

/* Takes the drawing thread's mutex, never under the lock and never twice. */
static void
mutex_lock(
	struct mutex *mutex)
{
	check(mutex->held == 0U && console_output_lock.held == 0U, __LINE__);
	mutex->held = 1U;
}

/* Gives the drawing thread's mutex back. */
static void
mutex_unlock(
	struct mutex *mutex)
{
	check(mutex->held == 1U && console_output_lock.held == 0U, __LINE__);
	mutex->held = 0U;
}

/* Records one character, and lets the echo's interrupt in when it is due. */
static void
draw(
	char byte)
{
	const char *text;

	check(screen_used < sizeof(screen), __LINE__);
	screen[screen_used] = byte;
	screen_used++;
	if (console_output_lock.held != 0U) {
		locked_drawn++;
		return;
	}

	/* The interrupt comes once. */
	if (echo_text != NULL && screen_used > echo_at) {
		text = echo_text;
		echo_text = NULL;
		tty_echo(&console_ttys[active_vt], text, strlen(text), 1);
	}
}

/* Records a run of text. */
static void
tty_console_text(
	unsigned vt,
	const char *bytes,
	unsigned length)
{
	unsigned index;

	check(vt == active_vt, __LINE__);
	for (index = 0; index < length; index++)
		draw(bytes[index]);
}

/* Records a control sequence. */
static void
tty_console_csi(
	unsigned vt)
{
	check(vt == active_vt, __LINE__);
	draw(COMMAND_MARK);
}

/* Blanks the screen. */
static void
kern_text_clear(
	void)
{
	screen_used = 0;
}

/* Records the bytes the serial line is given, and tells whether there is a screen beside it. */
static int
kern_text_line_write(
	const char *bytes,
	size_t length)
{
	check(line_used + length <= sizeof(line), __LINE__);
	memcpy(line + line_used, bytes, length);
	line_used += length;
	return line_alone;
}

/* Notes after which character the cursor was shown last. */
static void
kern_text_update_cursor(
	void)
{
	cursor_shown = screen_used;
}

#include EXTRACTED

/* Starts a case with empty consoles, and an echo at one character or none. */
static void
reset(
	const char *text,
	size_t at)
{
	unsigned vt;

	memset(vt_history_used, 0, sizeof(vt_history_used));
	memset(vt_history_unsent, 0, sizeof(vt_history_unsent));
	for (vt = 0; vt < TTY_VT_COUNT; vt++) {
		tty_csi_reset(&console_escape[vt]);
		tty_csi_attribute_reset(&console_attribute[vt]);
	}

	active_vt = 0;
	screen_used = 0;
	line_used = 0;
	line_alone = 0;
	cursor_shown = 0;
	locked_drawn = 0;
	echo_text = text;
	echo_at = at;
}

/* Tells whether the screen was given exactly a text, and nothing waits. */
static int
shown(
	const char *text,
	size_t length)
{
	if (console_unshown != 0 || console_output_lock.held != 0U || console_show_mutex.held != 0U)
		return 0;
	if (screen_used != length)
		return 0;
	return memcmp(screen, text, length) == 0;
}

/* Tells whether the serial line was given exactly a text. */
static int
sent(
	const char *text,
	size_t length)
{
	if (line_used != length)
		return 0;
	return memcmp(line, text, length) == 0;
}

int
main(
	void)
{
	static const struct {
		const char *bytes;
		size_t length;
		const char *screen;
	} controls[] = {
		{ "ab\007cd", 5, "abcd" },
		{ "\007", 1, "" },
		{ "a\000\001\002\003\004\005\006\016\017z", 11, "az" },
		{ "a\020\021\022\023\024\025\026\027z", 10, "az" },
		{ "a\030\031\032\034\035\036\037\177z", 10, "az" },
		{ "a\b\t\r\nz", 6, "a\b\t\r\nz" },
		{ "a\013b\014c", 5, "a\nb\nc" },
		{ "a\0337b\033(Bc\033=d", 12, "abcd" },
		{ "a\033\007b\033\nc", 7, "ab\nc" },
		{ "a\033\033[Kb", 6, "a#b" },
		{ "\303\251", 2, "\303\251" },
	};
	static char run[TTY_VT_HISTORY + 200U];
	static char expected[sizeof(run) + 8U];
	size_t index;
	size_t at;

	/* A lone echo is drawn at once, and inside the lock it takes. */
	reset(NULL, 0);
	tty_echo(&console_ttys[0], "ab", 2, 1);
	check(shown("ab", 2), __LINE__);
	check(locked_drawn == 2, __LINE__);

	/* The cursor is shown again after the echo, which rubbed it out, and after the one that erases. */
	check(cursor_shown == 2, __LINE__);
	tty_echo(&console_ttys[0], "\b \b", 3, 1);
	check(cursor_shown == 5, __LINE__);

	/* A control byte moves the cursor or shows nothing, whether output or echoed. */
	for (index = 0; index < sizeof(controls) / sizeof(controls[0]); index++) {
		reset(NULL, 0);
		tty_echo(&console_ttys[0], controls[index].bytes, controls[index].length, 0);
		check(shown(controls[index].screen, strlen(controls[index].screen)), __LINE__);
		reset(NULL, 0);
		tty_echo(&console_ttys[0], controls[index].bytes, controls[index].length, 1);
		check(shown(controls[index].screen, strlen(controls[index].screen)), __LINE__);
	}

	/* An echo at any character of a 256-byte write comes after it, outside the lock, and splits no sequence. */
	for (index = 0; index < 256; index++)
		run[index] = (char)('a' + index % 26U);
	memcpy(run + 60, "\033[1;31m", 7);
	memcpy(run + 128, "\033[0m", 4);
	memcpy(expected, run, 60);
	expected[60] = COMMAND_MARK;
	memcpy(expected + 61, run + 67, 61);
	expected[122] = COMMAND_MARK;
	memcpy(expected + 123, run + 132, 124);
	memcpy(expected + 247, "\r\nxy", 4);
	for (at = 0; at < 247; at++) {
		reset("\r\nxy", at);
		tty_echo(&console_ttys[0], run, 256, 0);
		check(shown(expected, 251), __LINE__);
		check(line_used == 260 && memcmp(line, run, 256) == 0 && memcmp(line + 256, "\r\nxy", 4) == 0, __LINE__);
		check(locked_drawn == 0, __LINE__);
		check(vt_history_used[0] == 260, __LINE__);
		check(memcmp(vt_history[0], run, 256) == 0, __LINE__);
	}

	/* A console off the screen keeps its output, and shows it once, with an echo after it, when it comes on. */
	reset("z", 5);
	tty_echo(&console_ttys[1], "hidden \033[1mtext", 15, 0);
	check(shown("", 0), __LINE__);
	tty_vt_activate(1);
	check(shown("hidden #textz", 13), __LINE__);
	check(locked_drawn == 0, __LINE__);

	/* The line got the kept output when it was shown, and the echo after it. */
	check(sent("hidden \033[1mtextz", 16), __LINE__);

	/* An empty console comes on with nothing on the screen, and the first echo is drawn at once. */
	tty_vt_activate(2);
	check(shown("", 0), __LINE__);
	tty_echo(&console_ttys[2], "q", 1, 1);
	check(shown("q", 1), __LINE__);

	/* A full history is drawn once, in order, also when an echo pushes out its first byte meanwhile. */
	for (index = 0; index < sizeof(run); index++)
		run[index] = (char)('A' + index % 23U);
	for (at = 0; at < TTY_VT_HISTORY; at += 61) {
		reset("z", at);
		for (index = 0; index < sizeof(run); index += 100) {
			size_t length = sizeof(run) - index;

			if (length > 100)
				length = 100;
			tty_echo(&console_ttys[3], run + index, length, 0);
		}

		memcpy(expected, run + sizeof(run) - TTY_VT_HISTORY, TTY_VT_HISTORY);
		expected[TTY_VT_HISTORY] = 'z';
		tty_vt_activate(3);
		check(shown(expected, TTY_VT_HISTORY + 1U), __LINE__);
		check(sent(expected, TTY_VT_HISTORY + 1U), __LINE__);
		check(locked_drawn == 0, __LINE__);
	}

	/* A full history that the line has is drawn again with nothing on the line but the echo, wherever it comes. */
	for (at = 0; at < TTY_VT_HISTORY; at += 61) {
		reset(NULL, 0);
		for (index = 0; index < TTY_VT_HISTORY; index += 128)
			tty_echo(&console_ttys[0], run + index, 128, 0);
		check(sent(run, TTY_VT_HISTORY), __LINE__);
		line_used = 0;
		echo_text = "z";
		echo_at = at;
		tty_vt_activate(0);
		check(screen_used == TTY_VT_HISTORY + 1U && screen[TTY_VT_HISTORY] == 'z', __LINE__);
		check(memcmp(screen, run, TTY_VT_HISTORY) == 0, __LINE__);
		check(sent("z", 1), __LINE__);
	}

	/* Going to another console and back repeats nothing on the line, and sends what was written meanwhile once. */
	reset(NULL, 0);
	tty_echo(&console_ttys[0], "old\033[6n", 7, 0);
	tty_echo(&console_ttys[0], "e", 1, 1);
	tty_vt_activate(1);
	tty_echo(&console_ttys[0], "new", 3, 0);
	tty_echo(&console_ttys[1], "other", 5, 0);
	check(sent("old\033[6neother", 13), __LINE__);
	tty_vt_activate(0);
	check(shown("old#enew", 8), __LINE__);
	check(sent("old\033[6neothernew", 16), __LINE__);
	tty_vt_activate(0);
	tty_vt_activate(1);
	check(shown("other", 5), __LINE__);
	tty_echo(&console_ttys[1], "!", 1, 1);
	check(sent("old\033[6neothernew!", 17), __LINE__);

	/* A console that is the line alone sends its whole history again, which is all there is to show it on. */
	reset(NULL, 0);
	line_alone = 1;
	tty_echo(&console_ttys[0], "first", 5, 0);
	tty_vt_activate(1);
	tty_vt_activate(0);
	check(shown("", 0), __LINE__);
	check(sent("firstfirst", 10), __LINE__);

	printf("tty-console-show-host-test: ok\n");
	return 0;
}
