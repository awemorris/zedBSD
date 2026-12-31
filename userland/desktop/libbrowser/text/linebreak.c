/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Where a line may break: UAX #14 adjacent two-character line-breaking rules
 * (Unicode 15.1.0) with CSS Text Level 3 section 5.3 adjustments.
 *
 * Omitted UAX #14 rules: general LB9 combining marks, LB15a, LB15b, LB20a,
 * LB28a, and multi-character lookahead rules (including full LB25).
 *
 * Both-ASCII pairs use the dedicated ASCII path before the Unicode class
 * table.  Breaks after collapsible whitespace and zero width space are
 * allowed directly, and quotation marks matched by linebreak_is_quote stay
 * with their neighbors, but outside a pair of them with East Asian
 * characters on both sides a line may break (LB19a).  Other pairs are classified from Unicode 15.1.0
 * LineBreak.txt and EastAsianWidth.txt tables and decided by adjacent
 * two-character UAX #14 rules.
 *
 * Thai and Lao write no spaces between words (UAX #14 class SA).  No
 * dictionary is held: their letters break between the clusters of their
 * writing (a leading vowel with its consonant, the vowels and tone marks with
 * theirs), so a line may break inside a word at such a boundary.
 */

#include "text/linebreak.h"
#include "text/text.h"

/* What stands for a hyphen that may be a minus sign (no code point). */
#define LINEBREAK_MINUS		(0x80000000U | '-')

/* What stands for the second Regional Indicator of a completed flag pair (no code point). */
#define LINEBREAK_RI_PAIR	0x80000001U

/* Bit ORed into a separator or closing mark preceded by a numeric sequence (UAX #14 LB25). */
#define LINEBREAK_NU_FLAG	0x40000000U

/* Bit ORed into an opening quotation mark with an East Asian character after it, or a closing one with such a one before it (UAX #14 LB19a). */
#define LINEBREAK_QUOTE_FLAG	0x20000000U

static uint32_t linebreak_strip_flags(uint32_t c);
static int linebreak_has_nu_flag(uint32_t c);
static enum linebreak_class linebreak_class_of(uint32_t c);
static int linebreak_ascii_no_break_before(uint32_t c);
static int linebreak_ascii_opens_after(uint32_t c);
static int linebreak_ascii_break_between(uint32_t before, uint32_t after);
static int linebreak_pair_breaks(uint32_t before, uint32_t after, int nu_ctx, int flags);
static int linebreak_is_hangul(enum linebreak_class cls);
static int linebreak_hangul_no_break(enum linebreak_class before, enum linebreak_class after);
static int linebreak_cj_forbids_break(int flags);
static int linebreak_is_iteration_mark(uint32_t c);
static int linebreak_is_loose_hyphen(uint32_t c);
static int linebreak_is_loose_centered(uint32_t c);
static int linebreak_is_loose_prefix(uint32_t c);
static int linebreak_is_loose_postfix(uint32_t c);
static int linebreak_allows_wave_hyphen(int flags);
static int linebreak_is_cjk(uint32_t c);
static int linebreak_is_cjk_letter(uint32_t c);
static int linebreak_is_ri(uint32_t c);
static int linebreak_no_break_before(uint32_t c, int flags);
static int linebreak_no_break_after(uint32_t c);
static int linebreak_is_glue(uint32_t c);
static int linebreak_beside_dash(uint32_t before, uint32_t after);
static int linebreak_is_quote(uint32_t c);
static int linebreak_quote_break(uint32_t before, uint32_t after, int flags);
static int linebreak_is_wide(uint32_t c);
static int linebreak_is_unspaced(uint32_t c);
static int linebreak_cluster_break(uint32_t before, uint32_t after);

/*
 * The code points a justified line grows beside, in order: the ideographs, kana, bopomofo, fullwidth forms and CJK
 * punctuation, and the symbols set as wide as an ideograph.
 */
static const uint32_t linebreak_justifies[][2] = {
	{ 0x02c7U, 0x02c7U }, { 0x02caU, 0x02cbU }, { 0x02d9U, 0x02d9U }, { 0x2020U, 0x2021U },
	{ 0x202eU, 0x202eU }, { 0x2030U, 0x2030U }, { 0x203bU, 0x203cU }, { 0x2042U, 0x2042U },
	{ 0x2047U, 0x2049U }, { 0x2051U, 0x2051U }, { 0x2100U, 0x2100U }, { 0x2103U, 0x2103U },
	{ 0x2105U, 0x2105U }, { 0x2109U, 0x210aU }, { 0x2113U, 0x2113U }, { 0x2116U, 0x2116U },
	{ 0x2121U, 0x2121U }, { 0x212bU, 0x212bU }, { 0x213bU, 0x213bU }, { 0x2150U, 0x2152U },
	{ 0x2156U, 0x215aU }, { 0x2160U, 0x216bU }, { 0x2170U, 0x217bU }, { 0x217fU, 0x217fU },
	{ 0x2189U, 0x2189U }, { 0x2194U, 0x2195U }, { 0x2307U, 0x2307U }, { 0x2312U, 0x2312U },
	{ 0x231aU, 0x231bU }, { 0x23beU, 0x23ccU }, { 0x23ceU, 0x23ceU }, { 0x23e9U, 0x23ecU },
	{ 0x23f0U, 0x23f0U }, { 0x23f3U, 0x23f3U }, { 0x2423U, 0x2423U }, { 0x2460U, 0x2492U },
	{ 0x249cU, 0x24ffU }, { 0x25a0U, 0x25a2U }, { 0x25aaU, 0x25abU }, { 0x25b1U, 0x25b3U },
	{ 0x25b6U, 0x25b7U }, { 0x25bcU, 0x25bdU }, { 0x25c0U, 0x25c1U }, { 0x25c6U, 0x25c7U },
	{ 0x25c9U, 0x25c9U }, { 0x25cbU, 0x25ccU }, { 0x25ceU, 0x25d3U }, { 0x25e2U, 0x25e6U },
	{ 0x25efU, 0x25efU }, { 0x25fdU, 0x25feU }, { 0x2600U, 0x2603U }, { 0x2605U, 0x2606U },
	{ 0x260eU, 0x260eU }, { 0x2614U, 0x2617U }, { 0x261dU, 0x261dU }, { 0x2620U, 0x2620U },
	{ 0x2640U, 0x2640U }, { 0x2642U, 0x2642U }, { 0x2648U, 0x2653U }, { 0x2660U, 0x266fU },
	{ 0x2672U, 0x267dU }, { 0x267fU, 0x267fU }, { 0x2693U, 0x2693U }, { 0x2695U, 0x2696U },
	{ 0x26a0U, 0x26a1U }, { 0x26a7U, 0x26a7U }, { 0x26aaU, 0x26abU }, { 0x26bdU, 0x26beU },
	{ 0x26c4U, 0x26c5U }, { 0x26ceU, 0x26ceU }, { 0x26d3U, 0x26d4U }, { 0x26eaU, 0x26eaU },
	{ 0x26f2U, 0x26f3U }, { 0x26f5U, 0x26f5U }, { 0x26f9U, 0x26faU }, { 0x26fdU, 0x26fdU },
	{ 0x2705U, 0x2705U }, { 0x2708U, 0x2708U }, { 0x270aU, 0x270dU }, { 0x2713U, 0x2713U },
	{ 0x271aU, 0x271aU }, { 0x2728U, 0x2728U }, { 0x273fU, 0x2740U }, { 0x2744U, 0x2744U },
	{ 0x274cU, 0x274cU }, { 0x274eU, 0x274eU }, { 0x2753U, 0x2757U }, { 0x2763U, 0x2764U },
	{ 0x2776U, 0x277fU }, { 0x2795U, 0x2797U }, { 0x27a1U, 0x27a1U }, { 0x27b0U, 0x27b0U },
	{ 0x27bfU, 0x27bfU }, { 0x2b1aU, 0x2b1cU }, { 0x2b50U, 0x2b50U }, { 0x2b55U, 0x2b55U },
	{ 0x2e80U, 0x2fdfU }, { 0x2ff0U, 0x3029U }, { 0x3031U, 0x3098U }, { 0x309bU, 0x312fU },
	{ 0x3190U, 0x31efU }, { 0x3200U, 0x9fffU }, { 0xf860U, 0xf862U }, { 0xf900U, 0xfaffU },
	{ 0xfe10U, 0xfe12U }, { 0xfe19U, 0xfe19U }, { 0xfe30U, 0xfe6fU }, { 0xff00U, 0xff0cU },
	{ 0xff0eU, 0xff1aU }, { 0xff1dU, 0xff1dU }, { 0xff1fU, 0xff9fU }, { 0xffa1U, 0xffefU },
	{ 0x16fe0U, 0x18affU }, { 0x1b000U, 0x1b2ffU }, { 0x1f004U, 0x1f004U }, { 0x1f0cfU, 0x1f0cfU },
	{ 0x1f100U, 0x1f169U }, { 0x1f170U, 0x1f189U }, { 0x1f18eU, 0x1f18eU }, { 0x1f191U, 0x1f19aU },
	{ 0x1f1e6U, 0x1f6ffU }, { 0x1f7e0U, 0x1f7ebU }, { 0x1f7f0U, 0x1f7f0U }, { 0x1f900U, 0x1f9ffU },
	{ 0x1fa70U, 0x1faf8U }, { 0x20000U, 0x3ffffU }
};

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
 * Tells whether a line may break between two code points; flags carries
 * TEXT_BREAK_* language, CSS line-break strictness and hyphens bits.
 */
int
text_break_between(
	uint32_t before,
	uint32_t after,
	int flags)
{
	uint32_t raw_before;
	int nu_ctx;
	int space;
	int quote_before;
	int quote_after;
	int unspaced_before;
	int unspaced_after;
	int allowed;

	/* line-break: anywhere permits a soft wrap opportunity around every typographic character unit. */
	if ((flags & TEXT_BREAK_ANYWHERE) != 0)
		return before != 0;

	/* Fast path for plain both-ASCII pairs with no internal context flag. */
	if ((before | after) < 0x80U) {
		space = text_is_space(before);
		if (space)
			return 1;
		allowed = linebreak_ascii_break_between(before, after);
		return allowed;
	}

	/* Extracts any LB25 numeric-context flag carried from text_break_previous. */
	nu_ctx = linebreak_has_nu_flag(before);
	raw_before = linebreak_strip_flags(before);

	/* A break after collapsible whitespace or a zero width space (UAX #14 LB8). */
	space = text_is_space(raw_before);
	if (space || raw_before == 0x200bU)
		return 1;

	/* hyphens: none takes no break after a soft hyphen; before a space the space's rules stand. */
	if ((flags & TEXT_BREAK_NO_SOFT_HYPHEN) != 0 && raw_before == 0x00adU) {
		space = text_is_space(after);
		if (!space)
			return 0;
	}

	/* Both-ASCII pairs (including LINEBREAK_MINUS or flagged ASCII) use the ASCII path. */
	if ((raw_before < 0x80U || raw_before == LINEBREAK_MINUS) && after < 0x80U) {
		allowed = linebreak_ascii_break_between(raw_before, after);
		return allowed;
	}

	/* Quotation marks handled by linebreak_is_quote stay with their neighbors. */
	quote_before = linebreak_is_quote(raw_before);
	quote_after = linebreak_is_quote(linebreak_strip_flags(after));
	if (quote_before || quote_after) {
		allowed = linebreak_quote_break(before, after, flags);
		return allowed;
	}

	/* Two Thai or Lao letters break between the clusters of their writing (the range is tested first, so other text pays no more). */
	if (after >= 0x0e00U && after <= 0x0effU) {
		unspaced_before = linebreak_is_unspaced(raw_before);
		unspaced_after = linebreak_is_unspaced(after);
		if (unspaced_before && unspaced_after) {
			allowed = linebreak_cluster_break(raw_before, after);
			return allowed;
		}
	}

	/* Evaluates the two-character UAX #14 rules for all remaining pairs. */
	allowed = linebreak_pair_breaks(raw_before, after, nu_ctx, flags);
	return allowed;
}

/*
 * Gives what stands for a code point before the next: tracks Regional
 * Indicator flag pairs, LB9 emoji extenders, LB25 numeric-closing context,
 * and minus-like hyphens.
 */
uint32_t
text_break_previous(
	uint32_t before,
	uint32_t code_point)
{
	uint32_t raw_before;
	int nu_ctx;
	int ri_before;
	int ri_after;
	int wide;
	enum linebreak_class before_cls;
	enum linebreak_class code_cls;

	/* Fast path for common letters, digits, spaces and CJK ideographs/kana that carry no context. */
	if (code_point == ' ' ||
	    ((code_point | 0x20U) >= 'a' && (code_point | 0x20U) <= 'z') ||
	    (code_point >= '0' && code_point <= '9') ||
	    (code_point >= 0x4e00U && code_point <= 0x9fffU) ||
	    (code_point >= 0x3041U && code_point <= 0x30ffU))
		return code_point;

	/* Extracts the underlying code point and any LB25 numeric-context flag. */
	nu_ctx = linebreak_has_nu_flag(before);
	raw_before = linebreak_strip_flags(before);

	/* A closing quotation mark after an East Asian character. */
	if (code_point == 0x2019U || code_point == 0x201dU || code_point == 0xbbU || code_point == 0x203aU) {
		wide = linebreak_is_wide(raw_before);
		if (wide)
			return code_point | LINEBREAK_QUOTE_FLAG;
		return code_point;
	}

	/* A second Regional Indicator completes a flag pair so a break may follow it (UAX #14 LB30a). */
	ri_after = linebreak_is_ri(code_point);
	if (ri_after) {
		ri_before = linebreak_is_ri(raw_before);
		if (ri_before)
			return LINEBREAK_RI_PAIR;
		return code_point;
	}

	/* VS16, the combining enclosing keycap and tag characters inherit the base class (UAX #14 LB9). */
	if (code_point == 0xfe0fU || code_point == 0x20e3U || (code_point >= 0xe0020U && code_point <= 0xe007fU))
		return before;

	/* Tracks NU (SY | IS)* (CL | CP)? so LB25 keeps a following PO or PR attached. */
	if (raw_before != 0U) {
		code_cls = linebreak_class_of(code_point);
		if (code_cls == LB_SY || code_cls == LB_IS || code_cls == LB_CL || code_cls == LB_CP) {
			before_cls = linebreak_class_of(raw_before);
			if (before_cls == LB_NU || (nu_ctx && (before_cls == LB_SY || before_cls == LB_IS)))
				return code_point | LINEBREAK_NU_FLAG;
		}
	}

	/* Marks a hyphen not preceded by an ASCII letter or digit as a potential minus sign. */
	if (code_point != '-' || (raw_before >= '0' && raw_before <= '9') || ((raw_before | 0x20U) >= 'a' && (raw_before | 0x20U) <= 'z'))
		return code_point;

	/* Reports a minus-like hyphen sentinel. */
	return LINEBREAK_MINUS;
}

/*
 * Gives what stands for a code point after another: an opening quotation mark
 * is marked when the text after it (units) starts with an East Asian
 * character, so a line may break before the mark.
 */
uint32_t
text_break_next(
	uint32_t code_point,
	const uint16_t *units,
	size_t count)
{
	uint32_t following;
	int wide;

	/* Only an opening quotation mark with text after it. */
	if (code_point != 0x2018U && code_point != 0x201cU && code_point != 0xabU && code_point != 0x2039U)
		return code_point;
	if (count == 0)
		return code_point;

	/* The character after it. */
	(void)wb_utf16_decode(units, count, &following);
	wide = linebreak_is_wide(following);
	if (wide)
		return code_point | LINEBREAK_QUOTE_FLAG;
	return code_point;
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
	int flags)
{
	uint32_t raw_before;
	int may_break;
	int quote_before;
	int quote_after;
	int space;
	int dash;
	int cjk_before;
	int cjk_after;
	int letter_before;
	int letter_after;
	int unspaced_before;
	int unspaced_after;

	/* Only where a line may break anyway. */
	may_break = text_break_between(before, after, flags);
	if (!may_break)
		return 0;

	/* Beside a quotation mark, where a line may break only outside it between East Asian characters. */
	quote_before = linebreak_is_quote(linebreak_strip_flags(before));
	quote_after = linebreak_is_quote(linebreak_strip_flags(after));
	if (quote_before || quote_after)
		return 1;

	/* Strips any internal context flag before inspecting the previous character. */
	raw_before = linebreak_strip_flags(before);

	/* After a space, a zero width space or a soft hyphen. */
	space = text_is_space(raw_before);
	if (space || raw_before == 0x200bU || raw_before == 0x00adU)
		return 1;

	/* Between the clusters of Thai or Lao, whose words no space keeps apart. */
	unspaced_before = linebreak_is_unspaced(raw_before);
	unspaced_after = linebreak_is_unspaced(after);
	if (unspaced_before && unspaced_after)
		return 1;

	/* Beside a dash or CJK punctuation; the letters of a word stay together. */
	dash = linebreak_beside_dash(raw_before, after);
	if (dash)
		return 1;
	cjk_before = linebreak_is_cjk(raw_before);
	if (cjk_before) {
		letter_before = linebreak_is_cjk_letter(raw_before);
		if (!letter_before)
			return 1;
	}
	cjk_after = linebreak_is_cjk(after);
	if (cjk_after) {
		letter_after = linebreak_is_cjk_letter(after);
		if (!letter_after)
			return 1;
	}

	/* Word letters stay together under keep-all. */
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
	int flags)
{
	uint32_t raw_before;
	enum linebreak_class class_before;
	enum linebreak_class class_after;
	int quote_before;
	int quote_after;
	int allowed;
	int forbidden;

	if ((flags & TEXT_BREAK_ANYWHERE) != 0)
		return before != 0;

	/* Strips any internal context flag before inspecting the previous character. */
	raw_before = linebreak_strip_flags(before);

	/* Quotation marks are no letters: they stay with their neighbors as in any other text. */
	quote_before = linebreak_is_quote(raw_before);
	quote_after = linebreak_is_quote(linebreak_strip_flags(after));
	if (quote_before || quote_after) {
		allowed = text_break_between(before, after, flags);
		return allowed;
	}

	/* Both-ASCII pairs use the ASCII no-break lists so break-all allows breaking before '|'. */
	if ((raw_before < 0x80U || raw_before == LINEBREAK_MINUS) && after < 0x80U) {
		forbidden = linebreak_ascii_no_break_before(after);
		if (forbidden)
			return 0;
		if (raw_before == '(' || raw_before == '[' || raw_before == '{')
			return 0;

		/* A dollar sign stays with what it is before, a percent sign with what it is after. */
		class_before = linebreak_class_of(raw_before);
		class_after = linebreak_class_of(after);
		if (after == '%' && (class_before == LB_AL || class_before == LB_NU))
			return 0;
		if (raw_before == '$' && (class_after == LB_AL || class_after == LB_NU))
			return 0;
		return 1;
	}

	/* Forbids breaking before closing punctuation or after opening punctuation. */
	forbidden = linebreak_no_break_before(after, flags);
	if (forbidden)
		return 0;
	forbidden = linebreak_no_break_after(raw_before);
	if (forbidden)
		return 0;

	/* Forbids breaking beside glue characters. */
	forbidden = linebreak_is_glue(raw_before);
	if (forbidden)
		return 0;
	forbidden = linebreak_is_glue(after);
	if (forbidden)
		return 0;

	/* A letter or a digit, each as an ideograph here, keeps a sign after a number or before one with it. */
	class_before = linebreak_class_of(raw_before);
	class_after = linebreak_class_of(after);
	if (class_after == LB_PO &&
	    (class_before == LB_ID || class_before == LB_AL || class_before == LB_NU || class_before == LB_CJ))
		return 0;
	if (class_before == LB_PR &&
	    (class_after == LB_ID || class_after == LB_AL || class_after == LB_NU || class_after == LB_CJ))
		return 0;

	/* Anywhere else inside a word may break under break-all. */
	return 1;
}

/*
 * Tells whether a justified line may grow beside a code point: a CJK
 * ideograph, kana, fullwidth form, CJK punctuation or a symbol as wide,
 * between which there are no spaces to grow.  Hangul is spaced by words, so
 * it grows only at its spaces.
 */
int
text_justifies_beside(
	uint32_t code_point)
{
	uint32_t raw_code_point;
	size_t middle;
	size_t first;
	size_t last;

	/* Strips any internal context flag carried from text_break_previous. */
	raw_code_point = linebreak_strip_flags(code_point);

	/* Halves the ranges until the one that could hold the code point is left. */
	first = 0;
	last = sizeof(linebreak_justifies) / sizeof(linebreak_justifies[0]);
	while (first < last) {
		middle = first + (last - first) / 2U;
		if (raw_code_point > linebreak_justifies[middle][1])
			first = middle + 1U;
		else if (raw_code_point < linebreak_justifies[middle][0])
			last = middle;
		else
			return 1;
	}

	/* No range holds it. */
	return 0;
}

/* Removes the context bits (LB25's and LB19a's) while preserving sentinel values. */
static uint32_t
linebreak_strip_flags(
	uint32_t c)
{
	/* Sentinels carry bit 31 and must remain intact. */
	if ((c & 0x80000000U) != 0U)
		return c;

	/* Clears the context bits from an ordinary code point. */
	return c & ~(LINEBREAK_NU_FLAG | LINEBREAK_QUOTE_FLAG);
}

/* Reports whether a previous-state value carries the LB25 numeric-context bit. */
static int
linebreak_has_nu_flag(
	uint32_t c)
{
	/* Sentinels never carry the numeric-context bit. */
	if ((c & 0x80000000U) != 0U)
		return 0;

	/* Tests the numeric-context bit. */
	if ((c & LINEBREAK_NU_FLAG) != 0U)
		return 1;

	/* No numeric context is attached. */
	return 0;
}

/* Classifies a code point or sentinel into its UAX #14 Line_Break class. */
static enum linebreak_class
linebreak_class_of(
	uint32_t c)
{
	size_t low;
	size_t high;
	size_t mid;
	size_t count;

	/* Fast path for U+0000..U+0FFF via the 4096-entry direct lookup table. */
	if (c < 0x1000U)
		return (enum linebreak_class)text_linebreak_low_class[c];

	/* Fast path for CJK symbols, hiragana and katakana via the 256-entry table. */
	if (c >= 0x3000U && c <= 0x30ffU)
		return (enum linebreak_class)text_linebreak_cjk30_class[c - 0x3000U];

	/* Fast path for large contiguous CJK ideograph blocks (all UAX #14 ID). */
	if ((c >= 0x4e00U && c <= 0x9fffU) ||
	    (c >= 0x3400U && c <= 0x4dbfU) ||
	    (c >= 0xf900U && c <= 0xfaffU) ||
	    (c >= 0x20000U && c <= 0x2fffdU) ||
	    (c >= 0x30000U && c <= 0x3fffdU))
		return LB_ID;

	/* Handles internal sentinels from text_break_previous. */
	if (c == LINEBREAK_MINUS)
		return LB_HY;
	if (c == LINEBREAK_RI_PAIR)
		return LB_RI_PAIR;

	/* Precomposed Hangul syllables (UAX #14 H2 without trailing jamo, H3 with one). */
	if (c >= 0xac00U && c <= 0xd7a3U) {
		if ((c - 0xac00U) % 28U == 0U)
			return LB_H2;
		return LB_H3;
	}

	/* Hangul jamo blocks (UAX #14 JL, JV, JT). */
	if ((c >= 0x1100U && c <= 0x115fU) || (c >= 0xa960U && c <= 0xa97cU))
		return LB_JL;
	if ((c >= 0x1160U && c <= 0x11a7U) || (c >= 0xd7b0U && c <= 0xd7c6U))
		return LB_JV;
	if ((c >= 0x11a8U && c <= 0x11ffU) || (c >= 0xd7cbU && c <= 0xd7fbU))
		return LB_JT;

	/* Direct checks for zero-width joiners, word joiners, object replacement, flags and skin-tone modifiers. */
	if (c == 0x200bU)
		return LB_ZW;
	if (c == 0x200dU)
		return LB_ZWJ;
	if (c == 0x2060U || c == 0xfeffU)
		return LB_WJ;
	if (c == 0xfffcU)
		return LB_CB;
	if (c >= 0x1f1e6U && c <= 0x1f1ffU)
		return LB_RI;
	if (c >= 0x1f3fbU && c <= 0x1f3ffU)
		return LB_EM;

	/* Binary search over the sorted Unicode 15.1.0 Line_Break range table. */
	count = text_linebreak_range_count;
	low = 0U;
	high = count;
	while (low < high) {
		mid = low + (high - low) / 2U;
		if (c < text_linebreak_ranges[mid].first)
			high = mid;
		else if (c > text_linebreak_ranges[mid].last)
			low = mid + 1U;
		else
			return (enum linebreak_class)text_linebreak_ranges[mid].cls;
	}

	/* Unlisted code points default to alphabetic (LB_AL). */
	return LB_AL;
}

/* Tells whether an ASCII code point forbids a preceding line break. */
static int
linebreak_ascii_no_break_before(
	uint32_t c)
{
	/* Closing punctuation, infix separators and slash forbid a preceding break. */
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

/* Tells whether a line may break between an ASCII sign and an opening bracket after it. */
static int
linebreak_ascii_opens_after(
	uint32_t c)
{
	/* Closing brackets, sentence marks and signs that belong to no word or price. */
	switch (c) {
	case '!':
	case '"':
	case '#':
	case '%':
	case '&':
	case ')':
	case '*':
	case '+':
	case ',':
	case '.':
	case ':':
	case ';':
	case '=':
	case '>':
	case '\\':
	case ']':
	case '|':
	case '}':
	case '~':
		return 1;
	default:
		return 0;
	}
}

/* Evaluates the line-break rules for pairs where both characters are ASCII. */
static int
linebreak_ascii_break_between(
	uint32_t before,
	uint32_t after)
{
	int forbidden;
	int opens;
	int space;
	int quote_before;
	int quote_after;

	/* Never break before ASCII closing punctuation, infix separators or slash. */
	forbidden = linebreak_ascii_no_break_before(after);
	if (forbidden)
		return 0;

	/* Never break after ASCII opening brackets. */
	if (before == '(' || before == '[' || before == '{')
		return 0;

	/* An opening bracket begins a line after closing brackets and most signs ("[1][2]"), not after a letter or a digit. */
	if (after == '(' || after == '<' || after == '[' || after == '{') {
		opens = linebreak_ascii_opens_after(before);
		if (opens)
			return 1;
	}

	/* A trailing space and quotation marks suppress question-mark breaks; a quotation mark may follow a hyphen's. */
	space = text_is_space(after);
	quote_before = linebreak_is_quote(before);
	quote_after = linebreak_is_quote(after);
	if (space || quote_before || (quote_after && before != '-'))
		return 0;

	/* Breaks after a hyphen (except before '$' or a minus before a digit) or '?'. */
	if (before == '-' || before == LINEBREAK_MINUS) {
		if (after != '$' && (before == '-' || after < '0' || after > '9'))
			return 1;
		return 0;
	}
	if (before == '?')
		return 1;

	/* No break inside an ASCII word. */
	return 0;
}

/* Evaluates adjacent two-character UAX #14 rules for non-ASCII pairs. */
static int
linebreak_pair_breaks(
	uint32_t before,
	uint32_t after,
	int nu_ctx,
	int flags)
{
	enum linebreak_class b;
	enum linebreak_class a;
	int cjk_lang;
	int loose;
	int b_al;
	int a_al;
	int forbid_cj;
	int cjk_before;
	int hangul_forbid;
	int b_hangul;
	int a_hangul;

	cjk_lang = (flags & (TEXT_BREAK_CHINESE | TEXT_BREAK_JAPANESE)) != 0;
	loose = (flags & TEXT_BREAK_LOOSE) != 0;

	/* Classifies both adjacent code points. */
	b = linebreak_class_of(before);
	a = linebreak_class_of(after);

	/* Fast path for two ordinary alphabetic letters (UAX #14 LB28). */
	if (b == LB_AL && a == LB_AL)
		return 0;

	/* Resolves UAX #14 class CJ via the single strictness policy point (CSS Text 3 section 5.3). */
	if (b == LB_CJ)
		b = LB_ID;
	if (a == LB_CJ) {
		forbid_cj = linebreak_cj_forbids_break(flags);
		if (forbid_cj)
			a = LB_NS;
		else
			a = LB_ID;
	}

	/* LB7: do not break before spaces or zero width space. */
	if (a == LB_SP || a == LB_ZW)
		return 0;

	/* LB8a: do not break after a zero width joiner. */
	if (b == LB_ZWJ)
		return 0;

	/* LB9 / LB30b: do not break before zero width joiner, emoji modifiers, VS16, keycap or tag characters. */
	if (a == LB_ZWJ || a == LB_EM || after == 0xfe0fU || after == 0x20e3U ||
	    (after >= 0xe0020U && after <= 0xe007fU))
		return 0;

	/* LB11: do not break before or after word joiner. */
	if (b == LB_WJ || a == LB_WJ)
		return 0;

	/* LB12 / LB12a: do not break after GL, before GL after soft hyphen, or before GL except after SP, BA or HY. */
	if (b == LB_GL)
		return 0;
	if (before == 0x00adU && a == LB_GL)
		return 0;
	if (a == LB_GL &&
	    b != LB_SP &&
	    b != LB_BA &&
	    b != LB_HY)
		return 0;

	/* LB13: do not break before CL, CP, EX, IS or SY (except centered punctuation in loose ja/zh). */
	if (a == LB_CL || a == LB_CP || a == LB_EX || a == LB_IS || a == LB_SY) {
		if (!(loose && cjk_lang && linebreak_is_loose_centered(after)))
			return 0;
	}

	/* LB14: do not break after opening punctuation. */
	if (b == LB_OP || b == LB_OP_EA)
		return 0;

	/* LB17: do not break between two B2 dashes. */
	if (b == LB_B2 && a == LB_B2)
		return 0;

	/* LB19: do not break before or after quotation marks. */
	if (b == LB_QU || a == LB_QU)
		return 0;

	/* LB20: break before and after unresolved contingent break opportunities (U+FFFC). */
	if (b == LB_CB || a == LB_CB)
		return 1;

	/* LB21: do not break before BA, HY or NS (with CSS Text 3 section 5.3 strictness exceptions), or after BB. */
	if (b == LB_BB)
		return 0;
	if (a == LB_BA || a == LB_HY) {
		if (!(loose && cjk_lang && linebreak_is_loose_hyphen(after)))
			return 0;
	}
	if (a == LB_NS) {
		if (loose && linebreak_is_iteration_mark(after)) {
			/* Allowed under loose line-break. */
		} else if (loose && cjk_lang && linebreak_is_loose_centered(after)) {
			/* Allowed under loose line-break for ja/zh. */
		} else if ((after == 0x301cU || after == 0x30a0U) && linebreak_allows_wave_hyphen(flags)) {
			/* Allowed by language and strictness policy. */
		} else {
			return 0;
		}
	}

	/* LB21a: do not break after Hebrew maqaf unless followed by a Hebrew letter. */
	if (before == 0x05beU && a != LB_HL)
		return 0;

	/* LB21b: do not break between solidus and Hebrew letters. */
	if (b == LB_SY && a == LB_HL)
		return 0;

	/* LB22: do not break before inseparable characters. */
	if (a == LB_IN)
		return 0;

	/* Groups alphabetic and Hebrew letter classes for LB23 through LB30. */
	b_al = 0;
	if (b == LB_AL || b == LB_HL)
		b_al = 1;
	a_al = 0;
	if (a == LB_AL || a == LB_HL)
		a_al = 1;

	/* LB23: do not break between digits and letters. */
	if ((b_al && a == LB_NU) || (b == LB_NU && a_al))
		return 0;

	/* LB23a: do not break between numeric prefixes and ideographs, or ideographs and postfixes (relaxed in loose ja/zh). */
	if (b == LB_PR && (a == LB_ID || a == LB_EM)) {
		if (!(loose && cjk_lang && linebreak_is_loose_prefix(before)))
			return 0;
	}
	if ((b == LB_ID || b == LB_EM) && a == LB_PO) {
		if (!(loose && cjk_lang && linebreak_is_loose_postfix(after)))
			return 0;
	}

	/* LB24: do not break between numeric prefix/postfix and letters. */
	if ((b == LB_PR || b == LB_PO) && a_al)
		return 0;
	if (b_al && (a == LB_PR || a == LB_PO))
		return 0;

	/* LB25: do not break inside numeric expressions, including NU (SY|IS)* (CL|CP)? before PO/PR. */
	if ((b == LB_PR || b == LB_PO || b == LB_HY || b == LB_IS || b == LB_SY || b == LB_NU) && a == LB_NU)
		return 0;
	if (a == LB_PR || a == LB_PO) {
		if (b == LB_NU)
			return 0;
		if (nu_ctx && (b == LB_CL || b == LB_CP || b == LB_SY || b == LB_IS))
			return 0;
	}

	/* Keep non-CJK PR/PO attached to non-East-Asian OP without lookahead (UAX #14 LB25). */
	if ((b == LB_PR || b == LB_PO) && a == LB_OP) {
		cjk_before = linebreak_is_cjk(before);
		if (!cjk_before)
			return 0;
	}

	/* LB26: do not break a Hangul syllable sequence. */
	hangul_forbid = linebreak_hangul_no_break(b, a);
	if (hangul_forbid)
		return 0;

	/* LB27: treat a Hangul syllable block the same as ID beside PR and PO. */
	b_hangul = linebreak_is_hangul(b);
	a_hangul = linebreak_is_hangul(a);
	if ((b_hangul && a == LB_PO) || (b == LB_PR && a_hangul))
		return 0;

	/* LB28: do not break between alphabetics. */
	if (b_al && a_al)
		return 0;

	/* LB29: do not break between numeric punctuation and alphabetics. */
	if (b == LB_IS && a_al)
		return 0;

	/* LB30: do not break between letters or numbers and non-East-Asian opening/closing parentheses. */
	if ((b_al || b == LB_NU) && a == LB_OP)
		return 0;
	if (b == LB_CP && (a_al || a == LB_NU))
		return 0;

	/* LB30a: do not break between two Regional Indicators of a flag pair. */
	if (b == LB_RI && a == LB_RI)
		return 0;

	/* LB31: break everywhere else. */
	return 1;
}

/* Tells whether a line-break class is one of the five Hangul jamo or syllable classes. */
static int
linebreak_is_hangul(
	enum linebreak_class cls)
{
	/* Checks the five Hangul classes of UAX #14 LB26 and LB27. */
	if (cls == LB_JL || cls == LB_JV || cls == LB_JT || cls == LB_H2 || cls == LB_H3)
		return 1;

	/* Not a Hangul class. */
	return 0;
}

/* Tells whether UAX #14 LB26 forbids breaking between two Hangul classes. */
static int
linebreak_hangul_no_break(
	enum linebreak_class before,
	enum linebreak_class after)
{
	/* JL does not break before JL, JV, H2 or H3. */
	if (before == LB_JL) {
		if (after == LB_JL || after == LB_JV || after == LB_H2 || after == LB_H3)
			return 1;
		return 0;
	}

	/* JV and H2 do not break before JV or JT. */
	if (before == LB_JV || before == LB_H2) {
		if (after == LB_JV || after == LB_JT)
			return 1;
		return 0;
	}

	/* JT and H3 do not break before JT. */
	if (before == LB_JT || before == LB_H3) {
		if (after == LB_JT)
			return 1;
		return 0;
	}

	/* All other pairs are not forbidden by LB26. */
	return 0;
}

/*
 * Reports whether UAX #14 class CJ forbids a break before it under the active
 * line-break strictness (CSS Text 3 section 5.3).
 *
 * Under auto, normal and loose, CJ is treated as ID so breaks before small
 * kana and the prolonged sound mark are allowed; only strict treats CJ as NS.
 */
static int
linebreak_cj_forbids_break(
	int flags)
{
	/* Strict treats CJ as NS; auto, normal and loose treat CJ as ID. */
	return (flags & TEXT_BREAK_STRICT) != 0;
}

/* Reports whether a code point is an iteration mark allowed to start a line under loose. */
static int
linebreak_is_iteration_mark(
	uint32_t c)
{
	return c == 0x3005U || c == 0x303bU || c == 0x309dU || c == 0x309eU ||
	    c == 0x30fdU || c == 0x30feU;
}

/* Reports whether a hyphen/dash may start a line under loose in Japanese or Chinese. */
static int
linebreak_is_loose_hyphen(
	uint32_t c)
{
	return c == 0x2010U || c == 0x2013U;
}

/* Reports whether centered punctuation may start a line under loose in Japanese or Chinese. */
static int
linebreak_is_loose_centered(
	uint32_t c)
{
	return c == 0x30fbU || c == 0xff1aU || c == 0xff1bU || c == 0xff01U ||
	    c == 0xff1fU || c == 0x203cU || c == 0x2048U || c == 0x2049U;
}

/* Reports whether a prefix may end a line before an ideograph under loose in Japanese or Chinese. */
static int
linebreak_is_loose_prefix(
	uint32_t c)
{
	return c == 0x20acU || c == 0x2116U || c == 0xff04U || c == 0xffe1U ||
	    c == 0xffe5U;
}

/* Reports whether a postfix may start a line after an ideograph under loose in Japanese or Chinese. */
static int
linebreak_is_loose_postfix(
	uint32_t c)
{
	return c == 0x00b0U || c == 0x2030U || c == 0x2031U || c == 0x2032U ||
	    c == 0x2033U || c == 0x2103U || c == 0x2109U || c == 0xff05U ||
	    c == 0xffe0U;
}

/* Reports whether U+301C/U+30A0 may start a line under the active language and line-break strictness. */
static int
linebreak_allows_wave_hyphen(
	int flags)
{
	if ((flags & TEXT_BREAK_STRICT) != 0)
		return 0;
	if ((flags & TEXT_BREAK_CHINESE) != 0)
		return 1;
	if ((flags & TEXT_BREAK_JAPANESE) != 0 &&
	    (flags & (TEXT_BREAK_NORMAL | TEXT_BREAK_LOOSE)) != 0)
		return 1;
	return 0;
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

/* Tells whether a CJK code point is a letter (an ideograph, kana, hangul or a fullwidth letter or digit), not punctuation. */
static int
linebreak_is_cjk_letter(
	uint32_t c)
{
	int cjk;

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
	cjk = linebreak_is_cjk(c);
	return cjk;
}

/* Tells whether a code point is a Unicode Regional Indicator symbol. */
static int
linebreak_is_ri(
	uint32_t c)
{
	/* Regional Indicator Symbols span U+1F1E6 through U+1F1FF. */
	if (c >= 0x1f1e6U && c <= 0x1f1ffU)
		return 1;

	/* Anything else is not a Regional Indicator. */
	return 0;
}

/* Tells whether a line may not break before a code point (for word-break: break-all). */
static int
linebreak_no_break_before(
	uint32_t c,
	int flags)
{
	enum linebreak_class cls;
	int forbid_cj;

	if ((flags & TEXT_BREAK_ANYWHERE) != 0)
		return 0;

	/* Wave dash and katakana double hyphen depend on language and line-break strictness. */
	if ((c == 0x301cU || c == 0x30a0U) && linebreak_allows_wave_hyphen(flags))
		return 0;

	/* Classifies the code point using the unified UAX #14 table. */
	cls = linebreak_class_of(c);
	if (cls == LB_CJ) {
		forbid_cj = linebreak_cj_forbids_break(flags);
		return forbid_cj;
	}
	if (cls == LB_CL || cls == LB_CP || cls == LB_EX || cls == LB_IS ||
	    cls == LB_SY || cls == LB_NS || cls == LB_IN || cls == LB_BA)
		return 1;

	/* Breaking before other classes is permitted under break-all. */
	return 0;
}

/* Tells whether a line may not break after a code point (for word-break: break-all). */
static int
linebreak_no_break_after(
	uint32_t c)
{
	enum linebreak_class cls;

	/* Opening punctuation and break-before marks forbid a following break. */
	cls = linebreak_class_of(c);
	if (cls == LB_OP || cls == LB_OP_EA || cls == LB_BB)
		return 1;

	/* Breaking after other classes is permitted under break-all. */
	return 0;
}

/*
 * Tells whether a code point is a letter or sign of a script that writes no
 * spaces between words and breaks between its clusters: Thai or Lao (their
 * digits and punctuation break as elsewhere).
 */
static int
linebreak_is_unspaced(
	uint32_t c)
{
	/* The Thai consonants, vowels and marks. */
	if ((c >= 0x0e01U && c <= 0x0e3aU) || (c >= 0x0e40U && c <= 0x0e4eU))
		return 1;

	/* The Lao consonants, vowels and marks. */
	if ((c >= 0x0e81U && c <= 0x0ec4U) || c == 0x0ec6U || (c >= 0x0ec8U && c <= 0x0eceU) || (c >= 0x0edcU && c <= 0x0edfU))
		return 1;

	/* Anything else has spaces or its own rules. */
	return 0;
}

/*
 * Tells whether a line may break between two Thai or Lao letters: between two
 * clusters, never inside one.
 */
static int
linebreak_cluster_break(
	uint32_t before,
	uint32_t after)
{
	/* A leading vowel stays with the consonant written after it. */
	if ((before >= 0x0e40U && before <= 0x0e44U) || (before >= 0x0ec0U && before <= 0x0ec4U))
		return 0;

	/* Thai: the abbreviation sign, the vowels written after, above and below, the repetition sign and the tone marks stay with what is before. */
	if (after == 0x0e2fU || (after >= 0x0e30U && after <= 0x0e3aU) || (after >= 0x0e45U && after <= 0x0e4eU))
		return 0;

	/* Lao: the same signs. */
	if (after == 0x0eafU || (after >= 0x0eb0U && after <= 0x0ebdU) || after == 0x0ec6U || (after >= 0x0ec8U && after <= 0x0eceU))
		return 0;

	/* Anything else starts a cluster. */
	return 1;
}

/* Tells whether a code point glues its neighbors together (UAX #14 LB8a, LB11, LB12). */
static int
linebreak_is_glue(
	uint32_t c)
{
	enum linebreak_class cls;

	/* Glue, word joiners and zero width joiner prevent breaks beside them. */
	cls = linebreak_class_of(c);
	if (cls == LB_GL || cls == LB_WJ || cls == LB_ZWJ)
		return 1;

	/* Not a glue character. */
	return 0;
}

/* Tells whether a line may break after a hyphen, a dash, a fixed-width space, an ellipsis or a question mark, or before an em dash. */
static int
linebreak_beside_dash(
	uint32_t before,
	uint32_t after)
{
	int space;
	int quote_before;
	int quote_after;
	int em_before;
	int em_after;

	/* A quotation mark stays with the text on either side of it, and a space with the text before it. */
	space = text_is_space(after);
	quote_before = linebreak_is_quote(before);
	quote_after = linebreak_is_quote(after);
	if (space || quote_before || quote_after)
		return 0;

	/* A hyphen stays with a dollar sign after it, and one that may be a minus sign with a digit. */
	if (before == '-' || before == LINEBREAK_MINUS) {
		if (after != '$' && (before == '-' || after < '0' || after > '9'))
			return 1;
		return 0;
	}
	if ((before >= 0x2000U && before <= 0x200aU) || (before >= 0x2010U && before <= 0x2013U) ||
	    before == 0x2026U || before == '?')
		return 1;

	/* On both sides of an em dash, but not between two. */
	em_before = 0;
	if (before == 0x2014U)
		em_before = 1;
	em_after = 0;
	if (after == 0x2014U)
		em_after = 1;
	if (em_before != em_after)
		return 1;

	/* Not beside a dash break point. */
	return 0;
}

/*
 * Tells whether a line may break beside a quotation mark: only outside a mark
 * with East Asian characters on both sides, before an opening one or after a
 * closing one (UAX #14 LB19 and LB19a).
 */
static int
linebreak_quote_break(
	uint32_t before,
	uint32_t after,
	int flags)
{
	enum linebreak_class cls;
	uint32_t raw_before;
	int wide;
	int allowed;

	/* Before an opening mark: after an East Asian character that is no opening bracket. */
	if ((after & LINEBREAK_QUOTE_FLAG) != 0U) {
		raw_before = linebreak_strip_flags(before);
		wide = linebreak_is_wide(raw_before);
		if (!wide)
			return 0;
		cls = linebreak_class_of(raw_before);
		if (cls == LB_OP || cls == LB_OP_EA)
			return 0;
		return 1;
	}

	/* After a closing mark: before an East Asian character that may begin a line (a sign of money or a percent sign may here). */
	if ((before & 0x80000000U) == 0U && (before & LINEBREAK_QUOTE_FLAG) != 0U) {
		wide = linebreak_is_wide(after);
		if (!wide)
			return 0;
		cls = linebreak_class_of(after);
		if (cls == LB_PR || cls == LB_PO)
			return 1;
		allowed = linebreak_pair_breaks(0x4e00U, after, 0, flags);
		return allowed;
	}

	/* Beside any other, never. */
	return 0;
}

/* Tells whether a code point is as wide as an ideograph: CJK, or a picture. */
static int
linebreak_is_wide(
	uint32_t c)
{
	int cjk;

	/* The emoji. */
	if (c >= 0x1f300U && c <= 0x1faffU)
		return 1;

	/* The rest are the CJK blocks. */
	cjk = linebreak_is_cjk(c);
	return cjk;
}

/* Tells whether a character is a quotation mark that stays with its neighbors. */
static int
linebreak_is_quote(
	uint32_t c)
{
	/* Straight, curly and angle quotation marks. */
	if (c == '"' || c == '\'' || c == 0xabU || c == 0xbbU ||
	    (c >= 0x2018U && c <= 0x201fU) || c == 0x2039U || c == 0x203aU)
		return 1;

	/* Anything else is not a quotation mark in this set. */
	return 0;
}
