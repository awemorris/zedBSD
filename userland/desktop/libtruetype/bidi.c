/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The order in which a line of text that holds Hebrew, Arabic or another
 * right-to-left script is drawn: the Unicode Bidirectional Algorithm (UAX #9)
 * without its explicit formatting characters, which are neutral here, so that
 * a name cannot be turned round by them.  The line's direction is that of its
 * first strong character (rules P2 and P3).
 *
 * One pass goes over the characters in the order written, and gives each a
 * kind: left, right, a number, or neutral until what follows is known (rules
 * W1 to W7, N0 to N2).  Stretches of one level become runs, which are then put
 * in the order they stand from the left (rules L1 and L2).  Only the levels 0
 * to 2 exist without the explicit characters.
 */

#include <truetype/truetype.h>

#include "../bidi.h"

#include <string.h>

/* What a character stands for once the rules for numbers are applied. */
#define BIDI_KIND_NEUTRAL	0
#define BIDI_KIND_LEFT		1
#define BIDI_KIND_NUMBER	2
#define BIDI_KIND_RIGHT		3

/* What the character before was to a number: none, a digit, an Arabic digit, or a sign that ends a number. */
#define BIDI_DIGIT_NONE		0
#define BIDI_DIGIT_EUROPEAN	1
#define BIDI_DIGIT_ARABIC	2
#define BIDI_DIGIT_SIGN		3

/* The brackets open at once whose kind is remembered, the bytes looked through for a closing one, and the signs for a digit. */
#define BIDI_BRACKETS		8U
#define BIDI_BRACKET_BYTES	256U
#define BIDI_SIGNS		8U

/* The character a byte that starts none is read as. */
#define BIDI_REPLACEMENT	0xfffdU

/*
 * The pass over a line: the text and the level of its direction (0 or 1); the
 * last strong class met (DESKTOP_BIDI_ARABIC for an Arabic letter); the kind of
 * the character before and what it was to a number; the kind before the
 * neutral characters that are waiting (left or right); the closing brackets
 * whose kind is known; and the runs so far.
 */
struct bidi_pass {
	const char *text;
	size_t length;
	int base;
	int strong;
	int kind;
	int digit;
	int side;
	size_t closing[BIDI_BRACKETS];
	int closing_kind[BIDI_BRACKETS];
	unsigned closing_count;
	struct truetype_bidi_run *runs;
	unsigned count;
};

static int bidi_needed(const char *text, size_t length, int *base);
static void bidi_lay(struct bidi_pass *pass, size_t solid);
static int bidi_kind(struct bidi_pass *pass, size_t offset, uint32_t code_point, size_t next);
static int bidi_neutral(struct bidi_pass *pass, size_t offset, uint32_t code_point, size_t next);
static int bidi_bracket(struct bidi_pass *pass, size_t offset, uint32_t code_point, size_t next);
static int bidi_side(int kind);
static int bidi_mark(uint32_t code_point);
static int bidi_arabic_letter(uint32_t code_point);
static int bidi_sign(uint32_t code_point);
static void bidi_push(struct bidi_pass *pass, size_t start, size_t end, int kind);
static void bidi_turn(struct truetype_bidi_run *runs, unsigned count);
static uint32_t bidi_decode(const char *text, size_t length, size_t *offset);

/*
 * Puts a line of UTF-8 text in the order it is drawn: the runs from the left,
 * each a stretch of the text with its level (odd: its characters follow one
 * another from its right), and the level of the line's direction in *base.
 * runs holds TRUETYPE_BIDI_RUNS.  Returns their count, or 0, with nothing
 * written to runs, for a line without right-to-left text, which is drawn as
 * it is written.
 */
unsigned
truetype_bidi_runs(
	const char *text,
	size_t length,
	struct truetype_bidi_run *runs,
	int *base)
{
	struct bidi_pass pass;
	size_t solid;
	int needed;

	/* Most lines have no such text. */
	needed = bidi_needed(text, length, base);
	if (!needed)
		return 0U;

	/* The spaces that end the line stand at the end its direction gives them (rule L1). */
	solid = length;
	while (solid > 0U && (unsigned char)text[solid - 1U] <= 0x20U)
		solid--;

	/* Before the line stands its direction. */
	memset(&pass, 0, sizeof(pass));
	pass.text = text;
	pass.length = solid;
	pass.base = *base;
	pass.strong = DESKTOP_BIDI_LEFT;
	pass.side = BIDI_KIND_LEFT;
	if (*base != 0) {
		pass.strong = DESKTOP_BIDI_RIGHT;
		pass.side = BIDI_KIND_RIGHT;
	}
	pass.runs = runs;

	/* The runs in the order written, then those spaces, then the order drawn. */
	bidi_lay(&pass, solid);
	if (solid < length)
		bidi_push(&pass, solid, length, BIDI_KIND_NEUTRAL);
	bidi_turn(runs, pass.count);

	/* Succeeded: the line is in the order it is drawn. */
	return pass.count;
}

/*
 * Gives the mirror image a character is shown by in text read from the right
 * (brackets, comparisons and quotation marks of Unicode's Bidi_Mirrored), or
 * the character itself.
 */
uint32_t
truetype_bidi_mirror(
	uint32_t code_point)
{
	/* The pairs, each character followed by its mirror image; the table is read and never written. */
	static const uint16_t pairs[] = {
		0x0028U, 0x0029U, 0x003cU, 0x003eU, 0x005bU, 0x005dU, 0x007bU, 0x007dU,
		0x00abU, 0x00bbU, 0x2039U, 0x203aU, 0x2045U, 0x2046U, 0x2264U, 0x2265U,
		0x27e8U, 0x27e9U, 0x3008U, 0x3009U, 0x300aU, 0x300bU, 0x300cU, 0x300dU,
		0x300eU, 0x300fU, 0x3010U, 0x3011U
	};
	size_t index;

	/* The other of its pair. */
	for (index = 0; index < sizeof(pairs) / sizeof(pairs[0]); index++) {
		if (pairs[index] == code_point)
			return pairs[index ^ 1U];
	}

	/* It has none. */
	return code_point;
}

/*
 * Tells whether a line holds right-to-left text or Arabic digits, and the
 * level of its direction in *base: 1 when its first strong character is of a
 * right-to-left script, else 0.
 */
static int
bidi_needed(
	const char *text,
	size_t length,
	int *base)
{
	uint32_t code_point;
	size_t offset;
	int class;
	int found;
	int holds;
	int mark;

	/* Every character until both are known; the others of ASCII and Latin are passed by their first byte. */
	*base = 0;
	found = 0;
	holds = 0;
	offset = 0;
	while (offset < length && !(found && holds)) {
		/* After the first strong character only what may be right-to-left is read. */
		if (found && (unsigned char)text[offset] < 0xd6U) {
			offset++;
			continue;
		}

		/* The character's class; a mark has none of its own. */
		code_point = bidi_decode(text, length, &offset);
		mark = bidi_mark(code_point);
		if (mark)
			continue;
		class = desktop_bidi_class(code_point);
		if (class == DESKTOP_BIDI_RIGHT || class == DESKTOP_BIDI_ARABIC)
			holds = 1;

		/* The first strong one gives the direction. */
		if (!found && class == DESKTOP_BIDI_RIGHT)
			*base = 1;
		if (class == DESKTOP_BIDI_RIGHT || class == DESKTOP_BIDI_LEFT)
			found = 1;
	}

	/* Reports whether the order changes. */
	return holds;
}

/* Gives every character before solid a level, as runs in the order written. */
static void
bidi_lay(
	struct bidi_pass *pass,
	size_t solid)
{
	uint32_t code_point;
	size_t offset;
	size_t start;
	size_t waiting;
	int kind;

	/* Each character; the neutral ones wait for the next that is not. */
	offset = 0;
	waiting = 0;
	while (offset < solid) {
		start = offset;
		code_point = bidi_decode(pass->text, solid, &offset);
		kind = bidi_kind(pass, start, code_point, offset);
		pass->kind = kind;
		if (kind == BIDI_KIND_NEUTRAL)
			continue;

		/* Those between two of one side take it, the others the line's direction (N1 and N2). */
		if (waiting < start) {
			if (bidi_side(kind) == pass->side)
				bidi_push(pass, waiting, start, pass->side);
			else
				bidi_push(pass, waiting, start, BIDI_KIND_NEUTRAL);
		}

		/* The character itself. */
		bidi_push(pass, start, offset, kind);
		pass->side = bidi_side(kind);
		waiting = offset;
	}

	/* Those at the end stand between a side and the line's direction, which is theirs either way. */
	if (waiting < solid)
		bidi_push(pass, waiting, solid, BIDI_KIND_NEUTRAL);
}

/*
 * Tells the kind of the character at offset, which ends at next, and notes
 * what it is to those after it.
 */
static int
bidi_kind(
	struct bidi_pass *pass,
	size_t offset,
	uint32_t code_point,
	size_t next)
{
	int class;
	int kind;

	/* A mark goes with the character it stands on (W1). */
	kind = bidi_mark(code_point);
	if (kind)
		return pass->kind;

	/* A strong character. */
	class = desktop_bidi_class(code_point);
	if (class == DESKTOP_BIDI_LEFT) {
		pass->strong = DESKTOP_BIDI_LEFT;
		pass->digit = BIDI_DIGIT_NONE;
		return BIDI_KIND_LEFT;
	}

	/* One of a right-to-left script; an Arabic letter makes the digits after it Arabic (W2). */
	if (class == DESKTOP_BIDI_RIGHT) {
		pass->strong = DESKTOP_BIDI_RIGHT;
		kind = bidi_arabic_letter(code_point);
		if (kind)
			pass->strong = DESKTOP_BIDI_ARABIC;
		pass->digit = BIDI_DIGIT_NONE;
		return BIDI_KIND_RIGHT;
	}

	/* An Arabic digit, its own or by the letter before it. */
	if (class == DESKTOP_BIDI_ARABIC ||
	    (class == DESKTOP_BIDI_NUMBER && pass->strong == DESKTOP_BIDI_ARABIC)) {
		pass->digit = BIDI_DIGIT_ARABIC;
		return BIDI_KIND_NUMBER;
	}

	/* A European digit is part of the left-to-right text before it (W7), else a number. */
	if (class == DESKTOP_BIDI_NUMBER) {
		pass->digit = BIDI_DIGIT_EUROPEAN;
		if (pass->strong == DESKTOP_BIDI_LEFT)
			return BIDI_KIND_LEFT;
		return BIDI_KIND_NUMBER;
	}

	/* The others are neutral, unless a number or a pair of brackets has them. */
	kind = bidi_neutral(pass, offset, code_point, next);
	return kind;
}

/* Tells the kind of a neutral character: that of the number it is in (W4 and W5), or of its pair of brackets. */
static int
bidi_neutral(
	struct bidi_pass *pass,
	size_t offset,
	uint32_t code_point,
	size_t next)
{
	uint32_t after;
	size_t at;
	unsigned signs;
	int common;
	int sign;
	int class;
	int digit;
	int kind;

	/* The number before it goes on only when the character is part of it. */
	digit = pass->digit;
	pass->digit = BIDI_DIGIT_NONE;

	/* The class of the character after it. */
	class = DESKTOP_BIDI_NEUTRAL;
	after = 0U;
	at = next;
	if (at < pass->length) {
		after = bidi_decode(pass->text, pass->length, &at);
		class = desktop_bidi_class(after);
	}

	/* One separator between two digits is part of their number; a plus or a minus only between European ones (W4). */
	common = 0;
	if (code_point == ',' || code_point == '.' || code_point == ':' || code_point == '/' ||
	    code_point == 0xa0U || code_point == 0x060cU || code_point == 0x202fU)
		common = 1;
	if (digit == BIDI_DIGIT_EUROPEAN && class == DESKTOP_BIDI_NUMBER &&
	    (common || code_point == '+' || code_point == '-'))
		return pass->kind;
	if (digit == BIDI_DIGIT_ARABIC && common &&
	    (class == DESKTOP_BIDI_ARABIC || (class == DESKTOP_BIDI_NUMBER && pass->strong == DESKTOP_BIDI_ARABIC)))
		return pass->kind;

	/* A currency or a percent sign after a European number is part of it (W5). */
	sign = bidi_sign(code_point);
	if (sign && (digit == BIDI_DIGIT_EUROPEAN || digit == BIDI_DIGIT_SIGN)) {
		pass->digit = BIDI_DIGIT_SIGN;
		return pass->kind;
	}

	/* So is one before such a number, past the signs between them. */
	if (sign && pass->strong != DESKTOP_BIDI_ARABIC) {
		for (signs = 0; signs < BIDI_SIGNS && at < pass->length; signs++) {
			sign = bidi_sign(after);
			if (!sign)
				break;
			after = bidi_decode(pass->text, pass->length, &at);
		}

		/* The number there. */
		class = desktop_bidi_class(after);
		if (class == DESKTOP_BIDI_NUMBER) {
			pass->digit = BIDI_DIGIT_SIGN;
			if (pass->strong == DESKTOP_BIDI_LEFT)
				return BIDI_KIND_LEFT;
			return BIDI_KIND_NUMBER;
		}
	}

	/* A bracket goes with the other of its pair (N0). */
	kind = bidi_bracket(pass, offset, code_point, next);
	return kind;
}

/*
 * Tells the kind of a bracket of a pair, which is that of its partner (N0):
 * the line's direction when the pair holds text of it, else the other side when
 * the pair holds text of that one and stands after such text.  A pair without
 * text, and any other character, is neutral.
 */
static int
bidi_bracket(
	struct bidi_pass *pass,
	size_t offset,
	uint32_t code_point,
	size_t next)
{
	uint32_t closing;
	uint32_t inside;
	size_t limit;
	size_t at;
	size_t found;
	unsigned depth;
	int strong;
	int class;
	int left;
	int right;
	int kind;

	/* The partner of an opening bracket before it says what a closing one is. */
	if (pass->closing_count > 0U && pass->closing[pass->closing_count - 1U] == offset) {
		pass->closing_count--;
		kind = pass->closing_kind[pass->closing_count];
		return kind;
	}

	/* An opening bracket, while there is room to remember its partner. */
	if (code_point != '(' && code_point != '[' && code_point != '{')
		return BIDI_KIND_NEUTRAL;
	if (pass->closing_count == BIDI_BRACKETS)
		return BIDI_KIND_NEUTRAL;
	closing = truetype_bidi_mirror(code_point);

	/* What the pair holds, up to the partner. */
	limit = pass->length;
	if (limit - offset > BIDI_BRACKET_BYTES)
		limit = offset + BIDI_BRACKET_BYTES;
	strong = pass->strong;
	depth = 1U;
	left = 0;
	right = 0;
	at = next;
	found = 0U;
	while (at < limit) {
		found = at;
		inside = bidi_decode(pass->text, pass->length, &at);
		if (inside == code_point)
			depth++;
		if (inside == closing) {
			depth--;
			if (depth == 0U)
				break;
		}

		/* A digit counts as the side it is set on. */
		class = desktop_bidi_class(inside);
		if (class == DESKTOP_BIDI_LEFT || class == DESKTOP_BIDI_RIGHT)
			strong = class;
		if (class == DESKTOP_BIDI_LEFT || (class == DESKTOP_BIDI_NUMBER && strong == DESKTOP_BIDI_LEFT))
			left = 1;
		else if (class != DESKTOP_BIDI_NEUTRAL)
			right = 1;
	}

	/* A bracket without its partner, or a pair without text, is neutral. */
	if (depth != 0U || (!left && !right))
		return BIDI_KIND_NEUTRAL;

	/* The line's direction, unless the pair holds only the other side's text after text of that side. */
	kind = BIDI_KIND_LEFT;
	if (pass->base != 0)
		kind = BIDI_KIND_RIGHT;
	if (kind == BIDI_KIND_LEFT && !left && pass->side == BIDI_KIND_RIGHT)
		kind = BIDI_KIND_RIGHT;
	else if (kind == BIDI_KIND_RIGHT && !right && pass->side == BIDI_KIND_LEFT)
		kind = BIDI_KIND_LEFT;

	/* The partner takes the same. */
	pass->closing[pass->closing_count] = found;
	pass->closing_kind[pass->closing_count] = kind;
	pass->closing_count++;
	return kind;
}

/* Tells the side a kind is on for the neutral characters beside it: a number is on the right. */
static int
bidi_side(
	int kind)
{
	/* Left-to-right text alone is on the left. */
	if (kind == BIDI_KIND_LEFT)
		return BIDI_KIND_LEFT;
	return BIDI_KIND_RIGHT;
}

/* Tells whether a character is a mark that stands on the one before it, or a joiner. */
static int
bidi_mark(
	uint32_t code_point)
{
	/* The combining marks of the left-to-right scripts. */
	if (code_point < 0x0300U)
		return 0;
	if (code_point <= 0x036fU)
		return 1;

	/* The points of Hebrew and the vowel marks of Arabic. */
	if (code_point >= 0x0591U && code_point <= 0x05bdU)
		return 1;
	if (code_point >= 0x0610U && code_point <= 0x061aU)
		return 1;
	if (code_point >= 0x064bU && code_point <= 0x065fU)
		return 1;
	if (code_point == 0x0670U)
		return 1;

	/* A joiner, the marks of signs and the variation selectors. */
	if (code_point == 0x200dU)
		return 1;
	if (code_point >= 0x20d0U && code_point <= 0x20f0U)
		return 1;
	if (code_point >= 0xfe00U && code_point <= 0xfe0fU)
		return 1;
	return 0;
}

/* Tells whether a right-to-left character is an Arabic letter (class AL), after which digits are Arabic. */
static int
bidi_arabic_letter(
	uint32_t code_point)
{
	/* The Arabic, Syriac and Thaana blocks, the Arabic extensions and the presentation forms. */
	if (code_point >= 0x0600U && code_point <= 0x07bfU)
		return 1;
	if (code_point >= 0x0860U && code_point <= 0x08ffU)
		return 1;
	if (code_point >= 0xfb50U && code_point <= 0xfdffU)
		return 1;
	if (code_point >= 0xfe70U && code_point <= 0xfefeU)
		return 1;
	return 0;
}

/* Tells whether a character ends a European number: a currency, percent or degree sign. */
static int
bidi_sign(
	uint32_t code_point)
{
	/* The signs of ASCII and Latin-1. */
	if (code_point == '#' || code_point == '$' || code_point == '%')
		return 1;
	if (code_point >= 0xa2U && code_point <= 0xa5U)
		return 1;
	if (code_point == 0xb0U || code_point == 0xb1U)
		return 1;

	/* The Arabic percent sign, the per mille signs and primes, and the currency signs. */
	if (code_point == 0x066aU)
		return 1;
	if (code_point >= 0x2030U && code_point <= 0x2034U)
		return 1;
	if (code_point >= 0x20a0U && code_point <= 0x20cfU)
		return 1;
	return 0;
}

/*
 * Adds a stretch of the text to the runs, one with the last when they are of
 * one level.  A neutral one takes the line's direction.  The last run there is
 * room for takes all that follows it, in the order written.
 */
static void
bidi_push(
	struct bidi_pass *pass,
	size_t start,
	size_t end,
	int kind)
{
	struct truetype_bidi_run *last;
	int level;

	/* The level: left-to-right text and numbers stand one higher in right-to-left text. */
	level = pass->base;
	if (kind == BIDI_KIND_LEFT)
		level = pass->base * 2;
	else if (kind == BIDI_KIND_NUMBER)
		level = 2;
	else if (kind == BIDI_KIND_RIGHT)
		level = 1;

	/* The last run goes on. */
	last = NULL;
	if (pass->count > 0U)
		last = &pass->runs[pass->count - 1U];
	if (last != NULL && (last->level == level || pass->count == TRUETYPE_BIDI_RUNS)) {
		last->end = end;
		return;
	}

	/* A run of its own. */
	pass->runs[pass->count].start = start;
	pass->runs[pass->count].end = end;
	pass->runs[pass->count].level = level;
	if (pass->count == TRUETYPE_BIDI_RUNS - 1U)
		pass->runs[pass->count].level = pass->base * 2;
	pass->count++;
}

/*
 * Puts runs in the order they stand from the left (rule L2).  Two runs beside
 * each other never have one level, so only the stretches of levels above 0
 * turn round.
 */
static void
bidi_turn(
	struct truetype_bidi_run *runs,
	unsigned count)
{
	struct truetype_bidi_run held;
	unsigned first;
	unsigned after;
	unsigned low;
	unsigned high;

	/* Each stretch between two runs at level 0. */
	first = 0;
	while (first < count) {
		if (runs[first].level == 0) {
			first++;
			continue;
		}

		/* Its end. */
		after = first + 1U;
		while (after < count && runs[after].level != 0)
			after++;

		/* Its runs, the first with the last and so on. */
		low = first;
		high = after - 1U;
		while (low < high) {
			held = runs[low];
			runs[low] = runs[high];
			runs[high] = held;
			low++;
			high--;
		}
		first = after;
	}
}

/* Decodes the UTF-8 character at *offset and moves *offset past it; a byte that starts no well-formed one is U+FFFD alone. */
static uint32_t
bidi_decode(
	const char *text,
	size_t length,
	size_t *offset)
{
	const unsigned char *bytes;
	uint32_t code_point;
	uint32_t minimum;
	size_t count;
	size_t index;

	/* ASCII is itself. */
	bytes = (const unsigned char *)text + *offset;
	*offset += 1U;
	if (bytes[0] < 0x80U)
		return bytes[0];

	/* The first byte says how many follow. */
	if (bytes[0] >= 0xc2U && bytes[0] < 0xe0U) {
		count = 1U;
		code_point = bytes[0] & 0x1fU;
		minimum = 0x80U;
	} else if (bytes[0] >= 0xe0U && bytes[0] < 0xf0U) {
		count = 2U;
		code_point = bytes[0] & 0x0fU;
		minimum = 0x800U;
	} else if (bytes[0] >= 0xf0U && bytes[0] < 0xf5U) {
		count = 3U;
		code_point = bytes[0] & 0x07U;
		minimum = 0x10000U;
	} else {
		return BIDI_REPLACEMENT;
	}

	/* Those bytes, which the text may not have. */
	if (length - *offset < count)
		return BIDI_REPLACEMENT;
	for (index = 1U; index <= count; index++) {
		if ((bytes[index] & 0xc0U) != 0x80U)
			return BIDI_REPLACEMENT;
		code_point = (code_point << 6) | (bytes[index] & 0x3fU);
	}

	/* An overlong form or a surrogate is no character. */
	if (code_point < minimum || (code_point >= 0xd800U && code_point < 0xe000U))
		return BIDI_REPLACEMENT;

	/* Succeeded: the character, and the offset past it. */
	*offset += count;
	return code_point;
}
