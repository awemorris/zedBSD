/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The glyphs of a text: a walk over a range of it that gives, one at a time,
 * the glyph each of its characters draws (its own, or a ligature of the
 * font's face, text_ligature, that draws it and the ones after it) and where
 * its grapheme clusters start.  The layout, the painting and the caret walk
 * their texts this way, so that what one measures the others draw.
 *
 * What a glyph takes of the room is the caller's: the letter-spacing, the
 * word-spacing and the width of a preserved tab differ from one of them to
 * another.
 */

#include "text/text.h"

#include <string.h>

/*
 * Starts a walk over the units from start to end of a text (UTF-16 units,
 * length of them) drawn with a font: no ligature reaches past end.  The text,
 * the font and the text system are kept by their pointers and must outlive
 * the walk.  joins says what outside the range joins to its letters; no
 * script whose letters join is shaped, so neither it nor the units past end
 * are looked at.
 */
void
text_shape_begin(
	struct text_shape_walk *walk,
	struct text_system *system,
	const struct text_font *font,
	const uint16_t *text,
	size_t length,
	size_t start,
	size_t end,
	unsigned joins)
{
	(void)length;
	(void)joins;

	/* Stands before the range's first character, with no cluster begun. */
	memset(walk, 0, sizeof(*walk));
	walk->system = system;
	walk->font = font;
	walk->text = text;
	walk->position = start;
	walk->end = end;
}

/*
 * Gives the next glyph of a walk: what text_glyph takes for it, the first
 * character it draws, the units it covers from where (the ones after its
 * first character draw no glyph of their own) and whether a grapheme cluster
 * starts with it (counted from the walk's first character).  A preserved tab
 * is given as the character it is.  Reports 1 with a glyph, 0 at the end of
 * the range.
 */
int
text_shape_next(
	struct text_shape_walk *walk,
	struct text_shaped *shaped)
{
	uint32_t code_point;
	uint32_t covered;
	uint32_t ligature;
	size_t used;
	size_t at;
	size_t step;
	size_t ligature_units;
	int joins;
	int found;

	/* Past the range there is no glyph. */
	if (walk->position >= walk->end)
		return 0;

	/* The character at the walk's place, drawn by its own glyph. */
	used = wb_utf16_decode(walk->text + walk->position, walk->end - walk->position, &code_point);
	shaped->code_point = code_point;
	shaped->character = code_point;
	shaped->offset = walk->position;
	shaped->units = used;

	/* A character that does not continue the cluster before it starts one. */
	joins = text_cluster_add(&walk->cluster, code_point);
	shaped->starts = 0;
	if (!joins)
		shaped->starts = 1;

	/* A ligature from it is one glyph for it and the characters it covers. */
	found = text_ligature(walk->system, walk->font, walk->text, walk->end, walk->position, &ligature, &ligature_units);
	if (found) {
		shaped->code_point = ligature;
		shaped->units = ligature_units;

		/* The walk over the clusters goes over the characters it covers too. */
		for (at = used; at < ligature_units; at += step) {
			step = wb_utf16_decode(walk->text + walk->position + at, walk->end - walk->position - at, &covered);
			(void)text_cluster_add(&walk->cluster, covered);
		}
	}

	/* The next glyph starts after the units this one covers. */
	walk->position += shaped->units;

	/* Succeeded: the glyph is given. */
	return 1;
}
