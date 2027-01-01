/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The order in which Devanagari and Bengali draw vowel signs, and the signs of
 * the two that stay with the character before them on a line.
 *
 * Some vowel signs are written after their consonant in a text and drawn
 * before it, and two Bengali ones are drawn on both sides of it.  This file
 * gives, for the characters at one place of a text, the code points in the
 * order they are drawn: the part before the consonant, the consonant (and
 * its nukta), then the part after.  The sign goes before the consonant right
 * before it, not before the head of a conjunct: no conjunct form is made, so
 * a virama shows and the sign stands after it (the reordering of the
 * OpenType specifications for Devanagari and Bengali where a halant stays
 * visible).  No reph, half form or other substitution is made.
 *
 * The characters are those of the Unicode Character Database:
 * IndicPositionalCategory.txt (the signs drawn to the left and on both
 * sides), IndicSyllabicCategory.txt (the consonants and the nuktas) and
 * UnicodeData.txt (the canonical decompositions of the two signs on both
 * sides).  The signs of other scripts are left alone.
 *
 * Thai and Lao write a tone mark after the vowel mark it stands over.  A font
 * draws both at one height and leaves the stacking to its layout tables; this
 * file says which tone marks have to be raised, from the text alone.
 */

#include <truetype/truetype.h>

#include <stddef.h>

/* The first and last consonants of the two scripts: a code point outside them starts no syllable here. */
#define INDIC_FIRST	0x0915U
#define INDIC_LAST	0x09f1U

/* The bits of a code point that name its block, of 128 code points, one for each script. */
#define INDIC_BLOCK	0xff80U

/* Where each script has its nukta in its block. */
#define INDIC_NUKTA	0x3cU

/* A range of code points. */
struct indic_range {
	uint32_t first;
	uint32_t last;
};

/* The consonants of the two scripts, sorted. */
static const struct indic_range indic_consonants[] = {
	{ 0x0915U, 0x0939U },
	{ 0x0958U, 0x095fU },
	{ 0x0978U, 0x097fU },
	{ 0x0995U, 0x09a8U },
	{ 0x09aaU, 0x09b0U },
	{ 0x09b2U, 0x09b2U },
	{ 0x09b6U, 0x09b9U },
	{ 0x09dcU, 0x09ddU },
	{ 0x09dfU, 0x09dfU },
	{ 0x09f0U, 0x09f1U }
};

/* The signs of the two scripts drawn with the character before them (general category M), sorted. */
static const struct indic_range indic_signs[] = {
	{ 0x0900U, 0x0903U },
	{ 0x093aU, 0x093cU },
	{ 0x093eU, 0x094fU },
	{ 0x0951U, 0x0957U },
	{ 0x0962U, 0x0963U },
	{ 0x0981U, 0x0983U },
	{ 0x09bcU, 0x09bcU },
	{ 0x09beU, 0x09c4U },
	{ 0x09c7U, 0x09c8U },
	{ 0x09cbU, 0x09cdU },
	{ 0x09d7U, 0x09d7U },
	{ 0x09e2U, 0x09e3U },
	{ 0x09feU, 0x09feU }
};

static int indic_above(uint32_t code_point);
static int indic_sign(uint32_t code_point);
static int indic_consonant(uint32_t code_point);
static int indic_vowel(uint32_t code_point, uint32_t *before, uint32_t *after);

/*
 * Orders the characters at a place of a text for drawing, when a vowel sign
 * there is drawn before its consonant: code_points are the count characters
 * from that place (no more than TRUETYPE_INDIC_READ are looked at).  Writes
 * the code points to draw to order, which holds TRUETYPE_INDIC_GLYPHS, and
 * how many of the characters they stand for to *covered, and returns their
 * count.  Returns 0, with nothing written, when no reordering starts there.
 */
unsigned
truetype_indic_order(
	const uint32_t *code_points,
	unsigned count,
	uint32_t *order,
	unsigned *covered)
{
	uint32_t block;
	uint32_t before;
	uint32_t after;
	unsigned at;
	unsigned length;
	int consonant;
	int nukta;
	int found;

	/* Most text is of no script this reorders. */
	if (count < 2U)
		return 0U;
	if (code_points[0] < INDIC_FIRST)
		return 0U;
	if (code_points[0] > INDIC_LAST)
		return 0U;

	/* A consonant is what a sign is drawn around. */
	consonant = indic_consonant(code_points[0]);
	if (!consonant)
		return 0U;
	block = code_points[0] & INDIC_BLOCK;

	/* The consonant's nukta, when it has one, moves with it. */
	at = 1U;
	nukta = 0;
	if (code_points[1] == (block | INDIC_NUKTA)) {
		nukta = 1;
		at = 2U;
	}

	/* Then a sign drawn before it, of the same script. */
	if (at >= count)
		return 0U;
	if ((code_points[at] & INDIC_BLOCK) != block)
		return 0U;
	found = indic_vowel(code_points[at], &before, &after);
	if (!found)
		return 0U;

	/* The part before, the consonant and its nukta, then the part after. */
	length = 0U;
	order[length] = before;
	length++;
	order[length] = code_points[0];
	length++;
	if (nukta) {
		order[length] = code_points[1];
		length++;
	}
	if (after != 0U) {
		order[length] = after;
		length++;
	}
	*covered = at + 1U;

	/* Succeeded: the syllable is in the order it is drawn. */
	return length;
}

/*
 * Finds where the signs of the two scripts that start at offset of a UTF-8
 * text of length bytes end (offset when none does), passing over no more than
 * TRUETYPE_INDIC_SIGNS.  A line is not broken before them: they are drawn
 * with the character before.
 */
size_t
truetype_indic_signs(
	const char *text,
	size_t length,
	size_t offset)
{
	const unsigned char *bytes;
	uint32_t code_point;
	unsigned count;
	int sign;

	/* Every sign of the two scripts is three bytes: E0, A4 to A7, and a continuation byte. */
	bytes = (const unsigned char *)text;
	for (count = 0; count < TRUETYPE_INDIC_SIGNS; count++) {
		if (offset >= length || length - offset < 3U)
			break;
		if (bytes[offset] != 0xe0U)
			break;
		if (bytes[offset + 1U] < 0xa4U || bytes[offset + 1U] > 0xa7U)
			break;
		if ((bytes[offset + 2U] & 0xc0U) != 0x80U)
			break;
		code_point = (uint32_t)(bytes[offset + 1U] & 0x3fU) << 6;
		code_point |= bytes[offset + 2U] & 0x3fU;
		sign = indic_sign(code_point);
		if (!sign)
			break;
		offset += 3U;
	}
	return offset;
}

/*
 * Tells whether a tone mark of Thai or Lao is drawn raised over another mark:
 * the code points before and after it in its text decide (0 at an end of the
 * text).  The vowel written after the tone and drawn with a ring over the
 * consonant (U+0E33, U+0EB3) puts its ring under the tone.
 */
int
truetype_tone_raised(
	uint32_t before,
	uint32_t mark,
	uint32_t after)
{
	int above;

	/* The tone marks and the cancellation marks of the two scripts, which have one layout 0x80 apart. */
	if (mark < 0x0e48U || mark > 0x0eccU)
		return 0;
	if ((mark & 0x7fU) < 0x48U || (mark & 0x7fU) > 0x4cU)
		return 0;

	/* Over a mark above the consonant, or over the ring of the vowel after it. */
	above = indic_above(before);
	if (above)
		return 1;
	if (after == 0x0e33U || after == 0x0eb3U)
		return 1;

	/* The mark stands over the consonant alone. */
	return 0;
}

/* Gives the vowel mark a raised tone mark has to clear: the tallest of its script. */
uint32_t
truetype_tone_vowel(
	uint32_t mark)
{
	/* The long i of Thai, or of Lao. */
	if (mark < 0x0e80U)
		return 0x0e35U;
	return 0x0eb5U;
}

/* Reports whether a code point is a mark Thai or Lao draws above its consonant, under a tone mark. */
static int
indic_above(
	uint32_t code_point)
{
	/* Mai han-akat and the vowels i to uee, and their Lao fellows. */
	if (code_point == 0x0e31U || code_point == 0x0eb1U)
		return 1;
	if (code_point >= 0x0e34U && code_point <= 0x0e37U)
		return 1;
	if (code_point >= 0x0eb4U && code_point <= 0x0eb7U)
		return 1;

	/* The short o sign of Lao, maitaikhu, and the two rings. */
	if (code_point == 0x0ebbU || code_point == 0x0e47U)
		return 1;
	if (code_point == 0x0e4dU || code_point == 0x0ecdU)
		return 1;

	/* No mark above. */
	return 0;
}

/* Reports whether a code point is a sign of the two scripts that stays with the character before it. */
static int
indic_sign(
	uint32_t code_point)
{
	size_t index;

	/* The ranges are few, so they are looked through one by one. */
	for (index = 0; index < sizeof(indic_signs) / sizeof(indic_signs[0]); index++) {
		if (code_point < indic_signs[index].first)
			break;
		if (code_point <= indic_signs[index].last)
			return 1;
	}

	/* No sign. */
	return 0;
}

/* Reports whether a code point is a consonant of the two scripts. */
static int
indic_consonant(
	uint32_t code_point)
{
	size_t index;

	/* The ranges are few, so they are looked through one by one. */
	for (index = 0; index < sizeof(indic_consonants) / sizeof(indic_consonants[0]); index++) {
		if (code_point < indic_consonants[index].first)
			break;
		if (code_point <= indic_consonants[index].last)
			return 1;
	}

	/* No consonant. */
	return 0;
}

/*
 * Reports whether a code point is a vowel sign drawn before its consonant,
 * and writes the part drawn before it to *before and the part drawn after it
 * to *after (0 for none).
 */
static int
indic_vowel(
	uint32_t code_point,
	uint32_t *before,
	uint32_t *after)
{
	/* The signs on one side are drawn as they are; the two on both sides are written as their two parts. */
	*after = 0U;
	switch (code_point) {
	case 0x093fU:
	case 0x094eU:
	case 0x09bfU:
	case 0x09c7U:
	case 0x09c8U:
		*before = code_point;
		return 1;
	case 0x09cbU:
		*before = 0x09c7U;
		*after = 0x09beU;
		return 1;
	case 0x09ccU:
		*before = 0x09c7U;
		*after = 0x09d7U;
		return 1;
	default:
		break;
	}

	/* No sign drawn before. */
	return 0;
}
