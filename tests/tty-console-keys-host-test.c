/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Checks what the text console does with a key from the keyboard.
 *
 * The functions of the terminal driver are included as they are built (the
 * script beside this file cuts them out).  The line discipline is replaced
 * by a record of the bytes it is given.
 *
 * What the cases check:
 *   - Backspace gives the byte that a new terminal's erase character is,
 *     and Ctrl+Backspace gives a backspace;
 *   - the other keys that give a byte keep theirs;
 *   - Alt with F1 to F4 shows a console that is open, or was closed a
 *     moment ago, and the first one always; one that nobody has open is
 *     not shown, and typing goes on where it was;
 *   - a key at a console whose programs are gone for good shows the first
 *     console and is typed nowhere;
 *   - a graphical display's hold keeps every key away.
 */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <uapi/termios.h>

#include "kern/input-keymap.h"

#define TTY_VT_COUNT	4U
#define TTY_INPUT_MAX	512U
#define TTY_VDISABLE	((cc_t)0xffU)

#define kern_memset	memset

/* The lock, which counts its holders. */
struct spinlock {
	unsigned held;
};

/* The queue of readers, which nobody waits on here. */
struct wait_queue {
	unsigned woken;
};

/* One terminal, with the fields the functions under test use. */
struct tty {
	struct spinlock lock;
	struct wait_queue read_waitq;
	struct termios termios;
	unsigned input_used;
};

/* The serial line's driver, which does not exist here. */
struct tty_line_ops {
	void (*modem)(void *line, int raise);
};

/* The mutex of the line, never taken as there is no driver. */
struct mutex {
	unsigned held;
};

/* The console's line, with the fields the functions under test use. */
struct tty_line {
	struct spinlock lock;
	struct mutex mutex;
	const struct tty_line_ops *ops;
	void *line;
	unsigned soft_cflag;
	unsigned hungup;
	unsigned dropped_by_close;
	unsigned opens;
};

static struct tty console_ttys[TTY_VT_COUNT];
static struct tty_line console_line;
static unsigned console_vt_opens[TTY_VT_COUNT];
static uint64_t console_vt_closed[TTY_VT_COUNT];
static unsigned console_input_holds;
static unsigned active_vt;

/* The bytes the terminals were given, in order. */
static uint8_t typed[64];
static size_t typed_used;

/* The time now, in milliseconds, which are the ticks here. */
static uint64_t now_ms = 5000U;

/* How often a console was shown. */
static unsigned shown;

static int tty_vt_in_use(unsigned vt);
void tty_console_line_open(unsigned vt);
void tty_console_line_close(unsigned vt);
void tty_console_input_event(uint32_t event);
static void tty_default_termios(struct termios *termios);

/* Stops the test with the line of a condition that does not hold. */
static void
check(
	int condition,
	int line)
{
	if (condition)
		return;

	printf("tty-console-keys-host-test: FAIL (line %d)\n", line);
	exit(1);
}

/* Takes a lock, which nothing may hold already. */
static unsigned long
spin_lock_irqsave(
	struct spinlock *lock)
{
	check(lock->held == 0U, __LINE__);
	lock->held = 1U;
	return 1UL;
}

/* Gives a lock back. */
static void
spin_unlock_irqrestore(
	struct spinlock *lock,
	unsigned long irq)
{
	check(lock->held == 1U && irq == 1UL, __LINE__);
	lock->held = 0U;
}

/* Records one byte. */
static void
record(
	uint8_t byte)
{
	check(typed_used < sizeof(typed), __LINE__);
	typed[typed_used] = byte;
	typed_used++;
}

/* Takes one byte of a key's sequence. */
static void
tty_input_append_locked(
	struct tty *tty,
	uint8_t byte)
{
	check(tty == &console_ttys[active_vt] && tty->lock.held == 1U, __LINE__);
	record(byte);
}

/* Takes one byte through the line discipline. */
static void
tty_console_input_byte(
	uint8_t byte)
{
	record(byte);
}

/* Wakes nobody. */
static void
waitq_wake_all(
	struct wait_queue *queue)
{
	queue->woken++;
}

/* Tells nobody. */
static void
poll_notify(
	void)
{
}

/* Tells nobody. */
static void
file_async_notify(
	const void *key)
{
	(void)key;
}

/* Shows another console. */
static int
tty_vt_activate(
	unsigned vt)
{
	active_vt = vt;
	shown++;
	return 0;
}

/* Gives the time. */
static uint64_t
clock_ticks(
	void)
{
	return now_ms;
}

/* Turns milliseconds into ticks. */
static uint64_t
kern_ms_to_ticks(
	uint64_t milliseconds)
{
	return milliseconds;
}

/* Finds the line's driver, or none. */
static const struct tty_line_ops *
tty_line_ops_get(
	const struct tty_line *line)
{
	return line->ops;
}

/* Is not reached without a driver. */
static void
mutex_lock(
	struct mutex *mutex)
{
	mutex->held = 1U;
	check(0, __LINE__);
}

/* Is not reached without a driver. */
static void
mutex_unlock(
	struct mutex *mutex)
{
	mutex->held = 0U;
}

#include EXTRACTED

/* Presses one key and tells whether it gave exactly one byte. */
static int
gives(
	uint32_t event,
	uint8_t byte)
{
	typed_used = 0;
	tty_console_input_event(event);
	return typed_used == 1U && typed[0] == byte;
}

/* Presses Alt with a function key and tells whether the console asked for is shown now. */
static int
switches(
	unsigned vt)
{
	typed_used = 0;
	tty_console_input_event((INPUT_KEY_F1 + vt) | INPUT_KEY_GRAPH);
	check(typed_used == 0U, __LINE__);
	return active_vt == vt;
}

int
main(
	void)
{
	uint8_t erase;

	/* A terminal starts with DEL as its erase character, and Backspace gives it. */
	tty_default_termios(&console_ttys[0].termios);
	erase = console_ttys[0].termios.c_cc[VERASE];
	check(erase == 127U, __LINE__);
	check(gives(INPUT_KEY_BACKSPACE, erase), __LINE__);
	check(gives(INPUT_KEY_BACKSPACE | INPUT_KEY_SHIFT, erase), __LINE__);

	/* Ctrl+Backspace and Ctrl+H give a backspace. */
	check(gives(INPUT_KEY_BACKSPACE | INPUT_KEY_CTRL, 8U), __LINE__);
	check(gives((uint32_t)'h' | INPUT_KEY_CTRL, 8U), __LINE__);

	/* The other keys keep their bytes. */
	check(gives(INPUT_KEY_ENTER, '\n'), __LINE__);
	check(gives(INPUT_KEY_TAB, '\t'), __LINE__);
	check(gives(INPUT_KEY_ESCAPE, 0x1bU), __LINE__);
	check(gives('a', 'a'), __LINE__);
	check(gives((uint32_t)'c' | INPUT_KEY_CTRL, 3U), __LINE__);

	/* A console that nobody ever opened is not shown, and typing goes on. */
	tty_console_line_open(0U);
	check(!switches(3U) && !switches(1U) && shown == 0U, __LINE__);
	check(active_vt == 0U && gives('b', 'b'), __LINE__);

	/* One that is open is shown, and stays when it is closed for a moment. */
	tty_console_line_open(1U);
	tty_console_line_open(1U);
	check(switches(1U) && gives('c', 'c'), __LINE__);
	check(switches(0U) && switches(1U), __LINE__);
	tty_console_line_close(1U);
	now_ms += 60000U;
	check(gives('d', 'd') && active_vt == 1U, __LINE__);
	tty_console_line_close(1U);
	now_ms += 6000U;
	check(gives('e', 'e') && active_vt == 1U, __LINE__);
	tty_console_line_open(1U);
	now_ms += 60000U;
	check(gives('f', 'f') && active_vt == 1U, __LINE__);

	/* Closed for good, the next key only shows the first console. */
	tty_console_line_close(1U);
	now_ms += 60000U;
	check(!switches(3U) && active_vt == 1U, __LINE__);
	typed_used = 0;
	tty_console_input_event('g');
	check(typed_used == 0U && active_vt == 0U, __LINE__);
	check(gives('h', 'h') && !switches(1U), __LINE__);

	/* While a graphical display holds the keyboard, no key does anything. */
	tty_console_line_open(2U);
	console_input_holds = 1U;
	shown = 0U;
	check(!switches(2U) && shown == 0U, __LINE__);
	typed_used = 0;
	tty_console_input_event('i');
	check(typed_used == 0U, __LINE__);
	console_input_holds = 0U;
	check(switches(2U), __LINE__);

	printf("tty-console-keys-host-test: ok\n");
	return 0;
}
