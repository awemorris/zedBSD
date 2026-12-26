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
 * Omitted UAX #14 rules: general LB9 combining marks, LB15a, LB15b, LB19a,
 * LB20a, LB28a, and multi-character lookahead rules (including full LB25).
 *
 * Both-ASCII pairs use the dedicated ASCII path before the Unicode class
 * table.  Breaks after collapsible whitespace and zero width space are
 * allowed directly, and quotation marks matched by linebreak_is_quote stay
 * with their neighbors.  Other pairs are classified from Unicode 15.1.0
 * LineBreak.txt and EastAsianWidth.txt tables and decided by adjacent
 * two-character UAX #14 rules.
 */

#include "text/text.h"

/* What stands for a hyphen that may be a minus sign (no code point). */
#define LINEBREAK_MINUS		(0x80000000U | '-')

/* What stands for the second Regional Indicator of a completed flag pair (no code point). */
#define LINEBREAK_RI_PAIR	0x80000001U

/* Bit ORed into a separator or closing mark preceded by a numeric sequence (UAX #14 LB25). */
#define LINEBREAK_NU_FLAG	0x40000000U

/*
 * UAX #14 Line_Break classes used for adjacent-character decisions.
 *
 * OP is split into LB_OP (non-East-Asian width) and LB_OP_EA (East Asian
 * Fullwidth, Wide or Halfwidth) for UAX #14 LB30.  Default classes (AL, AI,
 * SA, SG, XX, and combining marks already joined by grapheme clustering) map
 * to LB_AL.
 */
enum linebreak_class {
	LB_AL = 0,
	LB_HL,
	LB_NU,
	LB_ID,
	LB_OP,
	LB_OP_EA,
	LB_CL,
	LB_CP,
	LB_QU,
	LB_NS,
	LB_EX,
	LB_IN,
	LB_IS,
	LB_SY,
	LB_HY,
	LB_B2,
	LB_BA,
	LB_BB,
	LB_PR,
	LB_PO,
	LB_GL,
	LB_WJ,
	LB_CJ,
	LB_ZW,
	LB_ZWJ,
	LB_SP,
	LB_CB,
	LB_EM,
	LB_RI,
	LB_RI_PAIR,
	LB_JL,
	LB_JV,
	LB_JT,
	LB_H2,
	LB_H3
};

/* Inclusive Unicode code point range mapped to a UAX #14 Line_Break class. */
struct linebreak_class_range {
	uint32_t first;
	uint32_t last;
	uint8_t cls;
};

/*
 * UAX #14 Line_Break classes for ASCII code points (U+0000..U+007F).
 *
 * Derived from Unicode 15.1.0 LineBreak.txt with HTML whitespace (space, tab,
 * line feed) mapped to LB_SP.  Constant lookup table indexed by code point.
 */
static const uint8_t linebreak_ascii_class[128] = {
	LB_AL, LB_AL, LB_AL, LB_AL, LB_AL, LB_AL, LB_AL, LB_AL, LB_AL, LB_SP, LB_SP, LB_AL, LB_AL, LB_AL, LB_AL, LB_AL,
	LB_AL, LB_AL, LB_AL, LB_AL, LB_AL, LB_AL, LB_AL, LB_AL, LB_AL, LB_AL, LB_AL, LB_AL, LB_AL, LB_AL, LB_AL, LB_AL,
	LB_SP, LB_EX, LB_QU, LB_AL, LB_PR, LB_PO, LB_AL, LB_QU, LB_OP, LB_CP, LB_AL, LB_PR, LB_IS, LB_HY, LB_IS, LB_SY,
	LB_NU, LB_NU, LB_NU, LB_NU, LB_NU, LB_NU, LB_NU, LB_NU, LB_NU, LB_NU, LB_IS, LB_IS, LB_AL, LB_AL, LB_AL, LB_EX,
	LB_AL, LB_AL, LB_AL, LB_AL, LB_AL, LB_AL, LB_AL, LB_AL, LB_AL, LB_AL, LB_AL, LB_AL, LB_AL, LB_AL, LB_AL, LB_AL,
	LB_AL, LB_AL, LB_AL, LB_AL, LB_AL, LB_AL, LB_AL, LB_AL, LB_AL, LB_AL, LB_AL, LB_OP, LB_PR, LB_CP, LB_AL, LB_AL,
	LB_AL, LB_AL, LB_AL, LB_AL, LB_AL, LB_AL, LB_AL, LB_AL, LB_AL, LB_AL, LB_AL, LB_AL, LB_AL, LB_AL, LB_AL, LB_AL,
	LB_AL, LB_AL, LB_AL, LB_AL, LB_AL, LB_AL, LB_AL, LB_AL, LB_AL, LB_AL, LB_AL, LB_OP, LB_BA, LB_CL, LB_AL, LB_AL
};

/*
 * UAX #14 Line_Break classes for CJK symbols and kana (U+3000..U+30FF).
 *
 * Derived from Unicode 15.1.0 LineBreak.txt and EastAsianWidth.txt.  Direct
 * table lookup avoids binary search on Japanese punctuation, hiragana and
 * katakana.
 */
static const uint8_t linebreak_cjk30_class[256] = {
	LB_BA, LB_CL, LB_CL, LB_ID, LB_ID, LB_NS, LB_ID, LB_ID, LB_OP_EA, LB_CL, LB_OP_EA, LB_CL, LB_OP_EA, LB_CL, LB_OP_EA, LB_CL,
	LB_OP_EA, LB_CL, LB_ID, LB_ID, LB_OP_EA, LB_CL, LB_OP_EA, LB_CL, LB_OP_EA, LB_CL, LB_OP_EA, LB_CL, LB_NS, LB_OP_EA, LB_CL, LB_CL,
	LB_ID, LB_ID, LB_ID, LB_ID, LB_ID, LB_ID, LB_ID, LB_ID, LB_ID, LB_ID, LB_AL, LB_AL, LB_AL, LB_AL, LB_AL, LB_AL,
	LB_ID, LB_ID, LB_ID, LB_ID, LB_ID, LB_AL, LB_ID, LB_ID, LB_ID, LB_ID, LB_ID, LB_NS, LB_NS, LB_ID, LB_ID, LB_ID,
	LB_AL, LB_CJ, LB_ID, LB_CJ, LB_ID, LB_CJ, LB_ID, LB_CJ, LB_ID, LB_CJ, LB_ID, LB_ID, LB_ID, LB_ID, LB_ID, LB_ID,
	LB_ID, LB_ID, LB_ID, LB_ID, LB_ID, LB_ID, LB_ID, LB_ID, LB_ID, LB_ID, LB_ID, LB_ID, LB_ID, LB_ID, LB_ID, LB_ID,
	LB_ID, LB_ID, LB_ID, LB_CJ, LB_ID, LB_ID, LB_ID, LB_ID, LB_ID, LB_ID, LB_ID, LB_ID, LB_ID, LB_ID, LB_ID, LB_ID,
	LB_ID, LB_ID, LB_ID, LB_ID, LB_ID, LB_ID, LB_ID, LB_ID, LB_ID, LB_ID, LB_ID, LB_ID, LB_ID, LB_ID, LB_ID, LB_ID,
	LB_ID, LB_ID, LB_ID, LB_CJ, LB_ID, LB_CJ, LB_ID, LB_CJ, LB_ID, LB_ID, LB_ID, LB_ID, LB_ID, LB_ID, LB_CJ, LB_ID,
	LB_ID, LB_ID, LB_ID, LB_ID, LB_ID, LB_CJ, LB_CJ, LB_AL, LB_AL, LB_ID, LB_ID, LB_NS, LB_NS, LB_NS, LB_NS, LB_ID,
	LB_NS, LB_CJ, LB_ID, LB_CJ, LB_ID, LB_CJ, LB_ID, LB_CJ, LB_ID, LB_CJ, LB_ID, LB_ID, LB_ID, LB_ID, LB_ID, LB_ID,
	LB_ID, LB_ID, LB_ID, LB_ID, LB_ID, LB_ID, LB_ID, LB_ID, LB_ID, LB_ID, LB_ID, LB_ID, LB_ID, LB_ID, LB_ID, LB_ID,
	LB_ID, LB_ID, LB_ID, LB_CJ, LB_ID, LB_ID, LB_ID, LB_ID, LB_ID, LB_ID, LB_ID, LB_ID, LB_ID, LB_ID, LB_ID, LB_ID,
	LB_ID, LB_ID, LB_ID, LB_ID, LB_ID, LB_ID, LB_ID, LB_ID, LB_ID, LB_ID, LB_ID, LB_ID, LB_ID, LB_ID, LB_ID, LB_ID,
	LB_ID, LB_ID, LB_ID, LB_CJ, LB_ID, LB_CJ, LB_ID, LB_CJ, LB_ID, LB_ID, LB_ID, LB_ID, LB_ID, LB_ID, LB_CJ, LB_ID,
	LB_ID, LB_ID, LB_ID, LB_ID, LB_ID, LB_CJ, LB_CJ, LB_ID, LB_ID, LB_ID, LB_ID, LB_NS, LB_CJ, LB_NS, LB_NS, LB_ID
};

/*
 * Sorted non-ASCII UAX #14 Line_Break class ranges (non-LB_AL entries).
 *
 * Derived from Unicode 15.1.0 LineBreak.txt and EastAsianWidth.txt by merging
 * contiguous code points with the same class into sorted inclusive ranges.
 * ASCII, U+3000..U+30FF, large pure-ID CJK blocks, Hangul jamo/syllables,
 * ZW, ZWJ, WJ, CB, RI and EM are classified directly in linebreak_class_of.
 */
static const struct linebreak_class_range linebreak_class_ranges[] = {
	{ 0xa0U, 0xa0U, LB_GL }, { 0xa1U, 0xa1U, LB_OP }, { 0xa2U, 0xa2U, LB_PO }, { 0xa3U, 0xa5U, LB_PR },
	{ 0xabU, 0xabU, LB_QU }, { 0xadU, 0xadU, LB_BA }, { 0xb0U, 0xb0U, LB_PO }, { 0xb1U, 0xb1U, LB_PR },
	{ 0xb4U, 0xb4U, LB_BB }, { 0xbbU, 0xbbU, LB_QU }, { 0xbfU, 0xbfU, LB_OP }, { 0x2c8U, 0x2c8U, LB_BB },
	{ 0x2ccU, 0x2ccU, LB_BB }, { 0x2dfU, 0x2dfU, LB_BB }, { 0x34fU, 0x34fU, LB_GL }, { 0x35cU, 0x362U, LB_GL },
	{ 0x37eU, 0x37eU, LB_IS }, { 0x589U, 0x589U, LB_IS }, { 0x58aU, 0x58aU, LB_BA }, { 0x58fU, 0x58fU, LB_PR },
	{ 0x5beU, 0x5beU, LB_BA }, { 0x5c6U, 0x5c6U, LB_EX }, { 0x5d0U, 0x5eaU, LB_HL }, { 0x5efU, 0x5f2U, LB_HL },
	{ 0x600U, 0x605U, LB_NU }, { 0x609U, 0x60bU, LB_PO }, { 0x60cU, 0x60dU, LB_IS }, { 0x61bU, 0x61bU, LB_EX },
	{ 0x61dU, 0x61fU, LB_EX }, { 0x660U, 0x669U, LB_NU }, { 0x66aU, 0x66aU, LB_PO }, { 0x66bU, 0x66cU, LB_NU },
	{ 0x6d4U, 0x6d4U, LB_EX }, { 0x6ddU, 0x6ddU, LB_NU }, { 0x6f0U, 0x6f9U, LB_NU }, { 0x7c0U, 0x7c9U, LB_NU },
	{ 0x7f8U, 0x7f8U, LB_IS }, { 0x7f9U, 0x7f9U, LB_EX }, { 0x7feU, 0x7ffU, LB_PR }, { 0x890U, 0x891U, LB_NU },
	{ 0x8e2U, 0x8e2U, LB_NU }, { 0x964U, 0x965U, LB_BA }, { 0x966U, 0x96fU, LB_NU }, { 0x9e6U, 0x9efU, LB_NU },
	{ 0x9f2U, 0x9f3U, LB_PO }, { 0x9f9U, 0x9f9U, LB_PO }, { 0x9fbU, 0x9fbU, LB_PR }, { 0xa66U, 0xa6fU, LB_NU },
	{ 0xae6U, 0xaefU, LB_NU }, { 0xaf1U, 0xaf1U, LB_PR }, { 0xb66U, 0xb6fU, LB_NU }, { 0xbe6U, 0xbefU, LB_NU },
	{ 0xbf9U, 0xbf9U, LB_PR }, { 0xc66U, 0xc6fU, LB_NU }, { 0xc77U, 0xc77U, LB_BB }, { 0xc84U, 0xc84U, LB_BB },
	{ 0xce6U, 0xcefU, LB_NU }, { 0xd66U, 0xd6fU, LB_NU }, { 0xd79U, 0xd79U, LB_PO }, { 0xde6U, 0xdefU, LB_NU },
	{ 0xe3fU, 0xe3fU, LB_PR }, { 0xe50U, 0xe59U, LB_NU }, { 0xe5aU, 0xe5bU, LB_BA }, { 0xed0U, 0xed9U, LB_NU },
	{ 0xf01U, 0xf04U, LB_BB }, { 0xf06U, 0xf07U, LB_BB }, { 0xf08U, 0xf08U, LB_GL }, { 0xf09U, 0xf0aU, LB_BB },
	{ 0xf0bU, 0xf0bU, LB_BA }, { 0xf0cU, 0xf0cU, LB_GL }, { 0xf0dU, 0xf11U, LB_EX }, { 0xf12U, 0xf12U, LB_GL },
	{ 0xf14U, 0xf14U, LB_EX }, { 0xf20U, 0xf29U, LB_NU }, { 0xf34U, 0xf34U, LB_BA }, { 0xf3aU, 0xf3aU, LB_OP },
	{ 0xf3bU, 0xf3bU, LB_CL }, { 0xf3cU, 0xf3cU, LB_OP }, { 0xf3dU, 0xf3dU, LB_CL }, { 0xf7fU, 0xf7fU, LB_BA },
	{ 0xf85U, 0xf85U, LB_BA }, { 0xfbeU, 0xfbfU, LB_BA }, { 0xfd0U, 0xfd1U, LB_BB }, { 0xfd2U, 0xfd2U, LB_BA },
	{ 0xfd3U, 0xfd3U, LB_BB }, { 0xfd9U, 0xfdaU, LB_GL }, { 0x1040U, 0x1049U, LB_NU }, { 0x104aU, 0x104bU, LB_BA },
	{ 0x1090U, 0x1099U, LB_NU }, { 0x1361U, 0x1361U, LB_BA }, { 0x1400U, 0x1400U, LB_BA }, { 0x1680U, 0x1680U, LB_BA },
	{ 0x169bU, 0x169bU, LB_OP }, { 0x169cU, 0x169cU, LB_CL }, { 0x16ebU, 0x16edU, LB_BA }, { 0x1735U, 0x1736U, LB_BA },
	{ 0x17d4U, 0x17d5U, LB_BA }, { 0x17d6U, 0x17d6U, LB_NS }, { 0x17d8U, 0x17d8U, LB_BA }, { 0x17daU, 0x17daU, LB_BA },
	{ 0x17dbU, 0x17dbU, LB_PR }, { 0x17e0U, 0x17e9U, LB_NU }, { 0x1802U, 0x1803U, LB_EX }, { 0x1804U, 0x1805U, LB_BA },
	{ 0x1806U, 0x1806U, LB_BB }, { 0x1808U, 0x1809U, LB_EX }, { 0x180eU, 0x180eU, LB_GL }, { 0x1810U, 0x1819U, LB_NU },
	{ 0x1944U, 0x1945U, LB_EX }, { 0x1946U, 0x194fU, LB_NU }, { 0x19d0U, 0x19d9U, LB_NU }, { 0x1a80U, 0x1a89U, LB_NU },
	{ 0x1a90U, 0x1a99U, LB_NU }, { 0x1b50U, 0x1b59U, LB_ID }, { 0x1b5aU, 0x1b5bU, LB_BA }, { 0x1b5cU, 0x1b5cU, LB_ID },
	{ 0x1b5dU, 0x1b60U, LB_BA }, { 0x1b61U, 0x1b6aU, LB_ID }, { 0x1b74U, 0x1b7cU, LB_ID }, { 0x1b7dU, 0x1b7eU, LB_BA },
	{ 0x1bb0U, 0x1bb9U, LB_NU }, { 0x1c3bU, 0x1c3fU, LB_BA }, { 0x1c40U, 0x1c49U, LB_NU }, { 0x1c50U, 0x1c59U, LB_NU },
	{ 0x1c7eU, 0x1c7fU, LB_BA }, { 0x1dcdU, 0x1dcdU, LB_GL }, { 0x1dfcU, 0x1dfcU, LB_GL }, { 0x1ffdU, 0x1ffdU, LB_BB },
	{ 0x2000U, 0x2006U, LB_BA }, { 0x2007U, 0x2007U, LB_GL }, { 0x2008U, 0x200aU, LB_BA }, { 0x2010U, 0x2010U, LB_BA },
	{ 0x2011U, 0x2011U, LB_GL }, { 0x2012U, 0x2013U, LB_BA }, { 0x2014U, 0x2014U, LB_B2 }, { 0x2018U, 0x2019U, LB_QU },
	{ 0x201aU, 0x201aU, LB_OP }, { 0x201bU, 0x201dU, LB_QU }, { 0x201eU, 0x201eU, LB_OP }, { 0x201fU, 0x201fU, LB_QU },
	{ 0x2024U, 0x2026U, LB_IN }, { 0x2027U, 0x2027U, LB_BA }, { 0x202fU, 0x202fU, LB_GL }, { 0x2030U, 0x2037U, LB_PO },
	{ 0x2039U, 0x203aU, LB_QU }, { 0x203cU, 0x203dU, LB_NS }, { 0x2044U, 0x2044U, LB_IS }, { 0x2045U, 0x2045U, LB_OP },
	{ 0x2046U, 0x2046U, LB_CL }, { 0x2047U, 0x2049U, LB_NS }, { 0x2056U, 0x2056U, LB_BA }, { 0x2057U, 0x2057U, LB_PO },
	{ 0x2058U, 0x205bU, LB_BA }, { 0x205dU, 0x205fU, LB_BA }, { 0x207dU, 0x207dU, LB_OP }, { 0x207eU, 0x207eU, LB_CL },
	{ 0x208dU, 0x208dU, LB_OP }, { 0x208eU, 0x208eU, LB_CL }, { 0x20a0U, 0x20a6U, LB_PR }, { 0x20a7U, 0x20a7U, LB_PO },
	{ 0x20a8U, 0x20b5U, LB_PR }, { 0x20b6U, 0x20b6U, LB_PO }, { 0x20b7U, 0x20baU, LB_PR }, { 0x20bbU, 0x20bbU, LB_PO },
	{ 0x20bcU, 0x20bdU, LB_PR }, { 0x20beU, 0x20beU, LB_PO }, { 0x20bfU, 0x20bfU, LB_PR }, { 0x20c0U, 0x20c0U, LB_PO },
	{ 0x20c1U, 0x20cfU, LB_PR }, { 0x2103U, 0x2103U, LB_PO }, { 0x2109U, 0x2109U, LB_PO }, { 0x2116U, 0x2116U, LB_PR },
	{ 0x2212U, 0x2213U, LB_PR }, { 0x22efU, 0x22efU, LB_IN }, { 0x2308U, 0x2308U, LB_OP }, { 0x2309U, 0x2309U, LB_CL },
	{ 0x230aU, 0x230aU, LB_OP }, { 0x230bU, 0x230bU, LB_CL }, { 0x231aU, 0x231bU, LB_ID }, { 0x2329U, 0x2329U, LB_OP_EA },
	{ 0x232aU, 0x232aU, LB_CL }, { 0x23f0U, 0x23f3U, LB_ID }, { 0x2600U, 0x2603U, LB_ID }, { 0x2614U, 0x2615U, LB_ID },
	{ 0x2618U, 0x2618U, LB_ID }, { 0x261aU, 0x261fU, LB_ID }, { 0x2639U, 0x263bU, LB_ID }, { 0x2668U, 0x2668U, LB_ID },
	{ 0x267fU, 0x267fU, LB_ID }, { 0x26bdU, 0x26c8U, LB_ID }, { 0x26cdU, 0x26cdU, LB_ID }, { 0x26cfU, 0x26d1U, LB_ID },
	{ 0x26d3U, 0x26d4U, LB_ID }, { 0x26d8U, 0x26d9U, LB_ID }, { 0x26dcU, 0x26dcU, LB_ID }, { 0x26dfU, 0x26e1U, LB_ID },
	{ 0x26eaU, 0x26eaU, LB_ID }, { 0x26f1U, 0x26f5U, LB_ID }, { 0x26f7U, 0x26faU, LB_ID }, { 0x26fdU, 0x2704U, LB_ID },
	{ 0x2708U, 0x270dU, LB_ID }, { 0x275bU, 0x2760U, LB_QU }, { 0x2762U, 0x2763U, LB_EX }, { 0x2764U, 0x2764U, LB_ID },
	{ 0x2768U, 0x2768U, LB_OP }, { 0x2769U, 0x2769U, LB_CL }, { 0x276aU, 0x276aU, LB_OP }, { 0x276bU, 0x276bU, LB_CL },
	{ 0x276cU, 0x276cU, LB_OP }, { 0x276dU, 0x276dU, LB_CL }, { 0x276eU, 0x276eU, LB_OP }, { 0x276fU, 0x276fU, LB_CL },
	{ 0x2770U, 0x2770U, LB_OP }, { 0x2771U, 0x2771U, LB_CL }, { 0x2772U, 0x2772U, LB_OP }, { 0x2773U, 0x2773U, LB_CL },
	{ 0x2774U, 0x2774U, LB_OP }, { 0x2775U, 0x2775U, LB_CL }, { 0x27c5U, 0x27c5U, LB_OP }, { 0x27c6U, 0x27c6U, LB_CL },
	{ 0x27e6U, 0x27e6U, LB_OP }, { 0x27e7U, 0x27e7U, LB_CL }, { 0x27e8U, 0x27e8U, LB_OP }, { 0x27e9U, 0x27e9U, LB_CL },
	{ 0x27eaU, 0x27eaU, LB_OP }, { 0x27ebU, 0x27ebU, LB_CL }, { 0x27ecU, 0x27ecU, LB_OP }, { 0x27edU, 0x27edU, LB_CL },
	{ 0x27eeU, 0x27eeU, LB_OP }, { 0x27efU, 0x27efU, LB_CL }, { 0x2983U, 0x2983U, LB_OP }, { 0x2984U, 0x2984U, LB_CL },
	{ 0x2985U, 0x2985U, LB_OP }, { 0x2986U, 0x2986U, LB_CL }, { 0x2987U, 0x2987U, LB_OP }, { 0x2988U, 0x2988U, LB_CL },
	{ 0x2989U, 0x2989U, LB_OP }, { 0x298aU, 0x298aU, LB_CL }, { 0x298bU, 0x298bU, LB_OP }, { 0x298cU, 0x298cU, LB_CL },
	{ 0x298dU, 0x298dU, LB_OP }, { 0x298eU, 0x298eU, LB_CL }, { 0x298fU, 0x298fU, LB_OP }, { 0x2990U, 0x2990U, LB_CL },
	{ 0x2991U, 0x2991U, LB_OP }, { 0x2992U, 0x2992U, LB_CL }, { 0x2993U, 0x2993U, LB_OP }, { 0x2994U, 0x2994U, LB_CL },
	{ 0x2995U, 0x2995U, LB_OP }, { 0x2996U, 0x2996U, LB_CL }, { 0x2997U, 0x2997U, LB_OP }, { 0x2998U, 0x2998U, LB_CL },
	{ 0x29d8U, 0x29d8U, LB_OP }, { 0x29d9U, 0x29d9U, LB_CL }, { 0x29daU, 0x29daU, LB_OP }, { 0x29dbU, 0x29dbU, LB_CL },
	{ 0x29fcU, 0x29fcU, LB_OP }, { 0x29fdU, 0x29fdU, LB_CL }, { 0x2cf9U, 0x2cf9U, LB_EX }, { 0x2cfaU, 0x2cfcU, LB_BA },
	{ 0x2cfeU, 0x2cfeU, LB_EX }, { 0x2cffU, 0x2cffU, LB_BA }, { 0x2d70U, 0x2d70U, LB_BA }, { 0x2e00U, 0x2e0dU, LB_QU },
	{ 0x2e0eU, 0x2e15U, LB_BA }, { 0x2e17U, 0x2e17U, LB_BA }, { 0x2e18U, 0x2e18U, LB_OP }, { 0x2e19U, 0x2e19U, LB_BA },
	{ 0x2e1cU, 0x2e1dU, LB_QU }, { 0x2e20U, 0x2e21U, LB_QU }, { 0x2e22U, 0x2e22U, LB_OP }, { 0x2e23U, 0x2e23U, LB_CL },
	{ 0x2e24U, 0x2e24U, LB_OP }, { 0x2e25U, 0x2e25U, LB_CL }, { 0x2e26U, 0x2e26U, LB_OP }, { 0x2e27U, 0x2e27U, LB_CL },
	{ 0x2e28U, 0x2e28U, LB_OP }, { 0x2e29U, 0x2e29U, LB_CL }, { 0x2e2aU, 0x2e2dU, LB_BA }, { 0x2e2eU, 0x2e2eU, LB_EX },
	{ 0x2e30U, 0x2e31U, LB_BA }, { 0x2e33U, 0x2e34U, LB_BA }, { 0x2e3aU, 0x2e3bU, LB_B2 }, { 0x2e3cU, 0x2e3eU, LB_BA },
	{ 0x2e40U, 0x2e41U, LB_BA }, { 0x2e42U, 0x2e42U, LB_OP }, { 0x2e43U, 0x2e4aU, LB_BA }, { 0x2e4cU, 0x2e4cU, LB_BA },
	{ 0x2e4eU, 0x2e4fU, LB_BA }, { 0x2e53U, 0x2e54U, LB_EX }, { 0x2e55U, 0x2e55U, LB_OP }, { 0x2e56U, 0x2e56U, LB_CL },
	{ 0x2e57U, 0x2e57U, LB_OP }, { 0x2e58U, 0x2e58U, LB_CL }, { 0x2e59U, 0x2e59U, LB_OP }, { 0x2e5aU, 0x2e5aU, LB_CL },
	{ 0x2e5bU, 0x2e5bU, LB_OP }, { 0x2e5cU, 0x2e5cU, LB_CL }, { 0x2e5dU, 0x2e5dU, LB_BA }, { 0x2e80U, 0x2e99U, LB_ID },
	{ 0x2e9bU, 0x2ef3U, LB_ID }, { 0x2f00U, 0x2fd5U, LB_ID }, { 0x2ff0U, 0x2fffU, LB_ID }, { 0x3105U, 0x312fU, LB_ID },
	{ 0x3131U, 0x318eU, LB_ID }, { 0x3190U, 0x31e3U, LB_ID }, { 0x31efU, 0x31efU, LB_ID }, { 0x31f0U, 0x31ffU, LB_CJ },
	{ 0x3200U, 0x321eU, LB_ID }, { 0x3220U, 0x3247U, LB_ID }, { 0x3250U, 0x33ffU, LB_ID }, { 0xa000U, 0xa014U, LB_ID },
	{ 0xa015U, 0xa015U, LB_NS }, { 0xa016U, 0xa48cU, LB_ID }, { 0xa490U, 0xa4c6U, LB_ID }, { 0xa4feU, 0xa4ffU, LB_BA },
	{ 0xa60dU, 0xa60dU, LB_BA }, { 0xa60eU, 0xa60eU, LB_EX }, { 0xa60fU, 0xa60fU, LB_BA }, { 0xa620U, 0xa629U, LB_NU },
	{ 0xa6f3U, 0xa6f7U, LB_BA }, { 0xa838U, 0xa838U, LB_PO }, { 0xa874U, 0xa875U, LB_BB }, { 0xa876U, 0xa877U, LB_EX },
	{ 0xa8ceU, 0xa8cfU, LB_BA }, { 0xa8d0U, 0xa8d9U, LB_NU }, { 0xa8fcU, 0xa8fcU, LB_BB }, { 0xa900U, 0xa909U, LB_NU },
	{ 0xa92eU, 0xa92fU, LB_BA }, { 0xa9c1U, 0xa9c6U, LB_ID }, { 0xa9c7U, 0xa9c9U, LB_BA }, { 0xa9caU, 0xa9cdU, LB_ID },
	{ 0xa9cfU, 0xa9cfU, LB_BA }, { 0xa9d0U, 0xa9d9U, LB_ID }, { 0xa9deU, 0xa9dfU, LB_ID }, { 0xa9f0U, 0xa9f9U, LB_NU },
	{ 0xaa40U, 0xaa42U, LB_BA }, { 0xaa44U, 0xaa4bU, LB_BA }, { 0xaa50U, 0xaa59U, LB_ID }, { 0xaa5cU, 0xaa5cU, LB_ID },
	{ 0xaa5dU, 0xaa5fU, LB_BA }, { 0xaaf0U, 0xaaf1U, LB_BA }, { 0xabebU, 0xabebU, LB_BA }, { 0xabf0U, 0xabf9U, LB_NU },
	{ 0xfb1dU, 0xfb1dU, LB_HL }, { 0xfb1fU, 0xfb28U, LB_HL }, { 0xfb2aU, 0xfb36U, LB_HL }, { 0xfb38U, 0xfb3cU, LB_HL },
	{ 0xfb3eU, 0xfb3eU, LB_HL }, { 0xfb40U, 0xfb41U, LB_HL }, { 0xfb43U, 0xfb44U, LB_HL }, { 0xfb46U, 0xfb4fU, LB_HL },
	{ 0xfd3eU, 0xfd3eU, LB_CL }, { 0xfd3fU, 0xfd3fU, LB_OP }, { 0xfdfcU, 0xfdfcU, LB_PO }, { 0xfe10U, 0xfe10U, LB_IS },
	{ 0xfe11U, 0xfe12U, LB_CL }, { 0xfe13U, 0xfe14U, LB_IS }, { 0xfe15U, 0xfe16U, LB_EX }, { 0xfe17U, 0xfe17U, LB_OP_EA },
	{ 0xfe18U, 0xfe18U, LB_CL }, { 0xfe19U, 0xfe19U, LB_IN }, { 0xfe30U, 0xfe34U, LB_ID }, { 0xfe35U, 0xfe35U, LB_OP_EA },
	{ 0xfe36U, 0xfe36U, LB_CL }, { 0xfe37U, 0xfe37U, LB_OP_EA }, { 0xfe38U, 0xfe38U, LB_CL }, { 0xfe39U, 0xfe39U, LB_OP_EA },
	{ 0xfe3aU, 0xfe3aU, LB_CL }, { 0xfe3bU, 0xfe3bU, LB_OP_EA }, { 0xfe3cU, 0xfe3cU, LB_CL }, { 0xfe3dU, 0xfe3dU, LB_OP_EA },
	{ 0xfe3eU, 0xfe3eU, LB_CL }, { 0xfe3fU, 0xfe3fU, LB_OP_EA }, { 0xfe40U, 0xfe40U, LB_CL }, { 0xfe41U, 0xfe41U, LB_OP_EA },
	{ 0xfe42U, 0xfe42U, LB_CL }, { 0xfe43U, 0xfe43U, LB_OP_EA }, { 0xfe44U, 0xfe44U, LB_CL }, { 0xfe45U, 0xfe46U, LB_ID },
	{ 0xfe47U, 0xfe47U, LB_OP_EA }, { 0xfe48U, 0xfe48U, LB_CL }, { 0xfe49U, 0xfe4fU, LB_ID }, { 0xfe50U, 0xfe50U, LB_CL },
	{ 0xfe51U, 0xfe51U, LB_ID }, { 0xfe52U, 0xfe52U, LB_CL }, { 0xfe54U, 0xfe55U, LB_NS }, { 0xfe56U, 0xfe57U, LB_EX },
	{ 0xfe58U, 0xfe58U, LB_ID }, { 0xfe59U, 0xfe59U, LB_OP_EA }, { 0xfe5aU, 0xfe5aU, LB_CL }, { 0xfe5bU, 0xfe5bU, LB_OP_EA },
	{ 0xfe5cU, 0xfe5cU, LB_CL }, { 0xfe5dU, 0xfe5dU, LB_OP_EA }, { 0xfe5eU, 0xfe5eU, LB_CL }, { 0xfe5fU, 0xfe66U, LB_ID },
	{ 0xfe68U, 0xfe68U, LB_ID }, { 0xfe69U, 0xfe69U, LB_PR }, { 0xfe6aU, 0xfe6aU, LB_PO }, { 0xfe6bU, 0xfe6bU, LB_ID },
	{ 0xff01U, 0xff01U, LB_EX }, { 0xff02U, 0xff03U, LB_ID }, { 0xff04U, 0xff04U, LB_PR }, { 0xff05U, 0xff05U, LB_PO },
	{ 0xff06U, 0xff07U, LB_ID }, { 0xff08U, 0xff08U, LB_OP_EA }, { 0xff09U, 0xff09U, LB_CL }, { 0xff0aU, 0xff0bU, LB_ID },
	{ 0xff0cU, 0xff0cU, LB_CL }, { 0xff0dU, 0xff0dU, LB_ID }, { 0xff0eU, 0xff0eU, LB_CL }, { 0xff0fU, 0xff19U, LB_ID },
	{ 0xff1aU, 0xff1bU, LB_NS }, { 0xff1cU, 0xff1eU, LB_ID }, { 0xff1fU, 0xff1fU, LB_EX }, { 0xff20U, 0xff3aU, LB_ID },
	{ 0xff3bU, 0xff3bU, LB_OP_EA }, { 0xff3cU, 0xff3cU, LB_ID }, { 0xff3dU, 0xff3dU, LB_CL }, { 0xff3eU, 0xff5aU, LB_ID },
	{ 0xff5bU, 0xff5bU, LB_OP_EA }, { 0xff5cU, 0xff5cU, LB_ID }, { 0xff5dU, 0xff5dU, LB_CL }, { 0xff5eU, 0xff5eU, LB_ID },
	{ 0xff5fU, 0xff5fU, LB_OP_EA }, { 0xff60U, 0xff61U, LB_CL }, { 0xff62U, 0xff62U, LB_OP_EA }, { 0xff63U, 0xff64U, LB_CL },
	{ 0xff65U, 0xff65U, LB_NS }, { 0xff66U, 0xff66U, LB_ID }, { 0xff67U, 0xff70U, LB_CJ }, { 0xff71U, 0xff9dU, LB_ID },
	{ 0xff9eU, 0xff9fU, LB_NS }, { 0xffa0U, 0xffbeU, LB_ID }, { 0xffc2U, 0xffc7U, LB_ID }, { 0xffcaU, 0xffcfU, LB_ID },
	{ 0xffd2U, 0xffd7U, LB_ID }, { 0xffdaU, 0xffdcU, LB_ID }, { 0xffe0U, 0xffe0U, LB_PO }, { 0xffe1U, 0xffe1U, LB_PR },
	{ 0xffe2U, 0xffe4U, LB_ID }, { 0xffe5U, 0xffe6U, LB_PR }, { 0x10100U, 0x10102U, LB_BA }, { 0x1039fU, 0x1039fU, LB_BA },
	{ 0x103d0U, 0x103d0U, LB_BA }, { 0x104a0U, 0x104a9U, LB_NU }, { 0x10857U, 0x10857U, LB_BA }, { 0x1091fU, 0x1091fU, LB_BA },
	{ 0x10a50U, 0x10a57U, LB_BA }, { 0x10af0U, 0x10af5U, LB_BA }, { 0x10af6U, 0x10af6U, LB_IN }, { 0x10b39U, 0x10b3fU, LB_BA },
	{ 0x10d30U, 0x10d39U, LB_NU }, { 0x10eadU, 0x10eadU, LB_BA }, { 0x11047U, 0x11048U, LB_BA }, { 0x11049U, 0x1104dU, LB_ID },
	{ 0x11052U, 0x11065U, LB_ID }, { 0x1107fU, 0x1107fU, LB_GL }, { 0x110bdU, 0x110bdU, LB_NU }, { 0x110beU, 0x110c1U, LB_BA },
	{ 0x110cdU, 0x110cdU, LB_NU }, { 0x110f0U, 0x110f9U, LB_NU }, { 0x11136U, 0x1113fU, LB_NU }, { 0x11140U, 0x11143U, LB_BA },
	{ 0x11175U, 0x11175U, LB_BB }, { 0x111c5U, 0x111c6U, LB_BA }, { 0x111c8U, 0x111c8U, LB_BA }, { 0x111d0U, 0x111d9U, LB_NU },
	{ 0x111dbU, 0x111dbU, LB_BB }, { 0x111ddU, 0x111dfU, LB_BA }, { 0x11238U, 0x11239U, LB_BA }, { 0x1123bU, 0x1123cU, LB_BA },
	{ 0x112a9U, 0x112a9U, LB_BA }, { 0x112f0U, 0x112f9U, LB_NU }, { 0x1133dU, 0x1133dU, LB_BA }, { 0x1135dU, 0x1135dU, LB_BA },
	{ 0x1144bU, 0x1144eU, LB_BA }, { 0x11450U, 0x11459U, LB_NU }, { 0x1145aU, 0x1145bU, LB_BA }, { 0x114d0U, 0x114d9U, LB_NU },
	{ 0x115c1U, 0x115c1U, LB_BB }, { 0x115c2U, 0x115c3U, LB_BA }, { 0x115c4U, 0x115c5U, LB_EX }, { 0x115c9U, 0x115d7U, LB_BA },
	{ 0x11641U, 0x11642U, LB_BA }, { 0x11650U, 0x11659U, LB_NU }, { 0x11660U, 0x1166cU, LB_BB }, { 0x116c0U, 0x116c9U, LB_NU },
	{ 0x11730U, 0x11739U, LB_NU }, { 0x1173cU, 0x1173eU, LB_BA }, { 0x118e0U, 0x118e9U, LB_NU }, { 0x11944U, 0x11946U, LB_BA },
	{ 0x11950U, 0x11959U, LB_ID }, { 0x119e2U, 0x119e2U, LB_BB }, { 0x11a3fU, 0x11a3fU, LB_BB }, { 0x11a41U, 0x11a44U, LB_BA },
	{ 0x11a45U, 0x11a45U, LB_BB }, { 0x11a9aU, 0x11a9cU, LB_BA }, { 0x11a9eU, 0x11aa0U, LB_BB }, { 0x11aa1U, 0x11aa2U, LB_BA },
	{ 0x11b00U, 0x11b09U, LB_BB }, { 0x11c41U, 0x11c45U, LB_BA }, { 0x11c50U, 0x11c59U, LB_NU }, { 0x11c70U, 0x11c70U, LB_BB },
	{ 0x11c71U, 0x11c71U, LB_EX }, { 0x11d50U, 0x11d59U, LB_NU }, { 0x11da0U, 0x11da9U, LB_NU }, { 0x11ef2U, 0x11ef2U, LB_BA },
	{ 0x11ef7U, 0x11ef8U, LB_BA }, { 0x11f43U, 0x11f44U, LB_BA }, { 0x11f45U, 0x11f4fU, LB_ID }, { 0x11fddU, 0x11fe0U, LB_PO },
	{ 0x11fffU, 0x11fffU, LB_BA }, { 0x12470U, 0x12474U, LB_BA }, { 0x13258U, 0x1325aU, LB_OP }, { 0x1325bU, 0x1325dU, LB_CL },
	{ 0x13282U, 0x13282U, LB_CL }, { 0x13286U, 0x13286U, LB_OP }, { 0x13287U, 0x13287U, LB_CL }, { 0x13288U, 0x13288U, LB_OP },
	{ 0x13289U, 0x13289U, LB_CL }, { 0x13379U, 0x13379U, LB_OP }, { 0x1337aU, 0x1337bU, LB_CL }, { 0x1342fU, 0x1342fU, LB_OP },
	{ 0x13430U, 0x13436U, LB_GL }, { 0x13437U, 0x13437U, LB_OP }, { 0x13438U, 0x13438U, LB_CL }, { 0x13439U, 0x1343bU, LB_GL },
	{ 0x1343cU, 0x1343cU, LB_OP }, { 0x1343dU, 0x1343dU, LB_CL }, { 0x1343eU, 0x1343eU, LB_OP }, { 0x1343fU, 0x1343fU, LB_CL },
	{ 0x145ceU, 0x145ceU, LB_OP }, { 0x145cfU, 0x145cfU, LB_CL }, { 0x16a60U, 0x16a69U, LB_NU }, { 0x16a6eU, 0x16a6fU, LB_BA },
	{ 0x16ac0U, 0x16ac9U, LB_NU }, { 0x16af5U, 0x16af5U, LB_BA }, { 0x16b37U, 0x16b39U, LB_BA }, { 0x16b44U, 0x16b44U, LB_BA },
	{ 0x16b50U, 0x16b59U, LB_NU }, { 0x16e97U, 0x16e98U, LB_BA }, { 0x16fe0U, 0x16fe3U, LB_NS }, { 0x16fe4U, 0x16fe4U, LB_GL },
	{ 0x17000U, 0x187f7U, LB_ID }, { 0x18800U, 0x18affU, LB_ID }, { 0x18d00U, 0x18d08U, LB_ID }, { 0x1b000U, 0x1b122U, LB_ID },
	{ 0x1b132U, 0x1b132U, LB_CJ }, { 0x1b150U, 0x1b152U, LB_CJ }, { 0x1b155U, 0x1b155U, LB_CJ }, { 0x1b164U, 0x1b167U, LB_CJ },
	{ 0x1b170U, 0x1b2fbU, LB_ID }, { 0x1bc9fU, 0x1bc9fU, LB_BA }, { 0x1d7ceU, 0x1d7ffU, LB_NU }, { 0x1da87U, 0x1da8aU, LB_BA },
	{ 0x1e140U, 0x1e149U, LB_NU }, { 0x1e2f0U, 0x1e2f9U, LB_NU }, { 0x1e2ffU, 0x1e2ffU, LB_PR }, { 0x1e4f0U, 0x1e4f9U, LB_NU },
	{ 0x1e950U, 0x1e959U, LB_NU }, { 0x1e95eU, 0x1e95fU, LB_OP }, { 0x1ecacU, 0x1ecacU, LB_PO }, { 0x1ecb0U, 0x1ecb0U, LB_PO },
	{ 0x1f000U, 0x1f0ffU, LB_ID }, { 0x1f10dU, 0x1f10fU, LB_ID }, { 0x1f16dU, 0x1f16fU, LB_ID }, { 0x1f1adU, 0x1f1e5U, LB_ID },
	{ 0x1f200U, 0x1f39bU, LB_ID }, { 0x1f39eU, 0x1f3b4U, LB_ID }, { 0x1f3b7U, 0x1f3bbU, LB_ID }, { 0x1f3bdU, 0x1f3faU, LB_ID },
	{ 0x1f400U, 0x1f49fU, LB_ID }, { 0x1f4a1U, 0x1f4a1U, LB_ID }, { 0x1f4a3U, 0x1f4a3U, LB_ID }, { 0x1f4a5U, 0x1f4aeU, LB_ID },
	{ 0x1f4b0U, 0x1f4b0U, LB_ID }, { 0x1f4b3U, 0x1f4ffU, LB_ID }, { 0x1f507U, 0x1f516U, LB_ID }, { 0x1f525U, 0x1f531U, LB_ID },
	{ 0x1f54aU, 0x1f5d3U, LB_ID }, { 0x1f5dcU, 0x1f5f3U, LB_ID }, { 0x1f5faU, 0x1f64fU, LB_ID }, { 0x1f676U, 0x1f678U, LB_QU },
	{ 0x1f679U, 0x1f67bU, LB_NS }, { 0x1f680U, 0x1f6ffU, LB_ID }, { 0x1f774U, 0x1f77fU, LB_ID }, { 0x1f7d5U, 0x1f7ffU, LB_ID },
	{ 0x1f80cU, 0x1f80fU, LB_ID }, { 0x1f848U, 0x1f84fU, LB_ID }, { 0x1f85aU, 0x1f85fU, LB_ID }, { 0x1f888U, 0x1f88fU, LB_ID },
	{ 0x1f8aeU, 0x1f8ffU, LB_ID }, { 0x1f90cU, 0x1f9ffU, LB_ID }, { 0x1fa54U, 0x1faffU, LB_ID }, { 0x1fbf0U, 0x1fbf9U, LB_NU },
	{ 0x1fc00U, 0x1fffdU, LB_ID }
};

static uint32_t linebreak_strip_flags(uint32_t c);
static int linebreak_has_nu_flag(uint32_t c);
static enum linebreak_class linebreak_class_of(uint32_t c);
static int linebreak_ascii_no_break_before(uint32_t c);
static int linebreak_ascii_break_between(uint32_t before, uint32_t after);
static int linebreak_pair_breaks(uint32_t before, uint32_t after, int nu_ctx, int chinese);
static int linebreak_is_hangul(enum linebreak_class cls);
static int linebreak_hangul_no_break(enum linebreak_class before, enum linebreak_class after);
static int linebreak_cj_forbids_break(void);
static int linebreak_is_cjk(uint32_t c);
static int linebreak_is_cjk_letter(uint32_t c);
static int linebreak_is_ri(uint32_t c);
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
	uint32_t raw_before;
	int nu_ctx;
	int space;
	int quote_before;
	int quote_after;
	int allowed;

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

	/* Both-ASCII pairs (including LINEBREAK_MINUS or flagged ASCII) use the ASCII path. */
	if ((raw_before < 0x80U || raw_before == LINEBREAK_MINUS) && after < 0x80U) {
		allowed = linebreak_ascii_break_between(raw_before, after);
		return allowed;
	}

	/* Quotation marks handled by linebreak_is_quote stay with their neighbors. */
	quote_before = linebreak_is_quote(raw_before);
	quote_after = linebreak_is_quote(after);
	if (quote_before || quote_after)
		return 0;

	/* Evaluates the two-character UAX #14 rules for all remaining pairs. */
	allowed = linebreak_pair_breaks(raw_before, after, nu_ctx, chinese);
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
	uint32_t raw_before;
	int may_break;
	int space;
	int dash;
	int cjk_before;
	int cjk_after;
	int letter_before;
	int letter_after;

	/* Only where a line may break anyway. */
	may_break = text_break_between(before, after, chinese);
	if (!may_break)
		return 0;

	/* Strips any internal context flag before inspecting the previous character. */
	raw_before = linebreak_strip_flags(before);

	/* After a space, a zero width space or a soft hyphen. */
	space = text_is_space(raw_before);
	if (space || raw_before == 0x200bU || raw_before == 0x00adU)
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
	int chinese)
{
	uint32_t raw_before;
	int forbidden;

	/* Strips any internal context flag before inspecting the previous character. */
	raw_before = linebreak_strip_flags(before);

	/* Both-ASCII pairs use the ASCII no-break lists so break-all allows breaking before '|'. */
	if ((raw_before < 0x80U || raw_before == LINEBREAK_MINUS) && after < 0x80U) {
		forbidden = linebreak_ascii_no_break_before(after);
		if (forbidden)
			return 0;
		if (raw_before == '(' || raw_before == '[' || raw_before == '{')
			return 0;
		return 1;
	}

	/* Forbids breaking before closing punctuation or after opening punctuation. */
	forbidden = linebreak_no_break_before(after, chinese);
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

	/* Anywhere else inside a word may break under break-all. */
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
	uint32_t raw_code_point;
	int cjk;

	/* Strips any internal context flag carried from text_break_previous. */
	raw_code_point = linebreak_strip_flags(code_point);

	/* Hangul is spaced by words rather than between syllables. */
	if (raw_code_point >= 0xac00U && raw_code_point <= 0xd7afU)
		return 0;

	/* Reports whether the code point is in a CJK block. */
	cjk = linebreak_is_cjk(raw_code_point);
	return cjk;
}

/* Removes the LB25 numeric-context bit while preserving sentinel values. */
static uint32_t
linebreak_strip_flags(
	uint32_t c)
{
	/* Sentinels carry bit 31 and must remain intact. */
	if ((c & 0x80000000U) != 0U)
		return c;

	/* Clears the numeric-context bit from an ordinary code point. */
	return c & ~LINEBREAK_NU_FLAG;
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

	/* Fast path for ASCII code points via the 128-entry lookup table. */
	if (c < 0x80U)
		return (enum linebreak_class)linebreak_ascii_class[c];

	/* Fast path for CJK symbols, hiragana and katakana via the 256-entry table. */
	if (c >= 0x3000U && c <= 0x30ffU)
		return (enum linebreak_class)linebreak_cjk30_class[c - 0x3000U];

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
	count = sizeof(linebreak_class_ranges) / sizeof(linebreak_class_ranges[0]);
	low = 0U;
	high = count;
	while (low < high) {
		mid = low + (high - low) / 2U;
		if (c < linebreak_class_ranges[mid].first)
			high = mid;
		else if (c > linebreak_class_ranges[mid].last)
			low = mid + 1U;
		else
			return (enum linebreak_class)linebreak_class_ranges[mid].cls;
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

/* Evaluates the line-break rules for pairs where both characters are ASCII. */
static int
linebreak_ascii_break_between(
	uint32_t before,
	uint32_t after)
{
	int forbidden;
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

	/* Quotation marks and trailing space suppress hyphen and question-mark breaks. */
	space = text_is_space(after);
	quote_before = linebreak_is_quote(before);
	quote_after = linebreak_is_quote(after);
	if (space || quote_before || quote_after)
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
	int chinese)
{
	enum linebreak_class b;
	enum linebreak_class a;
	int b_al;
	int a_al;
	int forbid_cj;
	int cjk_before;
	int hangul_forbid;
	int b_hangul;
	int a_hangul;

	/* Classifies both adjacent code points. */
	b = linebreak_class_of(before);
	a = linebreak_class_of(after);

	/* Resolves UAX #14 class CJ via the single strictness policy point (CSS Text 3 section 5.3). */
	if (b == LB_CJ)
		b = LB_ID;
	if (a == LB_CJ) {
		forbid_cj = linebreak_cj_forbids_break();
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

	/* LB13: do not break before CL, CP, EX, IS or SY. */
	if (a == LB_CL || a == LB_CP || a == LB_EX || a == LB_IS || a == LB_SY)
		return 0;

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

	/* LB21: do not break before BA, HY or NS (except Chinese U+301C/U+30A0, CSS Text 3 section 5.3), or after BB. */
	if (a == LB_BA || a == LB_HY || b == LB_BB)
		return 0;
	if (a == LB_NS) {
		if (!chinese || (after != 0x301cU && after != 0x30a0U))
			return 0;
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

	/* LB23a: do not break between numeric prefixes and ideographs, or ideographs and postfixes. */
	if (b == LB_PR && (a == LB_ID || a == LB_EM))
		return 0;
	if ((b == LB_ID || b == LB_EM) && a == LB_PO)
		return 0;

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
linebreak_cj_forbids_break(void)
{
	/* Default auto/normal strictness allows breaks before CJ characters. */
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
	int chinese)
{
	enum linebreak_class cls;
	int forbid_cj;

	/* The two nonstarters Chinese text lets a line begin with (CSS Text 3 section 5.3). */
	if (chinese && (c == 0x301cU || c == 0x30a0U))
		return 0;

	/* Classifies the code point using the unified UAX #14 table. */
	cls = linebreak_class_of(c);
	if (cls == LB_CJ) {
		forbid_cj = linebreak_cj_forbids_break();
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
