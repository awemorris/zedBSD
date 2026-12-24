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
 * An emoji sequence (text_emoji_sequence) is drawn by the colour emoji face:
 * by the pictures its composition makes of it (text_emoji_ligature), one for
 * the whole sequence when the font has it, else one for each part of it that
 * the font has.  No ligature of the page's font is looked for inside it.
 *
 * What a glyph takes of the room is the caller's: the letter-spacing, the
 * word-spacing and the width of a preserved tab differ from one of them to
 * another.
 */

#include "text/emoji.h"
#include "text/grapheme.h"
#include "text/text.h"

#include <string.h>

static int shape_emoji_begin(struct text_shape_walk *walk, struct text_shaped *shaped, uint32_t code_point, size_t used);
static void shape_emoji_glyph(struct text_shape_walk *walk, struct text_shaped *shaped, size_t used);

/*
 * Starts a walk over the units from start to end of a text (UTF-16 units,
 * length of them) drawn with a font: no ligature reaches past end.  The text,
 * the font and the text system are kept by their pointers and must outlive
 * the walk.  joins says what outside the range joins to its letters; no
 * script whose letters join is shaped, so the units past end are not looked
 * at, and of joins only TEXT_SHAPE_NO_EMOJI and TEXT_SHAPE_NO_LIGATURES are.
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

	/* Stands before the range's first character, with no cluster begun. */
	memset(walk, 0, sizeof(*walk));
	walk->system = system;
	walk->font = font;
	walk->text = text;
	walk->position = start;
	walk->end = end;
	if ((joins & TEXT_SHAPE_NO_EMOJI) != 0U)
		walk->no_emoji = 1;
	if ((joins & TEXT_SHAPE_NO_LIGATURES) != 0U)
		walk->no_ligatures = 1;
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
	uint16_t next;
	size_t used;
	size_t at;
	size_t step;
	size_t ligature_units;
	int joins;
	int found;
	int plain;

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

	/*
	 * An emoji sequence starts only where one of a few units follows the
	 * character (a joiner, a variation selector, or the first half of a skin
	 * tone, a regional indicator or a tag): that is tested here first, so
	 * that other text pays no more than a comparison or a few.
	 */
	plain = 0;
	if (!walk->no_emoji && walk->position >= walk->emoji_end && walk->position + used < walk->end) {
		next = walk->text[walk->position + used];
		if (next >= 0x200dU && (next == 0x200dU || next == 0xfe0fU || next == 0xfe0eU || next == 0xd83cU || next == 0xdb40U))
			plain = shape_emoji_begin(walk, shaped, code_point, used);
	}

	/* Inside a sequence its pictures are drawn; else a ligature from the character is one glyph for it and the ones it covers. */
	if (walk->position < walk->emoji_end) {
		shape_emoji_glyph(walk, shaped, used);
	} else if (!plain && !walk->no_ligatures) {
		found = text_ligature(walk->system, walk->font, walk->text, walk->end, walk->position, &ligature, &ligature_units);
		if (found) {
			shaped->code_point = ligature;
			shaped->units = ligature_units;
		}
	}

	/* The walk over the clusters goes over the characters the glyph covers too. */
	for (at = used; at < shaped->units; at += step) {
		step = wb_utf16_decode(walk->text + walk->position + at, walk->end - walk->position - at, &covered);
		(void)text_cluster_add(&walk->cluster, covered);
	}

	/* The next glyph starts after the units this one covers. */
	walk->position += shaped->units;

	/* Succeeded: the glyph is given. */
	return 1;
}

/*
 * Looks at the emoji sequence that may start at the walk's place, whose first
 * character is code_point, used units long.  A sequence drawn as pictures is
 * noted in the walk; a picture's character asked for in its text form is
 * given as that (reports 1, the glyph is done).  Anything else is left to the
 * ordinary way (reports 0).
 */
static int
shape_emoji_begin(
	struct text_shape_walk *walk,
	struct text_shaped *shaped,
	uint32_t code_point,
	size_t used)
{
	size_t units;
	uint16_t next;
	int kind;
	int presented;
	int selected;
	int draws;
	int again;

	/*
	 * A picture inside a joined sequence already read (one whose pictures the
	 * face does not draw) starts the rest of that sequence, which is not read
	 * again: a long run of joiners would be read once for every picture of it.
	 * A text selector or a tag after it makes a sequence of its own.
	 */
	next = walk->text[walk->position + used];
	again = 0;
	if (walk->position < walk->emoji_scanned && next != 0xfe0eU && next != 0xdb40U)
		again = text_grapheme_pictographic(code_point);

	/* The sequence the character starts, if any. */
	if (again) {
		units = walk->emoji_scanned - walk->position;
		kind = TEXT_EMOJI_NONE;
		if (units > used)
			kind = TEXT_EMOJI_PICTURE;
	} else {
		kind = text_emoji_sequence(walk->text, walk->end, walk->position, &units);
		if (kind == TEXT_EMOJI_PICTURE)
			walk->emoji_scanned = walk->position + units;
	}
	if (kind == TEXT_EMOJI_NONE)
		return 0;

	/* The text form of a character drawn as a picture by default is its own glyph without the picture. */
	if (kind == TEXT_EMOJI_PLAIN) {
		presented = text_emoji_default(code_point);
		if (!presented)
			return 0;
		shaped->code_point = TEXT_GLYPH_PLAIN + code_point;
		shaped->units = units;
		return 1;
	}

	/* A web font that has the first character keeps it unless the emoji selector asks for the picture. */
	selected = 0;
	if (walk->text[walk->position + used] == 0xfe0fU)
		selected = 1;
	draws = text_emoji_draws(walk->system, walk->font, code_point, selected);
	if (!draws)
		return 0;

	/* The walk is in the sequence until its end. */
	walk->emoji_start = walk->position;
	walk->emoji_end = walk->position + units;
	walk->emoji_kind = kind;
	return 0;
}

/*
 * Gives the glyph at the walk's place inside an emoji sequence: the picture
 * the emoji face composes from there, or, for a flag it has no picture of,
 * its flag of an unknown region for the whole of it, else the character's own
 * glyph (a joiner, a selector or a tag has no picture and takes no room).  A
 * variation selector right after it is covered too.
 */
static void
shape_emoji_glyph(
	struct text_shape_walk *walk,
	struct text_shaped *shaped,
	size_t used)
{
	/* A black flag and the tag that cancels a flag's name: what the font composes into its unknown flag. */
	static const uint16_t unknown_flag[] = { 0xd83cU, 0xdff4U, 0xdb40U, 0xdc7fU };

	uint32_t glyph;
	uint32_t flag;
	uint32_t code_point;
	size_t units;
	size_t flag_units;
	size_t whole;
	unsigned index;
	int composed;
	int unknown;
	int short_of_flag;
	int hidden;

	/* The picture the face composes from here, if any. */
	units = 0;
	composed = text_emoji_ligature(walk->system, walk->text, walk->emoji_end, walk->position, &glyph, &units);

	/* A flag the font has no picture of is its unknown flag, one picture over all of it. */
	whole = walk->emoji_end - walk->position;
	short_of_flag = 0;
	if (walk->emoji_kind == TEXT_EMOJI_FLAG && walk->position == walk->emoji_start) {
		if (!composed || units < whole)
			short_of_flag = 1;
	}
	if (short_of_flag) {
		unknown = text_emoji_ligature(walk->system, unknown_flag, sizeof(unknown_flag) / sizeof(unknown_flag[0]), 0, &flag, &flag_units);
		if (unknown) {
			glyph = flag;
			units = whole;
			composed = 1;
		}
	}

	/* Else the character's own picture; one that only joins or selects has none. */
	if (!composed) {
		code_point = shaped->code_point;
		glyph = code_point;
		units = used;
		hidden = 0;
		if (code_point == 0x200dU || code_point == 0xfe0fU)
			hidden = 1;
		else if (code_point >= 0xe0000U && code_point <= 0xe0fffU)
			hidden = 1;
		if (!hidden) {
			index = text_emoji_index(walk->system, code_point);
			if (index != 0U)
				glyph = TEXT_GLYPH_EMOJI + index;
		}
	}

	/* A selector right after what was drawn belongs to it. */
	if (walk->position + units < walk->emoji_end && walk->text[walk->position + units] == 0xfe0fU)
		units++;
	shaped->code_point = glyph;
	shaped->units = units;
}
