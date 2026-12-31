/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The order of texts (base/collate.h).  Each text is decomposed (NFD) and
 * made into collation elements from the DUCET's weights (base/collate-table.c;
 * a kanji and anything else the table lacks take a weight computed from its
 * code point).  The elements are then compared level by level: the primary
 * weights (the letters), the secondary (the accents), and the case or the
 * tertiary weights.  With the numeric option a run of digits weighs as one
 * number.
 */

#include "base/collate.h"

#include "base/base.h"
#include "base/encoding.h"
#include "base/thread.h"
#include "base/unicode-normalize.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* The elements a list holds before it takes storage from the heap. */
#define COLLATE_FIXED		64U

/* A primary that is no rank: a code point the table lacks (a sub-group and a number) and Spanish's n with tilde. */
#define COLLATE_UNLISTED	0x80000000U
#define COLLATE_UNLISTED_SHIFT	24U
#define COLLATE_UNLISTED_NUMBER	0x001FFFFFU
#define COLLATE_N_TILDE		0x40000000U

/* The sub-groups of an unlisted code point: a kanji of JIS X 0208 (for Japanese), another kanji, anything else. */
#define COLLATE_SUB_JIS		0U
#define COLLATE_SUB_KANJI	1U
#define COLLATE_SUB_OTHER	2U

/* The secondary and tertiary weights of a character the table lacks, and of a number. */
#define COLLATE_SECONDARY_COMMON	0x20U
#define COLLATE_TERTIARY_COMMON		0x02U

/* The tertiary weights of the mark that lengthens a kana's vowel and of the mark that repeats a kana. */
#define COLLATE_TERTIARY_LENGTH		0x0CU
#define COLLATE_TERTIARY_ITERATION	0x0DU

/* The unified kanji's block, and the rows of the JIS X 0208 table that hold its kanji (row 13 is a vendor's). */
#define COLLATE_KANJI_FIRST	0x4E00U
#define COLLATE_KANJI_LAST	0x9FFFU
#define COLLATE_JIS_END		7896U
#define COLLATE_JIS_VENDOR_FIRST	1128U
#define COLLATE_JIS_VENDOR_END		1222U

/* The levels after the primary one. */
enum collate_level {
	COLLATE_LEVEL_SECONDARY,
	COLLATE_LEVEL_CASE,
	COLLATE_LEVEL_TERTIARY
};

/*
 * One collation element of a text.  primary is a rank (0: none) or one of the
 * values above; digit is a decimal digit's value plus 1, or 0.
 */
struct collate_element {
	uint32_t primary;
	uint16_t secondary;
	uint8_t tertiary;
	uint8_t digit;
};

/*
 * The elements of one text while it is compared.  It belongs to one call of
 * wb_collate; items points at fixed until the list outgrows it.
 */
struct collate_list {
	struct collate_element *items;
	size_t count;
	size_t capacity;
	struct collate_element fixed[COLLATE_FIXED];
};

/*
 * Where the reading of a list's primary keys is: the next element, and, inside
 * a number, the next of its digits still to give.
 */
struct collate_cursor {
	const struct collate_list *list;
	size_t index;
	size_t digit_index;
	size_t digits_left;
};

/*
 * The kana by their vowel, as katakana (a hiragana is 0x60 below); the
 * second of each row is the vowel itself.
 */
static const uint16_t collate_kana_a[] = {
	0x30A1, 0x30A2, 0x30AB, 0x30AC, 0x30B5, 0x30B6, 0x30BF, 0x30C0, 0x30CA, 0x30CF, 0x30D0, 0x30D1, 0x30DE, 0x30E3, 0x30E4, 0x30E9, 0x30EE, 0x30EF, 0
};
static const uint16_t collate_kana_i[] = {
	0x30A3, 0x30A4, 0x30AD, 0x30AE, 0x30B7, 0x30B8, 0x30C1, 0x30C2, 0x30CB, 0x30D2, 0x30D3, 0x30D4, 0x30DF, 0x30EA, 0x30F0, 0
};
static const uint16_t collate_kana_u[] = {
	0x30A5, 0x30A6, 0x30AF, 0x30B0, 0x30B9, 0x30BA, 0x30C4, 0x30C5, 0x30CC, 0x30D5, 0x30D6, 0x30D7, 0x30E0, 0x30E5, 0x30E6, 0x30EB, 0x30F4, 0x30C3, 0
};
static const uint16_t collate_kana_e[] = {
	0x30A7, 0x30A8, 0x30B1, 0x30B2, 0x30BB, 0x30BC, 0x30C6, 0x30C7, 0x30CD, 0x30D8, 0x30D9, 0x30DA, 0x30E1, 0x30EC, 0x30F1, 0
};
static const uint16_t collate_kana_o[] = {
	0x30A9, 0x30AA, 0x30B3, 0x30B4, 0x30BD, 0x30BE, 0x30C8, 0x30C9, 0x30CE, 0x30DB, 0x30DC, 0x30DD, 0x30E2, 0x30E7, 0x30E8, 0x30ED, 0x30F2, 0
};

/* The five rows above, for a search over all of them. */
static const uint16_t *const collate_kana_rows[] = {
	collate_kana_a,
	collate_kana_i,
	collate_kana_u,
	collate_kana_e,
	collate_kana_o
};

/*
 * Where each unified kanji stands in JIS X 0208 (its place plus 1; 0 when the
 * standard lacks it).  Filled once, the first time a Japanese order needs it,
 * and constant after that.
 */
static uint16_t collate_jis[COLLATE_KANJI_LAST - COLLATE_KANJI_FIRST + 1U];
static struct wb_once collate_jis_once = WB_ONCE_INIT;

static int collate_decompose(const uint16_t *units, size_t length, struct wb_units *decomposed, const uint16_t **text, size_t *text_length);
static int collate_build(struct collate_list *list, const uint16_t *units, size_t length, const struct wb_collate_options *options);
static int collate_append(struct collate_list *list, uint32_t primary, unsigned secondary, unsigned tertiary, unsigned digit);
static int collate_append_weights(struct collate_list *list, size_t offset, unsigned count, uint32_t first_step);
static int collate_append_code_point(struct collate_list *list, uint32_t code_point, const struct wb_collate_options *options);
static const struct wb_collate_range *collate_find_range(uint32_t code_point);
static int collate_starts_contraction(uint32_t code_point);
static const struct wb_collate_contraction *collate_find_contraction(const uint32_t *points);
static int collate_is_kanji(uint32_t code_point);
static void collate_fill_jis(void *argument);
static uint32_t collate_first_primary(uint32_t code_point);
static int collate_single_kana(uint32_t code_point, uint32_t *kana);
static uint32_t collate_kana_vowel(uint32_t code_point);
static void collate_strip_punctuation(struct collate_list *list);
static uint64_t collate_primary_key(uint32_t primary, enum wb_collate_language language);
static int collate_next_primary(struct collate_cursor *cursor, const struct wb_collate_options *options, uint64_t *key);
static int collate_compare_primary(const struct collate_list *left, const struct collate_list *right, const struct wb_collate_options *options);
static int collate_next_element(const struct collate_list *list, size_t *index, int numeric, struct collate_element *element);
static uint32_t collate_next_weight(const struct collate_list *list, size_t *index, const struct wb_collate_options *options, enum collate_level level);
static int collate_compare_level(const struct collate_list *left, const struct collate_list *right, const struct wb_collate_options *options, enum collate_level level);
static int collate_is_upper(unsigned tertiary);
static unsigned collate_japanese_tertiary(unsigned tertiary);

/*
 * Compares two texts of UTF-16 units in the order the options give.
 *
 * Stores -1, 0 or 1 in *order.  Returns 0 or ENOMEM.
 */
int
wb_collate(
	const uint16_t *left,
	size_t left_length,
	const uint16_t *right,
	size_t right_length,
	const struct wb_collate_options *options,
	int *order)
{
	struct collate_list left_list;
	struct collate_list right_list;
	struct wb_units left_decomposed;
	struct wb_units right_decomposed;
	const uint16_t *left_text;
	const uint16_t *right_text;
	size_t left_text_length;
	size_t right_text_length;
	int compared;
	int status;

	/* The same units are the same text. */
	if (left_length == right_length && (left_length == 0 || memcmp(left, right, left_length * sizeof(left[0])) == 0)) {
		*order = 0;
		return 0;
	}

	/* The lists start in their own storage. */
	wb_units_init(&left_decomposed);
	wb_units_init(&right_decomposed);
	left_list.items = left_list.fixed;
	left_list.count = 0;
	left_list.capacity = COLLATE_FIXED;
	right_list.items = right_list.fixed;
	right_list.count = 0;
	right_list.capacity = COLLATE_FIXED;

	/* Decomposes each text and makes its elements. */
	status = collate_decompose(left, left_length, &left_decomposed, &left_text, &left_text_length);
	if (status == 0)
		status = collate_decompose(right, right_length, &right_decomposed, &right_text, &right_text_length);
	if (status == 0)
		status = collate_build(&left_list, left_text, left_text_length, options);
	if (status == 0)
		status = collate_build(&right_list, right_text, right_text_length, options);

	/* Compares level by level, as far as the strength goes. */
	compared = 0;
	if (status == 0) {
		if (options->ignore_punctuation) {
			collate_strip_punctuation(&left_list);
			collate_strip_punctuation(&right_list);
		}
		compared = collate_compare_primary(&left_list, &right_list, options);
		if (compared == 0 && options->strength == WB_COLLATE_CASE)
			compared = collate_compare_level(&left_list, &right_list, options, COLLATE_LEVEL_CASE);
		if (compared == 0 && (options->strength == WB_COLLATE_ACCENT || options->strength == WB_COLLATE_VARIANT))
			compared = collate_compare_level(&left_list, &right_list, options, COLLATE_LEVEL_SECONDARY);
		if (compared == 0 && options->strength == WB_COLLATE_VARIANT)
			compared = collate_compare_level(&left_list, &right_list, options, COLLATE_LEVEL_TERTIARY);
		*order = compared;
	}

	/* The lists and the copies are done with. */
	if (left_list.items != left_list.fixed)
		free(left_list.items);
	if (right_list.items != right_list.fixed)
		free(right_list.items);
	wb_units_release(&left_decomposed);
	wb_units_release(&right_decomposed);
	if (status != 0)
		return status;

	/* Succeeded: the order is in *order. */
	return 0;
}

/* Gives a text in NFD: itself when its characters are all too low to decompose, otherwise a copy in decomposed. */
static int
collate_decompose(
	const uint16_t *units,
	size_t length,
	struct wb_units *decomposed,
	const uint16_t **text,
	size_t *text_length)
{
	int quick;
	int status;

	/* Most texts need no copy. */
	quick = wb_normal_quick(units, length, WB_NFD);
	if (quick) {
		*text = units;
		*text_length = length;
		return 0;
	}

	/* The decomposed copy. */
	status = wb_normalize(units, length, WB_NFD, decomposed);
	if (status != 0)
		return status;
	*text = decomposed->data;
	*text_length = decomposed->length;

	/* Succeeded: the text in NFD. */
	return 0;
}

/* Makes the elements of a decomposed text, with the language's own rules. */
static int
collate_build(
	struct collate_list *list,
	const uint16_t *units,
	size_t length,
	const struct wb_collate_options *options)
{
	const struct wb_collate_contraction *contraction;
	uint32_t points[3];
	uint32_t point;
	uint32_t next;
	uint32_t kana;
	uint32_t vowel;
	uint32_t previous_kana;
	uint32_t previous_vowel;
	size_t sizes[3];
	size_t index;
	size_t used;
	size_t after;
	unsigned read;
	unsigned matched;
	unsigned combining;
	int single;
	int starts;
	int status;

	/* The kana before, which a length mark or an iteration mark stands for (0: none). */
	previous_kana = 0;
	previous_vowel = 0;

	/* Each code point, or contraction of them. */
	for (index = 0; index < length; index += used) {
		used = wb_utf16_decode(units + index, length - index, &point);

		/* In Japanese a length mark takes the vowel of the kana before, an iteration mark the kana itself. */
		if (options->language == WB_COLLATE_JAPANESE && previous_kana != 0) {
			if (point == 0x30FCU || point == 0xFF70U) {
				status = collate_append(list, collate_first_primary(previous_vowel), COLLATE_SECONDARY_COMMON, COLLATE_TERTIARY_LENGTH, 0);
				if (status != 0)
					return status;
				previous_kana = previous_vowel;
				continue;
			}
			if (point == 0x309DU || point == 0x30FDU) {
				status = collate_append(list, collate_first_primary(previous_kana), COLLATE_SECONDARY_COMMON, COLLATE_TERTIARY_ITERATION, 0);
				if (status != 0)
					return status;
				continue;
			}
		}

		/* The longest contraction that begins here, if any. */
		contraction = NULL;
		starts = collate_starts_contraction(point);
		if (starts) {
			points[0] = point;
			sizes[0] = used;
			after = index + used;
			for (read = 1; read < 3U && after < length; read++) {
				sizes[read] = wb_utf16_decode(units + after, length - after, &points[read]);
				after += sizes[read];
			}
			for (matched = read; matched >= 2U; matched--) {
				if (matched < 3U)
					points[2] = 0;
				contraction = collate_find_contraction(points);
				if (contraction != NULL)
					break;
				points[matched - 1U] = 0;
			}
		}

		/* The elements of the contraction, or of the code point alone. */
		if (contraction != NULL) {
			for (read = 1; read < contraction->length; read++)
				used += sizes[read];
			status = collate_append_weights(list, contraction->offset, contraction->count, 0);
		} else {
			status = collate_append_code_point(list, point, options);
		}
		if (status != 0)
			return status;

		/* Which kana a mark after this would stand for. */
		if (options->language == WB_COLLATE_JAPANESE) {
			single = collate_single_kana(point, &kana);
			if (single != 0)
				return single;
			vowel = collate_kana_vowel(kana);
			if (vowel != 0) {
				previous_kana = kana;
				previous_vowel = vowel;
			} else {
				combining = wb_combining_class(point);
				if (combining == 0) {
					previous_kana = 0;
					previous_vowel = 0;
				}
			}
		}

		/* The code point after, which two languages look at. */
		next = 0;
		if (index + used < length)
			(void)wb_utf16_decode(units + index + used, length - index - used, &next);

		/* Spanish: an n with a tilde is a letter of its own, after n. */
		if (options->language == WB_COLLATE_SPANISH && (point == 'n' || point == 'N') && next == 0x0303U) {
			status = collate_append(list, COLLATE_N_TILDE, 0, 0, 0);
			if (status != 0)
				return status;
			used++;
			continue;
		}

		/* German search: an umlaut is its letter and an e, apart from "ae" only in the accent. */
		if (options->language == WB_COLLATE_GERMAN_SEARCH && next == 0x0308U) {
			if (point == 'a' || point == 'o' || point == 'u' || point == 'A' || point == 'O' || point == 'U') {
				status = collate_append_code_point(list, 'e', options);
				if (status != 0)
					return status;
			}
		}
	}

	/* Succeeded: the elements of the whole text. */
	return 0;
}

/* Appends an element. */
static int
collate_append(
	struct collate_list *list,
	uint32_t primary,
	unsigned secondary,
	unsigned tertiary,
	unsigned digit)
{
	struct collate_element *items;
	struct collate_element *element;
	size_t capacity;

	/* Grows the storage when it is full, never past what a size can count. */
	if (list->count == list->capacity) {
		if (list->capacity > (SIZE_MAX / sizeof(*items)) / 2U)
			return ENOMEM;
		capacity = list->capacity * 2U;
		if (list->items == list->fixed) {
			items = malloc(capacity * sizeof(*items));
			if (items == NULL)
				return ENOMEM;
			memcpy(items, list->fixed, list->count * sizeof(*items));
		} else {
			items = realloc(list->items, capacity * sizeof(*items));
			if (items == NULL)
				return ENOMEM;
		}
		list->items = items;
		list->capacity = capacity;
	}

	/* The element. */
	element = &list->items[list->count];
	element->primary = primary;
	element->secondary = (uint16_t)secondary;
	element->tertiary = (uint8_t)tertiary;
	element->digit = (uint8_t)digit;
	list->count++;

	/* Succeeded: the element is at the end. */
	return 0;
}

/* Appends the elements of a sequence of weights, its first primary raised by first_step ranks. */
static int
collate_append_weights(
	struct collate_list *list,
	size_t offset,
	unsigned count,
	uint32_t first_step)
{
	uint32_t weight;
	uint32_t rank;
	unsigned digit;
	unsigned item;
	int status;

	/* Each weight, unpacked. */
	for (item = 0; item < count; item++) {
		weight = wb_collate_weights[offset + item];
		rank = (weight >> WB_COLLATE_PRIMARY_SHIFT) & WB_COLLATE_PRIMARY_MASK;
		if (item == 0)
			rank += first_step;

		/* A decimal digit keeps its value for the numeric option. */
		digit = 0;
		if ((weight & WB_COLLATE_DIGIT_FLAG) != 0U &&
		    rank >= wb_collate_digit_rank && rank < wb_collate_digit_rank + 10U)
			digit = (unsigned)(rank - wb_collate_digit_rank) + 1U;

		status = collate_append(list,
					rank,
					(weight >> WB_COLLATE_SECONDARY_SHIFT) & WB_COLLATE_SECONDARY_MASK,
					weight & WB_COLLATE_TERTIARY_MASK,
					digit);
		if (status != 0)
			return status;
	}

	/* Succeeded: the elements are at the end. */
	return 0;
}

/* Appends the elements of one code point: the table's, or a weight computed for what the table lacks. */
static int
collate_append_code_point(
	struct collate_list *list,
	uint32_t code_point,
	const struct wb_collate_options *options)
{
	const struct wb_collate_range *range;
	uint32_t sub;
	uint32_t number;
	uint32_t place;
	int kanji;
	int status;

	/* A code point of the table. */
	range = collate_find_range(code_point);
	if (range != NULL) {
		status = collate_append_weights(list, range->offset, range->count, range->step * (code_point - range->first));
		if (status != 0)
			return status;
		return 0;
	}

	/* A kanji by its code point (for Japanese, one of JIS X 0208 by its place there), anything else after the kanji. */
	sub = COLLATE_SUB_OTHER;
	number = code_point;
	kanji = collate_is_kanji(code_point);
	if (kanji) {
		sub = COLLATE_SUB_KANJI;
		if (options->language == WB_COLLATE_JAPANESE &&
		    code_point >= COLLATE_KANJI_FIRST && code_point <= COLLATE_KANJI_LAST) {
			wb_once_run(&collate_jis_once, collate_fill_jis, NULL);
			place = collate_jis[code_point - COLLATE_KANJI_FIRST];
			if (place != 0) {
				sub = COLLATE_SUB_JIS;
				number = place - 1U;
			}
		}
	}
	status = collate_append(list,
				COLLATE_UNLISTED | (sub << COLLATE_UNLISTED_SHIFT) | number,
				COLLATE_SECONDARY_COMMON,
				COLLATE_TERTIARY_COMMON,
				0);
	if (status != 0)
		return status;

	/* Succeeded: the computed element. */
	return 0;
}

/* Finds the range of the table a code point is in, or NULL. */
static const struct wb_collate_range *
collate_find_range(
	uint32_t code_point)
{
	size_t low;
	size_t high;
	size_t middle;

	/* The ranges are sorted and apart. */
	low = 0;
	high = wb_collate_ranges_count;
	while (low < high) {
		middle = low + (high - low) / 2U;
		if (code_point < wb_collate_ranges[middle].first) {
			high = middle;
		} else if (code_point > wb_collate_ranges[middle].last) {
			low = middle + 1U;
		} else {
			return &wb_collate_ranges[middle];
		}
	}

	/* In no range. */
	return NULL;
}

/* Tells whether a contraction may begin with a code point. */
static int
collate_starts_contraction(
	uint32_t code_point)
{
	size_t low;
	size_t high;
	size_t middle;

	/* Searches the sorted first code points. */
	low = 0;
	high = wb_collate_starts_count;
	while (low < high) {
		middle = low + (high - low) / 2U;
		if (code_point < wb_collate_starts[middle]) {
			high = middle;
		} else if (code_point > wb_collate_starts[middle]) {
			low = middle + 1U;
		} else {
			return 1;
		}
	}

	/* None begins with it. */
	return 0;
}

/* Finds the contraction of exactly three code points (the last 0 for two), or NULL. */
static const struct wb_collate_contraction *
collate_find_contraction(
	const uint32_t *points)
{
	const struct wb_collate_contraction *row;
	size_t low;
	size_t high;
	size_t middle;
	unsigned item;

	/* The rows are sorted by their three code points. */
	low = 0;
	high = wb_collate_contractions_count;
	while (low < high) {
		middle = low + (high - low) / 2U;
		row = &wb_collate_contractions[middle];

		/* The first code point that differs decides. */
		for (item = 0; item < 3U; item++) {
			if (points[item] != row->points[item])
				break;
		}
		if (item == 3U)
			return row;
		if (points[item] < row->points[item]) {
			high = middle;
		} else {
			low = middle + 1U;
		}
	}

	/* No such contraction. */
	return NULL;
}

/* Tells whether a code point is a unified kanji of the first block or of the few among the compatibility ones. */
static int
collate_is_kanji(
	uint32_t code_point)
{
	/* The unified block. */
	if (code_point >= COLLATE_KANJI_FIRST && code_point <= COLLATE_KANJI_LAST)
		return 1;

	/* The compatibility block's unified kanji. */
	switch (code_point) {
	case 0xFA0EU:
	case 0xFA0FU:
	case 0xFA11U:
	case 0xFA13U:
	case 0xFA14U:
	case 0xFA1FU:
	case 0xFA21U:
	case 0xFA23U:
	case 0xFA24U:
	case 0xFA27U:
	case 0xFA28U:
	case 0xFA29U:
		return 1;
	default:
		break;
	}

	/* No kanji of these. */
	return 0;
}

/* Fills collate_jis from the encoding's JIS X 0208 index, whose order is the standard's. */
static void
collate_fill_jis(
	void *argument)
{
	size_t place;
	uint32_t code_point;

	UNUSED_PARAMETER(argument);

	/* The rows of the standard, the vendor's row left out. */
	for (place = 0; place < COLLATE_JIS_END && place < wb_encoding_jis0208_count; place++) {
		if (place >= COLLATE_JIS_VENDOR_FIRST && place < COLLATE_JIS_VENDOR_END)
			continue;
		code_point = wb_encoding_jis0208[place];
		if (code_point < COLLATE_KANJI_FIRST || code_point > COLLATE_KANJI_LAST)
			continue;
		if (collate_jis[code_point - COLLATE_KANJI_FIRST] == 0)
			collate_jis[code_point - COLLATE_KANJI_FIRST] = (uint16_t)(place + 1U);
	}
}

/* Reports the primary rank of a character the table has (0 when it lacks it). */
static uint32_t
collate_first_primary(
	uint32_t code_point)
{
	const struct wb_collate_range *range;
	uint32_t rank;

	/* Finds the character's first weight. */
	range = collate_find_range(code_point);
	if (range == NULL)
		return 0;
	rank = (wb_collate_weights[range->offset] >> WB_COLLATE_PRIMARY_SHIFT) & WB_COLLATE_PRIMARY_MASK;
	rank += range->step * (code_point - range->first);

	/* Succeeded: the rank. */
	return rank;
}

/*
 * Stores in *kana the one character a code point stands for under NFKC, when
 * it can be a kana (0 when it becomes several).  Returns 0 or ENOMEM.
 */
static int
collate_single_kana(
	uint32_t code_point,
	uint32_t *kana)
{
	struct wb_units normal;
	uint16_t units[2];
	size_t length;
	int status;

	/* Only the circled, the halfwidth and the squared forms become another kana. */
	*kana = code_point;
	if ((code_point < 0x32D0U || code_point > 0x32FFU) &&
	    (code_point < 0xFF00U || code_point > 0xFFEFU) &&
	    (code_point < 0x1F200U || code_point > 0x1F2FFU))
		return 0;

	/* The form's NFKC. */
	wb_units_init(&normal);
	length = wb_utf16_encode(code_point, units);
	status = wb_normalize(units, length, WB_NFKC, &normal);
	if (status == 0) {
		*kana = 0;
		if (normal.length == 1U)
			*kana = normal.data[0];
	}
	wb_units_release(&normal);
	if (status != 0)
		return status;

	/* Succeeded: the character, or 0. */
	return 0;
}

/* Reports the vowel, as katakana, of a kana (0 for anything else). */
static uint32_t
collate_kana_vowel(
	uint32_t code_point)
{
	const uint16_t *row;
	uint32_t katakana;
	size_t item;
	size_t index;

	/* A hiragana is looked up as its katakana. */
	katakana = code_point;
	if (katakana >= 0x3041U && katakana <= 0x3096U)
		katakana += 0x60U;

	/* The row the kana is in. */
	for (index = 0; index < sizeof(collate_kana_rows) / sizeof(collate_kana_rows[0]); index++) {
		row = collate_kana_rows[index];
		for (item = 0; row[item] != 0; item++) {
			if (row[item] == katakana)
				return row[1];
		}
	}

	/* No kana with a vowel. */
	return 0;
}

/* Drops the spaces and punctuation of a list, with the marks that belong to them. */
static void
collate_strip_punctuation(
	struct collate_list *list)
{
	const struct collate_element *element;
	size_t kept;
	size_t index;
	int dropped;

	/* Keeps the other elements at the front. */
	kept = 0;
	dropped = 0;
	for (index = 0; index < list->count; index++) {
		element = &list->items[index];
		if (element->primary > 0 && element->primary < wb_collate_symbol_rank) {
			dropped = 1;
			continue;
		}
		if (element->primary == 0 && dropped)
			continue;
		dropped = 0;
		list->items[kept] = *element;
		kept++;
	}
	list->count = kept;
}

/* Turns a primary into the value texts are ordered by in a language: a band and the primary within it. */
static uint64_t
collate_primary_key(
	uint32_t primary,
	enum wb_collate_language language)
{
	uint32_t sub;
	uint32_t number;
	unsigned band;

	/* Spanish's n with tilde is past everything n can be followed by. */
	if (primary == COLLATE_N_TILDE)
		return (uint64_t)99U << 56;

	/* What the table lacks: kanji (first for Japanese and Chinese), then the rest. */
	if ((primary & COLLATE_UNLISTED) != 0U) {
		sub = (primary >> COLLATE_UNLISTED_SHIFT) & 0x3U;
		number = primary & COLLATE_UNLISTED_NUMBER;
		band = 8;
		if (language == WB_COLLATE_JAPANESE) {
			band = 9;
			if (sub != COLLATE_SUB_OTHER)
				band = 5;
		} else if (language == WB_COLLATE_CHINESE) {
			band = 9;
			if (sub != COLLATE_SUB_OTHER)
				band = 2;
		}
		return ((uint64_t)band << 56) | ((uint64_t)sub << 32) | number;
	}

	/* A rank: what is below the Latin letters first, then by the language. */
	band = 3;
	if (primary < wb_collate_latin_rank) {
		band = 1;
	} else if (language == WB_COLLATE_JAPANESE && primary >= wb_collate_greek_rank) {
		band = 6;
		if (primary >= wb_collate_kana_first_rank && primary <= wb_collate_kana_last_rank)
			band = 4;
	}

	/* The rank within its band. */
	return ((uint64_t)band << 56) | ((uint64_t)primary << 32);
}

/*
 * Gives the next primary key of a list; returns 0 at the end.  With the
 * numeric option a run of digits gives a key with the number of its digits,
 * then each digit (leading zeros left out).
 */
static int
collate_next_primary(
	struct collate_cursor *cursor,
	const struct wb_collate_options *options,
	uint64_t *key)
{
	const struct collate_element *items;
	size_t count;
	size_t end;
	size_t digits;
	size_t zeros;
	size_t skip;

	items = cursor->list->items;
	count = cursor->list->count;

	/* The next digit of a number being given. */
	if (cursor->digits_left > 0) {
		while (items[cursor->digit_index].primary == 0)
			cursor->digit_index++;
		*key = (uint64_t)(items[cursor->digit_index].digit - 1U);
		cursor->digit_index++;
		cursor->digits_left--;
		return 1;
	}

	/* The next element with a primary. */
	while (cursor->index < count && items[cursor->index].primary == 0)
		cursor->index++;
	if (cursor->index >= count)
		return 0;

	/* Anything but a number by itself. */
	if (!options->numeric || items[cursor->index].digit == 0) {
		*key = collate_primary_key(items[cursor->index].primary, options->language);
		cursor->index++;
		return 1;
	}

	/* The run of digits (elements without a primary do not end it), and its leading zeros. */
	digits = 0;
	zeros = 0;
	for (end = cursor->index; end < count; end++) {
		if (items[end].primary == 0)
			continue;
		if (items[end].digit == 0)
			break;
		if (zeros == digits && items[end].digit == 1U)
			zeros++;
		digits++;
	}

	/* A number of zeros keeps one. */
	if (zeros == digits)
		zeros = digits - 1U;

	/* The digits start after the zeros left out. */
	cursor->digit_index = cursor->index;
	skip = zeros;
	while (skip > 0) {
		if (items[cursor->digit_index].primary != 0)
			skip--;
		cursor->digit_index++;
	}
	cursor->digits_left = digits - zeros;
	cursor->index = end;

	/* A number sorts where the digits do, by how long it is first. */
	*key = ((uint64_t)1U << 56) | ((uint64_t)wb_collate_digit_rank << 32) | (uint64_t)(cursor->digits_left + 1U);
	return 1;
}

/* Compares the primary keys of two lists. */
static int
collate_compare_primary(
	const struct collate_list *left,
	const struct collate_list *right,
	const struct wb_collate_options *options)
{
	struct collate_cursor left_cursor;
	struct collate_cursor right_cursor;
	uint64_t left_key;
	uint64_t right_key;
	int left_more;
	int right_more;

	left_cursor.list = left;
	left_cursor.index = 0;
	left_cursor.digit_index = 0;
	left_cursor.digits_left = 0;
	right_cursor = left_cursor;
	right_cursor.list = right;

	/* Key by key; the shorter of two that agree comes first. */
	for (;;) {
		left_more = collate_next_primary(&left_cursor, options, &left_key);
		right_more = collate_next_primary(&right_cursor, options, &right_key);
		if (!left_more && !right_more)
			return 0;
		if (!left_more)
			return -1;
		if (!right_more)
			return 1;
		if (left_key < right_key)
			return -1;
		if (left_key > right_key)
			return 1;
	}
}

/* Gives the next element of a list for the levels after the primary; with the numeric option a run of digits is one element. */
static int
collate_next_element(
	const struct collate_list *list,
	size_t *index,
	int numeric,
	struct collate_element *element)
{
	/* The end of the list. */
	if (*index >= list->count)
		return 0;

	/* One element as it is. */
	*element = list->items[*index];
	(*index)++;
	if (!numeric || element->digit == 0)
		return 1;

	/* The rest of the number weighs nothing more. */
	while (*index < list->count && list->items[*index].digit != 0)
		(*index)++;
	element->secondary = COLLATE_SECONDARY_COMMON;
	element->tertiary = COLLATE_TERTIARY_COMMON;
	return 1;
}

/* Gives the next weight of a level, or 0 at the end (every weight given is above 0). */
static uint32_t
collate_next_weight(
	const struct collate_list *list,
	size_t *index,
	const struct wb_collate_options *options,
	enum collate_level level)
{
	struct collate_element element;
	uint32_t weight;
	uint32_t first_case;
	int more;
	int upper;

	/* The next element that weighs anything at this level. */
	for (;;) {
		more = collate_next_element(list, index, options->numeric, &element);
		if (!more)
			return 0;

		/* The accents. */
		if (level == COLLATE_LEVEL_SECONDARY) {
			if (element.secondary != 0)
				return element.secondary;
			continue;
		}

		/* The case alone, lower first unless the options put upper first. */
		upper = collate_is_upper(element.tertiary);
		first_case = 0;
		if (options->case_first == WB_COLLATE_CASE_UPPER)
			first_case = 1;
		if (level == COLLATE_LEVEL_CASE) {
			if (element.primary == 0)
				continue;
			weight = 2;
			if (upper == (int)first_case)
				weight = 1;
			return weight;
		}

		/* The tertiary weight, with the case above it when the options put one case first. */
		if (element.tertiary == 0)
			continue;
		weight = element.tertiary;
		if (options->language == WB_COLLATE_JAPANESE)
			weight = collate_japanese_tertiary(element.tertiary);
		if (options->case_first != WB_COLLATE_CASE_NONE && upper != (int)first_case)
			weight |= 0x100U;
		return weight;
	}
}

/* Compares one level after the primary of two lists. */
static int
collate_compare_level(
	const struct collate_list *left,
	const struct collate_list *right,
	const struct wb_collate_options *options,
	enum collate_level level)
{
	size_t left_index;
	size_t right_index;
	uint32_t left_weight;
	uint32_t right_weight;

	/* Weight by weight; the shorter of two that agree comes first. */
	left_index = 0;
	right_index = 0;
	for (;;) {
		left_weight = collate_next_weight(left, &left_index, options, level);
		right_weight = collate_next_weight(right, &right_index, options, level);
		if (left_weight < right_weight)
			return -1;
		if (left_weight > right_weight)
			return 1;
		if (left_weight == 0)
			return 0;
	}
}

/* Tells whether a tertiary weight is a capital's. */
static int
collate_is_upper(
	unsigned tertiary)
{
	/* The DUCET's capital and capital compatibility weights. */
	switch (tertiary) {
	case 0x08U:
	case 0x09U:
	case 0x0AU:
	case 0x0BU:
	case 0x0CU:
	case 0x0EU:
	case 0x11U:
	case 0x12U:
	case 0x1DU:
		return 1;
	default:
		break;
	}

	/* Any other is not. */
	return 0;
}

/* Gives a tertiary weight as Japanese sees it: width and kana kind do not count. */
static unsigned
collate_japanese_tertiary(
	unsigned tertiary)
{
	/* The groups that weigh the same. */
	switch (tertiary) {
	case 0x03U:
	case 0x04U:
	case 0x05U:
	case 0x06U:
		return 0x02U;
	case 0x09U:
	case 0x0AU:
	case 0x0BU:
		return 0x08U;
	case 0x0FU:
	case 0x10U:
		return 0x0DU;
	case 0x11U:
	case 0x12U:
	case 0x13U:
		return 0x0EU;
	default:
		break;
	}

	/* The others as they are. */
	return tertiary;
}
