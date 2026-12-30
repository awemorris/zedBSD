/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unicode's case mappings (the full mappings of SpecialCasing first, then
 * the simple ones of UnicodeData) and the Cased and Case_Ignorable
 * properties, looked up in the generated tables by binary search.
 */

#include "base/unicode.h"

static const struct wb_case_simple *unicode_find_simple(const struct wb_case_simple *table, size_t count, uint32_t code_point);
static const struct wb_case_full *unicode_find_full(const struct wb_case_full *table, size_t count, uint32_t code_point);
static int unicode_in_ranges(const struct wb_code_range *table, size_t count, uint32_t code_point);

/* A range of code points of one class; code points in no range are left-to-right. */
struct wb_bidi_range {
	uint32_t first;
	uint32_t last;
	unsigned char bidi;
};

/*
 * Maps a code point to lower or upper case (the full mapping, context-free);
 * stores the code points and reports how many (the code point itself when
 * it has no mapping).
 */
unsigned
wb_case_map(
	uint32_t code_point,
	int upper,
	uint32_t mapped[WB_CASE_MAX])
{
	const struct wb_case_full *full;
	const struct wb_case_simple *simple;
	unsigned index;

	/* A full mapping of SpecialCasing. */
	if (upper) {
		full = unicode_find_full(wb_case_upper_full, wb_case_upper_full_count, code_point);
	} else {
		full = unicode_find_full(wb_case_lower_full, wb_case_lower_full_count, code_point);
	}

	/* Found: its code points. */
	if (full != NULL) {
		for (index = 0; index < full->count; index++)
			mapped[index] = full->points[index];
		return full->count;
	}

	/* A simple mapping. */
	if (upper) {
		simple = unicode_find_simple(wb_case_upper, wb_case_upper_count, code_point);
	} else {
		simple = unicode_find_simple(wb_case_lower, wb_case_lower_count, code_point);
	}

	/* Found: its one code point. */
	if (simple != NULL) {
		mapped[0] = simple->mapping;
		return 1;
	}

	/* No mapping: the code point itself. */
	mapped[0] = code_point;
	return 1;
}

/*
 * Tells whether a code point is cased (a letter with case).
 */
int
wb_case_is_cased(
	uint32_t code_point)
{
	int found;

	/* In the ranges. */
	found = unicode_in_ranges(wb_case_cased, wb_case_cased_count, code_point);
	if (found)
		return 1;

	/* Not cased. */
	return 0;
}

/*
 * Tells whether a code point is case-ignorable (skipped by the final
 * sigma rule's look around).
 */
int
wb_case_is_ignorable(
	uint32_t code_point)
{
	int found;

	/* In the ranges. */
	found = unicode_in_ranges(wb_case_ignorable, wb_case_ignorable_count, code_point);
	if (found)
		return 1;

	/* Not ignorable. */
	return 0;
}

/*
 * Maps a code point to its titlecase (the simple mapping): the upper case,
 * but for the digraphs that have a titlecase letter of their own and the
 * Georgian Mkhedruli letters, which are their own titlecase.
 */
uint32_t
wb_case_title(
	uint32_t code_point)
{
	const struct wb_case_simple *simple;

	/* DZ with caron, LJ, NJ: each of the three is titlecased to the middle one. */
	if (code_point >= 0x01c4U && code_point <= 0x01ccU)
		return 0x01c5U + (code_point - 0x01c4U) / 3U * 3U;

	/* DZ. */
	if (code_point >= 0x01f1U && code_point <= 0x01f3U)
		return 0x01f2U;

	/* Mkhedruli. */
	if ((code_point >= 0x10d0U && code_point <= 0x10faU) || (code_point >= 0x10fdU && code_point <= 0x10ffU))
		return code_point;

	/* The simple upper case, or the code point itself. */
	simple = unicode_find_simple(wb_case_upper, wb_case_upper_count, code_point);
	if (simple != NULL)
		return simple->mapping;
	return code_point;
}

/*
 * Maps a code point to its upper case (the simple mapping of one code point to
 * one), or to itself when it has none.
 */
uint32_t
wb_case_upper_simple(
	uint32_t code_point)
{
	const struct wb_case_simple *simple;

	/* The simple upper case, or the code point itself. */
	simple = unicode_find_simple(wb_case_upper, wb_case_upper_count, code_point);
	if (simple != NULL)
		return simple->mapping;

	/* Succeeded: it has none. */
	return code_point;
}

/* Finds a code point's simple mapping in a sorted table. */
static const struct wb_case_simple *
unicode_find_simple(
	const struct wb_case_simple *table,
	size_t count,
	uint32_t code_point)
{
	size_t low;
	size_t high;
	size_t middle;

	/* Halving the range that could hold it. */
	low = 0;
	high = count;
	while (low < high) {
		middle = low + (high - low) / 2U;
		if (table[middle].code_point == code_point)
			return &table[middle];
		if (table[middle].code_point < code_point) {
			low = middle + 1U;
		} else {
			high = middle;
		}
	}

	/* Not in the table. */
	return NULL;
}

/* Finds a code point's full mapping in a sorted table. */
static const struct wb_case_full *
unicode_find_full(
	const struct wb_case_full *table,
	size_t count,
	uint32_t code_point)
{
	size_t low;
	size_t high;
	size_t middle;

	/* Halving the range that could hold it. */
	low = 0;
	high = count;
	while (low < high) {
		middle = low + (high - low) / 2U;
		if (table[middle].code_point == code_point)
			return &table[middle];
		if (table[middle].code_point < code_point) {
			low = middle + 1U;
		} else {
			high = middle;
		}
	}

	/* Not in the table. */
	return NULL;
}

/* Tells whether a code point is in one of a sorted table's ranges. */
static int
unicode_in_ranges(
	const struct wb_code_range *table,
	size_t count,
	uint32_t code_point)
{
	size_t low;
	size_t high;
	size_t middle;

	/* Halving the range of ranges that could hold it. */
	low = 0;
	high = count;
	while (low < high) {
		middle = low + (high - low) / 2U;
		if (code_point < table[middle].first) {
			high = middle;
		} else if (code_point > table[middle].last) {
			low = middle + 1U;
		} else {
			return 1;
		}
	}

	/* In none. */
	return 0;
}

/*
 * A compact form of the Unicode bidirectional classes: the strong
 * right-to-left blocks, the European digits, and the neutral blocks; enough to
 * order lines that hold left-to-right text and numbers.  The explicit
 * embedding and isolate controls (U+202A to U+202E, U+2066 to U+2069) are
 * neutral here.  The Arabic-Indic digits are Arabic numbers (AN) and the
 * extended ones European digits, as in the Unicode data; the other characters
 * of the right-to-left blocks, their marks too, are right-to-left.
 */
static const struct wb_bidi_range wb_bidi_ranges[] = {
	{ 0x0000U, 0x002FU, WB_BIDI_NEUTRAL },
	{ 0x0030U, 0x0039U, WB_BIDI_NUMBER },
	{ 0x003AU, 0x0040U, WB_BIDI_NEUTRAL },
	{ 0x005BU, 0x0060U, WB_BIDI_NEUTRAL },
	{ 0x007BU, 0x00A9U, WB_BIDI_NEUTRAL },
	{ 0x00ABU, 0x00B1U, WB_BIDI_NEUTRAL },
	{ 0x00B2U, 0x00B3U, WB_BIDI_NUMBER },
	{ 0x00B4U, 0x00B4U, WB_BIDI_NEUTRAL },
	{ 0x00B6U, 0x00B8U, WB_BIDI_NEUTRAL },
	{ 0x00B9U, 0x00B9U, WB_BIDI_NUMBER },
	{ 0x00BBU, 0x00BFU, WB_BIDI_NEUTRAL },
	{ 0x00D7U, 0x00D7U, WB_BIDI_NEUTRAL },
	{ 0x00F7U, 0x00F7U, WB_BIDI_NEUTRAL },
	{ 0x02B9U, 0x036FU, WB_BIDI_NEUTRAL },
	{ 0x0374U, 0x0375U, WB_BIDI_NEUTRAL },
	{ 0x037EU, 0x037EU, WB_BIDI_NEUTRAL },
	{ 0x0384U, 0x0385U, WB_BIDI_NEUTRAL },
	{ 0x0387U, 0x0387U, WB_BIDI_NEUTRAL },
	{ 0x03F6U, 0x03F6U, WB_BIDI_NEUTRAL },
	{ 0x0483U, 0x0489U, WB_BIDI_NEUTRAL },
	{ 0x058AU, 0x058AU, WB_BIDI_NEUTRAL },
	{ 0x058DU, 0x058FU, WB_BIDI_NEUTRAL },
	{ 0x0590U, 0x05FFU, WB_BIDI_RIGHT },
	{ 0x0600U, 0x0605U, WB_BIDI_ARABIC },
	{ 0x0606U, 0x0608U, WB_BIDI_RIGHT },
	{ 0x0609U, 0x060AU, WB_BIDI_NEUTRAL },
	{ 0x060BU, 0x060BU, WB_BIDI_RIGHT },
	{ 0x060CU, 0x060CU, WB_BIDI_NEUTRAL },
	{ 0x060DU, 0x065FU, WB_BIDI_RIGHT },
	{ 0x0660U, 0x0669U, WB_BIDI_ARABIC },
	{ 0x066AU, 0x066AU, WB_BIDI_NEUTRAL },
	{ 0x066BU, 0x066CU, WB_BIDI_ARABIC },
	{ 0x066DU, 0x06DCU, WB_BIDI_RIGHT },
	{ 0x06DDU, 0x06DDU, WB_BIDI_ARABIC },
	{ 0x06DEU, 0x06EFU, WB_BIDI_RIGHT },
	{ 0x06F0U, 0x06F9U, WB_BIDI_NUMBER },
	{ 0x06FAU, 0x08E1U, WB_BIDI_RIGHT },
	{ 0x08E2U, 0x08E2U, WB_BIDI_ARABIC },
	{ 0x08E3U, 0x08FFU, WB_BIDI_RIGHT },
	{ 0x1680U, 0x1680U, WB_BIDI_NEUTRAL },
	{ 0x2000U, 0x200DU, WB_BIDI_NEUTRAL },
	{ 0x200FU, 0x200FU, WB_BIDI_RIGHT },
	{ 0x2010U, 0x206FU, WB_BIDI_NEUTRAL },
	{ 0x2070U, 0x2070U, WB_BIDI_NUMBER },
	{ 0x2072U, 0x2073U, WB_BIDI_NEUTRAL },
	{ 0x2074U, 0x2079U, WB_BIDI_NUMBER },
	{ 0x207AU, 0x207EU, WB_BIDI_NEUTRAL },
	{ 0x2080U, 0x2089U, WB_BIDI_NUMBER },
	{ 0x208AU, 0x208FU, WB_BIDI_NEUTRAL },
	{ 0x209DU, 0x215FU, WB_BIDI_NEUTRAL },
	{ 0x2189U, 0x2487U, WB_BIDI_NEUTRAL },
	{ 0x2488U, 0x249BU, WB_BIDI_NUMBER },
	{ 0x24EAU, 0x27FFU, WB_BIDI_NEUTRAL },
	{ 0x2900U, 0x2BFFU, WB_BIDI_NEUTRAL },
	{ 0x2CE5U, 0x2CEAU, WB_BIDI_NEUTRAL },
	{ 0x2CF9U, 0x2CFFU, WB_BIDI_NEUTRAL },
	{ 0x2E00U, 0x3004U, WB_BIDI_NEUTRAL },
	{ 0x3008U, 0x3020U, WB_BIDI_NEUTRAL },
	{ 0x302AU, 0x3030U, WB_BIDI_NEUTRAL },
	{ 0x3036U, 0x3037U, WB_BIDI_NEUTRAL },
	{ 0x303DU, 0x303FU, WB_BIDI_NEUTRAL },
	{ 0x3099U, 0x309CU, WB_BIDI_NEUTRAL },
	{ 0x30A0U, 0x30A0U, WB_BIDI_NEUTRAL },
	{ 0x30FBU, 0x30FBU, WB_BIDI_NEUTRAL },
	{ 0x31C0U, 0x31EFU, WB_BIDI_NEUTRAL },
	{ 0x4DC0U, 0x4DFFU, WB_BIDI_NEUTRAL },
	{ 0xA490U, 0xA4CFU, WB_BIDI_NEUTRAL },
	{ 0xA700U, 0xA721U, WB_BIDI_NEUTRAL },
	{ 0xA788U, 0xA788U, WB_BIDI_NEUTRAL },
	{ 0xD800U, 0xDFFFU, WB_BIDI_NEUTRAL },
	{ 0xFB1DU, 0xFDFFU, WB_BIDI_RIGHT },
	{ 0xFE00U, 0xFE6FU, WB_BIDI_NEUTRAL },
	{ 0xFE70U, 0xFEFEU, WB_BIDI_RIGHT },
	{ 0xFEFFU, 0xFF0FU, WB_BIDI_NEUTRAL },
	{ 0xFF10U, 0xFF19U, WB_BIDI_NUMBER },
	{ 0xFF1AU, 0xFF20U, WB_BIDI_NEUTRAL },
	{ 0xFF3BU, 0xFF40U, WB_BIDI_NEUTRAL },
	{ 0xFF5BU, 0xFF65U, WB_BIDI_NEUTRAL },
	{ 0xFFE0U, 0xFFFFU, WB_BIDI_NEUTRAL },
	{ 0x10800U, 0x10E5FU, WB_BIDI_RIGHT },
	{ 0x10E60U, 0x10E7EU, WB_BIDI_ARABIC },
	{ 0x10E7FU, 0x10FFFU, WB_BIDI_RIGHT },
	{ 0x1E800U, 0x1EFFFU, WB_BIDI_RIGHT },
	{ 0x1F000U, 0x1FBFFU, WB_BIDI_NEUTRAL },
	{ 0xE0000U, 0xE0FFFU, WB_BIDI_NEUTRAL },
};

/* The bidirectional class of a code point; what no range holds is left-to-right. */
int
wb_bidi_class(uint32_t code_point)
{
	size_t low;
	size_t high;
	size_t middle;

	low = 0;
	high = sizeof(wb_bidi_ranges) / sizeof(wb_bidi_ranges[0]);
	while (low < high) {
		middle = low + (high - low) / 2U;
		if (code_point < wb_bidi_ranges[middle].first)
			high = middle;
		else if (code_point > wb_bidi_ranges[middle].last)
			low = middle + 1U;
		else
			return wb_bidi_ranges[middle].bidi;
	}
	return WB_BIDI_LEFT;
}
