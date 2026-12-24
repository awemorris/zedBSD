/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The combining characters a cell of terminal's grid carries (marks.c).
 *
 * A cell keeps one number for the list of characters drawn over its own:
 * 0 for none.  The lists are kept in one table for the whole process, so
 * equal lists have the same number, in every tab, and the glyph atlas can
 * use the number in its key.  A cell takes at most TERMINAL_MARKS_MAX
 * characters; a longer one, a full table, or no memory to grow the table
 * leaves the number as it was.  The table starts small and grows as lists
 * arrive.
 * The grid keeps the characters as they came, in order (copying gives them
 * back); the drawing and the search compose a few pairs, the kana voicing
 * marks and the Hangul letters, on their own.
 *
 * It has no other part of the terminal in it, so that the host tests
 * compile marks.c on its own.
 */

#ifndef TERMINAL_MARKS_H
#define TERMINAL_MARKS_H

#include <stdint.h>

/* The most characters one cell carries over its own. */
#define TERMINAL_MARKS_MAX	4U

/* The most lists the table holds (number 0 is the empty list): a number fits 16 bits. */
#define TERMINAL_MARKS_SETS	65536U

unsigned terminal_marks_add(unsigned marks, uint32_t mark);
unsigned terminal_marks_read(unsigned marks, uint32_t *codepoints);
uint32_t terminal_marks_pair(uint32_t base, uint32_t mark);

#endif
