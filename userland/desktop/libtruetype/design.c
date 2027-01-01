/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The font's own measures, in its design units: the size of its em, its
 * ascent, descent and line gap, and each glyph's advance.
 *
 * A caller that lays text out at fractional sizes (the Web browser) scales
 * these itself instead of taking the whole-pixel measures of
 * truetype_metrics and truetype_glyph_metrics.
 *
 * And the place of the marks a font leaves to its layout tables.  A mark has
 * no advance, and most fonts draw it left of its origin, over the character
 * before it.  The Oriya ones are published with the marks right of their
 * origins, to be put in place by GPOS, which this library does not read: drawn
 * as they are, they stand over the next character.  Such marks are moved back
 * by the distance that is right for most consonants, found in a face when it
 * is opened.
 */

#include "internal.h"

#include <errno.h>

/* A mark, and how far it goes back in thousandths of an em. */
struct design_mark {
	uint32_t code_point;
	int back;
};

/*
 * The Oriya marks.  Each distance is the middle one of those the GPOS table of
 * Noto Sans Oriya gives the mark over the consonants, from the consonant's
 * end.
 */
static const struct design_mark design_marks[TRUETYPE_MARKS_BACK] = {
	{ 0x0b01U, 528 },
	{ 0x0b3cU, 683 },
	{ 0x0b3fU, 684 },
	{ 0x0b41U, 682 },
	{ 0x0b42U, 673 },
	{ 0x0b43U, 648 },
	{ 0x0b44U, 625 },
	{ 0x0b4dU, 315 },
	{ 0x0b56U, 656 },
	{ 0x0b62U, 622 },
	{ 0x0b63U, 656 }
};

/*
 * Reports the face's design measures: units per em, ascent, descent (a
 * negative number) and line gap.
 */
int
truetype_design_metrics(
	const struct truetype_face *face,
	struct truetype_design_metrics *metrics)
{
	/* Refuses missing arguments. */
	if (face == NULL || metrics == NULL)
		return EINVAL;

	/* Copies the head and hhea values the face read when it opened. */
	metrics->units_per_em = face->units_per_em;
	metrics->ascent = face->ascent;
	metrics->descent = face->descent;
	metrics->line_gap = face->line_gap;

	/* Succeeded: the measures are filled. */
	return 0;
}

/*
 * Reports a glyph's advance width in design units.
 */
int
truetype_glyph_design_advance(
	const struct truetype_face *face,
	unsigned glyph,
	int *advance)
{
	const struct truetype_face *drawn;
	unsigned drawn_glyph;
	unsigned index;
	int units;
	long scaled;
	int error;

	/* Refuses missing arguments. */
	if (face == NULL || advance == NULL)
		return EINVAL;

	/* The face among its companions that draws the glyph (companion.c), which must have advance widths. */
	index = glyph;
	drawn = truetype_resolve_const(face, &index);
	if (drawn->hmetric_count == 0)
		return EINVAL;
	drawn_glyph = index;

	/* Glyphs past the long metrics share the last advance. */
	if (index >= drawn->hmetric_count)
		index = (unsigned)(drawn->hmetric_count - 1U);

	/* The entry must be inside the table. */
	if ((uint32_t)index * 4U + 2U > drawn->hmtx_size)
		return EINVAL;

	/* The advance is the entry's first field, moved to the face's instance when it has one (variation.c). */
	units = (int)truetype_u16(drawn->hmtx + (size_t)index * 4U);
	error = truetype_vary_advance(drawn, drawn_glyph, &units);
	if (error != 0)
		return error;

	/* In the units of the face asked (a companion's em may be another). */
	scaled = (long)units;
	if (drawn->units_per_em != face->units_per_em && drawn->units_per_em != 0U)
		scaled = (scaled * (long)face->units_per_em + (long)drawn->units_per_em / 2L) / (long)drawn->units_per_em;

	/* Succeeded: the advance. */
	*advance = (int)scaled;
	return 0;
}

/*
 * Finds the marks of a face just opened that are drawn moved back: the ones of
 * the table above that the face has without an advance and right of their
 * origins.  A face that draws them in place keeps them there.
 */
void
truetype_marks_find(
	struct truetype_face *face)
{
	struct truetype_mark_back *mark;
	unsigned glyph;
	unsigned index;
	int advance;
	int bearing;
	int error;

	/* Each mark the face has. */
	face->mark_back_count = 0;
	for (index = 0; index < TRUETYPE_MARKS_BACK; index++) {
		glyph = truetype_glyph_index(face, design_marks[index].code_point);
		if (glyph == 0U)
			continue;

		/* One that moves the pen is no mark to put over a character. */
		error = truetype_glyph_design_advance(face, glyph, &advance);
		if (error != 0 || advance != 0)
			continue;

		/* One left of its origin is in its place. */
		error = truetype_side_bearing(face, glyph, &bearing);
		if (error != 0 || bearing < 0)
			continue;

		/* Noted with its distance in the face's units. */
		mark = &face->marks_back[face->mark_back_count];
		mark->glyph = glyph;
		mark->back = (float)design_marks[index].back * (float)face->units_per_em / 1000.0f;
		face->mark_back_count++;
	}
}

/* Tells how far back a glyph of a face is drawn, in design units: 0 for all but the marks found in it. */
float
truetype_mark_back(
	const struct truetype_face *face,
	unsigned glyph)
{
	unsigned index;

	/* The marks are few, and most faces have none. */
	for (index = 0; index < face->mark_back_count; index++) {
		if (face->marks_back[index].glyph == glyph)
			return face->marks_back[index].back;
	}

	/* Drawn where its outline is. */
	return 0.0f;
}
