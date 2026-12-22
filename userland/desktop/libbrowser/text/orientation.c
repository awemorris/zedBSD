/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The orientation of a character in vertical text: whether it stands
 * upright or is turned clockwise (Unicode's Vertical_Orientation, UAX #50),
 * by the table of orientation-table.c.
 */

#include "text/text.h"

/*
 * Finds the Vertical_Orientation of a code point: one of the
 * TEXT_ORIENTATION values (rotated when the table does not list it).
 */
int
text_orientation(
	uint32_t code_point)
{
	size_t low;
	size_t high;
	size_t middle;

	low = 0;
	high = text_orientation_range_count;
	while (low < high) {
		middle = low + (high - low) / 2U;
		if (code_point < text_orientation_ranges[middle].first) {
			high = middle;
		} else if (code_point > text_orientation_ranges[middle].last) {
			low = middle + 1U;
		} else {
			return text_orientation_ranges[middle].value;
		}
	}
	return TEXT_ORIENTATION_R;
}
