/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The column a terminal's cursor is in.
 *
 * The terminal's output is read as UTF-8, and a character takes the columns
 * the C library's wcwidth gives it: the same ranges, copied into
 * tty-columns.h, so that the line editing of the kernel agrees with what the
 * programs and the terminal show.  A byte sequence is split into characters
 * as the terminal of the desktop splits it.
 */

#include <stddef.h>

#include "tty-column.h"
#include "tty-columns.h"

/* The first code point that the width tables list; everything below takes one column. */
#define TTY_COLUMN_FIRST_LISTED 0x300U

/* The most bytes a UTF-8 character has. */
#define TTY_COLUMN_CHARACTER_MAX 4U

static unsigned tty_column_width(uint32_t scalar);
static int tty_column_listed(const struct columns_range *table, size_t count, uint32_t scalar);

/*
 * Moves the column by one byte sent to the terminal.
 */
void
tty_column_advance(
	struct tty_column *at,
	uint8_t byte)
{
	unsigned width;

	/* A continuation byte of the character being gathered adds its six bits. */
	if (at->remaining != 0U && (byte & 0xc0U) == 0x80U) {
		at->scalar = (at->scalar << 6) | (byte & 0x3fU);
		at->remaining--;

		/* The last byte gives the character its columns. */
		if (at->remaining == 0U) {
			width = tty_column_width(at->scalar);
			at->column += width;
		}

		return;
	}

	/* A character cut short takes the column of a replacement; the byte then starts afresh. */
	if (at->remaining != 0U) {
		at->remaining = 0U;
		at->column++;
	}

	/* A printing ASCII byte takes a column, and the other ASCII bytes take none. */
	if (byte < 0x80U) {
		if (byte >= 0x20U && byte <= 0x7eU)
			at->column++;

		return;
	}

	/* A lead byte starts a character; any other byte of the upper half is a column of its own. */
	if (byte >= 0xc2U && byte <= 0xdfU) {
		at->scalar = byte & 0x1fU;
		at->remaining = 1U;
	} else if (byte >= 0xe0U && byte <= 0xefU) {
		at->scalar = byte & 0x0fU;
		at->remaining = 2U;
	} else if (byte >= 0xf0U && byte <= 0xf4U) {
		at->scalar = byte & 0x07U;
		at->remaining = 3U;
	} else {
		at->column++;
	}
}

/*
 * Reports how many bytes the last character of a text has.
 */
unsigned
tty_column_last_character(
	const uint8_t *bytes,
	unsigned count,
	unsigned *columns)
{
	struct tty_column at;
	unsigned continuations;
	unsigned length;
	unsigned index;

	/* Until a whole character is found at the end, the last byte stands alone. */
	*columns = 1U;

	/* Counts the continuation bytes at the end, which belong to one lead byte at most. */
	continuations = 0U;
	while (continuations < TTY_COLUMN_CHARACTER_MAX - 1U && continuations < count) {
		if ((bytes[count - 1U - continuations] & 0xc0U) != 0x80U)
			break;

		/* One more byte may belong to the character. */
		continuations++;
	}

	/* A byte that continues nothing, or a run with no byte before it, is a single one. */
	if (continuations == 0U || continuations == count)
		return 1U;

	/* Runs the byte before them and the continuations as one character would. */
	length = continuations + 1U;
	at.column = 0U;
	at.scalar = 0U;
	at.remaining = 0U;
	for (index = 0U; index < length; index++) {
		tty_column_advance(&at, bytes[count - length + index]);

		/* A character that ends before the last byte leaves that byte alone. */
		if (index + 1U < length && at.remaining == 0U)
			return 1U;
	}

	/* A character still waiting for bytes is not a whole one. */
	if (at.remaining != 0U)
		return 1U;

	/* Succeeded: the bytes are one character, with its columns. */
	*columns = at.column;
	return length;
}

/* Reports the columns a character takes. */
static unsigned
tty_column_width(
	uint32_t scalar)
{
	int listed;

	/* Nothing below the first listed range takes other than one column. */
	if (scalar < TTY_COLUMN_FIRST_LISTED)
		return 1U;

	/* A combining mark and the like take none. */
	listed = tty_column_listed(columns_zero, COLUMNS_ZERO_RANGES, scalar);
	if (listed)
		return 0U;

	/* A wide or full-width character takes two. */
	listed = tty_column_listed(columns_wide, COLUMNS_WIDE_RANGES, scalar);
	if (listed)
		return 2U;

	/* Succeeded: every other character takes one. */
	return 1U;
}

/* Reports whether a character lies in one of the sorted ranges of a width table. */
static int
tty_column_listed(
	const struct columns_range *table,
	size_t count,
	uint32_t scalar)
{
	size_t low;
	size_t high;
	size_t middle;

	/* Halves the ranges still in question until one holds the character or none is left. */
	low = 0U;
	high = count;
	while (low < high) {
		/* Compares the character with the range in the middle of those left. */
		middle = low + (high - low) / 2U;
		if (scalar < table[middle].first) {
			/* The character is below this range. */
			high = middle;
		} else if (scalar > table[middle].last) {
			/* The character is above this range. */
			low = middle + 1U;
		} else {
			/* The character is in this range. */
			return 1;
		}
	}

	/* No range holds the character. */
	return 0;
}
