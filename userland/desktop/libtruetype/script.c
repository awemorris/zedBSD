/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The fonts of the characters a program's own fonts lack.
 *
 * A program opens such a font only when a character it cannot draw needs it,
 * and this file says which one to open, so that no font is opened to be
 * asked and found empty.  The fonts of a script (Arabic, Hebrew, Thai,
 * Hangul) are looked in before the general fallbacks, which a few ranges decide
 * (truetype_script_of).  The fonts of signs and the other scripts are looked
 * in after every other font, so that no character drawn today changes; which
 * one has a code point is a table made from the fonts' character maps
 * (script-table.inc).  A font's file is named here too, so that the programs
 * that open them and the images that carry them agree on one list.
 */

#include <truetype/truetype.h>

/*
 * A range of code points one font of signs and other scripts has.
 */
struct script_range {
	uint32_t first;
	uint32_t last;
	enum truetype_script script;
};

#include "script-table.inc"

/* The files of the fonts in the desktop's font directory, by enum truetype_script; NONE has none. */
static const char *const script_fonts[] = {
	NULL,
	"keiland-arabic.ttf",
	"keiland-hebrew.ttf",
	"keiland-thai.ttf",
	"keiland-hangul.ttf",
	"keiland-symbols2.ttf",
	"keiland-symbols.ttf",
	"keiland-math.ttf",
	"keiland-latin.ttf",
	"keiland-yi.ttf",
	"keiland-kannada.ttf",
	"keiland-canadian.ttf",
	"keiland-tibetan.ttf"
};

/* Every script has a file name: a script added to enum truetype_script adds one here. */
_Static_assert(sizeof(script_fonts) / sizeof(script_fonts[0]) == 1U + TRUETYPE_SCRIPTS, "each script names its font's file");

/*
 * Names the script of a code point whose font is looked in before the
 * general fallbacks, or TRUETYPE_SCRIPT_NONE.
 */
enum truetype_script
truetype_script_of(
	uint32_t code_point)
{
	/* The Latin, Greek and Cyrillic text of most pages ends here. */
	if (code_point < 0x0590U)
		return TRUETYPE_SCRIPT_NONE;

	/*
	 * Hangul: the jamo and their extensions, the compatibility jamo and the
	 * syllables, all from one font so that one text keeps one form (the
	 * general fallback has a few of them).
	 */
	if (code_point >= 0x1100U && code_point <= 0x11ffU)
		return TRUETYPE_SCRIPT_HANGUL;
	if (code_point >= 0x3130U && code_point <= 0x318fU)
		return TRUETYPE_SCRIPT_HANGUL;
	if (code_point >= 0xa960U && code_point <= 0xa97fU)
		return TRUETYPE_SCRIPT_HANGUL;
	if (code_point >= 0xac00U && code_point <= 0xd7a3U)
		return TRUETYPE_SCRIPT_HANGUL;
	if (code_point >= 0xd7b0U && code_point <= 0xd7ffU)
		return TRUETYPE_SCRIPT_HANGUL;

	/* Japanese and Chinese text, the other large run of characters, ends here. */
	if (code_point >= 0x0e80U && code_point < 0xfb1dU)
		return TRUETYPE_SCRIPT_NONE;

	/* Hebrew, then Arabic with its supplement and extended blocks. */
	if (code_point <= 0x05ffU)
		return TRUETYPE_SCRIPT_HEBREW;
	if (code_point <= 0x06ffU)
		return TRUETYPE_SCRIPT_ARABIC;
	if (code_point >= 0x0750U && code_point <= 0x077fU)
		return TRUETYPE_SCRIPT_ARABIC;
	if (code_point >= 0x0870U && code_point <= 0x08ffU)
		return TRUETYPE_SCRIPT_ARABIC;

	/* Thai. */
	if (code_point >= 0x0e00U && code_point <= 0x0e7fU)
		return TRUETYPE_SCRIPT_THAI;

	/* The presentation forms of Hebrew and of Arabic. */
	if (code_point >= 0xfb1dU && code_point <= 0xfb4fU)
		return TRUETYPE_SCRIPT_HEBREW;
	if (code_point >= 0xfb50U && code_point <= 0xfdffU)
		return TRUETYPE_SCRIPT_ARABIC;
	if (code_point >= 0xfe70U && code_point <= 0xfefeU)
		return TRUETYPE_SCRIPT_ARABIC;

	/* No script of its own. */
	return TRUETYPE_SCRIPT_NONE;
}

/*
 * Names the font of signs or of another script that has a code point, looked
 * in after every other font, or TRUETYPE_SCRIPT_NONE when none has it.
 */
enum truetype_script
truetype_script_last(
	uint32_t code_point)
{
	size_t low;
	size_t high;
	size_t middle;

	/* A binary search of the table's ranges, which are sorted and do not overlap. */
	low = 0;
	high = sizeof(script_ranges) / sizeof(script_ranges[0]);
	while (low < high) {
		middle = low + (high - low) / 2U;
		if (code_point < script_ranges[middle].first) {
			high = middle;
		} else if (code_point > script_ranges[middle].last) {
			low = middle + 1U;
		} else {
			return script_ranges[middle].script;
		}
	}

	/* No such font has it. */
	return TRUETYPE_SCRIPT_NONE;
}

/*
 * Names the file of a script's font in the desktop's font directory, or NULL
 * for no script.  The name is the library's and lasts.
 */
const char *
truetype_script_font(
	enum truetype_script script)
{
	/* Only the scripts after NONE have a font. */
	if (script <= TRUETYPE_SCRIPT_NONE || (int)script > TRUETYPE_SCRIPTS)
		return NULL;

	/* The script's file. */
	return script_fonts[script];
}
