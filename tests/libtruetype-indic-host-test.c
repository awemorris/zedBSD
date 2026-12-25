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
	{ "a b", 1, 1 },
	{ "\xe0\xa6\x95\xe0\xa6", 3, 3 },						/* cut off at the end */
	{ "\xe0\xa6\x95", 3, 3 },
	{ "\xe0\xa4\x95"								/* ten signs: eight are passed over */
	  "\xe0\xa4\xbf\xe0\xa4\xbf\xe0\xa4\xbf\xe0\xa4\xbf\xe0\xa4\xbf"
	  "\xe0\xa4\xbf\xe0\xa4\xbf\xe0\xa4\xbf\xe0\xa4\xbf\xe0\xa4\xbf", 3, 27 }
};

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
