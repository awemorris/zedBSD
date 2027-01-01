/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The column a terminal's cursor is in, counted from the bytes it is sent.
 *
 * The bytes are UTF-8.  It touches no terminal and no kernel state, so the
 * same file is compiled into a host test.
 */

#ifndef KERN_TTY_COLUMN_H
#define KERN_TTY_COLUMN_H

#include <stdint.h>

/*
 * The column a terminal's cursor is in, and the UTF-8 character whose bytes
 * are still coming.  All zero is the start of a row with nothing pending.
 */
struct tty_column {
	unsigned column;

	/* The bits of the character so far, and the bytes it still needs. */
	uint32_t scalar;
	unsigned remaining;
};

/*
 * Moves the column by one byte sent to the terminal.
 *
 * A printing ASCII byte takes one column.  A UTF-8 character takes its zero,
 * one or two columns at its last byte.  A byte that belongs to no character,
 * and a character cut short by another byte, take one column, as the
 * terminal's replacement character does.  A control byte takes none: what it
 * does to the column is the caller's.
 */
void
tty_column_advance(
	struct tty_column *at,
	uint8_t byte);

/*
 * Reports how many bytes the last character of a text has: 1 to 4.
 *
 * bytes holds the end of the text, count (1 or more) bytes of it; four are
 * enough.  columns receives the columns of a character of more than one byte
 * and 1 for a single byte.  Bytes that end no character count as single ones.
 */
unsigned
tty_column_last_character(
	const uint8_t *bytes,
	unsigned count,
	unsigned *columns);

#endif
