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
	uint32_t at;
	int off;
	int best_off;

	/*
	 * Each character's box, and how far the point is from it (0 inside).  A
	 * box whose height holds the point's is taken before any other, so that a
	 * point far past the end of a line stays on that line.
	 */
	best = 0.0;
	best_off = 1;
	for (at = 0U; at < count; at++) {
		box = &characters[at];
		away_x = fmax(fmax((double)box->left - x, x - (double)box->right), 0.0);
		away_y = fmax(fmax((double)box->top - y, y - (double)box->bottom), 0.0);
		distance = away_x * away_x + away_y * away_y * TEXT_DOWN_WEIGHT;
		if (distance == 0.0) {
			*index = at;
			return 1;
		}

		off = 0;
		if (away_y > 0.0)
			off = 1;
		if (at == 0U || off < best_off || (off == best_off && distance < best)) {
			best = distance;
			best_off = off;
			*index = at;
		}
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
