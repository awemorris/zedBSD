/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The bidirectional classes of the characters, as far as the order of a line
 * tells them apart.  libtruetype orders a line of the desktop's text with this
 * (bidi.c), and libbrowser a line of a page (base/unicode.c).
 */

#ifndef DESKTOP_BIDI_H
#define DESKTOP_BIDI_H

#include <stddef.h>
#include <stdint.h>

/* The classes. */
#define DESKTOP_BIDI_NEUTRAL	0	/* whitespace, punctuation, symbols, marks */
#define DESKTOP_BIDI_LEFT	1	/* L */
#define DESKTOP_BIDI_NUMBER	2	/* EN */
#define DESKTOP_BIDI_RIGHT	3	/* R and AL, and what only comes with them */
#define DESKTOP_BIDI_ARABIC	4	/* AN: the Arabic-Indic digits and their separators */

/* A range of code points of one class; code points in no range are left-to-right. */
struct desktop_bidi_range {
	uint32_t first;
	uint32_t last;
	unsigned char bidi;
};

/*
 * A compact form of the Unicode bidirectional classes: the strong
 * right-to-left blocks, the European digits, and the neutral blocks; enough to
 * order lines that hold left-to-right text and numbers.  The explicit
 * embedding and isolate controls (U+202A to U+202E, U+2066 to U+2069) are
 * neutral here.  The Arabic-Indic digits are Arabic numbers (AN) and the
 * extended ones European digits, as in the Unicode data; the other characters
 * of the right-to-left blocks, their marks too, are right-to-left.
 */
static const struct desktop_bidi_range desktop_bidi_ranges[] = {
	{ 0x0000U, 0x002fU, DESKTOP_BIDI_NEUTRAL },
	{ 0x0030U, 0x0039U, DESKTOP_BIDI_NUMBER },
	{ 0x003aU, 0x0040U, DESKTOP_BIDI_NEUTRAL },
	{ 0x005bU, 0x0060U, DESKTOP_BIDI_NEUTRAL },
	{ 0x007bU, 0x00a9U, DESKTOP_BIDI_NEUTRAL },
	{ 0x00abU, 0x00b1U, DESKTOP_BIDI_NEUTRAL },
	{ 0x00b2U, 0x00b3U, DESKTOP_BIDI_NUMBER },
	{ 0x00b4U, 0x00b4U, DESKTOP_BIDI_NEUTRAL },
	{ 0x00b6U, 0x00b8U, DESKTOP_BIDI_NEUTRAL },
	{ 0x00b9U, 0x00b9U, DESKTOP_BIDI_NUMBER },
	{ 0x00bbU, 0x00bfU, DESKTOP_BIDI_NEUTRAL },
	{ 0x00d7U, 0x00d7U, DESKTOP_BIDI_NEUTRAL },
	{ 0x00f7U, 0x00f7U, DESKTOP_BIDI_NEUTRAL },
	{ 0x02b9U, 0x036fU, DESKTOP_BIDI_NEUTRAL },
	{ 0x0374U, 0x0375U, DESKTOP_BIDI_NEUTRAL },
	{ 0x037eU, 0x037eU, DESKTOP_BIDI_NEUTRAL },
	{ 0x0384U, 0x0385U, DESKTOP_BIDI_NEUTRAL },
	{ 0x0387U, 0x0387U, DESKTOP_BIDI_NEUTRAL },
	{ 0x03f6U, 0x03f6U, DESKTOP_BIDI_NEUTRAL },
	{ 0x0483U, 0x0489U, DESKTOP_BIDI_NEUTRAL },
	{ 0x058aU, 0x058aU, DESKTOP_BIDI_NEUTRAL },
	{ 0x058dU, 0x058fU, DESKTOP_BIDI_NEUTRAL },
	{ 0x0590U, 0x05ffU, DESKTOP_BIDI_RIGHT },
	{ 0x0600U, 0x0605U, DESKTOP_BIDI_ARABIC },
	{ 0x0606U, 0x0608U, DESKTOP_BIDI_RIGHT },
	{ 0x0609U, 0x060aU, DESKTOP_BIDI_NEUTRAL },
	{ 0x060bU, 0x060bU, DESKTOP_BIDI_RIGHT },
	{ 0x060cU, 0x060cU, DESKTOP_BIDI_NEUTRAL },
	{ 0x060dU, 0x065fU, DESKTOP_BIDI_RIGHT },
	{ 0x0660U, 0x0669U, DESKTOP_BIDI_ARABIC },
	{ 0x066aU, 0x066aU, DESKTOP_BIDI_NEUTRAL },
	{ 0x066bU, 0x066cU, DESKTOP_BIDI_ARABIC },
	{ 0x066dU, 0x06dcU, DESKTOP_BIDI_RIGHT },
	{ 0x06ddU, 0x06ddU, DESKTOP_BIDI_ARABIC },
	{ 0x06deU, 0x06efU, DESKTOP_BIDI_RIGHT },
	{ 0x06f0U, 0x06f9U, DESKTOP_BIDI_NUMBER },
	{ 0x06faU, 0x08e1U, DESKTOP_BIDI_RIGHT },
	{ 0x08e2U, 0x08e2U, DESKTOP_BIDI_ARABIC },
	{ 0x08e3U, 0x08ffU, DESKTOP_BIDI_RIGHT },
	{ 0x1680U, 0x1680U, DESKTOP_BIDI_NEUTRAL },
	{ 0x2000U, 0x200dU, DESKTOP_BIDI_NEUTRAL },
	{ 0x200fU, 0x200fU, DESKTOP_BIDI_RIGHT },
	{ 0x2010U, 0x206fU, DESKTOP_BIDI_NEUTRAL },
	{ 0x2070U, 0x2070U, DESKTOP_BIDI_NUMBER },
	{ 0x2072U, 0x2073U, DESKTOP_BIDI_NEUTRAL },
	{ 0x2074U, 0x2079U, DESKTOP_BIDI_NUMBER },
	{ 0x207aU, 0x207eU, DESKTOP_BIDI_NEUTRAL },
	{ 0x2080U, 0x2089U, DESKTOP_BIDI_NUMBER },
	{ 0x208aU, 0x208fU, DESKTOP_BIDI_NEUTRAL },
	{ 0x209dU, 0x215fU, DESKTOP_BIDI_NEUTRAL },
	{ 0x2189U, 0x2487U, DESKTOP_BIDI_NEUTRAL },
	{ 0x2488U, 0x249bU, DESKTOP_BIDI_NUMBER },
	{ 0x24eaU, 0x27ffU, DESKTOP_BIDI_NEUTRAL },
	{ 0x2900U, 0x2bffU, DESKTOP_BIDI_NEUTRAL },
	{ 0x2ce5U, 0x2ceaU, DESKTOP_BIDI_NEUTRAL },
	{ 0x2cf9U, 0x2cffU, DESKTOP_BIDI_NEUTRAL },
	{ 0x2e00U, 0x3004U, DESKTOP_BIDI_NEUTRAL },
	{ 0x3008U, 0x3020U, DESKTOP_BIDI_NEUTRAL },
	{ 0x302aU, 0x3030U, DESKTOP_BIDI_NEUTRAL },
	{ 0x3036U, 0x3037U, DESKTOP_BIDI_NEUTRAL },
	{ 0x303dU, 0x303fU, DESKTOP_BIDI_NEUTRAL },
	{ 0x3099U, 0x309cU, DESKTOP_BIDI_NEUTRAL },
	{ 0x30a0U, 0x30a0U, DESKTOP_BIDI_NEUTRAL },
	{ 0x30fbU, 0x30fbU, DESKTOP_BIDI_NEUTRAL },
	{ 0x31c0U, 0x31efU, DESKTOP_BIDI_NEUTRAL },
	{ 0x4dc0U, 0x4dffU, DESKTOP_BIDI_NEUTRAL },
	{ 0xa490U, 0xa4cfU, DESKTOP_BIDI_NEUTRAL },
	{ 0xa700U, 0xa721U, DESKTOP_BIDI_NEUTRAL },
	{ 0xa788U, 0xa788U, DESKTOP_BIDI_NEUTRAL },
	{ 0xd800U, 0xdfffU, DESKTOP_BIDI_NEUTRAL },
	{ 0xfb1dU, 0xfdffU, DESKTOP_BIDI_RIGHT },
	{ 0xfe00U, 0xfe6fU, DESKTOP_BIDI_NEUTRAL },
	{ 0xfe70U, 0xfefeU, DESKTOP_BIDI_RIGHT },
	{ 0xfeffU, 0xff0fU, DESKTOP_BIDI_NEUTRAL },
	{ 0xff10U, 0xff19U, DESKTOP_BIDI_NUMBER },
	{ 0xff1aU, 0xff20U, DESKTOP_BIDI_NEUTRAL },
	{ 0xff3bU, 0xff40U, DESKTOP_BIDI_NEUTRAL },
	{ 0xff5bU, 0xff65U, DESKTOP_BIDI_NEUTRAL },
	{ 0xffe0U, 0xffffU, DESKTOP_BIDI_NEUTRAL },
	{ 0x10800U, 0x10e5fU, DESKTOP_BIDI_RIGHT },
	{ 0x10e60U, 0x10e7eU, DESKTOP_BIDI_ARABIC },
	{ 0x10e7fU, 0x10fffU, DESKTOP_BIDI_RIGHT },
	{ 0x1e800U, 0x1efffU, DESKTOP_BIDI_RIGHT },
	{ 0x1f000U, 0x1fbffU, DESKTOP_BIDI_NEUTRAL },
	{ 0xe0000U, 0xe0fffU, DESKTOP_BIDI_NEUTRAL },
};

/* Gives the bidirectional class of a code point; what no range holds is left-to-right. */
static inline int
desktop_bidi_class(
	uint32_t code_point)
{
	size_t low;
	size_t high;
	size_t middle;

	/* The ranges are in order, so each look halves what is left of them. */
	low = 0;
	high = sizeof(desktop_bidi_ranges) / sizeof(desktop_bidi_ranges[0]);
	while (low < high) {
		middle = low + (high - low) / 2U;
		if (code_point < desktop_bidi_ranges[middle].first)
			high = middle;
		else if (code_point > desktop_bidi_ranges[middle].last)
			low = middle + 1U;
		else
			return desktop_bidi_ranges[middle].bidi;
	}

	/* In no range. */
	return DESKTOP_BIDI_LEFT;
}

#endif
