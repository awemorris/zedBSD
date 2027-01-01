/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The order in which the scripts of India and Sri Lanka draw vowel signs, and
 * the signs of these scripts that stay with the character before them on a
 * line: Devanagari, Bengali, Gurmukhi, Gujarati, Oriya, Tamil, Telugu (which
 * draws none of its vowel signs first), Malayalam and Sinhala.
 *
 * Some vowel signs are written after their consonant in a text and drawn
 * before it, and some are drawn on both sides of it.  This file gives, for
 * the characters at one place of a text, the code points in the order they
 * are drawn: the part before the consonant, the consonant (and its nukta),
 * then the part after.  The sign goes before the consonant right before it,
 * not before the head of a conjunct: no conjunct form is made, so a virama
 * shows and the sign stands after it (the reordering of the OpenType
 * specifications for these scripts where a halant stays visible).  No reph,
 * half form or other substitution is made.
 *
 * The characters are those of the Unicode Character Database:
 * IndicPositionalCategory.txt (the signs drawn to the left and on both
 * sides), IndicSyllabicCategory.txt (the consonants and the nuktas) and
 * UnicodeData.txt (the canonical decompositions of the signs on both sides).
 * The signs of other scripts are left alone.
 *
 * Thai and Lao write a tone mark after the vowel mark it stands over.  A font
 * draws both at one height and leaves the stacking to its layout tables; this
 * file says which tone marks have to be raised, from the text alone.
 */

#include <truetype/truetype.h>

#include <stddef.h>

/* The bits of a code point that name its block, of 128 code points, one for each script. */
#define INDIC_BLOCK	0xff80U

/* A range of code points. */
struct indic_range {
	uint32_t first;
	uint32_t last;
};

/*
 * A vowel sign drawn before its consonant: the sign, the part drawn before
 * the consonant, and the one or two drawn after it (0 for none).
 */
struct indic_vowel {
	uint32_t sign;
	uint32_t before;
	uint32_t after;
	uint32_t last;
};

/* The consonants of the scripts, sorted. */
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
	{ 0x09f0U, 0x09f1U },
	{ 0x0a15U, 0x0a28U },
	{ 0x0a2aU, 0x0a30U },
	{ 0x0a32U, 0x0a33U },
	{ 0x0a35U, 0x0a36U },
	{ 0x0a38U, 0x0a39U },
	{ 0x0a59U, 0x0a5cU },
	{ 0x0a5eU, 0x0a5eU },
	{ 0x0a95U, 0x0aa8U },
	{ 0x0aaaU, 0x0ab0U },
	{ 0x0ab2U, 0x0ab3U },
	{ 0x0ab5U, 0x0ab9U },
	{ 0x0af9U, 0x0af9U },
	{ 0x0b15U, 0x0b28U },
	{ 0x0b2aU, 0x0b30U },
	{ 0x0b32U, 0x0b33U },
	{ 0x0b35U, 0x0b39U },
	{ 0x0b5cU, 0x0b5dU },
	{ 0x0b5fU, 0x0b5fU },
	{ 0x0b71U, 0x0b71U },
	{ 0x0b95U, 0x0b95U },
	{ 0x0b99U, 0x0b9aU },
	{ 0x0b9cU, 0x0b9cU },
	{ 0x0b9eU, 0x0b9fU },
	{ 0x0ba3U, 0x0ba4U },
	{ 0x0ba8U, 0x0baaU },
	{ 0x0baeU, 0x0bb9U },
	{ 0x0c15U, 0x0c28U },
	{ 0x0c2aU, 0x0c39U },
	{ 0x0c58U, 0x0c5aU },
	{ 0x0d15U, 0x0d3aU },
	{ 0x0d9aU, 0x0db1U },
	{ 0x0db3U, 0x0dbbU },
	{ 0x0dbdU, 0x0dbdU },
	{ 0x0dc0U, 0x0dc6U }
};

/* The signs of the scripts drawn with the character before them (general category M), sorted. */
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
	{ 0x09feU, 0x09feU },
	{ 0x0a01U, 0x0a03U },
	{ 0x0a3cU, 0x0a3cU },
	{ 0x0a3eU, 0x0a42U },
	{ 0x0a47U, 0x0a48U },
	{ 0x0a4bU, 0x0a4dU },
	{ 0x0a51U, 0x0a51U },
	{ 0x0a70U, 0x0a71U },
	{ 0x0a75U, 0x0a75U },
	{ 0x0a81U, 0x0a83U },
	{ 0x0abcU, 0x0abcU },
	{ 0x0abeU, 0x0ac5U },
	{ 0x0ac7U, 0x0ac9U },
	{ 0x0acbU, 0x0acdU },
	{ 0x0ae2U, 0x0ae3U },
	{ 0x0afaU, 0x0affU },
	{ 0x0b01U, 0x0b03U },
	{ 0x0b3cU, 0x0b3cU },
	{ 0x0b3eU, 0x0b44U },
	{ 0x0b47U, 0x0b48U },
	{ 0x0b4bU, 0x0b4dU },
	{ 0x0b55U, 0x0b57U },
	{ 0x0b62U, 0x0b63U },
	{ 0x0b82U, 0x0b82U },
	{ 0x0bbeU, 0x0bc2U },
	{ 0x0bc6U, 0x0bc8U },
	{ 0x0bcaU, 0x0bcdU },
	{ 0x0bd7U, 0x0bd7U },
	{ 0x0c00U, 0x0c04U },
	{ 0x0c3cU, 0x0c3cU },
	{ 0x0c3eU, 0x0c44U },
	{ 0x0c46U, 0x0c48U },
	{ 0x0c4aU, 0x0c4dU },
	{ 0x0c55U, 0x0c56U },
	{ 0x0c62U, 0x0c63U },
	{ 0x0d00U, 0x0d03U },
	{ 0x0d3bU, 0x0d3cU },
	{ 0x0d3eU, 0x0d44U },
	{ 0x0d46U, 0x0d48U },
	{ 0x0d4aU, 0x0d4dU },
	{ 0x0d57U, 0x0d57U },
	{ 0x0d62U, 0x0d63U },
	{ 0x0d81U, 0x0d83U },
	{ 0x0dcaU, 0x0dcaU },
	{ 0x0dcfU, 0x0dd4U },
	{ 0x0dd6U, 0x0dd6U },
	{ 0x0dd8U, 0x0ddfU },
	{ 0x0df2U, 0x0df3U }
};

/*
 * The vowel signs drawn before their consonant, sorted.  One on both sides is
 * written as its parts: the sign before, then what stands after.
 */
static const struct indic_vowel indic_vowels[] = {
	{ 0x093fU, 0x093fU, 0x0000U, 0x0000U },
	{ 0x094eU, 0x094eU, 0x0000U, 0x0000U },
	{ 0x09bfU, 0x09bfU, 0x0000U, 0x0000U },
	{ 0x09c7U, 0x09c7U, 0x0000U, 0x0000U },
	{ 0x09c8U, 0x09c8U, 0x0000U, 0x0000U },
	{ 0x09cbU, 0x09c7U, 0x09beU, 0x0000U },
	{ 0x09ccU, 0x09c7U, 0x09d7U, 0x0000U },
	{ 0x0a3fU, 0x0a3fU, 0x0000U, 0x0000U },
	{ 0x0abfU, 0x0abfU, 0x0000U, 0x0000U },
	{ 0x0b47U, 0x0b47U, 0x0000U, 0x0000U },
	{ 0x0b48U, 0x0b47U, 0x0b56U, 0x0000U },
	{ 0x0b4bU, 0x0b47U, 0x0b3eU, 0x0000U },
	{ 0x0b4cU, 0x0b47U, 0x0b57U, 0x0000U },
	{ 0x0bc6U, 0x0bc6U, 0x0000U, 0x0000U },
	{ 0x0bc7U, 0x0bc7U, 0x0000U, 0x0000U },
	{ 0x0bc8U, 0x0bc8U, 0x0000U, 0x0000U },
	{ 0x0bcaU, 0x0bc6U, 0x0bbeU, 0x0000U },
	{ 0x0bcbU, 0x0bc7U, 0x0bbeU, 0x0000U },
	{ 0x0bccU, 0x0bc6U, 0x0bd7U, 0x0000U },
	{ 0x0d46U, 0x0d46U, 0x0000U, 0x0000U },
	{ 0x0d47U, 0x0d47U, 0x0000U, 0x0000U },
	{ 0x0d48U, 0x0d48U, 0x0000U, 0x0000U },
	{ 0x0d4aU, 0x0d46U, 0x0d3eU, 0x0000U },
	{ 0x0d4bU, 0x0d47U, 0x0d3eU, 0x0000U },
	{ 0x0d4cU, 0x0d46U, 0x0d57U, 0x0000U },
	{ 0x0dd9U, 0x0dd9U, 0x0000U, 0x0000U },
	{ 0x0ddaU, 0x0dd9U, 0x0dcaU, 0x0000U },
	{ 0x0ddbU, 0x0ddbU, 0x0000U, 0x0000U },
	{ 0x0ddcU, 0x0dd9U, 0x0dcfU, 0x0000U },
	{ 0x0dddU, 0x0dd9U, 0x0dcfU, 0x0dcaU },
	{ 0x0ddeU, 0x0dd9U, 0x0ddfU, 0x0000U }
};

static int indic_above(uint32_t code_point);
static int indic_sign(uint32_t code_point);
static int indic_consonant(uint32_t code_point);
static int indic_nukta(uint32_t code_point);
static const struct indic_vowel *indic_vowel(uint32_t code_point);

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
	const struct indic_vowel *vowel;
	uint32_t block;
	unsigned at;
	unsigned length;
	int consonant;
	int nukta;

	/* Most text is of no script this reorders. */
	if (count < 2U)
		return 0U;
	if (code_points[0] < TRUETYPE_INDIC_FIRST)
		return 0U;
	if (code_points[0] > TRUETYPE_INDIC_LAST)
		return 0U;

	/* A consonant is what a sign is drawn around. */
	consonant = indic_consonant(code_points[0]);
	if (!consonant)
		return 0U;
	block = code_points[0] & INDIC_BLOCK;

	/* The consonant's nukta, when it has one, moves with it. */
	at = 1U;
	nukta = 0;
	if ((code_points[1] & INDIC_BLOCK) == block)
		nukta = indic_nukta(code_points[1]);
	if (nukta)
		at = 2U;

	/* Then a sign drawn before it, of the same script. */
	if (at >= count)
		return 0U;
	if ((code_points[at] & INDIC_BLOCK) != block)
		return 0U;
	vowel = indic_vowel(code_points[at]);
	if (vowel == NULL)
		return 0U;

	/* The part before, and the consonant with its nukta. */
	length = 0U;
	order[length] = vowel->before;
	length++;
	order[length] = code_points[0];
	length++;
	if (nukta) {
		order[length] = code_points[1];
		length++;
	}

	/* Then the parts after; a sign with two of them is of a script without a nukta, so the order holds four at most. */
	if (vowel->after != 0U) {
		order[length] = vowel->after;
		length++;
	}
	if (vowel->last != 0U) {
		order[length] = vowel->last;
		length++;
	}
	*covered = at + 1U;

	/* Succeeded: the syllable is in the order it is drawn. */
	return length;
}

/*
 * Counts how many more glyphs than one a code point can add to a text drawn
 * in the order truetype_indic_order gives: one or two for a vowel sign drawn
 * on both sides of its consonant, 0 for any other character.
 */
unsigned
truetype_indic_extra(
	uint32_t code_point)
{
	const struct indic_vowel *vowel;

	/* Most text has no such sign. */
	if (code_point < TRUETYPE_INDIC_FIRST)
		return 0U;
	if (code_point > TRUETYPE_INDIC_END)
		return 0U;

	/* One more for each part drawn after the consonant. */
	vowel = indic_vowel(code_point);
	if (vowel == NULL || vowel->after == 0U)
		return 0U;
	if (vowel->last == 0U)
		return 1U;
	return 2U;
}

/*
 * Finds where the signs of the scripts that start at offset of a UTF-8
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

	/* Every sign of the scripts is three bytes: E0, A4 to B7, and a continuation byte. */
	bytes = (const unsigned char *)text;
	for (count = 0; count < TRUETYPE_INDIC_SIGNS; count++) {
		if (offset >= length || length - offset < 3U)
			break;
		if (bytes[offset] != 0xe0U)
			break;
		if (bytes[offset + 1U] < 0xa4U || bytes[offset + 1U] > 0xb7U)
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

/* Reports whether a code point is a sign of the scripts that stays with the character before it. */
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

/* Reports whether a code point is a consonant of the scripts. */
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

/* Finds the vowel sign drawn before its consonant that a code point is, or NULL. */
static const struct indic_vowel *
indic_vowel(
	uint32_t code_point)
{
	size_t index;

	/* The signs are few, so they are looked through one by one. */
	for (index = 0; index < sizeof(indic_vowels) / sizeof(indic_vowels[0]); index++) {
		if (code_point < indic_vowels[index].sign)
			break;
		if (code_point == indic_vowels[index].sign)
			return &indic_vowels[index];
	}

	/* No sign drawn before. */
	return NULL;
}

/* Reports whether a code point is the nukta of one of the scripts, a dot that belongs to the consonant before it. */
static int
indic_nukta(
	uint32_t code_point)
{
	/* The scripts that have one; the same place of the other blocks holds another sign or none. */
	switch (code_point) {
	case 0x093cU:
	case 0x09bcU:
	case 0x0a3cU:
	case 0x0abcU:
	case 0x0b3cU:
		return 1;
	default:
		break;
	}

	/* No nukta. */
	return 0;
}
