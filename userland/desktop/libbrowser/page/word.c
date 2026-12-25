/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The words of a text for the keys that edit or move word by word (Control
 * with Backspace, Delete or an arrow along the line) and for a double click,
 * which takes the word under the pointer.  A word is a run of letters, digits and underscores
 * (with an apostrophe between letters and a point or comma between digits),
 * a run of one script of Japanese or Chinese text, or a run of anything else
 * that is no white space.  A step goes over the white space it meets first,
 * then over one word; a line break is a step of its own.
 */

#include "page/page.h"

/* What a character is to a word. */
enum word_class {
	WORD_SPACE,
	WORD_BREAK,
	WORD_LETTER,
	WORD_DIGIT,
	WORD_HAN,
	WORD_HIRAGANA,
	WORD_KATAKANA,
	WORD_EXTEND,
	WORD_OTHER
};

static int word_class_of(uint32_t code_point);
static int word_class_at(const struct wb_units *units, size_t offset, size_t *next);
static int word_class_before(const struct wb_units *units, size_t offset, size_t *previous);
static int word_same(int left, int right);
static int word_joins(const struct wb_units *units, size_t offset);

/* Finds where a step to the next word from an offset of a text ends. */
size_t
page_word_after(
	const struct wb_units *units,
	size_t offset)
{
	size_t start;
	size_t next;
	int kind;
	int seen;
	int same;
	int joins;

	/* The white space first. */
	start = offset;
	kind = WORD_SPACE;
	next = offset;
	while (offset < units->length) {
		kind = word_class_at(units, offset, &next);
		if (kind != WORD_SPACE)
			break;
		offset = next;
	}

	/* The end of the text. */
	if (offset >= units->length)
		return units->length;

	/* A line break is a step of its own, and ends one over white space. */
	if (kind == WORD_BREAK) {
		if (offset > start)
			return offset;
		return next;
	}

	/* The word: what is of the first character's kind, or joins two that are. */
	seen = kind;
	offset = next;
	while (offset < units->length) {
		kind = word_class_at(units, offset, &next);
		same = word_same(seen, kind);
		joins = 0;
		if (!same)
			joins = word_joins(units, offset);
		if (!same && !joins)
			break;
		offset = next;
	}

	/* The word's end. */
	return offset;
}

/* Finds where a step to the previous word from an offset of a text ends. */
size_t
page_word_before(
	const struct wb_units *units,
	size_t offset)
{
	size_t start;
	size_t previous;
	int kind;
	int seen;
	int same;
	int joins;

	/* The white space first. */
	start = offset;
	kind = WORD_SPACE;
	previous = offset;
	while (offset > 0) {
		kind = word_class_before(units, offset, &previous);
		if (kind != WORD_SPACE)
			break;
		offset = previous;
	}

	/* The start of the text. */
	if (offset == 0)
		return 0;

	/* A line break is a step of its own, and ends one over white space. */
	if (kind == WORD_BREAK) {
		if (offset < start)
			return offset;
		return previous;
	}

	/* The word: what is of the last character's kind, or joins two that are. */
	seen = kind;
	offset = previous;
	while (offset > 0) {
		kind = word_class_before(units, offset, &previous);
		same = word_same(seen, kind);
		joins = 0;
		if (!same)
			joins = word_joins(units, previous);
		if (!same && !joins)
			break;
		offset = previous;
	}

	/* The word's start. */
	return offset;
}

/*
 * Gives the word around the character at an offset of a text: a run of
 * white space around it there, nothing (start and end at the offset) on a
 * line break, and nothing at the end of the text for an offset past it.  An
 * apostrophe or a point inside a word gives the whole word.
 */
void
page_word_around(
	const struct wb_units *units,
	size_t offset,
	size_t *start,
	size_t *end)
{
	size_t previous;
	size_t next;
	size_t from;
	size_t to;
	int kind;
	int beside;

	/* Past the text is no word. */
	if (offset >= units->length) {
		*start = units->length;
		*end = units->length;
		return;
	}

	/* A line break has no word. */
	kind = word_class_at(units, offset, &next);
	if (kind == WORD_BREAK) {
		*start = offset;
		*end = offset;
		return;
	}

	/* The white space around it is taken together. */
	if (kind == WORD_SPACE) {
		/* Back over the white space before it. */
		from = offset;
		while (from > 0) {
			beside = word_class_before(units, from, &previous);
			if (beside != WORD_SPACE)
				break;
			from = previous;
		}

		/* On over the white space after it. */
		to = next;
		while (to < units->length) {
			beside = word_class_at(units, to, &next);
			if (beside != WORD_SPACE)
				break;
			to = next;
		}

		/* The run of white space. */
		*start = from;
		*end = to;
		return;
	}

	/* The word's end from the character before, when that word goes on past here (the character joins it), else from here. */
	to = offset;
	if (offset > 0) {
		beside = word_class_before(units, offset, &previous);
		if (beside != WORD_SPACE && beside != WORD_BREAK)
			to = page_word_after(units, previous);
	}
	if (to <= offset)
		to = page_word_after(units, offset);

	/* The word's start from that end. */
	from = page_word_before(units, to);
	*start = from;
	*end = to;
}

/* Tells what a character is to a word. */
static int
word_class_of(
	uint32_t code_point)
{
	/* ASCII. */
	if (code_point == 0x0aU || code_point == 0x0dU)
		return WORD_BREAK;
	if (code_point == ' ' || code_point == '\t' || code_point == 0xa0U)
		return WORD_SPACE;
	if (code_point >= '0' && code_point <= '9')
		return WORD_DIGIT;
	if (code_point == '_')
		return WORD_LETTER;
	if (code_point >= 'a' && code_point <= 'z')
		return WORD_LETTER;
	if (code_point >= 'A' && code_point <= 'Z')
		return WORD_LETTER;
	if (code_point < 0xc0U) {
		if (code_point == 0xaaU || code_point == 0xb5U || code_point == 0xbaU)
			return WORD_LETTER;
		return WORD_OTHER;
	}

	/* The multiplication and division signs among the Latin letters. */
	if (code_point == 0xd7U || code_point == 0xf7U)
		return WORD_OTHER;

	/* The marks that go on the character before them, and the joiners. */
	if (code_point >= 0x300U && code_point <= 0x36fU)
		return WORD_EXTEND;
	if (code_point >= 0x20d0U && code_point <= 0x20ffU)
		return WORD_EXTEND;
	if (code_point >= 0xfe00U && code_point <= 0xfe0fU)
		return WORD_EXTEND;
	if (code_point == 0x200cU || code_point == 0x200dU || code_point == 0x3099U || code_point == 0x309aU)
		return WORD_EXTEND;

	/* The other spaces, then the punctuation, arrows and symbols. */
	if ((code_point >= 0x2000U && code_point <= 0x200aU) || code_point == 0x3000U)
		return WORD_SPACE;
	if (code_point >= 0x2010U && code_point <= 0x2bffU)
		return WORD_OTHER;

	/* The Japanese and Chinese scripts. */
	if (code_point == 0x3005U || code_point == 0x3007U)
		return WORD_HAN;
	if (code_point >= 0x3001U && code_point <= 0x3040U)
		return WORD_OTHER;
	if (code_point >= 0x3041U && code_point <= 0x309fU)
		return WORD_HIRAGANA;
	if (code_point == 0x30fbU)
		return WORD_OTHER;
	if (code_point >= 0x30a0U && code_point <= 0x30ffU)
		return WORD_KATAKANA;
	if (code_point >= 0x3400U && code_point <= 0x9fffU)
		return WORD_HAN;
	if (code_point >= 0xf900U && code_point <= 0xfaffU)
		return WORD_HAN;
	if (code_point >= 0x20000U && code_point <= 0x3ffffU)
		return WORD_HAN;

	/* The full-width and half-width forms. */
	if (code_point >= 0xff10U && code_point <= 0xff19U)
		return WORD_DIGIT;
	if (code_point >= 0xff21U && code_point <= 0xff3aU)
		return WORD_LETTER;
	if (code_point >= 0xff41U && code_point <= 0xff5aU)
		return WORD_LETTER;
	if (code_point >= 0xff66U && code_point <= 0xff9fU)
		return WORD_KATAKANA;
	if (code_point >= 0xff00U && code_point <= 0xffefU)
		return WORD_OTHER;

	/* The emoji and other symbols past the first plane, and an unpaired surrogate. */
	if (code_point >= 0x1f000U && code_point <= 0x1ffffU)
		return WORD_OTHER;
	if (code_point >= 0xd800U && code_point <= 0xdfffU)
		return WORD_OTHER;

	/* The letters of the other scripts. */
	return WORD_LETTER;
}

/* Tells what the character at an offset is, and where the next one starts. */
static int
word_class_at(
	const struct wb_units *units,
	size_t offset,
	size_t *next)
{
	uint32_t code_point;
	size_t used;
	int kind;

	/* The character. */
	used = wb_utf16_decode(units->data + offset, units->length - offset, &code_point);
	if (used == 0)
		used = 1;
	*next = offset + used;

	/* Its kind. */
	kind = word_class_of(code_point);
	return kind;
}

/* Tells what the character before an offset is with the marks on it, and where it starts. */
static int
word_class_before(
	const struct wb_units *units,
	size_t offset,
	size_t *previous)
{
	size_t next;
	uint16_t unit;
	int kind;

	/* Back over the marks to the character they are on. */
	kind = WORD_EXTEND;
	while (offset > 0 && kind == WORD_EXTEND) {
		offset--;
		unit = units->data[offset];
		if (offset > 0 && unit >= 0xdc00U && unit <= 0xdfffU &&
		    units->data[offset - 1U] >= 0xd800U && units->data[offset - 1U] <= 0xdbffU)
			offset--;
		kind = word_class_at(units, offset, &next);
	}

	/* The character. */
	*previous = offset;
	return kind;
}

/* Tells whether a character of one kind goes on a word of another: the same kind, a letter and a digit, or a mark. */
static int
word_same(
	int left,
	int right)
{
	/* The same, or a mark on what is before it. */
	if (left == right || right == WORD_EXTEND)
		return 1;

	/* Letters and digits make one word. */
	if (left == WORD_LETTER && right == WORD_DIGIT)
		return 1;
	if (left == WORD_DIGIT && right == WORD_LETTER)
		return 1;

	/* Two words. */
	return 0;
}

/* Tells whether the character at an offset joins the two around it in one word: an apostrophe letters, a point or a comma digits. */
static int
word_joins(
	const struct wb_units *units,
	size_t offset)
{
	size_t other;
	uint16_t unit;
	int wanted;
	int before;
	int after;

	/* Only within the text. */
	if (offset == 0 || offset + 1U >= units->length)
		return 0;

	/* What it joins. */
	unit = units->data[offset];
	if (unit == '\'' || unit == 0x2019U) {
		wanted = WORD_LETTER;
	} else if (unit == '.' || unit == ',') {
		wanted = WORD_DIGIT;
	} else {
		return 0;
	}

	/* On both sides. */
	before = word_class_before(units, offset, &other);
	after = word_class_at(units, offset + 1U, &other);
	return before == wanted && after == wanted;
}
