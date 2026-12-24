/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The code points of the Emoji_Presentation property (emoji-data.txt).
 *
 * The table is taken from the Unicode Character Database 17.0.0
 * (emoji-data.txt).  Copyright (C) 1991-2026 Unicode, Inc.  Distributed
 * under the Unicode License V3 (https://www.unicode.org/license.txt): the
 * copyright and permission notice appears with all copies of the data
 * files, in userland/base/licenses/browser/Unicode-License-V3, which is
 * installed as /usr/share/licenses/browser/Unicode-License-V3.
 */

#include "text/emoji.h"

#include <stddef.h>

/* The first code point of the table: every one below it is no emoji by default. */
#define EMOJI_FIRST	0x231aU

/* A range of code points, first to last inclusive. */
struct emoji_range {
	uint32_t first;
	uint32_t last;
};

/*
 * The ranges of Emoji_Presentation, in order and not overlapping; constant
 * for the life of the program.
 */
static const struct emoji_range emoji_ranges[] = {
	{ 0x0231A, 0x0231B },
	{ 0x023E9, 0x023EC },
	{ 0x023F0, 0x023F0 },
	{ 0x023F3, 0x023F3 },
	{ 0x025FD, 0x025FE },
	{ 0x02614, 0x02615 },
	{ 0x02648, 0x02653 },
	{ 0x0267F, 0x0267F },
	{ 0x02693, 0x02693 },
	{ 0x026A1, 0x026A1 },
	{ 0x026AA, 0x026AB },
	{ 0x026BD, 0x026BE },
	{ 0x026C4, 0x026C5 },
	{ 0x026CE, 0x026CE },
	{ 0x026D4, 0x026D4 },
	{ 0x026EA, 0x026EA },
	{ 0x026F2, 0x026F3 },
	{ 0x026F5, 0x026F5 },
	{ 0x026FA, 0x026FA },
	{ 0x026FD, 0x026FD },
	{ 0x02705, 0x02705 },
	{ 0x0270A, 0x0270B },
	{ 0x02728, 0x02728 },
	{ 0x0274C, 0x0274C },
	{ 0x0274E, 0x0274E },
	{ 0x02753, 0x02755 },
	{ 0x02757, 0x02757 },
	{ 0x02795, 0x02797 },
	{ 0x027B0, 0x027B0 },
	{ 0x027BF, 0x027BF },
	{ 0x02B1B, 0x02B1C },
	{ 0x02B50, 0x02B50 },
	{ 0x02B55, 0x02B55 },
	{ 0x1F004, 0x1F004 },
	{ 0x1F0CF, 0x1F0CF },
	{ 0x1F18E, 0x1F18E },
	{ 0x1F191, 0x1F19A },
	{ 0x1F1E6, 0x1F1FF },
	{ 0x1F201, 0x1F201 },
	{ 0x1F21A, 0x1F21A },
	{ 0x1F22F, 0x1F22F },
	{ 0x1F232, 0x1F236 },
	{ 0x1F238, 0x1F23A },
	{ 0x1F250, 0x1F251 },
	{ 0x1F300, 0x1F320 },
	{ 0x1F32D, 0x1F335 },
	{ 0x1F337, 0x1F37C },
	{ 0x1F37E, 0x1F393 },
	{ 0x1F3A0, 0x1F3CA },
	{ 0x1F3CF, 0x1F3D3 },
	{ 0x1F3E0, 0x1F3F0 },
	{ 0x1F3F4, 0x1F3F4 },
	{ 0x1F3F8, 0x1F43E },
	{ 0x1F440, 0x1F440 },
	{ 0x1F442, 0x1F4FC },
	{ 0x1F4FF, 0x1F53D },
	{ 0x1F54B, 0x1F54E },
	{ 0x1F550, 0x1F567 },
	{ 0x1F57A, 0x1F57A },
	{ 0x1F595, 0x1F596 },
	{ 0x1F5A4, 0x1F5A4 },
	{ 0x1F5FB, 0x1F64F },
	{ 0x1F680, 0x1F6C5 },
	{ 0x1F6CC, 0x1F6CC },
	{ 0x1F6D0, 0x1F6D2 },
	{ 0x1F6D5, 0x1F6D8 },
	{ 0x1F6DC, 0x1F6DF },
	{ 0x1F6EB, 0x1F6EC },
	{ 0x1F6F4, 0x1F6FC },
	{ 0x1F7E0, 0x1F7EB },
	{ 0x1F7F0, 0x1F7F0 },
	{ 0x1F90C, 0x1F93A },
	{ 0x1F93C, 0x1F945 },
	{ 0x1F947, 0x1F9FF },
	{ 0x1FA70, 0x1FA7C },
	{ 0x1FA80, 0x1FA8A },
	{ 0x1FA8E, 0x1FAC6 },
	{ 0x1FAC8, 0x1FAC8 },
	{ 0x1FACD, 0x1FADC },
	{ 0x1FADF, 0x1FAEA },
	{ 0x1FAEF, 0x1FAF8 },
};

/*
 * Tells whether a code point has the Emoji_Presentation property: it is
 * drawn as an emoji's picture unless something asks for its text form.
 */
int
text_emoji_presentation(
	uint32_t code_point)
{
	size_t low;
	size_t high;
	size_t middle;

	/* Most text lies below the first emoji. */
	if (code_point < EMOJI_FIRST)
		return 0;

	/* A binary search of the ranges. */
	low = 0;
	high = sizeof(emoji_ranges) / sizeof(emoji_ranges[0]);
	while (low < high) {
		middle = low + (high - low) / 2U;
		if (code_point < emoji_ranges[middle].first) {
			high = middle;
		} else if (code_point > emoji_ranges[middle].last) {
			low = middle + 1U;
		} else {
			return 1;
		}
	}

	/* Succeeded: the code point is in no range. */
	return 0;
}
