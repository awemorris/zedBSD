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
 * puts the characters one after another from the left.  It also places a
 * caret and a selection among them (the title bar's text field).
 */

#include "line-order.h"

#include <keiland/keiland.h>
#include <truetype/truetype.h>

/* The first and last Arabic letters that have forms, and the marks of a direction, which are not seen. */
#define LINE_ARABIC_FIRST	0x0621U
#define LINE_ARABIC_LAST	0x06d3U
#define LINE_MARK_LEFT		0x200eU
#define LINE_MARK_RIGHT		0x200fU

static int32_t line_point_place(const struct kwl_line_point *point, int32_t left, size_t offset);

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
	struct kwl_line_point read[KWL_LINE_POINTS];
	unsigned count;
	unsigned index;
	int base;

	/* The line's characters, from the left. */
	count = kwl_line_read(text, length, read, &base);

	/* Only their code points are asked for. */
	for (index = 0; index < count; index++)
		points[index] = read[index].code;

	/* Reports how many characters are drawn. */
	return count;
}

/*
 * Writes the characters that draw a line with right-to-left text, from the
 * left, and returns how many; 0 for a line drawn as it is written.
 */
unsigned
kwl_line_read(
	const char *text,
	size_t length,
	struct kwl_line_point *points,
	int *base)
{
	struct truetype_bidi_run runs[TRUETYPE_BIDI_RUNS];
	struct kwl_line_point held;
	struct kwl_line_point *point;
	size_t offset;
	size_t start;
	unsigned run_count;
	unsigned run;
	unsigned count;
	unsigned first;
	unsigned low;
	unsigned high;

	/* The line's runs, from the left. */
	run_count = truetype_bidi_runs(text, length, runs, base);
	count = 0;
	for (run = 0; run < run_count; run++) {
		/* Its characters in the order written. */
		first = count;
		offset = runs[run].start;
		while (offset < runs[run].end && count < KWL_LINE_POINTS) {
			/* The character and the bytes it took (a lam and its alef are one). */
			point = &points[count];
			start = offset;
			point->code = kl_utf8_next(text, length, &offset);
			if (point->code >= LINE_ARABIC_FIRST && point->code <= LINE_ARABIC_LAST)
				point->code = truetype_arabic_form(text, length, start, &offset, point->code);
			point->start = start;
			point->end = offset;
			point->level = runs[run].level;
			point->advance = 0;

			/* A mark of a direction is not seen. */
			if (point->code != LINE_MARK_LEFT && point->code != LINE_MARK_RIGHT)
				count++;
		}

		/* A left-to-right run stands so. */
		if ((runs[run].level & 1) == 0 || count == first)
			continue;

		/* A right-to-left one stands the other way round, its brackets mirrored. */
		for (low = first; low < count; low++)
			points[low].code = truetype_bidi_mirror(points[low].code);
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

/*
 * Reports where a caret at a byte offset of a line stands, in pixels from its
 * left end: at the end of the character before it or the start of the one
 * after it, whichever's run has the lower level (the one before at equal
 * levels), as libkeiland's kl_text_place does.
 */
int32_t
kwl_line_caret(
	const struct kwl_line_point *points,
	unsigned count,
	int base,
	size_t offset)
{
	const struct kwl_line_point *point;
	const struct kwl_line_point *before;
	const struct kwl_line_point *after;
	int32_t before_left;
	int32_t after_left;
	int32_t before_place;
	int32_t after_place;
	int32_t place;
	int32_t width;
	int before_level;
	int after_level;
	unsigned index;

	/* The characters written right before the offset and right after it, and where each stands. */
	before = NULL;
	after = NULL;
	before_left = 0;
	after_left = 0;
	width = 0;
	for (index = 0; index < count; index++) {
		point = &points[index];
		if (point->start < offset) {
			if (before == NULL || point->start > before->start) {
				before = point;
				before_left = width;
			}
		} else if (after == NULL || point->start < after->start) {
			after = point;
			after_left = width;
		}
		width += point->advance;
	}

	/* Inside one form of two characters (a lam and its alef) the caret stands within it. */
	if (before != NULL && offset < before->end) {
		place = line_point_place(before, before_left, offset);
		return place;
	}

	/* Before the line and after it stands its direction: the left end and the right end, or the other way round. */
	before_level = base;
	after_level = base;
	before_place = 0;
	after_place = width;
	if (base != 0) {
		before_place = width;
		after_place = 0;
	}

	/* The end of the character before. */
	if (before != NULL) {
		before_level = before->level;
		before_place = line_point_place(before, before_left, before->end);
	}

	/* The start of the character after. */
	if (after != NULL) {
		after_level = after->level;
		after_place = line_point_place(after, after_left, after->start);
	}

	/* The side of the lower level. */
	if (before_level <= after_level)
		return before_place;

	/* Succeeded: the side of the character after. */
	return after_place;
}

/*
 * Finds the parts of a line that show its bytes from one offset to another,
 * from the left, one for each stretch they are drawn in; returns their count,
 * at most KWL_LINE_SPANS (the last takes what there is no room for).
 */
unsigned
kwl_line_spans(
	const struct kwl_line_point *points,
	unsigned count,
	size_t from,
	size_t to,
	struct kwl_line_span *spans)
{
	const struct kwl_line_point *point;
	size_t first;
	size_t last;
	int32_t left;
	int32_t pen;
	int32_t low;
	int32_t high;
	int32_t held;
	unsigned made;
	unsigned index;

	/* Each character from the left that has some of the bytes. */
	made = 0;
	pen = 0;
	for (index = 0; index < count; index++) {
		point = &points[index];
		left = pen;
		pen += point->advance;
		if (point->start >= to || point->end <= from)
			continue;

		/* The bytes of it that are asked for. */
		first = point->start;
		if (from > first)
			first = from;
		last = point->end;
		if (to < last)
			last = to;

		/* Where they stand, the lower pixel first. */
		low = line_point_place(point, left, first);
		high = line_point_place(point, left, last);
		if (high < low) {
			held = low;
			low = high;
			high = held;
		}

		/* Nothing shows of a part of no width. */
		if (high == low)
			continue;

		/* A part that goes on from the one before, or for which there is no room, joins it. */
		if (made != 0U && (spans[made - 1U].right == low || made == KWL_LINE_SPANS)) {
			spans[made - 1U].right = high;
			continue;
		}

		/* A new part. */
		spans[made].left = low;
		spans[made].right = high;
		made++;
	}

	/* Reports how many parts there are. */
	return made;
}

/*
 * Reports where a byte offset within a character drawn from left stands: its
 * start is its left edge, or its right edge at a right-to-left level, and the
 * bytes of a form of two characters share its width.
 */
static int32_t
line_point_place(
	const struct kwl_line_point *point,
	int32_t left,
	size_t offset)
{
	int32_t start_edge;
	int32_t end_edge;
	int32_t taken;
	int32_t bytes;

	/* The edges the character is read from and to. */
	if ((point->level & 1) == 0) {
		start_edge = left;
		end_edge = left + point->advance;
	} else {
		start_edge = left + point->advance;
		end_edge = left;
	}

	/* The share of its bytes before the offset. */
	taken = (int32_t)(offset - point->start);
	bytes = (int32_t)(point->end - point->start);

	/* Succeeded: that share of the way across. */
	return start_edge + (end_edge - start_edge) * taken / bytes;
}
