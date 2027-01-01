/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Checks which font libtruetype names for a code point (script.c): the ends
 * of each range truetype_script_of takes, code points it leaves to the
 * general fallbacks, a few of truetype_script_last's table, and the file
 * names.  The last line is PASS or FAIL.
 */

#include <truetype/truetype.h>

#include <stdio.h>
#include <string.h>

/* One code point and the script expected for it. */
struct expected {
	uint32_t code_point;
	enum truetype_script script;
};

/* The script whose font is looked in before the general fallbacks. */
static const struct expected of_expected[] = {
	{ 0x0041U, TRUETYPE_SCRIPT_NONE },
	{ 0x00e9U, TRUETYPE_SCRIPT_NONE },
	{ 0x058fU, TRUETYPE_SCRIPT_NONE },
	{ 0x0590U, TRUETYPE_SCRIPT_HEBREW },
	{ 0x05ffU, TRUETYPE_SCRIPT_HEBREW },
	{ 0x0600U, TRUETYPE_SCRIPT_ARABIC },
	{ 0x06ffU, TRUETYPE_SCRIPT_ARABIC },
	{ 0x0700U, TRUETYPE_SCRIPT_NONE },
	{ 0x0750U, TRUETYPE_SCRIPT_ARABIC },
	{ 0x077fU, TRUETYPE_SCRIPT_ARABIC },
	{ 0x0780U, TRUETYPE_SCRIPT_NONE },
	{ 0x0870U, TRUETYPE_SCRIPT_ARABIC },
	{ 0x08ffU, TRUETYPE_SCRIPT_ARABIC },
	{ 0x0900U, TRUETYPE_SCRIPT_NONE },
	{ 0x0e00U, TRUETYPE_SCRIPT_THAI },
	{ 0x0e3eU, TRUETYPE_SCRIPT_THAI },
	{ 0x0e3fU, TRUETYPE_SCRIPT_NONE },
	{ 0x0e40U, TRUETYPE_SCRIPT_THAI },
	{ 0x0e7fU, TRUETYPE_SCRIPT_THAI },
	{ 0x0e80U, TRUETYPE_SCRIPT_NONE },
	{ 0x1100U, TRUETYPE_SCRIPT_HANGUL },
	{ 0x11ffU, TRUETYPE_SCRIPT_HANGUL },
	{ 0x1200U, TRUETYPE_SCRIPT_NONE },
	{ 0x3042U, TRUETYPE_SCRIPT_NONE },
	{ 0x3130U, TRUETYPE_SCRIPT_HANGUL },
	{ 0x318fU, TRUETYPE_SCRIPT_HANGUL },
	{ 0x3190U, TRUETYPE_SCRIPT_NONE },
	{ 0x31ffU, TRUETYPE_SCRIPT_NONE },
	{ 0x3200U, TRUETYPE_SCRIPT_HANGUL },
	{ 0x321eU, TRUETYPE_SCRIPT_HANGUL },
	{ 0x321fU, TRUETYPE_SCRIPT_NONE },
	{ 0x325fU, TRUETYPE_SCRIPT_NONE },
	{ 0x3260U, TRUETYPE_SCRIPT_HANGUL },
	{ 0x327eU, TRUETYPE_SCRIPT_HANGUL },
	{ 0x327fU, TRUETYPE_SCRIPT_NONE },
	{ 0x3280U, TRUETYPE_SCRIPT_NONE },
	{ 0x4e00U, TRUETYPE_SCRIPT_NONE },
	{ 0xa960U, TRUETYPE_SCRIPT_HANGUL },
	{ 0xa97fU, TRUETYPE_SCRIPT_HANGUL },
	{ 0xac00U, TRUETYPE_SCRIPT_HANGUL },
	{ 0xd7a3U, TRUETYPE_SCRIPT_HANGUL },
	{ 0xd7a4U, TRUETYPE_SCRIPT_NONE },
	{ 0xd7b0U, TRUETYPE_SCRIPT_HANGUL },
	{ 0xd7ffU, TRUETYPE_SCRIPT_HANGUL },
	{ 0xfb1cU, TRUETYPE_SCRIPT_NONE },
	{ 0xfb1dU, TRUETYPE_SCRIPT_HEBREW },
	{ 0xfb4fU, TRUETYPE_SCRIPT_HEBREW },
	{ 0xfb50U, TRUETYPE_SCRIPT_ARABIC },
	{ 0xfdffU, TRUETYPE_SCRIPT_ARABIC },
	{ 0xfe00U, TRUETYPE_SCRIPT_NONE },
	{ 0xfe70U, TRUETYPE_SCRIPT_ARABIC },
	{ 0xfefeU, TRUETYPE_SCRIPT_ARABIC },
	{ 0xfeffU, TRUETYPE_SCRIPT_NONE }
};

/* The font of signs or of another script looked in after every other font. */
static const struct expected last_expected[] = {
	{ 0x0041U, TRUETYPE_SCRIPT_NONE },
	{ 0x00a0U, TRUETYPE_SCRIPT_LATIN },
	{ 0x0531U, TRUETYPE_SCRIPT_ARMENIAN },
	{ 0x0561U, TRUETYPE_SCRIPT_ARMENIAN },
	{ 0x0780U, TRUETYPE_SCRIPT_THAANA },
	{ 0x07a6U, TRUETYPE_SCRIPT_THAANA },
	{ 0x0915U, TRUETYPE_SCRIPT_DEVANAGARI },
	{ 0x0964U, TRUETYPE_SCRIPT_DEVANAGARI },
	{ 0x0995U, TRUETYPE_SCRIPT_BENGALI },
	{ 0x0a15U, TRUETYPE_SCRIPT_GURMUKHI },
	{ 0x0a3fU, TRUETYPE_SCRIPT_GURMUKHI },
	{ 0x0a95U, TRUETYPE_SCRIPT_GUJARATI },
	{ 0x0abfU, TRUETYPE_SCRIPT_GUJARATI },
	{ 0x0b15U, TRUETYPE_SCRIPT_ORIYA },
	{ 0x0b47U, TRUETYPE_SCRIPT_ORIYA },
	{ 0x0b95U, TRUETYPE_SCRIPT_TAMIL },
	{ 0x0bcaU, TRUETYPE_SCRIPT_TAMIL },
	{ 0x0c15U, TRUETYPE_SCRIPT_TELUGU },
	{ 0x0c4aU, TRUETYPE_SCRIPT_TELUGU },
	{ 0x0c85U, TRUETYPE_SCRIPT_KANNADA },
	{ 0x0d15U, TRUETYPE_SCRIPT_MALAYALAM },
	{ 0x0d4aU, TRUETYPE_SCRIPT_MALAYALAM },
	{ 0x0d9aU, TRUETYPE_SCRIPT_SINHALA },
	{ 0x0dddU, TRUETYPE_SCRIPT_SINHALA },
	{ 0x0e3fU, TRUETYPE_SCRIPT_THAI },
	{ 0x0e81U, TRUETYPE_SCRIPT_LAO },
	{ 0x0ec8U, TRUETYPE_SCRIPT_LAO },
	{ 0x0f40U, TRUETYPE_SCRIPT_TIBETAN },
	{ 0x10a0U, TRUETYPE_SCRIPT_GEORGIAN },
	{ 0x10d0U, TRUETYPE_SCRIPT_GEORGIAN },
	{ 0x1200U, TRUETYPE_SCRIPT_ETHIOPIC },
	{ 0x1401U, TRUETYPE_SCRIPT_CANADIAN },
	{ 0x1770U, TRUETYPE_SCRIPT_TAGBANWA },
	{ 0x196bU, TRUETYPE_SCRIPT_TAI_LE },
	{ 0x1b61U, TRUETYPE_SCRIPT_BALINESE },
	{ 0x1bd3U, TRUETYPE_SCRIPT_BATAK },
	{ 0x1be4U, TRUETYPE_SCRIPT_BATAK },
	{ 0x1c3bU, TRUETYPE_SCRIPT_LEPCHA },
	{ 0x1c90U, TRUETYPE_SCRIPT_GEORGIAN },
	{ 0x2d00U, TRUETYPE_SCRIPT_GEORGIAN },
	{ 0x2d80U, TRUETYPE_SCRIPT_ETHIOPIC },
	{ 0x4e00U, TRUETYPE_SCRIPT_NONE },
	{ 0xa000U, TRUETYPE_SCRIPT_YI },
	{ 0xa51bU, TRUETYPE_SCRIPT_VAI },
	{ 0xa564U, TRUETYPE_SCRIPT_VAI },
	{ 0xaa04U, TRUETYPE_SCRIPT_CHAM },
	{ 0xaa5cU, TRUETYPE_SCRIPT_CHAM },
	{ 0xaa86U, TRUETYPE_SCRIPT_TAI_VIET },
	{ 0xaa94U, TRUETYPE_SCRIPT_TAI_VIET },
	{ 0xab01U, TRUETYPE_SCRIPT_ETHIOPIC },
	{ 0xac00U, TRUETYPE_SCRIPT_NONE },
	{ 0xfb13U, TRUETYPE_SCRIPT_ARMENIAN },
	{ 0x1065aU, TRUETYPE_SCRIPT_LINEAR_A },
	{ 0x10b69U, TRUETYPE_SCRIPT_PAHLAVI },
	{ 0x13083U, TRUETYPE_SCRIPT_EGYPTIAN },
	{ 0x1342fU, TRUETYPE_SCRIPT_EGYPTIAN },
	{ 0x1d400U, TRUETYPE_SCRIPT_MATH },
	{ 0x1e7e0U, TRUETYPE_SCRIPT_ETHIOPIC }
};

/* The file names by script, in the enum's order. */
static const char *const names_expected[] = {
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
	"keiland-tibetan.ttf",
	"keiland-devanagari.ttf",
	"keiland-bengali.ttf",
	"keiland-armenian.ttf",
	"keiland-georgian.ttf",
	"keiland-ethiopic.ttf",
	"keiland-lao.ttf",
	"keiland-thaana.ttf",
	"keiland-cham.ttf",
	"keiland-batak.ttf",
	"keiland-tai-viet.ttf",
	"keiland-tai-le.ttf",
	"keiland-vai.ttf",
	"keiland-linear-a.ttf",
	"keiland-tagbanwa.ttf",
	"keiland-lepcha.ttf",
	"keiland-pahlavi.ttf",
	"keiland-balinese.ttf",
	"keiland-egyptian.ttf",
	"keiland-tamil.ttf",
	"keiland-telugu.ttf",
	"keiland-gujarati.ttf",
	"keiland-gurmukhi.ttf",
	"keiland-malayalam.ttf",
	"keiland-sinhala.ttf",
	"keiland-oriya.ttf"
};

int
main(void)
{
	enum truetype_script script;
	const char *name;
	size_t index;
	int same;
	int failures;

	/* The ranges looked in before the fallbacks. */
	failures = 0;
	for (index = 0; index < sizeof(of_expected) / sizeof(of_expected[0]); index++) {
		script = truetype_script_of(of_expected[index].code_point);
		if (script != of_expected[index].script) {
			printf("FAIL of U+%04X: %d, not %d\n", (unsigned)of_expected[index].code_point, (int)script, (int)of_expected[index].script);
			failures++;
		}
	}

	/* The table looked in last. */
	for (index = 0; index < sizeof(last_expected) / sizeof(last_expected[0]); index++) {
		script = truetype_script_last(last_expected[index].code_point);
		if (script != last_expected[index].script) {
			printf("FAIL last U+%04X: %d, not %d\n", (unsigned)last_expected[index].code_point, (int)script, (int)last_expected[index].script);
			failures++;
		}
	}

	/* The names, none for no script and past the last. */
	for (index = 0; index <= TRUETYPE_SCRIPTS + 1U; index++) {
		name = truetype_script_font((enum truetype_script)index);
		if (index == 0U || index > TRUETYPE_SCRIPTS) {
			same = name == NULL;
		} else {
			same = name != NULL && strcmp(name, names_expected[index]) == 0;
		}
		if (!same) {
			printf("FAIL name %u: %s\n", (unsigned)index, name != NULL ? name : "(none)");
			failures++;
		}
	}

	/* The verdict. */
	if (failures != 0) {
		printf("FAIL (%d)\n", failures);
		return 1;
	}
	printf("PASS\n");
	return 0;
}
