/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The forms of Arabic letters: a letter of U+0621 to U+06D3 is drawn by the
 * glyph of its isolated, final, initial or medial presentation form (U+FB50 to
 * U+FDFF and U+FE70 to U+FEFC), chosen by whether the letters around it join
 * it, and lam followed by an alef by their ligature.  The forms are those of
 * the Unicode Character Database's compatibility decompositions
 * (arabic-table.c): a letter joins the one after it when it has an initial
 * form, and the one before it when it has a final one; the tatweel and ZWJ
 * join both, and a mark between two letters does not part them.  No GSUB of a
 * font is read.
 */

#include "text/text.h"

/* The most marks passed over to find the letter beside another. */
#define ARABIC_MARKS_MAX	16U

/* The characters the joining looks for by name. */
#define ARABIC_TATWEEL		0x0640U
#define ARABIC_LAM		0x0644U
#define ARABIC_ZWJ		0x200dU

static const struct text_arabic_letter *arabic_letter(uint32_t code_point);
static int arabic_mark(uint32_t code_point);
static int arabic_joins_next(uint32_t code_point);
static int arabic_joins_previous(uint32_t code_point);
static uint32_t arabic_before(const uint16_t *text, size_t offset);
static uint32_t arabic_after(const uint16_t *text, size_t length, size_t offset);

/*
 * Finds the form that draws the letter at offset of a text of length units:
 * the letters before it and after it are looked at, to the text's ends.  When
 * ligate is set, a lam followed by an alef before end is one form for the two.
 * Sets *form to the presentation form and *units to the units it draws, and
 * reports 1; reports 0 for a character that is not a letter with forms.
 */
int
text_arabic_form(
	const uint16_t *text,
	size_t length,
	size_t offset,
	size_t end,
	int ligate,
	uint32_t *form,
	size_t *units)
{
	const struct text_arabic_letter *letter;
	uint32_t chosen;
	uint32_t neighbor;
	unsigned index;
	int before;
	int after;

	/* A letter that has forms. */
	letter = arabic_letter(text[offset]);
	if (letter == NULL)
		return 0;

	/* Whether the letter before it joins it. */
	neighbor = arabic_before(text, offset);
	before = 0;
	if (letter->final != 0U && arabic_joins_next(neighbor))
		before = 1;

	/* Lam and the alef right after it are one ligature. */
	if (ligate && letter->letter == ARABIC_LAM && offset + 1U < end) {
		for (index = 0; index < TEXT_ARABIC_LAM_ALEFS; index++) {
			if (text[offset + 1U] != text_arabic_lam_alefs[index].alef)
				continue;
			*form = text_arabic_lam_alefs[index].isolated;
			if (before)
				*form = text_arabic_lam_alefs[index].final;
			*units = 2U;

			/* Succeeded: the ligature draws the two. */
			return 1;
		}
	}

	/* Whether it joins the letter after it. */
	neighbor = arabic_after(text, length, offset + 1U);
	after = 0;
	if (letter->initial != 0U && arabic_joins_previous(neighbor))
		after = 1;

	/* The form of the two answers. */
	if (before && after)
		chosen = letter->medial;
	else if (before)
		chosen = letter->final;
	else if (after)
		chosen = letter->initial;
	else
		chosen = letter->isolated;
	if (chosen == 0U)
		return 0;

	/* Succeeded: the form draws the one letter. */
	*form = chosen;
	*units = 1U;
	return 1;
}

/* Finds a letter in the table of forms (NULL for any other character). */
static const struct text_arabic_letter *
arabic_letter(
	uint32_t code_point)
{
	size_t low;
	size_t high;
	size_t middle;

	/* The table is in order of its letters. */
	low = 0;
	high = text_arabic_letter_count;
	while (low < high) {
		middle = low + (high - low) / 2U;
		if (text_arabic_letters[middle].letter == code_point)
			return &text_arabic_letters[middle];
		if (text_arabic_letters[middle].letter < code_point)
			low = middle + 1U;
		else
			high = middle;
	}
	return NULL;
}

/* Reports whether a character is a mark that stands on a letter, which the joining passes over. */
static int
arabic_mark(
	uint32_t code_point)
{
	if (code_point >= 0x0610U && code_point <= 0x061aU)
		return 1;
	if (code_point >= 0x064bU && code_point <= 0x065fU)
		return 1;
	if (code_point == 0x0670U)
		return 1;
	if (code_point >= 0x06d6U && code_point <= 0x06dcU)
		return 1;
	if (code_point >= 0x06dfU && code_point <= 0x06e4U)
		return 1;
	if (code_point == 0x06e7U || code_point == 0x06e8U)
		return 1;
	if (code_point >= 0x06eaU && code_point <= 0x06edU)
		return 1;
	return 0;
}

/* Reports whether a character joins the letter after it. */
static int
arabic_joins_next(
	uint32_t code_point)
{
	const struct text_arabic_letter *letter;

	/* The tatweel and ZWJ join on both sides; a letter does when it has an initial form. */
	if (code_point == ARABIC_TATWEEL || code_point == ARABIC_ZWJ)
		return 1;
	letter = arabic_letter(code_point);
	if (letter == NULL)
		return 0;
	if (letter->initial == 0U)
		return 0;
	return 1;
}

/* Reports whether a character joins the letter before it. */
static int
arabic_joins_previous(
	uint32_t code_point)
{
	const struct text_arabic_letter *letter;

	/* The tatweel and ZWJ join on both sides; a letter does when it has a final form. */
	if (code_point == ARABIC_TATWEEL || code_point == ARABIC_ZWJ)
		return 1;
	letter = arabic_letter(code_point);
	if (letter == NULL)
		return 0;
	if (letter->final == 0U)
		return 0;
	return 1;
}

/* Finds the character before offset that is not a mark (0 at the text's start or after too many marks). */
static uint32_t
arabic_before(
	const uint16_t *text,
	size_t offset)
{
	size_t at;
	unsigned marks;

	/* Back over the marks. */
	at = offset;
	for (marks = 0; marks <= ARABIC_MARKS_MAX && at > 0U; marks++) {
		at--;
		if (!arabic_mark(text[at]))
			return text[at];
	}
	return 0U;
}

/* Finds the character from offset on that is not a mark (0 at the text's end or after too many marks). */
static uint32_t
arabic_after(
	const uint16_t *text,
	size_t length,
	size_t offset)
{
	size_t at;
	unsigned marks;

	/* On over the marks. */
	at = offset;
	for (marks = 0; marks <= ARABIC_MARKS_MAX && at < length; marks++) {
		if (!arabic_mark(text[at]))
			return text[at];
		at++;
	}
	return 0U;
}
