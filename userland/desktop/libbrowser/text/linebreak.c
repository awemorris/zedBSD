/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Where a line may break: a simplified form of UAX #14 for the first pass.
 *
 * A line may break after a space, a zero width space or a soft hyphen (where
 * the layout then shows a hyphen), and between two characters when either is
 * a CJK ideograph, kana or hangul, except before closing punctuation and
 * small kana and after opening punctuation (the basic Japanese kinsoku
 * rules), and except beside a character that glues its neighbors together (a
 * no-break space, a word joiner); after a hyphen, a dash and the like, and
 * before an em dash; with word-break: keep-all, not between two letters.  The
 * full Line_Break classes would come from the Unicode tables.
 */

#include "text/text.h"

/* What stands for a hyphen that may be a minus sign (no code point). */
#define LINEBREAK_MINUS		(0x80000000U | '-')

/* What stands for the second Regional Indicator of a completed flag pair (no code point). */
#define LINEBREAK_RI_PAIR	0x80000001U

/* Inclusive Unicode code point range for binary search in line-break tables. */
struct linebreak_range {
	uint32_t first;
	uint32_t last;
};

/*
 * Hangul line-break classes (UAX #14 LB26): leading, vowel and trailing
 * jamo, and two-jamo or three-jamo precomposed syllables.
 */
enum linebreak_hangul_class {
	LINEBREAK_HANGUL_NONE = 0,
	LINEBREAK_HANGUL_JL,
	LINEBREAK_HANGUL_JV,
	LINEBREAK_HANGUL_JT,
	LINEBREAK_HANGUL_H2,
	LINEBREAK_HANGUL_H3
};

static int linebreak_in_ranges(uint32_t c, const struct linebreak_range *ranges, size_t count);
static int linebreak_is_cjk(uint32_t c);
static int linebreak_is_cjk_letter(uint32_t c);
static int linebreak_is_cj(uint32_t c);
static int linebreak_is_ns(uint32_t c);
static int linebreak_cj_forbids_break(void);
static int linebreak_is_emoji(uint32_t c);
static int linebreak_is_ri(uint32_t c);
static int linebreak_is_emoji_extend(uint32_t c);
static int linebreak_joins_ideograph(uint32_t before, uint32_t after);
static int linebreak_is_fullwidth_sign(uint32_t c);
static int linebreak_is_other_letter(uint32_t c);
static int linebreak_is_ideographic(uint32_t c);
static enum linebreak_hangul_class linebreak_hangul_class(uint32_t c);
static int linebreak_hangul_no_break(enum linebreak_hangul_class before, enum linebreak_hangul_class after);
static int linebreak_no_break_before(uint32_t c, int chinese);
static int linebreak_no_break_after(uint32_t c);
static int linebreak_is_glue(uint32_t c);
static int linebreak_beside_dash(uint32_t before, uint32_t after);
static int linebreak_is_quote(uint32_t c);

/*
 * Tells whether a code point is collapsible whitespace (space, tab or line
 * feed).
 */
int
text_is_space(
	uint32_t code_point)
{
	/* The three whitespace characters of HTML text. */
	if (code_point == 0x20U || code_point == 0x09U || code_point == 0x0aU)
		return 1;

	/* Anything else is not. */
	return 0;
}

/*
 * Tells whether a line may break between two code points; chinese is nonzero
 * when the text of the one before is Chinese.
 */
int
text_break_between(
	uint32_t before,
	uint32_t after,
	int chinese)
{
	int space;
	int cjk_before;
	int cjk_after;
	int forbidden;
	enum linebreak_hangul_class hangul_before;
	enum linebreak_hangul_class hangul_after;

	/* A break after a space or a zero width space. */
	space = text_is_space(before);
	if (space || before == 0x200bU)
		return 1;

	/* Never before closing punctuation, never after opening punctuation. */
	forbidden = linebreak_no_break_before(after, chinese);
	if (forbidden)
		return 0;
	forbidden = linebreak_no_break_after(before);
	if (forbidden)
		return 0;

	/* Never beside a character that glues the text on both of its sides. */
	forbidden = linebreak_is_glue(before);
	if (forbidden)
		return 0;
	forbidden = linebreak_is_glue(after);
	if (forbidden)
		return 0;

	/* After a soft hyphen, where the word may be hyphenated, but not before a space or another soft hyphen that follows one. */
	space = text_is_space(after);
	if (before == 0x00adU && !space && after != 0x00adU)
		return 1;

	/* After a hyphen or a dash, and before an em dash. */
	if (linebreak_beside_dash(before, after))
		return 1;

	/* Never break before emoji modifiers, VS16, or combining enclosing keycap (UAX #14 LB9, LB30b). */
	if (linebreak_is_emoji_extend(after))
		return 0;

	/* Never break inside a two-character Regional Indicator flag pair (UAX #14 LB30a). */
	if (linebreak_is_ri(before) && linebreak_is_ri(after))
		return 0;

	/* Never break inside a Hangul syllable sequence (UAX #14 LB26). */
	hangul_before = linebreak_hangul_class(before);
	hangul_after = linebreak_hangul_class(after);
	forbidden = linebreak_hangul_no_break(hangul_before, hangul_after);
	if (forbidden)
		return 0;

	/* Between CJK, Hangul, or emoji/flag characters, or between one and other text. */
	cjk_before = linebreak_is_cjk(before);
	cjk_after = linebreak_is_cjk(after);
	if (cjk_before || cjk_after ||
	    hangul_before != LINEBREAK_HANGUL_NONE ||
	    hangul_after != LINEBREAK_HANGUL_NONE ||
	    before == LINEBREAK_RI_PAIR ||
	    linebreak_is_ri(before) || linebreak_is_ri(after) ||
	    (before >= 0x1f3fbU && before <= 0x1f3ffU) ||
	    linebreak_is_emoji(before) || linebreak_is_emoji(after)) {
		space = text_is_space(after);
		if (!space && after != '-' && !linebreak_joins_ideograph(before, after))
			return 1;
	}

	/* Elsewhere inside a word there is no break. */
	return 0;
}

/* Gives what stands for a code point before the next: tracks flag pairs, LB9 combining marks, and minus-like hyphens. */
uint32_t
text_break_previous(
	uint32_t before,
	uint32_t code_point)
{
	/* A second Regional Indicator completes a flag pair so a break may follow it. */
	if (linebreak_is_ri(code_point)) {
		if (linebreak_is_ri(before))
			return LINEBREAK_RI_PAIR;
		return code_point;
	}

	/* VS16, the combining enclosing keycap and the tags of a flag inherit the base character's line-break class (UAX #14 LB9). */
	if (code_point == 0xfe0fU || code_point == 0x20e3U || (code_point >= 0xe0020U && code_point <= 0xe007fU))
		return before;
	if (code_point != '-' || (before >= '0' && before <= '9') || ((before | 0x20U) >= 'a' && (before | 0x20U) <= 'z'))
		return code_point;
	return LINEBREAK_MINUS;
}

/*
 * Tells whether a line may break between two code points where words are
 * kept whole (word-break: keep-all): where they may break otherwise, but
 * not between two letters, CJK or not; beside CJK punctuation, after a
 * space and after a zero width space they still may.
 */
int
text_break_keep_all(
	uint32_t before,
	uint32_t after,
	int chinese)
{
	/* Only where a line may break anyway. */
	if (!text_break_between(before, after, chinese))
		return 0;

	/* After a space, a zero width space or a soft hyphen. */
	if (text_is_space(before) || before == 0x200bU || before == 0x00adU)
		return 1;

	/* Beside a dash or CJK punctuation; the letters of a word stay together. */
	if (linebreak_beside_dash(before, after))
		return 1;
	if (linebreak_is_cjk(before) && !linebreak_is_cjk_letter(before))
		return 1;
	if (linebreak_is_cjk(after) && !linebreak_is_cjk_letter(after))
		return 1;
	return 0;
}

/*
 * Tells whether a line may break between two characters of a word that
 * breaks between any letters (word-break: break-all): anywhere but before
 * closing punctuation, after opening punctuation and beside a character
 * that glues.
 */
int
text_break_letters(
	uint32_t before,
	uint32_t after,
	int chinese)
{
	if (linebreak_no_break_before(after, chinese) || linebreak_no_break_after(before))
		return 0;
	if (linebreak_is_glue(before) || linebreak_is_glue(after))
		return 0;
	return 1;
}

/*
 * Tells whether a justified line may grow beside a code point: a CJK
 * ideograph, kana, fullwidth form or CJK punctuation, between which there
 * are no spaces to grow.  Hangul is spaced by words, so it grows only at
 * its spaces.
 */
int
text_justifies_beside(
	uint32_t code_point)
{
	if (code_point >= 0xac00U && code_point <= 0xd7afU)
		return 0;
	return linebreak_is_cjk(code_point);
}

/* Tells whether a code point is a CJK ideograph, kana, hangul or CJK punctuation. */
static int
linebreak_is_cjk(
	uint32_t c)
{
	/* CJK punctuation, hiragana, katakana, katakana phonetic extensions and the halfwidth forms. */
	if (c >= 0x3000U && c <= 0x30ffU)
		return 1;
	if (c >= 0x31f0U && c <= 0x31ffU)
		return 1;
	if (c >= 0xff00U && c <= 0xffefU)
		return 1;

	/* The ideographs and their extensions, and the compatibility ideographs. */
	if (c >= 0x3400U && c <= 0x4dbfU)
		return 1;
	if (c >= 0x4e00U && c <= 0x9fffU)
		return 1;
	if (c >= 0xf900U && c <= 0xfaffU)
		return 1;
	if (c >= 0x20000U && c <= 0x3ffffU)
		return 1;

	/* Hangul syllables. */
	if (c >= 0xac00U && c <= 0xd7afU)
		return 1;

	/* Anything else is not CJK. */
	return 0;
}

/*
 * Emoji code points with UAX #14 Line_Break class ID or EB.
 *
 * Generated from Unicode 15.1.0 data (/usr/share/unicode/emoji/emoji-data.txt
 * Extended_Pictographic intersected with /usr/share/unicode/LineBreak.txt
 * classes ID and EB) by merging contiguous code points into sorted inclusive
 * ranges.
 */
static const struct linebreak_range linebreak_emoji_ranges[] = {
	{ 0x231aU, 0x231bU },
	{ 0x23f0U, 0x23f3U },
	{ 0x2600U, 0x2603U },
	{ 0x2614U, 0x2615U },
	{ 0x2618U, 0x2618U },
	{ 0x261aU, 0x261fU },
	{ 0x2639U, 0x263bU },
	{ 0x2668U, 0x2668U },
	{ 0x267fU, 0x267fU },
	{ 0x26bdU, 0x26c8U },
	{ 0x26cdU, 0x26cdU },
	{ 0x26cfU, 0x26d1U },
	{ 0x26d3U, 0x26d4U },
	{ 0x26d8U, 0x26d9U },
	{ 0x26dcU, 0x26dcU },
	{ 0x26dfU, 0x26e1U },
	{ 0x26eaU, 0x26eaU },
	{ 0x26f1U, 0x26f5U },
	{ 0x26f7U, 0x26faU },
	{ 0x26fdU, 0x2704U },
	{ 0x2708U, 0x270dU },
	{ 0x2764U, 0x2764U },
	{ 0x3030U, 0x3030U },
	{ 0x303dU, 0x303dU },
	{ 0x3297U, 0x3297U },
	{ 0x3299U, 0x3299U },
	{ 0x1f000U, 0x1f0ffU },
	{ 0x1f10dU, 0x1f10fU },
	{ 0x1f16dU, 0x1f16fU },
	{ 0x1f1adU, 0x1f1e5U },
	{ 0x1f201U, 0x1f20fU },
	{ 0x1f21aU, 0x1f21aU },
	{ 0x1f22fU, 0x1f22fU },
	{ 0x1f232U, 0x1f23aU },
	{ 0x1f23cU, 0x1f23fU },
	{ 0x1f249U, 0x1f39bU },
	{ 0x1f39eU, 0x1f3b4U },
	{ 0x1f3b7U, 0x1f3bbU },
	{ 0x1f3bdU, 0x1f3faU },
	{ 0x1f400U, 0x1f49fU },
	{ 0x1f4a1U, 0x1f4a1U },
	{ 0x1f4a3U, 0x1f4a3U },
	{ 0x1f4a5U, 0x1f4aeU },
	{ 0x1f4b0U, 0x1f4b0U },
	{ 0x1f4b3U, 0x1f4ffU },
	{ 0x1f507U, 0x1f516U },
	{ 0x1f525U, 0x1f531U },
	{ 0x1f54aU, 0x1f5d3U },
	{ 0x1f5dcU, 0x1f5f3U },
	{ 0x1f5faU, 0x1f64fU },
	{ 0x1f680U, 0x1f6ffU },
	{ 0x1f774U, 0x1f77fU },
	{ 0x1f7d5U, 0x1f7ffU },
	{ 0x1f80cU, 0x1f80fU },
	{ 0x1f848U, 0x1f84fU },
	{ 0x1f85aU, 0x1f85fU },
	{ 0x1f888U, 0x1f88fU },
	{ 0x1f8aeU, 0x1f8ffU },
	{ 0x1f90cU, 0x1f93aU },
	{ 0x1f93cU, 0x1f945U },
	{ 0x1f947U, 0x1f9ffU },
	{ 0x1fa54U, 0x1faffU },
	{ 0x1fc00U, 0x1fffdU }
};

/* Tells whether a code point is an emoji with ideographic or emoji-base line-break behavior. */
static int
linebreak_is_emoji(
	uint32_t c)
{
	size_t low;
	size_t high;
	size_t mid;

	/* Rejects code points below the lowest range quickly. */
	if (c < 0x231aU)
		return 0;

	/* Binary search over the sorted Unicode ranges. */
	low = 0U;
	high = sizeof(linebreak_emoji_ranges) / sizeof(linebreak_emoji_ranges[0]);
	while (low < high) {
		mid = low + (high - low) / 2U;
		if (c < linebreak_emoji_ranges[mid].first)
			high = mid;
		else if (c > linebreak_emoji_ranges[mid].last)
			low = mid + 1U;
		else
			return 1;
	}

	/* Not in the emoji table. */
	return 0;
}

/* Tells whether a code point is a Unicode Regional Indicator symbol. */
static int
linebreak_is_ri(
	uint32_t c)
{
	return c >= 0x1f1e6U && c <= 0x1f1ffU;
}

/* Tells whether a code point extends an emoji sequence and must not break before it. */
static int
linebreak_is_emoji_extend(
	uint32_t c)
{
	if (c >= 0x1f3fbU && c <= 0x1f3ffU)
		return 1;
	if (c == 0xfe0fU || c == 0x20e3U || (c >= 0xe0020U && c <= 0xe007fU))
		return 1;
	return 0;
}

/*
 * Tells whether an ideograph or an emoji stays with the character beside it:
 * a quotation mark on either side (UAX #14 LB19), a vertical bar or a zero
 * width space after it (LB21, LB7), a currency, plus or backslash sign before
 * it and a percent, degree or cent sign after it (LB23a).  A fullwidth
 * currency or percent sign also stays with a letter or digit that is not CJK,
 * on either side.
 */
static int
linebreak_joins_ideograph(
	uint32_t before,
	uint32_t after)
{
	int sign_before;
	int sign_after;
	int letter_before;
	int letter_after;

	/* The marks that stay whatever is on the other side. */
	if (linebreak_is_quote(before) || linebreak_is_quote(after) || after == '|' || after == 0x200bU)
		return 1;

	/* A fullwidth sign beside a letter or digit of another script. */
	sign_before = linebreak_is_fullwidth_sign(before);
	sign_after = linebreak_is_fullwidth_sign(after);
	letter_before = linebreak_is_other_letter(before);
	letter_after = linebreak_is_other_letter(after);
	if ((sign_before && letter_after) || (letter_before && sign_after))
		return 1;

	/* The signs before a number, and those after one. */
	switch (before) {
	case '$':
	case '+':
	case '\\':
	case 0x00a3U:	/* pound sign */
	case 0x00a5U:	/* yen sign */
	case 0x20acU:	/* euro sign */
	case 0xff04U:	/* fullwidth dollar sign */
	case 0xffe1U:	/* fullwidth pound sign */
	case 0xffe5U:	/* fullwidth yen sign */
	case 0xffe6U:	/* fullwidth won sign */
		return linebreak_is_ideographic(after);
	default:
		break;
	}
	switch (after) {
	case '%':
	case 0x00a2U:	/* cent sign */
	case 0x00b0U:	/* degree sign */
	case 0x2030U:	/* per mille sign */
	case 0xff05U:	/* fullwidth percent sign */
	case 0xffe0U:	/* fullwidth cent sign */
	case 0x2103U:	/* degree celsius */
		return linebreak_is_ideographic(before);
	default:
		break;
	}

	/* Nothing else keeps them together. */
	return 0;
}

/* Tells whether a code point is a fullwidth currency or percent sign. */
static int
linebreak_is_fullwidth_sign(
	uint32_t c)
{
	/* The fullwidth dollar and percent signs, and the fullwidth cent, pound, yen and won signs. */
	return c == 0xff04U || c == 0xff05U || c == 0xffe0U || c == 0xffe1U || c == 0xffe5U || c == 0xffe6U;
}

/* Tells whether a code point is a letter or digit that is not CJK: an ASCII one, or one from U+00C0 to U+1FFF. */
static int
linebreak_is_other_letter(
	uint32_t c)
{
	/* The ASCII digits and letters. */
	if ((c >= '0' && c <= '9') || ((c | 0x20U) >= 'a' && (c | 0x20U) <= 'z'))
		return 1;

	/* The letters of the other scripts below the CJK blocks. */
	return c >= 0x00c0U && c <= 0x1fffU;
}

/* Tells whether a code point is an ideograph, a kana, a hangul syllable or an emoji with its modifier (not a flag's half). */
static int
linebreak_is_ideographic(
	uint32_t c)
{
	return linebreak_is_cjk_letter(c) || linebreak_hangul_class(c) != LINEBREAK_HANGUL_NONE || linebreak_is_emoji(c) ||
	    (c >= 0x1f3fbU && c <= 0x1f3ffU);
}

/* Tells whether a CJK code point is a letter (an ideograph, kana, hangul or a fullwidth letter or digit), not punctuation. */
static int
linebreak_is_cjk_letter(
	uint32_t c)
{
	/* The iteration and closing marks, hiragana and katakana (not the double hyphen and the middle dot). */
	if ((c >= 0x3005U && c <= 0x3007U) || c == 0x303bU)
		return 1;
	if (c == 0x30a0U || c == 0x30fbU)
		return 0;
	if (c >= 0x3041U && c <= 0x30ffU)
		return 1;

	/* The fullwidth digits and Latin letters, and the halfwidth katakana. */
	if ((c >= 0xff10U && c <= 0xff19U) || (c >= 0xff21U && c <= 0xff3aU) || (c >= 0xff41U && c <= 0xff5aU))
		return 1;
	if (c >= 0xff66U && c <= 0xff9fU)
		return 1;

	/* The ideographs and hangul (all of the rest of what is CJK outside the punctuation blocks). */
	if (c >= 0x3000U && c <= 0x303fU)
		return 0;
	if (c >= 0xff00U && c <= 0xffefU)
		return 0;
	return linebreak_is_cjk(c);
}

/* Classifies a code point into its UAX #14 Hangul jamo or syllable class. */
static enum linebreak_hangul_class
linebreak_hangul_class(
	uint32_t c)
{
	/* Leading jamo (Hangul Jamo and Hangul Jamo Extended-A). */
	if ((c >= 0x1100U && c <= 0x115fU) || (c >= 0xa960U && c <= 0xa97cU))
		return LINEBREAK_HANGUL_JL;

	/* Vowel jamo (Hangul Jamo and Hangul Jamo Extended-B). */
	if ((c >= 0x1160U && c <= 0x11a7U) || (c >= 0xd7b0U && c <= 0xd7c6U))
		return LINEBREAK_HANGUL_JV;

	/* Trailing jamo (Hangul Jamo and Hangul Jamo Extended-B). */
	if ((c >= 0x11a8U && c <= 0x11ffU) || (c >= 0xd7cbU && c <= 0xd7fbU))
		return LINEBREAK_HANGUL_JT;

	/* Precomposed Hangul syllables: H2 without trailing jamo, H3 with one. */
	if (c >= 0xac00U && c <= 0xd7a3U) {
		if ((c - 0xac00U) % 28U == 0U)
			return LINEBREAK_HANGUL_H2;
		return LINEBREAK_HANGUL_H3;
	}

	/* Anything else is not a Hangul jamo or precomposed syllable. */
	return LINEBREAK_HANGUL_NONE;
}

/* Tells whether UAX #14 LB26 forbids breaking between two Hangul classes. */
static int
linebreak_hangul_no_break(
	enum linebreak_hangul_class before,
	enum linebreak_hangul_class after)
{
	/* JL does not break before JL, JV, H2 or H3. */
	if (before == LINEBREAK_HANGUL_JL) {
		if (after == LINEBREAK_HANGUL_JL ||
		    after == LINEBREAK_HANGUL_JV ||
		    after == LINEBREAK_HANGUL_H2 ||
		    after == LINEBREAK_HANGUL_H3)
			return 1;
		return 0;
	}

	/* JV and H2 do not break before JV or JT. */
	if (before == LINEBREAK_HANGUL_JV || before == LINEBREAK_HANGUL_H2) {
		if (after == LINEBREAK_HANGUL_JV || after == LINEBREAK_HANGUL_JT)
			return 1;
		return 0;
	}

	/* JT and H3 do not break before JT. */
	if (before == LINEBREAK_HANGUL_JT || before == LINEBREAK_HANGUL_H3) {
		if (after == LINEBREAK_HANGUL_JT)
			return 1;
		return 0;
	}

	/* All other pairs are not forbidden by LB26. */
	return 0;
}

/*
 * UAX #14 Line_Break class CJ (Conditional Japanese Starter).
 *
 * Generated from Unicode 15.1.0 /usr/share/unicode/LineBreak.txt (class CJ)
 * by merging contiguous code points into sorted inclusive ranges.
 */
static const struct linebreak_range linebreak_cj_ranges[] = {
	{ 0x3041U, 0x3041U },
	{ 0x3043U, 0x3043U },
	{ 0x3045U, 0x3045U },
	{ 0x3047U, 0x3047U },
	{ 0x3049U, 0x3049U },
	{ 0x3063U, 0x3063U },
	{ 0x3083U, 0x3083U },
	{ 0x3085U, 0x3085U },
	{ 0x3087U, 0x3087U },
	{ 0x308eU, 0x308eU },
	{ 0x3095U, 0x3096U },
	{ 0x30a1U, 0x30a1U },
	{ 0x30a3U, 0x30a3U },
	{ 0x30a5U, 0x30a5U },
	{ 0x30a7U, 0x30a7U },
	{ 0x30a9U, 0x30a9U },
	{ 0x30c3U, 0x30c3U },
	{ 0x30e3U, 0x30e3U },
	{ 0x30e5U, 0x30e5U },
	{ 0x30e7U, 0x30e7U },
	{ 0x30eeU, 0x30eeU },
	{ 0x30f5U, 0x30f6U },
	{ 0x30fcU, 0x30fcU },
	{ 0x31f0U, 0x31ffU },
	{ 0xff67U, 0xff70U },
	{ 0x1b132U, 0x1b132U },
	{ 0x1b150U, 0x1b152U },
	{ 0x1b155U, 0x1b155U },
	{ 0x1b164U, 0x1b167U }
};

/*
 * UAX #14 Line_Break class NS (Nonstarter).
 *
 * Generated from Unicode 15.1.0 /usr/share/unicode/LineBreak.txt (class NS)
 * by merging contiguous code points into sorted inclusive ranges.
 */
static const struct linebreak_range linebreak_ns_ranges[] = {
	{ 0x17d6U, 0x17d6U },
	{ 0x203cU, 0x203dU },
	{ 0x2047U, 0x2049U },
	{ 0x3005U, 0x3005U },
	{ 0x301cU, 0x301cU },
	{ 0x303bU, 0x303cU },
	{ 0x309bU, 0x309eU },
	{ 0x30a0U, 0x30a0U },
	{ 0x30fbU, 0x30fbU },
	{ 0x30fdU, 0x30feU },
	{ 0xa015U, 0xa015U },
	{ 0xfe54U, 0xfe55U },
	{ 0xff1aU, 0xff1bU },
	{ 0xff65U, 0xff65U },
	{ 0xff9eU, 0xff9fU },
	{ 0x16fe0U, 0x16fe3U },
	{ 0x1f679U, 0x1f67bU }
};

/* Tells whether a code point falls in a sorted inclusive range table. */
static int
linebreak_in_ranges(
	uint32_t c,
	const struct linebreak_range *ranges,
	size_t count)
{
	size_t low;
	size_t high;
	size_t mid;

	/* Rejects code points outside the table's endpoints in constant time. */
	if (count == 0U || c < ranges[0].first || c > ranges[count - 1U].last)
		return 0;

	/* Binary search over the sorted inclusive range table. */
	low = 0U;
	high = count;
	while (low < high) {
		mid = low + (high - low) / 2U;
		if (c < ranges[mid].first)
			high = mid;
		else if (c > ranges[mid].last)
			low = mid + 1U;
		else
			return 1;
	}

	/* Succeeded: the code point is not in the table. */
	return 0;
}

/* Tells whether a code point belongs to UAX #14 Line_Break class CJ. */
static int
linebreak_is_cj(
	uint32_t c)
{
	size_t count;
	int found;

	/* Searches the sorted UAX #14 CJ range table. */
	count = sizeof(linebreak_cj_ranges) / sizeof(linebreak_cj_ranges[0]);
	found = linebreak_in_ranges(c, linebreak_cj_ranges, count);

	/* Reports whether the code point is a conditional Japanese starter. */
	return found;
}

/* Tells whether a code point belongs to UAX #14 Line_Break class NS. */
static int
linebreak_is_ns(
	uint32_t c)
{
	size_t count;
	int found;

	/* Searches the sorted UAX #14 NS range table. */
	count = sizeof(linebreak_ns_ranges) / sizeof(linebreak_ns_ranges[0]);
	found = linebreak_in_ranges(c, linebreak_ns_ranges, count);

	/* Reports whether the code point is a nonstarter. */
	return found;
}

/*
 * Reports whether UAX #14 class CJ forbids a break before it under the active
 * line-break strictness (CSS Text 3 section 5.3).
 *
 * Under auto, normal and loose, CJ is treated as ID so breaks before small
 * kana and the prolonged sound mark are allowed; only strict treats CJ as NS.
 */
static int
linebreak_cj_forbids_break(void)
{
	/* Default auto/normal strictness allows breaks before CJ characters. */
	return 0;
}

/*
 * Tells whether a line may not break before a code point (UAX #14 NS, CL, EX, and conditional CJ).  In Chinese text CSS
 * Text allows a break before the wave dash (U+301C) and the katakana-hiragana double hyphen (U+30A0).
 */
static int
linebreak_no_break_before(
	uint32_t c,
	int chinese)
{
	int is_ns;
	int is_cj;
	int forbid_cj;

	/* Fast path for ASCII closing punctuation and infix separators. */
	if (c < 0x80U) {
		switch (c) {
		case '!':
		case '?':
		case ',':
		case '.':
		case '/':
		case ':':
		case ';':
		case ')':
		case ']':
		case '}':
			return 1;
		default:
			return 0;
		}
	}

	/* The two nonstarters Chinese text lets a line begin with. */
	if (chinese && (c == 0x301cU || c == 0x30a0U))
		return 0;

	/* UAX #14 LB21 forbids breaks before NS (nonstarters). */
	is_ns = linebreak_is_ns(c);
	if (is_ns)
		return 1;

	/* UAX #14 CJ is resolved to NS or ID by the single CJ policy point. */
	is_cj = linebreak_is_cj(c);
	if (is_cj) {
		forbid_cj = linebreak_cj_forbids_break();
		return forbid_cj;
	}

	/* Closing punctuation, fullwidth exclamation/interrogation, and non-starting dashes. */
	switch (c) {
	case 0x3001U:	/* 、 */
	case 0x3002U:	/* 。 */
	case 0xff0cU:	/* ， */
	case 0xff0eU:	/* ． */
	case 0x300dU:	/* 」 */
	case 0x300fU:	/* 』 */
	case 0xff09U:	/* ） */
	case 0x3015U:	/* 〕 */
	case 0x3011U:	/* 】 */
	case 0xff01U:	/* ！ */
	case 0xff1fU:	/* ？ */
	case 0x2010U:	/* hyphen */
	case 0x2013U:	/* en dash */
	case 0x2026U:	/* horizontal ellipsis */
		return 1;
	default:
		return 0;
	}
}

/* Tells whether a line may not break after a code point (opening punctuation). */
static int
linebreak_no_break_after(
	uint32_t c)
{
	/* The characters a Japanese line must not end with. */
	switch (c) {
	case 0x300cU:	/* 「 */
	case 0x300eU:	/* 『 */
	case 0xff08U:	/* （ */
	case 0x3014U:	/* 〔 */
	case 0x3010U:	/* 【 */
	case '(':
	case '[':
	case '{':
		return 1;
	default:
		return 0;
	}
}

/*
 * Tells whether a code point keeps a line from breaking on either side of it:
 * the glue, the word joiners and the zero width joiner of UAX #14 (LB8a, LB11,
 * LB12, LB12a).
 */
static int
linebreak_is_glue(
	uint32_t c)
{
	/* The no-break spaces and hyphen, the joiners, and the marks that tie two letters. */
	switch (c) {
	case 0x00a0U:	/* no-break space */
	case 0x034fU:	/* combining grapheme joiner */
	case 0x0f08U:	/* Tibetan mark sbrul shad */
	case 0x0f0cU:	/* Tibetan mark delimiter tsheg bstar */
	case 0x0f12U:	/* Tibetan mark rgya gram shad */
	case 0x180eU:	/* Mongolian vowel separator */
	case 0x2007U:	/* figure space */
	case 0x200dU:	/* zero width joiner */
	case 0x2011U:	/* non-breaking hyphen */
	case 0x202fU:	/* narrow no-break space */
	case 0x2060U:	/* word joiner */
	case 0xfeffU:	/* zero width no-break space */
		return 1;
	default:
		return 0;
	}
}

/* Tells whether a line may break after a hyphen, a dash, a space of a set width, an ellipsis or a question mark, or before an em dash. */
static int
linebreak_beside_dash(
	uint32_t before,
	uint32_t after)
{
	/* A quotation mark stays with the text on either side of it, and a space with the text before it. */
	if (text_is_space(after) || linebreak_is_quote(before) || linebreak_is_quote(after))
		return 0;

	/* A hyphen stays with a dollar sign after it, and one that may be a minus sign with a digit. */
	if (before == '-' || before == LINEBREAK_MINUS)
		return after != '$' && (before == '-' || after < '0' || after > '9');
	if ((before >= 0x2000U && before <= 0x200aU) || (before >= 0x2010U && before <= 0x2013U) || before == 0x2026U || before == '?')
		return 1;

	/* On both sides of an em dash, but not between two. */
	return (before == 0x2014U) != (after == 0x2014U);
}

/* Tells whether a character is a quotation mark: a straight, a curly or an angle one. */
static int
linebreak_is_quote(
	uint32_t c)
{
	return c == '"' || c == '\'' || c == 0xabU || c == 0xbbU || (c >= 0x2018U && c <= 0x201fU) || c == 0x2039U || c == 0x203aU;
}
