/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The unicode-range descriptor of @font-face: one <urange> (U+0-7F, U+4??,
 * U+A5) read into the first and last code point it covers, and a list of
 * them sorted and joined into the fewest ranges.  This file reads text
 * only, so that a host check can link it alone.
 */

#include "css/internal.h"

#include <errno.h>
#include <stdlib.h>

/* The most digits (with the question marks among them) of one end of a range. */
#define URANGE_DIGITS_MAX	6U

/* The largest code point. */
#define URANGE_CODE_POINT_MAX	0x10FFFFU

/* The most question marks of a range (the sixth would stand for every code point of a plane's bytes). */
#define URANGE_WILDCARDS_MAX	5U

/* Forward declarations. */
static int urange_hex_value(uint16_t unit);
static int urange_compare(const void *left, const void *right);

/*
 * Reads one <urange>.  The text is U+ and then one of: hex digits and
 * question marks (the question marks last, standing for any digit), one
 * number, or two numbers joined by a minus sign.  Gives EINVAL for anything
 * else, or for a range that ends before it starts or past the last code
 * point.
 */
int
css_urange_parse(
	const uint16_t *units,
	size_t length,
	uint32_t *first,
	uint32_t *last)
{
	uint32_t start;
	uint32_t end;
	size_t index;
	size_t digits;
	size_t wildcards;
	size_t shift;
	int value;

	/* The text begins with U or u, then a plus sign. */
	if (length < 3U)
		return EINVAL;
	if (units[0] != 'U' && units[0] != 'u')
		return EINVAL;
	if (units[1] != '+')
		return EINVAL;
	index = 2U;

	/* The hex digits, up to six. */
	start = 0;
	digits = 0;
	while (index < length) {
		value = urange_hex_value(units[index]);
		if (value < 0)
			break;
		if (digits == URANGE_DIGITS_MAX)
			return EINVAL;
		start = start * 16U + (uint32_t)value;
		digits++;
		index++;
	}

	/* The question marks that follow, which with the digits are at most six. */
	wildcards = 0;
	while (index < length && units[index] == '?') {
		if (digits + wildcards == URANGE_DIGITS_MAX)
			return EINVAL;
		wildcards++;
		index++;
	}
	if (wildcards > URANGE_WILDCARDS_MAX)
		return EINVAL;

	/* Question marks stand for any digit: the range runs from all zeros to all F. */
	if (wildcards > 0) {
		if (index != length)
			return EINVAL;
		end = start;
		for (shift = 0; shift < wildcards; shift++) {
			start = start * 16U;
			end = end * 16U + 15U;
		}
		if (end > URANGE_CODE_POINT_MAX)
			return EINVAL;
		*first = start;
		*last = end;
		return 0;
	}

	/* Without question marks, at least one digit. */
	if (digits == 0)
		return EINVAL;

	/* One number is the range of that one code point. */
	end = start;
	if (index < length) {
		/* Otherwise a minus sign and the last code point, one to six digits. */
		if (units[index] != '-')
			return EINVAL;
		index++;
		end = 0;
		digits = 0;
		while (index < length) {
			value = urange_hex_value(units[index]);
			if (value < 0)
				return EINVAL;
			if (digits == URANGE_DIGITS_MAX)
				return EINVAL;
			end = end * 16U + (uint32_t)value;
			digits++;
			index++;
		}
		if (digits == 0)
			return EINVAL;
	}

	/* The range lies within the code points and does not end before it starts. */
	if (start > URANGE_CODE_POINT_MAX || end > URANGE_CODE_POINT_MAX)
		return EINVAL;
	if (start > end)
		return EINVAL;
	*first = start;
	*last = end;
	return 0;
}

/*
 * Sorts the ranges by their first code point and joins the ones that overlap
 * or touch.  Gives how many remain, at the start of the array.
 */
size_t
css_urange_normalize(
	struct css_unicode_range *ranges,
	size_t count)
{
	size_t index;
	size_t kept;

	/* Nothing to join in fewer than two. */
	if (count < 2U)
		return count;
	qsort(ranges, count, sizeof(ranges[0]), urange_compare);

	/* Each range either extends the last kept one or starts a new one. */
	kept = 1U;
	for (index = 1U; index < count; index++) {
		if (ranges[index].first <= ranges[kept - 1U].last + 1U) {
			if (ranges[index].last > ranges[kept - 1U].last)
				ranges[kept - 1U].last = ranges[index].last;
		} else {
			ranges[kept] = ranges[index];
			kept++;
		}
	}
	return kept;
}

/* Gives the value of a hex digit, or -1 if the unit is not one. */
static int
urange_hex_value(
	uint16_t unit)
{
	if (unit >= '0' && unit <= '9')
		return (int)(unit - '0');
	if (unit >= 'a' && unit <= 'f')
		return (int)(unit - 'a') + 10;
	if (unit >= 'A' && unit <= 'F')
		return (int)(unit - 'A') + 10;
	return -1;
}

/* Orders two ranges by their first code point (for qsort). */
static int
urange_compare(
	const void *left,
	const void *right)
{
	const struct css_unicode_range *a;
	const struct css_unicode_range *b;

	a = left;
	b = right;
	if (a->first < b->first)
		return -1;
	if (a->first > b->first)
		return 1;
	if (a->last < b->last)
		return -1;
	if (a->last > b->last)
		return 1;
	return 0;
}
