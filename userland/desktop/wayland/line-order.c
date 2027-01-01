/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The order in which the compositor draws a line with Hebrew or Arabic text (a
 * window's title, a notification): libtruetype gives the line's runs, the
 * forms of Arabic letters and the mirror images of brackets, and this file
 * puts the characters one after another from the left.
 */

#include "line-order.h"

#include <keiland/keiland.h>
#include <truetype/truetype.h>

/* The first and last Arabic letters that have forms, and the marks of a direction, which are not seen. */
#define LINE_ARABIC_FIRST	0x0621U
#define LINE_ARABIC_LAST	0x06d3U
#define LINE_MARK_LEFT		0x200eU
#define LINE_MARK_RIGHT		0x200fU

/*
 * Writes the code points that draw a line with right-to-left text, from the
 * left, and returns how many; 0 for a line drawn as it is written.
 */
unsigned
kwl_line_points(
	const char *text,
	size_t length,
	uint32_t *points)
{
	struct truetype_bidi_run runs[TRUETYPE_BIDI_RUNS];
	uint32_t held;
	size_t offset;
	size_t start;
	unsigned run_count;
	unsigned run;
	unsigned count;
	unsigned first;
	unsigned low;
	unsigned high;
	int base;

	/* The line's runs, from the left. */
	run_count = truetype_bidi_runs(text, length, runs, &base);
	count = 0;
	for (run = 0; run < run_count; run++) {
		/* Its characters in the order written. */
		first = count;
		offset = runs[run].start;
		while (offset < runs[run].end && count < KWL_LINE_POINTS) {
			start = offset;
			points[count] = kl_utf8_next(text, length, &offset);
			if (points[count] >= LINE_ARABIC_FIRST && points[count] <= LINE_ARABIC_LAST)
				points[count] = truetype_arabic_form(text, length, start, &offset, points[count]);
			if (points[count] != LINE_MARK_LEFT && points[count] != LINE_MARK_RIGHT)
				count++;
		}

		/* A left-to-right run stands so. */
		if ((runs[run].level & 1) == 0 || count == first)
			continue;

		/* A right-to-left one stands the other way round, its brackets mirrored. */
		for (low = first; low < count; low++)
			points[low] = truetype_bidi_mirror(points[low]);
		low = first;
		high = count - 1U;
		while (low < high) {
			held = points[low];
			points[low] = points[high];
			points[high] = held;
			low++;
			high--;
		}
	}

	/* Reports how many characters are drawn. */
	return count;
}
