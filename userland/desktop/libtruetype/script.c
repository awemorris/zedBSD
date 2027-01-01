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
	[TRUETYPE_SCRIPT_NONE] = NULL,
	[TRUETYPE_SCRIPT_ARABIC] = "keiland-arabic.ttf",
	[TRUETYPE_SCRIPT_HEBREW] = "keiland-hebrew.ttf",
	[TRUETYPE_SCRIPT_THAI] = "keiland-thai.ttf",
	[TRUETYPE_SCRIPT_HANGUL] = "keiland-hangul.ttf",
	[TRUETYPE_SCRIPT_SYMBOLS2] = "keiland-symbols2.ttf",
	[TRUETYPE_SCRIPT_SYMBOLS] = "keiland-symbols.ttf",
	[TRUETYPE_SCRIPT_MATH] = "keiland-math.ttf",
	[TRUETYPE_SCRIPT_LATIN] = "keiland-latin.ttf",
	[TRUETYPE_SCRIPT_YI] = "keiland-yi.ttf",
	[TRUETYPE_SCRIPT_KANNADA] = "keiland-kannada.ttf",
	[TRUETYPE_SCRIPT_CANADIAN] = "keiland-canadian.ttf",
	[TRUETYPE_SCRIPT_TIBETAN] = "keiland-tibetan.ttf",
	[TRUETYPE_SCRIPT_DEVANAGARI] = "keiland-devanagari.ttf",
	[TRUETYPE_SCRIPT_BENGALI] = "keiland-bengali.ttf",
	[TRUETYPE_SCRIPT_ARMENIAN] = "keiland-armenian.ttf",
	[TRUETYPE_SCRIPT_GEORGIAN] = "keiland-georgian.ttf",
	[TRUETYPE_SCRIPT_ETHIOPIC] = "keiland-ethiopic.ttf",
	[TRUETYPE_SCRIPT_LAO] = "keiland-lao.ttf",
	[TRUETYPE_SCRIPT_THAANA] = "keiland-thaana.ttf",
	[TRUETYPE_SCRIPT_CHAM] = "keiland-cham.ttf",
	[TRUETYPE_SCRIPT_BATAK] = "keiland-batak.ttf",
	[TRUETYPE_SCRIPT_TAI_VIET] = "keiland-tai-viet.ttf",
	[TRUETYPE_SCRIPT_TAI_LE] = "keiland-tai-le.ttf",
	[TRUETYPE_SCRIPT_VAI] = "keiland-vai.ttf",
	[TRUETYPE_SCRIPT_LINEAR_A] = "keiland-linear-a.ttf",
	[TRUETYPE_SCRIPT_TAGBANWA] = "keiland-tagbanwa.ttf",
	[TRUETYPE_SCRIPT_LEPCHA] = "keiland-lepcha.ttf",
	[TRUETYPE_SCRIPT_PAHLAVI] = "keiland-pahlavi.ttf",
	[TRUETYPE_SCRIPT_BALINESE] = "keiland-balinese.ttf",
	[TRUETYPE_SCRIPT_EGYPTIAN] = "keiland-egyptian.ttf",
	[TRUETYPE_SCRIPT_TAMIL] = "keiland-tamil.ttf",
	[TRUETYPE_SCRIPT_TELUGU] = "keiland-telugu.ttf",
	[TRUETYPE_SCRIPT_GUJARATI] = "keiland-gujarati.ttf",
	[TRUETYPE_SCRIPT_GURMUKHI] = "keiland-gurmukhi.ttf",
	[TRUETYPE_SCRIPT_MALAYALAM] = "keiland-malayalam.ttf",
	[TRUETYPE_SCRIPT_SINHALA] = "keiland-sinhala.ttf",
	[TRUETYPE_SCRIPT_ORIYA] = "keiland-oriya.ttf"
};

/*
 * The count of scripts is the last of enum truetype_script, and every script
 * has a file name: a script added to the enum adds both here.
 */
_Static_assert((int)TRUETYPE_SCRIPT_ORIYA == TRUETYPE_SCRIPTS, "the count of scripts is the last script");
_Static_assert(sizeof(script_fonts) / sizeof(script_fonts[0]) == 1U + TRUETYPE_SCRIPTS, "each script names its font's file");
_Static_assert(TRUETYPE_SCRIPTS < 64, "a bit for each script fits the 64-bit word a program keeps of the fonts it tried");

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
	 * Hangul: the jamo and their extensions, the compatibility jamo, the
	 * enclosed letters and the syllables.  All come from one font so that a
	 * Korean word keeps one design: the general fallback has only some jamo
	 * and a few syllables, and taking those from it would mix two designs.
	 * The Korean standards mark (U+327F), a sign the fallback draws, is left
	 * to it.
	 */
	if (code_point >= 0x1100U && code_point <= 0x11ffU)
		return TRUETYPE_SCRIPT_HANGUL;
	if (code_point >= 0x3130U && code_point <= 0x318fU)
		return TRUETYPE_SCRIPT_HANGUL;
	if (code_point >= 0x3200U && code_point <= 0x321eU)
		return TRUETYPE_SCRIPT_HANGUL;
	if (code_point >= 0x3260U && code_point <= 0x327eU)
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

	/*
	 * Thai, but not the baht sign: it is a currency sign that text in other
	 * languages uses, so it comes from the general fallbacks like the other
	 * signs (truetype_script_last gives it the Thai font when none has it).
	 */
	if (code_point >= 0x0e00U && code_point <= 0x0e7fU && code_point != 0x0e3fU)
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

	/* The baht sign, when no other font has it. */
	if (code_point == 0x0e3fU)
		return TRUETYPE_SCRIPT_THAI;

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
