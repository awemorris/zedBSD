/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The width of a character in terminal's grid: one cell or two.
 *
 * East Asian wide and fullwidth characters (the emoji of wide presentation
 * among them) always take two cells, and combining marks and the other
 * characters of no width take none; both are the C library's tables
 * (src/libc/columns.h), so that the grid places them where the programs
 * expect them.  The
 * characters whose East Asian Width is Ambiguous (Greek, Cyrillic, circles,
 * box drawing and the like, which CJK fonts and programs draw full width)
 * take two only while the View menu's "Treat Ambiguous-Width Characters as
 * Wide" is on, and one otherwise, as before.  The Ambiguous
 * characters come from the Unicode data (ambiguous.h, made by
 * ambiguous-gen.py) and are found by a binary search over their ranges, so
 * the width costs a few comparisons per character.
 */

#include "width.h"

#include <stddef.h>

#include "ambiguous.h"
#include "src/libc/columns.h"

/* The first Ambiguous character (U+00A1); everything below it, ASCII included, is never Ambiguous. */
#define WIDTH_AMBIGUOUS_FIRST	0x00a1U

static int width_listed(const struct columns_range *table, size_t count, uint32_t codepoint);

/*
 * Tells whether a character takes two cells: an East Asian wide or
 * fullwidth character always, an Ambiguous one only when ambiguous_wide is
 * nonzero.
 */
int
terminal_width_wide(
	uint32_t codepoint,
	int ambiguous_wide)
{
	int wide;
	int ambiguous;

	/* Wide and fullwidth characters take two cells whatever the setting. */
	wide = width_listed(columns_wide, COLUMNS_WIDE_RANGES, codepoint);
	if (wide)
		return 1;

	/* With the setting off, every other character takes one cell. */
	if (!ambiguous_wide)
		return 0;

	/* With it on, an Ambiguous character takes two. */
	ambiguous = terminal_width_ambiguous(codepoint);
	if (ambiguous)
		return 1;

	/* Everything else is one cell. */
	return 0;
}

/*
 * Tells whether a character's East Asian Width is Ambiguous (combining
 * marks, format characters and controls excluded).
 */
int
terminal_width_ambiguous(
	uint32_t codepoint)
{
	size_t low;
	size_t high;
	size_t middle;

	/* ASCII and the rest of the low range are never Ambiguous. */
	if (codepoint < WIDTH_AMBIGUOUS_FIRST)
		return 0;

	/* Halves the ranges still in question until one holds the character or none is left. */
	low = 0U;
	high = AMBIGUOUS_RANGES;
	while (low < high) {
		/* Compares the character with the range in the middle of those left. */
		middle = low + (high - low) / 2U;
		if (codepoint < ambiguous_ranges[middle].first) {
			/* The character is below this range. */
			high = middle;
		} else if (codepoint > ambiguous_ranges[middle].last) {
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

/*
 * Tells whether a character takes no cell of its own: a combining mark, a
 * variation selector, a format character that shows nothing, a Hangul vowel
 * or trailing consonant, and the like.
 */
int
terminal_width_combining(
	uint32_t codepoint)
{
	int listed;

	/* Nothing below the first combining mark is one: ASCII and Latin text end here. */
	if (codepoint < 0x0300U)
		return 0;

	/* Looks the character up among those of no column. */
	listed = width_listed(columns_zero, COLUMNS_ZERO_RANGES, codepoint);

	/* Succeeded: whether it takes no cell. */
	return listed;
}

/* Tells whether one of the sorted ranges of a table of columns.h holds a character. */
static int
width_listed(
	const struct columns_range *table,
	size_t count,
	uint32_t codepoint)
{
	size_t low;
	size_t high;
	size_t middle;

	/* Nothing below the first range is listed: ASCII ends here. */
	if (codepoint < table[0].first)
		return 0;

	/* Halves the ranges still in question until one holds the character or none is left. */
	low = 0U;
	high = count;
	while (low < high) {
		/* Compares the character with the range in the middle of those left. */
		middle = low + (high - low) / 2U;
		if (codepoint < table[middle].first) {
			/* The character is below this range. */
			high = middle;
		} else if (codepoint > table[middle].last) {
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
