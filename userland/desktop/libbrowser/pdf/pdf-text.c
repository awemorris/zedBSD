/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The characters of a PDF's pages: found, grouped and written out.  See
 * pdf-text.h.  The rules of words and lines are those the PDF Viewer uses.
 */

#include "pdf/pdf-text.h"

#include "pdf/pdf-client.h"

#include <math.h>

/* The kinds of character a word is made of: a run of one kind. */
#define TEXT_CLASS_OTHER	0
#define TEXT_CLASS_LETTER	1
#define TEXT_CLASS_KANJI	2
#define TEXT_CLASS_HIRAGANA	3
#define TEXT_CLASS_KATAKANA	4

/* How much more a distance up or down counts than one across, so a point beside a line takes its characters. */
#define TEXT_DOWN_WEIGHT	4.0

/* Characters farther apart across than this share of their height (or a space wider) are not one line. */
#define TEXT_LINE_GAP		1.5

static int text_joined(const struct wb_pdf_character *one, const struct wb_pdf_character *next);
static void text_line(const struct wb_pdf_character *characters, uint32_t count, uint32_t at, double *left, double *right);
static int text_class(uint32_t character);

/*
 * Finds the character at a point of the page, or the nearest.
 */
int
wb_pdf_text_nearest(
	const struct wb_pdf_character *characters,
	uint32_t count,
	double x,
	double y,
	uint32_t *index)
{
	const struct wb_pdf_character *box;
	double away_x;
	double away_y;
	double distance;
	double best;
	double held_distance;
	double left;
	double right;
	double held_left;
	double held_right;
	double tall;
	uint32_t at;
	uint32_t held;
	int has_held;
	int off;
	int best_off;

	/*
	 * Each character's box, and how far the point is from it (0 inside).
	 * The nearest of those whose height, widened by half of it above and
	 * below, holds the point's height is taken before any other, so that a
	 * point between two lines keeps to its column.
	 */
	best = 0.0;
	best_off = 1;
	has_held = 0;
	held = 0U;
	held_distance = 0.0;
	for (at = 0U; at < count; at++) {
		box = &characters[at];
		away_x = fmax(fmax((double)box->left - x, x - (double)box->right), 0.0);
		away_y = fmax(fmax((double)box->top - y, y - (double)box->bottom), 0.0);
		distance = away_x * away_x + away_y * away_y * TEXT_DOWN_WEIGHT;
		if (distance == 0.0) {
			*index = at;
			return 1;
		}

		tall = (double)box->bottom - (double)box->top;
		off = 0;
		if (away_y > tall / 2.0)
			off = 1;
		if (at == 0U || off < best_off || (off == best_off && distance < best)) {
			best = distance;
			best_off = off;
			*index = at;
		}

		/* The nearest whose own height holds the point's. */
		if (away_y == 0.0 && (!has_held || distance < held_distance)) {
			has_held = 1;
			held = at;
			held_distance = distance;
		}
	}

	/*
	 * In the same column, the line at the point's height wins over a longer
	 * one nearer across just above or below it: a point past a short line's
	 * end stays on it.
	 */
	if (has_held && held != *index) {
		text_line(characters, count, held, &held_left, &held_right);
		text_line(characters, count, *index, &left, &right);
		if (held_left < right && left < held_right)
			*index = held;
	}

	/* Succeeded: the nearest, when there is one. */
	return count != 0U;
}

/*
 * Gives the ends of the unit around a character.
 */
void
wb_pdf_text_unit(
	const struct wb_pdf_character *characters,
	uint32_t count,
	uint32_t index,
	int unit,
	uint32_t *from,
	uint32_t *to)
{
	int kind;
	int other;

	/* The character alone. */
	*from = index;
	*to = index;

	/* A line: from after the last line's end to its own line's end. */
	if (unit == WB_PDF_UNIT_LINE) {
		while (*from > 0U && !characters[*from - 1U].line_end)
			(*from)--;
		while (*to + 1U < count && !characters[*to].line_end)
			(*to)++;
		return;
	}

	/* A word: the run of its kind within its line; one of another kind stands alone. */
	if (unit != WB_PDF_UNIT_WORD)
		return;
	kind = text_class(characters[index].character);
	if (kind == TEXT_CLASS_OTHER)
		return;
	while (*from > 0U && !characters[*from - 1U].line_end) {
		other = text_class(characters[*from - 1U].character);
		if (other != kind)
			break;
		(*from)--;
	}

	while (*to + 1U < count && !characters[*to].line_end) {
		other = text_class(characters[*to + 1U].character);
		if (other != kind)
			break;
		(*to)++;
	}
}

/*
 * Appends characters as UTF-8 with a newline between lines.
 */
int
wb_pdf_text_write(
	const struct wb_pdf_character *characters,
	uint32_t from,
	uint32_t to,
	struct wb_buffer *out)
{
	uint32_t at;
	int error;

	/* Each character, and the line's end after it when more follows. */
	for (at = from; at <= to; at++) {
		error = wb_buffer_append_utf8(out, characters[at].character);
		if (error != 0)
			return error;
		if (!characters[at].line_end || at == to)
			continue;
		error = wb_buffer_append_byte(out, '\n');
		if (error != 0)
			return error;
	}

	/* Succeeded: the text is appended. */
	return 0;
}

/*
 * Tells whether two characters, one after the other, are of one line across:
 * no line ends between them, and no gap or space as wide as between two
 * columns parts them.
 */
static int
text_joined(
	const struct wb_pdf_character *one,
	const struct wb_pdf_character *next)
{
	double tall;
	double gap;
	double width;

	/* The line's own end. */
	if (one->line_end)
		return 0;

	/* A gap across, either way. */
	tall = fmax((double)one->bottom - (double)one->top, (double)next->bottom - (double)next->top);
	gap = fmax((double)next->left - (double)one->right, (double)one->left - (double)next->right);
	if (gap > tall * TEXT_LINE_GAP)
		return 0;

	/* A space standing for such a gap. */
	width = (double)one->right - (double)one->left;
	if (one->character == ' ' && width > tall * TEXT_LINE_GAP)
		return 0;
	width = (double)next->right - (double)next->left;
	if (next->character == ' ' && width > tall * TEXT_LINE_GAP)
		return 0;

	/* One line. */
	return 1;
}

/* Gives how far across the line of a character reaches. */
static void
text_line(
	const struct wb_pdf_character *characters,
	uint32_t count,
	uint32_t at,
	double *left,
	double *right)
{
	uint32_t first;
	uint32_t last;
	uint32_t index;
	int joined;

	/* Back to the line's first character, and on to its last. */
	first = at;
	while (first > 0U) {
		joined = text_joined(&characters[first - 1U], &characters[first]);
		if (!joined)
			break;
		first--;
	}

	last = at;
	while (last + 1U < count) {
		joined = text_joined(&characters[last], &characters[last + 1U]);
		if (!joined)
			break;
		last++;
	}

	/* The widest the line's boxes reach. */
	*left = characters[at].left;
	*right = characters[at].right;
	for (index = first; index <= last; index++) {
		*left = fmin(*left, (double)characters[index].left);
		*right = fmax(*right, (double)characters[index].right);
	}
}

/* Reports the kind of a character (TEXT_CLASS_*). */
static int
text_class(
	uint32_t character)
{
	/* ASCII's letters and digits. */
	if ((character >= '0' && character <= '9') || (character >= 'A' && character <= 'Z') || (character >= 'a' && character <= 'z'))
		return TEXT_CLASS_LETTER;

	/* The letters of Latin past ASCII, Greek and Cyrillic, and the full width letters and digits. */
	if (character >= 0xc0U && character <= 0x24fU && character != 0xd7U && character != 0xf7U)
		return TEXT_CLASS_LETTER;
	if (character >= 0x370U && character <= 0x4ffU)
		return TEXT_CLASS_LETTER;
	if (character >= 0xff10U && character <= 0xff5aU)
		return TEXT_CLASS_LETTER;

	/* The ideographs and their iteration mark. */
	if ((character >= 0x4e00U && character <= 0x9fffU) || (character >= 0x3400U && character <= 0x4dbfU) || character == 0x3005U)
		return TEXT_CLASS_KANJI;

	/* The kana (the long vowel mark with the katakana). */
	if (character >= 0x3041U && character <= 0x309fU)
		return TEXT_CLASS_HIRAGANA;
	if ((character >= 0x30a0U && character <= 0x30ffU) || (character >= 0xff66U && character <= 0xff9fU))
		return TEXT_CLASS_KATAKANA;

	/* Anything else stands alone. */
	return TEXT_CLASS_OTHER;
}
