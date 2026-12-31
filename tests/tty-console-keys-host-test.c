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
 *   - the other keys that give a byte keep theirs.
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

static struct tty console_ttys[TTY_VT_COUNT];
static unsigned console_input_holds;
static unsigned active_vt;

/* The bytes the terminals were given, in order. */
static uint8_t typed[64];
static size_t typed_used;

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
	return 0;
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

	printf("tty-console-keys-host-test: ok\n");
	return 0;
}
