/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Checks truetype_indic_order (libtruetype's indic.c): short texts are walked
 * from their start, each syllable it reorders taking its characters and every
 * other character taken as it is, and the order drawn is compared.  Each text
 * is in an array of its own length, so a read past its end is caught by the
 * sanitizers.  The last line is PASS or FAIL.
 */

#include <truetype/truetype.h>

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The most characters of one text, and of its order (a sign on both sides adds one). */
#define TEXT_LENGTH	8U
#define ORDER_LENGTH	12U

/* One text and the code points expected in the order drawn (each ends at the first 0). */
struct expected {
	const char *name;
	uint32_t text[TEXT_LENGTH];
	uint32_t order[ORDER_LENGTH];
};

static const struct expected cases[] = {
	{ "bengali i", { 0x0995U, 0x09bfU }, { 0x09bfU, 0x0995U } },
	{ "bengali e", { 0x0995U, 0x09c7U }, { 0x09c7U, 0x0995U } },
	{ "bengali ai", { 0x0995U, 0x09c8U }, { 0x09c8U, 0x0995U } },
	{ "bengali o", { 0x0995U, 0x09cbU }, { 0x09c7U, 0x0995U, 0x09beU } },
	{ "bengali au", { 0x0995U, 0x09ccU }, { 0x09c7U, 0x0995U, 0x09d7U } },
	{ "bengali o decomposed", { 0x0995U, 0x09c7U, 0x09beU }, { 0x09c7U, 0x0995U, 0x09beU } },
	{ "bengali rra i", { 0x09dcU, 0x09bfU }, { 0x09bfU, 0x09dcU } },
	{ "bengali dda nukta i", { 0x09a1U, 0x09bcU, 0x09bfU }, { 0x09bfU, 0x09a1U, 0x09bcU } },
	{ "bengali dda nukta o", { 0x09a1U, 0x09bcU, 0x09cbU }, { 0x09c7U, 0x09a1U, 0x09bcU, 0x09beU } },
	{ "bengali kssa i", { 0x0995U, 0x09cdU, 0x09b7U, 0x09bfU }, { 0x0995U, 0x09cdU, 0x09bfU, 0x09b7U } },
	{ "bengali ra virama ka i", { 0x09b0U, 0x09cdU, 0x0995U, 0x09bfU }, { 0x09b0U, 0x09cdU, 0x09bfU, 0x0995U } },
	{ "bengali i anusvara", { 0x0995U, 0x09bfU, 0x0982U }, { 0x09bfU, 0x0995U, 0x0982U } },
	{ "bengali zwnj", { 0x0995U, 0x09cdU, 0x200cU, 0x09b7U, 0x09bfU }, { 0x0995U, 0x09cdU, 0x200cU, 0x09bfU, 0x09b7U } },
	{ "zwj before the sign", { 0x0995U, 0x200dU, 0x09bfU }, { 0x0995U, 0x200dU, 0x09bfU } },
	{ "vowel letter", { 0x0985U, 0x09bfU }, { 0x0985U, 0x09bfU } },
	{ "another sign first", { 0x0995U, 0x09c1U, 0x09bfU }, { 0x0995U, 0x09c1U, 0x09bfU } },
	{ "sign alone", { 0x09bfU }, { 0x09bfU } },
	{ "sign first", { 0x09bfU, 0x0995U }, { 0x09bfU, 0x0995U } },
	{ "dotted circle", { 0x25ccU, 0x09bfU }, { 0x25ccU, 0x09bfU } },
	{ "devanagari i", { 0x0915U, 0x093fU }, { 0x093fU, 0x0915U } },
	{ "devanagari qa i", { 0x0915U, 0x093cU, 0x093fU }, { 0x093fU, 0x0915U, 0x093cU } },
	{ "hindi", { 0x0939U, 0x093fU, 0x0928U, 0x094dU, 0x0926U, 0x0940U }, { 0x093fU, 0x0939U, 0x0928U, 0x094dU, 0x0926U, 0x0940U } },
	{ "nukta after", { 0x0915U, 0x093fU, 0x093cU }, { 0x093fU, 0x0915U, 0x093cU } },
	{ "bengali then devanagari", { 0x0995U, 0x093fU }, { 0x0995U, 0x093fU } },
	{ "devanagari then bengali", { 0x0915U, 0x09bfU }, { 0x0915U, 0x09bfU } },
	{ "other scripts", { 0x3042U, 0x4e00U, 0x0041U }, { 0x3042U, 0x4e00U, 0x0041U } },
	{ "gurmukhi i", { 0x0a15U, 0x0a3fU }, { 0x0a3fU, 0x0a15U } },
	{ "gujarati i", { 0x0a95U, 0x0abfU }, { 0x0abfU, 0x0a95U } },
	{ "oriya e", { 0x0b15U, 0x0b47U }, { 0x0b47U, 0x0b15U } },
	{ "tamil e", { 0x0b95U, 0x0bc6U }, { 0x0bc6U, 0x0b95U } },
	{ "tamil ee", { 0x0b95U, 0x0bc7U }, { 0x0bc7U, 0x0b95U } },
	{ "tamil ai", { 0x0b95U, 0x0bc8U }, { 0x0bc8U, 0x0b95U } },
	{ "malayalam e", { 0x0d15U, 0x0d46U }, { 0x0d46U, 0x0d15U } },
	{ "malayalam ee", { 0x0d15U, 0x0d47U }, { 0x0d47U, 0x0d15U } },
	{ "malayalam ai", { 0x0d15U, 0x0d48U }, { 0x0d48U, 0x0d15U } },
	{ "sinhala e", { 0x0d9aU, 0x0dd9U }, { 0x0dd9U, 0x0d9aU } },
	{ "sinhala ai", { 0x0d9aU, 0x0ddbU }, { 0x0ddbU, 0x0d9aU } },
	{ "oriya ai", { 0x0b15U, 0x0b48U }, { 0x0b47U, 0x0b15U, 0x0b56U } },
	{ "oriya o", { 0x0b15U, 0x0b4bU }, { 0x0b47U, 0x0b15U, 0x0b3eU } },
	{ "oriya au", { 0x0b15U, 0x0b4cU }, { 0x0b47U, 0x0b15U, 0x0b57U } },
	{ "tamil o", { 0x0b95U, 0x0bcaU }, { 0x0bc6U, 0x0b95U, 0x0bbeU } },
	{ "tamil oo", { 0x0b95U, 0x0bcbU }, { 0x0bc7U, 0x0b95U, 0x0bbeU } },
	{ "tamil au", { 0x0b95U, 0x0bccU }, { 0x0bc6U, 0x0b95U, 0x0bd7U } },
	{ "malayalam o", { 0x0d15U, 0x0d4aU }, { 0x0d46U, 0x0d15U, 0x0d3eU } },
	{ "malayalam oo", { 0x0d15U, 0x0d4bU }, { 0x0d47U, 0x0d15U, 0x0d3eU } },
	{ "malayalam au", { 0x0d15U, 0x0d4cU }, { 0x0d46U, 0x0d15U, 0x0d57U } },
	{ "sinhala ee", { 0x0d9aU, 0x0ddaU }, { 0x0dd9U, 0x0d9aU, 0x0dcaU } },
	{ "sinhala o", { 0x0d9aU, 0x0ddcU }, { 0x0dd9U, 0x0d9aU, 0x0dcfU } },
	{ "sinhala oo", { 0x0d9aU, 0x0dddU }, { 0x0dd9U, 0x0d9aU, 0x0dcfU, 0x0dcaU } },
	{ "sinhala au", { 0x0d9aU, 0x0ddeU }, { 0x0dd9U, 0x0d9aU, 0x0ddfU } },
	{ "gurmukhi nukta i", { 0x0a38U, 0x0a3cU, 0x0a3fU }, { 0x0a3fU, 0x0a38U, 0x0a3cU } },
	{ "gujarati nukta i", { 0x0a95U, 0x0abcU, 0x0abfU }, { 0x0abfU, 0x0a95U, 0x0abcU } },
	{ "oriya nukta o", { 0x0b21U, 0x0b3cU, 0x0b4bU }, { 0x0b47U, 0x0b21U, 0x0b3cU, 0x0b3eU } },
	{ "tamil kssa o", { 0x0b95U, 0x0bcdU, 0x0bb7U, 0x0bcaU }, { 0x0b95U, 0x0bcdU, 0x0bc6U, 0x0bb7U, 0x0bbeU } },
	{ "telugu i", { 0x0c15U, 0x0c3fU }, { 0x0c15U, 0x0c3fU } },
	{ "telugu ai", { 0x0c15U, 0x0c48U }, { 0x0c15U, 0x0c48U } },
	{ "malayalam vertical virama", { 0x0d15U, 0x0d3cU, 0x0d46U }, { 0x0d15U, 0x0d3cU, 0x0d46U } },
	{ "sinhala without a nukta", { 0x0d9aU, 0x0dbcU, 0x0dddU }, { 0x0d9aU, 0x0dbcU, 0x0dddU } },
	{ "tamil then malayalam", { 0x0b95U, 0x0d46U }, { 0x0b95U, 0x0d46U } },
	{ "kannada", { 0x0c95U, 0x0cc6U }, { 0x0c95U, 0x0cc6U } },
	{ "consonant alone", { 0x0995U }, { 0x0995U } },
	{ "consonant and nukta at the end", { 0x09a1U, 0x09bcU }, { 0x09a1U, 0x09bcU } },
	{ "consonant at the end", { 0x0915U, 0x093fU, 0x0915U }, { 0x093fU, 0x0915U, 0x0915U } }
};

/* Counts the code points before the first 0. */
static size_t
length_of(
	const uint32_t *code_points,
	size_t most)
{
	size_t length;

	for (length = 0; length < most; length++) {
		if (code_points[length] == 0U)
			break;
	}
	return length;
}

/* Walks a text and writes the order drawn to order; returns its length. */
static size_t
walk(
	const uint32_t *text,
	size_t length,
	uint32_t *order,
	int *failures,
	const char *name)
{
	uint32_t glyphs[TRUETYPE_INDIC_GLYPHS];
	unsigned count;
	unsigned covered;
	unsigned given;
	unsigned at;
	size_t offset;
	size_t used;

	offset = 0;
	used = 0;
	while (offset < length) {
		count = TRUETYPE_INDIC_READ;
		if (length - offset < count)
			count = (unsigned)(length - offset);
		covered = 99U;
		memset(glyphs, 0, sizeof(glyphs));
		given = truetype_indic_order(text + offset, count, glyphs, &covered);
		if (given == 0U) {
			/* Nothing is written when no reordering starts. */
			if (covered != 99U || glyphs[0] != 0U) {
				printf("FAIL %s: written without an order\n", name);
				(*failures)++;
			}
			order[used] = text[offset];
			used++;
			offset++;
			continue;
		}
		if (given > TRUETYPE_INDIC_GLYPHS ||
		    covered < 2U ||
		    covered > count) {
			printf("FAIL %s: %u glyphs for %u of %u characters\n", name, given, covered, count);
			(*failures)++;
			return used;
		}
		for (at = 0; at < given; at++) {
			order[used] = glyphs[at];
			used++;
		}
		offset += covered;
	}
	return used;
}

/* A UTF-8 text, where its signs are asked for from, and where they end. */
struct signs_case {
	const char *text;
	size_t offset;
	size_t end;
};

/* The signs after a character: the ones a line keeps with it. */
static const struct signs_case signs_cases[] = {
	{ "\xe0\xa6\x95\xe0\xa6\xbe\xe0\xa6\x95", 3, 6 },			/* U+09BE after U+0995, not the next U+0995 */
	{ "\xe0\xa6\x95\xe0\xa6\x95", 3, 3 },					/* a consonant is no sign */
	{ "\xe0\xa4\x95\xe0\xa4\xbc\xe0\xa4\xbf\xe0\xa4\x82", 3, 12 },		/* nukta, vowel sign, anusvara */
	{ "\xe0\xa6\x95\xe0\xa7\x8d\xe0\xa6\xb7", 3, 6 },			/* the virama, not the consonant after it */
	{ "\xe0\xa4\x95\xe0\xa4\xbd", 3, 3 },					/* U+093D is a letter */
	{ "\xe0\xae\x95\xe0\xaf\x8d\xe0\xae\xbe", 3, 9 },			/* Tamil: the virama, then a sign that makes no word */
	{ "\xe0\xb6\x9a\xe0\xb7\x99\xe0\xb7\x8a", 3, 9 },			/* Sinhala: U+0DD9, U+0DCA */
	{ "\xe0\xa8\x95\xe0\xa8\xbd", 3, 3 },					/* U+0A3D is not assigned */
	{ "\xe0\xb2\x95\xe0\xb2\xbf", 3, 3 },					/* a Kannada sign is not one of these */
	{ "\xe0\xb8\x81\xe0\xb8\xb4", 3, 3 },					/* a Thai mark is not one of these */
	{ "a b", 1, 1 },
	{ "\xe0\xa6\x95\xe0\xa6", 3, 3 },						/* cut off at the end */
	{ "\xe0\xa6\x95", 3, 3 },
	{ "\xe0\xa4\x95"								/* ten signs: eight are passed over */
	  "\xe0\xa4\xbf\xe0\xa4\xbf\xe0\xa4\xbf\xe0\xa4\xbf\xe0\xa4\xbf"
	  "\xe0\xa4\xbf\xe0\xa4\xbf\xe0\xa4\xbf\xe0\xa4\xbf\xe0\xa4\xbf", 3, 27 }
};

/* A code point, and how many more glyphs than one it can add. */
struct extra_case {
	uint32_t code_point;
	unsigned extra;
};

/* The signs on both sides add their further parts, and nothing else adds any. */
static const struct extra_case extra_cases[] = {
	{ 0x0041U, 0U }, { 0x0915U, 0U }, { 0x093fU, 0U }, { 0x09bfU, 0U }, { 0x09cbU, 1U }, { 0x09ccU, 1U },
	{ 0x0b47U, 0U }, { 0x0b48U, 1U }, { 0x0bcaU, 1U }, { 0x0c48U, 0U }, { 0x0d4cU, 1U },
	{ 0x0ddcU, 1U }, { 0x0dddU, 2U }, { 0x0ddeU, 1U }, { 0x0df3U, 0U }, { 0x4e00U, 0U }, { 0x1f600U, 0U }
};

/* Checks truetype_indic_extra. */
static int
check_extra(void)
{
	size_t index;
	unsigned extra;
	int failures;

	failures = 0;
	for (index = 0; index < sizeof(extra_cases) / sizeof(extra_cases[0]); index++) {
		extra = truetype_indic_extra(extra_cases[index].code_point);
		if (extra != extra_cases[index].extra) {
			printf("FAIL extra U+%04X: %u, expected %u\n", (unsigned)extra_cases[index].code_point, extra, extra_cases[index].extra);
			failures++;
		}
	}
	return failures;
}

/* Checks truetype_indic_signs over a copy without a NUL, of exactly the text's bytes. */
static int
check_signs(void)
{
	char *text;
	size_t index;
	size_t length;
	size_t end;
	int failures;

	failures = 0;
	for (index = 0; index < sizeof(signs_cases) / sizeof(signs_cases[0]); index++) {
		length = strlen(signs_cases[index].text);
		text = malloc(length);
		if (text == NULL)
			return 1;
		memcpy(text, signs_cases[index].text, length);
		end = truetype_indic_signs(text, length, signs_cases[index].offset);
		if (end != signs_cases[index].end) {
			printf("FAIL signs %zu: %zu, expected %zu\n", index, end, signs_cases[index].end);
			failures++;
		}
		free(text);
	}
	return failures;
}

int
main(void)
{
	uint32_t order[ORDER_LENGTH * 2U];
	uint32_t *text;
	size_t index;
	size_t length;
	size_t wanted;
	size_t used;
	int failures;

	failures = check_signs();
	failures += check_extra();
	for (index = 0; index < sizeof(cases) / sizeof(cases[0]); index++) {
		length = length_of(cases[index].text, TEXT_LENGTH);
		wanted = length_of(cases[index].order, ORDER_LENGTH);
		text = malloc(length * sizeof(*text));
		if (text == NULL)
			return 1;
		memcpy(text, cases[index].text, length * sizeof(*text));
		used = walk(text, length, order, &failures, cases[index].name);
		if (used != wanted || memcmp(order, cases[index].order, wanted * sizeof(order[0])) != 0) {
			printf("FAIL %s\n", cases[index].name);
			failures++;
		}
		free(text);
	}

	if (failures != 0) {
		printf("FAIL (%d)\n", failures);
		return 1;
	}
	printf("PASS (%u texts)\n", (unsigned)(sizeof(cases) / sizeof(cases[0])));
	return 0;
}
