/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The forms of Arabic letters in the desktop's text: a letter of U+0621 to
 * U+06D3 is drawn by the glyph of its isolated, final, initial or medial
 * presentation form (U+FB50 to U+FDFF and U+FE70 to U+FEFC), chosen by whether
 * the letters around it join it, and lam with the alef right after it by their
 * ligature.  A letter joins the one after it when it has an initial form and
 * the one before it when it has a final one; the tatweel and the joiner join
 * both, and a mark between two letters does not part them.  The layout tables
 * of a font are not read.
 *
 * The forms are the compatibility decompositions of UnicodeData.txt in the
 * Unicode Character Database.
 */

#include <truetype/truetype.h>

/* The characters the joining looks for by name. */
#define ARABIC_ALEF_MADDA	0x0622U
#define ARABIC_TATWEEL		0x0640U
#define ARABIC_LAM		0x0644U
#define ARABIC_FIRST		0x0621U
#define ARABIC_LAST		0x06d3U
#define ARABIC_ZWJ		0x200dU

/* The most marks passed over to find the letter beside another. */
#define ARABIC_MARKS_MAX	16U

/* A letter and its isolated, final and initial forms (0 where it has none); the medial one follows the initial one. */
struct arabic_letter {
	uint16_t letter;
	uint16_t isolated;
	uint16_t final;
	uint16_t initial;
};

/* The letters that have forms, in order. */
static const struct arabic_letter arabic_letters[] = {
	{ 0x0621U, 0xfe80U, 0x0000U, 0x0000U }, { 0x0622U, 0xfe81U, 0xfe82U, 0x0000U },
	{ 0x0623U, 0xfe83U, 0xfe84U, 0x0000U }, { 0x0624U, 0xfe85U, 0xfe86U, 0x0000U },
	{ 0x0625U, 0xfe87U, 0xfe88U, 0x0000U }, { 0x0626U, 0xfe89U, 0xfe8aU, 0xfe8bU },
	{ 0x0627U, 0xfe8dU, 0xfe8eU, 0x0000U }, { 0x0628U, 0xfe8fU, 0xfe90U, 0xfe91U },
	{ 0x0629U, 0xfe93U, 0xfe94U, 0x0000U }, { 0x062aU, 0xfe95U, 0xfe96U, 0xfe97U },
	{ 0x062bU, 0xfe99U, 0xfe9aU, 0xfe9bU }, { 0x062cU, 0xfe9dU, 0xfe9eU, 0xfe9fU },
	{ 0x062dU, 0xfea1U, 0xfea2U, 0xfea3U }, { 0x062eU, 0xfea5U, 0xfea6U, 0xfea7U },
	{ 0x062fU, 0xfea9U, 0xfeaaU, 0x0000U }, { 0x0630U, 0xfeabU, 0xfeacU, 0x0000U },
	{ 0x0631U, 0xfeadU, 0xfeaeU, 0x0000U }, { 0x0632U, 0xfeafU, 0xfeb0U, 0x0000U },
	{ 0x0633U, 0xfeb1U, 0xfeb2U, 0xfeb3U }, { 0x0634U, 0xfeb5U, 0xfeb6U, 0xfeb7U },
	{ 0x0635U, 0xfeb9U, 0xfebaU, 0xfebbU }, { 0x0636U, 0xfebdU, 0xfebeU, 0xfebfU },
	{ 0x0637U, 0xfec1U, 0xfec2U, 0xfec3U }, { 0x0638U, 0xfec5U, 0xfec6U, 0xfec7U },
	{ 0x0639U, 0xfec9U, 0xfecaU, 0xfecbU }, { 0x063aU, 0xfecdU, 0xfeceU, 0xfecfU },
	{ 0x0641U, 0xfed1U, 0xfed2U, 0xfed3U }, { 0x0642U, 0xfed5U, 0xfed6U, 0xfed7U },
	{ 0x0643U, 0xfed9U, 0xfedaU, 0xfedbU }, { 0x0644U, 0xfeddU, 0xfedeU, 0xfedfU },
	{ 0x0645U, 0xfee1U, 0xfee2U, 0xfee3U }, { 0x0646U, 0xfee5U, 0xfee6U, 0xfee7U },
	{ 0x0647U, 0xfee9U, 0xfeeaU, 0xfeebU }, { 0x0648U, 0xfeedU, 0xfeeeU, 0x0000U },
	{ 0x0649U, 0xfeefU, 0xfef0U, 0xfbe8U }, { 0x064aU, 0xfef1U, 0xfef2U, 0xfef3U },
	{ 0x0671U, 0xfb50U, 0xfb51U, 0x0000U }, { 0x0677U, 0xfbddU, 0x0000U, 0x0000U },
	{ 0x0679U, 0xfb66U, 0xfb67U, 0xfb68U }, { 0x067aU, 0xfb5eU, 0xfb5fU, 0xfb60U },
	{ 0x067bU, 0xfb52U, 0xfb53U, 0xfb54U }, { 0x067eU, 0xfb56U, 0xfb57U, 0xfb58U },
	{ 0x067fU, 0xfb62U, 0xfb63U, 0xfb64U }, { 0x0680U, 0xfb5aU, 0xfb5bU, 0xfb5cU },
	{ 0x0683U, 0xfb76U, 0xfb77U, 0xfb78U }, { 0x0684U, 0xfb72U, 0xfb73U, 0xfb74U },
	{ 0x0686U, 0xfb7aU, 0xfb7bU, 0xfb7cU }, { 0x0687U, 0xfb7eU, 0xfb7fU, 0xfb80U },
	{ 0x0688U, 0xfb88U, 0xfb89U, 0x0000U }, { 0x068cU, 0xfb84U, 0xfb85U, 0x0000U },
	{ 0x068dU, 0xfb82U, 0xfb83U, 0x0000U }, { 0x068eU, 0xfb86U, 0xfb87U, 0x0000U },
	{ 0x0691U, 0xfb8cU, 0xfb8dU, 0x0000U }, { 0x0698U, 0xfb8aU, 0xfb8bU, 0x0000U },
	{ 0x06a4U, 0xfb6aU, 0xfb6bU, 0xfb6cU }, { 0x06a6U, 0xfb6eU, 0xfb6fU, 0xfb70U },
	{ 0x06a9U, 0xfb8eU, 0xfb8fU, 0xfb90U }, { 0x06adU, 0xfbd3U, 0xfbd4U, 0xfbd5U },
	{ 0x06afU, 0xfb92U, 0xfb93U, 0xfb94U }, { 0x06b1U, 0xfb9aU, 0xfb9bU, 0xfb9cU },
	{ 0x06b3U, 0xfb96U, 0xfb97U, 0xfb98U }, { 0x06baU, 0xfb9eU, 0xfb9fU, 0x0000U },
	{ 0x06bbU, 0xfba0U, 0xfba1U, 0xfba2U }, { 0x06beU, 0xfbaaU, 0xfbabU, 0xfbacU },
	{ 0x06c0U, 0xfba4U, 0xfba5U, 0x0000U }, { 0x06c1U, 0xfba6U, 0xfba7U, 0xfba8U },
	{ 0x06c5U, 0xfbe0U, 0xfbe1U, 0x0000U }, { 0x06c6U, 0xfbd9U, 0xfbdaU, 0x0000U },
	{ 0x06c7U, 0xfbd7U, 0xfbd8U, 0x0000U }, { 0x06c8U, 0xfbdbU, 0xfbdcU, 0x0000U },
	{ 0x06c9U, 0xfbe2U, 0xfbe3U, 0x0000U }, { 0x06cbU, 0xfbdeU, 0xfbdfU, 0x0000U },
	{ 0x06ccU, 0xfbfcU, 0xfbfdU, 0xfbfeU }, { 0x06d0U, 0xfbe4U, 0xfbe5U, 0xfbe6U },
	{ 0x06d2U, 0xfbaeU, 0xfbafU, 0x0000U }, { 0x06d3U, 0xfbb0U, 0xfbb1U, 0x0000U }
};

static const struct arabic_letter *arabic_find(uint32_t code_point);
static int arabic_mark(uint32_t code_point);
static int arabic_joins_next(uint32_t code_point);
static int arabic_joins_previous(uint32_t code_point);
static uint32_t arabic_before(const unsigned char *bytes, size_t start);
static uint32_t arabic_after(const unsigned char *bytes, size_t length, size_t end);
static uint32_t arabic_read(const unsigned char *bytes, size_t length, size_t offset, size_t *size);

/*
 * Gives the code point that draws the character code_point of a UTF-8 text,
 * which stands from start to *end: the form its neighbours in the text give an
 * Arabic letter, or the character itself.  A lam with the alef right after it
 * is one form, and *end moves past the alef.
 */
uint32_t
truetype_arabic_form(
	const char *text,
	size_t length,
	size_t start,
	size_t *end,
	uint32_t code_point)
{
	const struct arabic_letter *letter;
	const unsigned char *bytes;
	uint32_t neighbor;
	uint32_t form;
	size_t size;
	int before;
	int after;

	/* Most characters are no letter with forms. */
	letter = arabic_find(code_point);
	if (letter == NULL)
		return code_point;

	/* Whether the letter before it joins it. */
	bytes = (const unsigned char *)text;
	before = 0;
	if (letter->final != 0U) {
		neighbor = arabic_before(bytes, start);
		before = arabic_joins_next(neighbor);
	}

	/* A lam and the alef right after it: four pairs of forms, one for each alef (madda, hamza above, hamza below, plain). */
	neighbor = arabic_read(bytes, length, *end, &size);
	if (code_point == ARABIC_LAM) {
		form = 0U;
		if (neighbor == ARABIC_ALEF_MADDA)
			form = 0xfef5U;
		else if (neighbor == 0x0623U)
			form = 0xfef7U;
		else if (neighbor == 0x0625U)
			form = 0xfef9U;
		else if (neighbor == 0x0627U)
			form = 0xfefbU;
		if (form != 0U) {
			*end += size;
			return form + (uint32_t)before;
		}
	}

	/* Whether it joins the letter after it. */
	after = 0;
	if (letter->initial != 0U) {
		neighbor = arabic_after(bytes, length, *end);
		after = arabic_joins_previous(neighbor);
	}

	/* The form of the two answers. */
	if (after)
		return letter->initial + (uint32_t)before;
	if (before)
		return letter->final;
	return letter->isolated;
}

/* Finds a letter in the table (NULL for any other character). */
static const struct arabic_letter *
arabic_find(
	uint32_t code_point)
{
	size_t low;
	size_t high;
	size_t middle;

	/* Only these may be in it. */
	if (code_point < ARABIC_FIRST || code_point > ARABIC_LAST)
		return NULL;

	/* The letters are in order, so each look halves what is left of them. */
	low = 0;
	high = sizeof(arabic_letters) / sizeof(arabic_letters[0]);
	while (low < high) {
		middle = low + (high - low) / 2U;
		if (arabic_letters[middle].letter == code_point)
			return &arabic_letters[middle];
		if (arabic_letters[middle].letter < code_point)
			low = middle + 1U;
		else
			high = middle;
	}

	/* It has no forms. */
	return NULL;
}

/* Tells whether a character is a mark that stands on a letter, which the joining passes over. */
static int
arabic_mark(
	uint32_t code_point)
{
	/* The signs over names and the vowel marks. */
	if (code_point >= 0x0610U && code_point <= 0x061aU)
		return 1;
	if (code_point >= 0x064bU && code_point <= 0x065fU)
		return 1;
	if (code_point == 0x0670U)
		return 1;

	/* The marks of the Quran, but the sign of a verse's end and the small letters that stand alone. */
	if (code_point < 0x06d6U || code_point > 0x06edU)
		return 0;
	if (code_point == 0x06ddU || code_point == 0x06deU || code_point == 0x06e5U || code_point == 0x06e6U || code_point == 0x06e9U)
		return 0;
	return 1;
}

/* Tells whether a character joins the letter after it. */
static int
arabic_joins_next(
	uint32_t code_point)
{
	const struct arabic_letter *letter;

	/* The tatweel and the joiner do, and a letter with an initial form. */
	if (code_point == ARABIC_TATWEEL || code_point == ARABIC_ZWJ)
		return 1;
	letter = arabic_find(code_point);
	if (letter == NULL || letter->initial == 0U)
		return 0;
	return 1;
}

/* Tells whether a character joins the letter before it. */
static int
arabic_joins_previous(
	uint32_t code_point)
{
	const struct arabic_letter *letter;

	/* The tatweel and the joiner do, and a letter with a final form. */
	if (code_point == ARABIC_TATWEEL || code_point == ARABIC_ZWJ)
		return 1;
	letter = arabic_find(code_point);
	if (letter == NULL || letter->final == 0U)
		return 0;
	return 1;
}

/* Finds the character before start that is no mark (0 at the text's start, or after too many marks). */
static uint32_t
arabic_before(
	const unsigned char *bytes,
	size_t start)
{
	uint32_t code_point;
	size_t size;
	size_t at;
	unsigned marks;
	int mark;

	/* Back over the marks, each character from its first byte. */
	at = start;
	for (marks = 0; marks <= ARABIC_MARKS_MAX && at > 0U; marks++) {
		at--;
		while (at > 0U && (bytes[at] & 0xc0U) == 0x80U)
			at--;
		code_point = arabic_read(bytes, start, at, &size);
		mark = arabic_mark(code_point);
		if (!mark)
			return code_point;
	}

	/* None. */
	return 0U;
}

/* Finds the character from end on that is no mark (0 at the text's end, or after too many marks). */
static uint32_t
arabic_after(
	const unsigned char *bytes,
	size_t length,
	size_t end)
{
	uint32_t code_point;
	size_t size;
	size_t at;
	unsigned marks;
	int mark;

	/* On over the marks. */
	at = end;
	for (marks = 0; marks <= ARABIC_MARKS_MAX && at < length; marks++) {
		code_point = arabic_read(bytes, length, at, &size);
		mark = arabic_mark(code_point);
		if (!mark)
			return code_point;
		at += size;
	}

	/* None. */
	return 0U;
}

/*
 * Reads the character at offset and its size in bytes.  The letters and marks
 * of Arabic are two bytes long and the joiner three: any other character is 0,
 * and one byte long, which is enough to know that it does not join.
 */
static uint32_t
arabic_read(
	const unsigned char *bytes,
	size_t length,
	size_t offset,
	size_t *size)
{
	/* A character of two bytes. */
	*size = 1U;
	if (offset >= length)
		return 0U;
	if (bytes[offset] >= 0xc2U && bytes[offset] < 0xe0U) {
		if (length - offset < 2U || (bytes[offset + 1U] & 0xc0U) != 0x80U)
			return 0U;
		*size = 2U;
		return ((uint32_t)(bytes[offset] & 0x1fU) << 6) | (bytes[offset + 1U] & 0x3fU);
	}

	/* The joiner. */
	if (length - offset >= 3U && bytes[offset] == 0xe2U && bytes[offset + 1U] == 0x80U && bytes[offset + 2U] == 0x8dU) {
		*size = 3U;
		return ARABIC_ZWJ;
	}

	/* Any other. */
	return 0U;
}
