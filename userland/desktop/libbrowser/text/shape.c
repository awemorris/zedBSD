/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What a character is to the closing up of full-width marks: nothing (most
 * characters), a mark its own half-width form tells the kind of, or a
 * quotation mark or the ideographic space, which count where the face has
 * half-width forms for brackets.
 */
#define SHAPE_MARK_NONE		0
#define SHAPE_MARK_MEASURED	1
#define SHAPE_MARK_QUOTE_OPEN	2
#define SHAPE_MARK_QUOTE_CLOSE	3
#define SHAPE_MARK_SPACE	4

/* The size marks are classified at, large enough that half an em stays whole where a vertical advance is rounded. */
#define SHAPE_MARK_SIZE		1000.0f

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
 * An Arabic letter is drawn by the glyph of the form its neighbours give it
 * (text_arabic_form), where a font has that form; the letters outside the
 * range are looked at for the joining.
 *
 * A syllable of Devanagari, Bengali or another script of India or Sri Lanka
 * whose vowel sign is drawn before its consonant gives its glyphs in the order they are drawn
 * (truetype_indic_order).  Each still stands at the place of one of the
 * syllable's characters, so a caret and a line break move as before; a part
 * of a sign drawn after the consonant covers no units, and follows a glyph
 * whose tail is set.
 *
 * What a glyph takes of the room is the caller's: the letter-spacing, the
 * word-spacing and the width of a preserved tab differ from one of them to
 * another.
 */

#include "base/unicode.h"
#include "text/emoji.h"
#include "text/grapheme.h"
#include "text/text.h"

#include <string.h>

static void shape_alternate(struct text_system *system, const struct text_font *font, unsigned alternates, int upright, struct text_glyph *glyph);
static int shape_face_units(struct text_system *system, const struct text_glyph *glyph, unsigned alternates, int upright, float size, int32_t *place, int32_t *advance);
static void shape_trim(struct text_shape_walk *walk, const struct text_shaped *shaped, const struct text_font *drawn, int upright, struct text_glyph *glyph);
static enum text_mark shape_mark_before(struct text_shape_walk *walk, const struct text_shaped *shaped, int *face);
static enum text_mark shape_mark_after(struct text_shape_walk *walk, const struct text_shaped *shaped, int *face);
static int shape_mark_group(uint32_t character);
static int shape_stands(const struct text_font *font, uint32_t character);
static int shape_covers_small(struct text_shape_walk *walk, size_t used, size_t units);
static void shape_proportional(struct text_shape_walk *walk, struct text_shaped *shaped);
static void shape_order_begin(struct text_shape_walk *walk, uint32_t code_point);
static void shape_order_glyph(struct text_shape_walk *walk, struct text_shaped *shaped);
static int shape_arabic(struct text_shape_walk *walk, struct text_shaped *shaped, uint32_t code_point);
static void shape_tone(struct text_shape_walk *walk, struct text_shaped *shaped, size_t used);
static int shape_emoji_begin(struct text_shape_walk *walk, struct text_shaped *shaped, uint32_t code_point, size_t used);
static void shape_emoji_glyph(struct text_shape_walk *walk, struct text_shaped *shaped, size_t used);

/*
 * Starts a walk over the units from start to end of a text (UTF-16 units,
 * length of them) drawn with a font: no ligature reaches past end.  The text,
 * the font and the text system are kept by their pointers and must outlive
 * the walk.  An Arabic letter's joining looks at the units past end, to
 * length, and before start; of joins only TEXT_SHAPE_NO_EMOJI,
 * TEXT_SHAPE_NO_LIGATURES and TEXT_SHAPE_NO_OPTIONAL_LIGATURES are used.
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
	/* Stands before the range's first character, with no cluster begun. */
	memset(walk, 0, sizeof(*walk));
	walk->system = system;
	walk->font = font;
	walk->text = text;
	walk->length = length;
	walk->position = start;
	walk->end = end;
	walk->start = start;
	if ((joins & TEXT_SHAPE_NO_EMOJI) != 0U)
		walk->no_emoji = 1;
	if ((joins & TEXT_SHAPE_NO_LIGATURES) != 0U)
		walk->no_ligatures = 1;
	if ((joins & TEXT_SHAPE_NO_OPTIONAL_LIGATURES) != 0U)
		walk->required_only = 1;
}

/*
 * Gives the next glyph of a walk: what text_glyph takes for it, the first
 * character it draws, the units it covers from where (the ones after its
 * first character draw no glyph of their own) and whether a grapheme cluster
 * starts with it (counted from the walk's first character).  A preserved tab
 * is given as the character it is.  A glyph that covers no units is at the
 * offset of the glyph before it, which has tail set, and starts no cluster.
 * Reports 1 with a glyph, 0 at the end of the range.
 */
int
text_shape_next(
	struct text_shape_walk *walk,
	struct text_shaped *shaped)
{
	uint32_t code_point;
	uint32_t covered;
	uint32_t ligature;
	uint32_t drawn;
	uint16_t next;
	size_t used;
	size_t at;
	size_t step;
	size_t ligature_units;
	int joins;
	int found;
	int plain;
	int ordered;
	int arabic;
	int covers;

	/* What is left of a reordered syllable, after its characters, comes first: it covers no units. */
	shaped->tail = 0;
	if (walk->order_at < walk->order_count && walk->order_at >= walk->order_covered) {
		shaped->offset = walk->position - 1U;
		shaped->units = 0;
		shaped->starts = 0;
		shape_order_glyph(walk, shaped);
		return 1;
	}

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

	/* A syllable whose vowel sign is drawn first starts here, or goes on. */
	shape_order_begin(walk, code_point);
	ordered = 0;
	if (walk->order_count != 0U)
		ordered = 1;

	/*
	 * An emoji sequence starts only where one of a few units follows the
	 * character (a joiner, a variation selector, or the first half of a skin
	 * tone, a regional indicator or a tag): that is tested here first, so
	 * that other text pays no more than a comparison or a few.
	 */
	plain = 0;
	if (!ordered && !walk->no_emoji && walk->position >= walk->emoji_end && walk->position + used < walk->end) {
		next = walk->text[walk->position + used];
		if (next >= 0x200dU && (next == 0x200dU || next == 0xfe0fU || next == 0xfe0eU || next == 0xd83cU || next == 0xdb40U))
			plain = shape_emoji_begin(walk, shaped, code_point, used);
	}

	/*
	 * In a reordered syllable the glyph is the next one in the order drawn; inside an emoji sequence its pictures are
	 * drawn; an Arabic letter takes its form; else a ligature from the character is one glyph for it and the ones it
	 * covers.
	 */
	if (ordered) {
		shape_order_glyph(walk, shaped);
	} else if (walk->position < walk->emoji_end) {
		shape_emoji_glyph(walk, shaped, used);
	} else if (!plain) {
		arabic = shape_arabic(walk, shaped, code_point);
		drawn = code_point;
		if (!arabic && walk->font->caps != 0U)
			drawn = text_glyph_small(walk->font, code_point);

		/* A small capital joins no ligature, and a ligature takes no character that would be one. */
		found = 0;
		if (!arabic && !walk->no_ligatures && drawn == code_point)
			found = text_ligature(walk->system, walk->font, walk->text, walk->end, walk->position, walk->required_only, &ligature, &ligature_units);
		if (found && walk->font->caps != 0U) {
			covers = shape_covers_small(walk, used, ligature_units);
			if (covers)
				found = 0;
		}
		if (found) {
			shaped->code_point = ligature;
			shaped->units = ligature_units;
		}

		/* A character that formed no ligature may have a proportional form. */
		if (!arabic && !found)
			shape_proportional(walk, shaped);

		/* A character with no form of its own is drawn as its small capital, when the font asks for one. */
		if (drawn != code_point && shaped->code_point == code_point)
			shaped->code_point = drawn;

		/* A tone mark over a vowel mark is drawn higher. */
		if (shaped->code_point >= 0x0e48U && shaped->code_point <= 0x0eccU)
			shape_tone(walk, shaped, used);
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
 * Finds the glyph a walk gave (text_glyph, without its bitmap), its advance
 * with the kerning of the character that follows it in the text, past the
 * walk's range too.
 */
int
text_shaped_glyph(
	struct text_shape_walk *walk,
	const struct text_shaped *shaped,
	struct text_glyph *glyph)
{
	struct text_font small;
	const struct text_font *drawn;
	uint32_t next;
	unsigned alternates;
	size_t after;
	int upright;
	int error;

	/* The glyph itself, which the character before it may have asked for already. */
	if (walk->next_code_point != 0 && walk->next_code_point == shaped->code_point) {
		*glyph = walk->next;
	} else {
		error = text_glyph(walk->system, walk->font, shaped->code_point, 0, glyph);
		if (error != 0)
			return error;
	}
	walk->next_code_point = 0;

	/* Whether it stands upright in a vertical line: a ligature's glyph or a picture lies, but not a character in its text form. */
	upright = 0;
	if (shaped->code_point < TEXT_GLYPH_NUMBERED || TEXT_GLYPH_IS_PLAIN(shaped->code_point))
		upright = shape_stands(walk->font, shaped->character);

	/* The place and room the alternates asked for give it, along the line or down it. */
	alternates = walk->font->alternates & (TEXT_ALTERNATE_PALT | TEXT_ALTERNATE_HALT);
	if (upright)
		alternates = walk->font->alternates & (TEXT_ALTERNATE_VPAL | TEXT_ALTERNATE_VHAL);

	/* A small capital's forms are looked up at its own size. */
	drawn = walk->font;
	if (TEXT_GLYPH_IS_SMALL(shaped->code_point)) {
		text_small_font(walk->font, &small);
		drawn = &small;
	}
	if (alternates != 0U)
		shape_alternate(walk->system, drawn, alternates, upright, glyph);

	/* A run of full-width marks closes up: the half-width form of one goes beside another. */
	if (walk->font->trims && !shaped->tail)
		shape_trim(walk, shaped, drawn, upright, glyph);

	/* A part of a sign, and the last character of the text, have none after them to be kerned with. */
	after = shaped->offset + shaped->units;
	if (shaped->tail || after >= walk->length)
		return 0;
	(void)wb_utf16_decode(walk->text + after, walk->length - after, &next);
	if (next == 0x0aU || next == 0x09U)
		next = 0x20U;
	if (walk->font->caps != 0U)
		next = text_glyph_small(walk->font, next);
	walk->next.face = -1;
	glyph->advance_units += text_kern_pair(walk->system, walk->font, shaped->code_point, glyph, next, &walk->next);
	if (walk->next.face >= 0)
		walk->next_code_point = next;

	/* Succeeded: the glyph and the room it takes there. */
	return 0;
}

/*
 * Gives what text_glyph takes for a character of a font: the character itself,
 * or its small capital when the font's caps asks for one.  A tab, a line feed,
 * a character standing upright and one past TEXT_UPRIGHT_LIMIT have none.
 */
uint32_t
text_glyph_small(
	const struct text_font *font,
	uint32_t character)
{
	uint32_t upper;
	int stands;

	/* Only a font asking for small capitals, and only a character with a number for one. */
	if (font->caps == 0U || character >= TEXT_UPRIGHT_LIMIT)
		return character;
	if (character == 0x09U || character == 0x0aU)
		return character;
	stands = shape_stands(font, character);
	if (stands)
		return character;

	/* A letter upper case changes is drawn as its small capital; else it keeps its own form. */
	upper = wb_case_upper_simple(character);
	if (upper != character) {
		if ((font->caps & TEXT_CAPS_LOWER) != 0U && upper < TEXT_UPRIGHT_LIMIT)
			return TEXT_GLYPH_SMALL + upper;
		return character;
	}

	/* Every other character is smaller when the font asks for it. */
	if ((font->caps & TEXT_CAPS_OTHER) != 0U)
		return TEXT_GLYPH_SMALL + character;

	/* Succeeded: its own form. */
	return character;
}

/* Gives the character a small capital's or a raised tone mark's code point stands for; another code point is given back as it is. */
uint32_t
text_glyph_unsmall(
	uint32_t code_point)
{
	/* A small capital carries its character past the first of them. */
	if (TEXT_GLYPH_IS_SMALL(code_point))
		return code_point - TEXT_GLYPH_SMALL;

	/* So does a raised tone mark. */
	if (TRUETYPE_IS_RAISED(code_point))
		return code_point - TRUETYPE_RAISED;

	/* Succeeded: it is neither. */
	return code_point;
}

/*
 * Reports how much wider a glyph of a font (drawn for code_point) is before the
 * glyph of next (as text_glyph takes it), in 1/64 pixels: text_kern_before,
 * with no kerning between a small capital and a glyph of the full size, and a
 * small capital's of a small capital at their size.
 */
int32_t
text_kern_pair(
	struct text_system *system,
	const struct text_font *font,
	uint32_t code_point,
	const struct text_glyph *glyph,
	uint32_t next,
	struct text_glyph *other)
{
	int32_t adjust;
	int small;
	int next_small;

	/* Glyphs of two sizes are not kerned. */
	other->face = -1;
	small = 0;
	if (TEXT_GLYPH_IS_SMALL(code_point))
		small = 1;
	next_small = 0;
	if (TEXT_GLYPH_IS_SMALL(next))
		next_small = 1;
	if (small != next_small)
		return 0;

	/* The kerning of the face, at the full size. */
	adjust = text_kern_before(system, font, glyph, next, other);
	if (!small)
		return adjust;

	/* Succeeded: at the small capitals' size. */
	return (int32_t)((float)adjust * TEXT_SMALL_SCALE);
}

/*
 * Reports how much wider (narrower when negative) a glyph of a font is before
 * a character, in 1/64 pixels: the kerning of the face that draws both, when
 * one does.  The character's glyph is left in *other when it was asked for.
 */
int32_t
text_kern_before(
	struct text_system *system,
	const struct text_font *font,
	const struct text_glyph *glyph,
	uint32_t next,
	struct text_glyph *other)
{
	struct text_face *face;
	float size;
	uint32_t character;
	int orientation;
	int error;

	/* Only a glyph of an open face whose file has kerning; the letters set from the right are left alone. */
	if (font->no_kern == TEXT_KERN_NONE || glyph->index == 0 || glyph->face < 0 || glyph->face >= TEXT_FACES)
		return 0;
	character = text_glyph_unsmall(next);
	if (character >= 0x0590U && character < 0x0900U)
		return 0;

	/* Of vertical text only the characters that are turned are kerned. */
	if (font->no_kern == TEXT_KERN_TURNED) {
		orientation = text_orientation(character);
		if (orientation != TEXT_ORIENTATION_R)
			return 0;
	}

	/* The kerning of the face's file. */
	face = &system->faces[glyph->face];
	if (!text_face_open(system, glyph->face) || face->bytes == NULL)
		return 0;
	text_tables_read(system, face);
	if (face->bytes->kern == NULL)
		return 0;

	/* The next character's glyph, of the same face. */
	error = text_glyph(system, font, next, 0, other);
	if (error != 0) {
		other->face = -1;
		return 0;
	}
	if (other->face != glyph->face)
		return 0;

	/* What the file says of the two, at the size the face is drawn at. */
	size = text_face_size(system, glyph->face, font);
	return text_kern_units(face->bytes, glyph->index, other->index, size);
}

/*
 * Sets a glyph in its alternates, where the file of its face has them: where it is drawn, and its advance.  A glyph
 * standing in a vertical line is looked up by its vertical form, which is drawn there.
 */
static void
shape_alternate(
	struct text_system *system,
	const struct text_font *font,
	unsigned alternates,
	int upright,
	struct text_glyph *glyph)
{
	int32_t place;
	int32_t advance;
	float size;
	int found;

	/* Only a glyph of an open face, at the size the face is drawn at. */
	if (glyph->index == 0 || glyph->face < 0 || glyph->face >= TEXT_FACES)
		return;
	size = text_face_size(system, glyph->face, font);
	found = shape_face_units(system, glyph, alternates, upright, size, &place, &advance);
	if (!found)
		return;

	/* What the file says of it. */
	glyph->place_units = place;
	glyph->advance_units += advance;
	glyph->alternate_units = advance;
}

/* Reports what the alternates of a glyph change at a size; 0 for a glyph whose face cannot be read. */
static int
shape_face_units(
	struct text_system *system,
	const struct text_glyph *glyph,
	unsigned alternates,
	int upright,
	float size,
	int32_t *place,
	int32_t *advance)
{
	struct text_face *face;
	unsigned index;
	int open;

	/* Only a glyph of an open face. */
	*place = 0;
	*advance = 0;
	if (glyph->index == 0 || glyph->face < 0 || glyph->face >= TEXT_FACES)
		return 0;
	face = &system->faces[glyph->face];
	open = text_face_open(system, glyph->face);
	if (!open || face->bytes == NULL)
		return 0;
	text_tables_read(system, face);

	/* The vertical form of an upright glyph (the fallback face's forms are other characters' glyphs). */
	index = glyph->index;
	if (upright && glyph->face != TEXT_FACE_FALLBACK)
		index = text_vertical_index(system, glyph->face, glyph->index);

	/* Succeeded: what the file says of it. */
	text_alternate_units(face->bytes, index, alternates, size, place, advance);
	return 1;
}

/*
 * Tells what kind of full-width mark a character of a font is, by its code
 * point and by what the half-width feature of the face that draws it ('halt',
 * or 'vhal' for one standing in a vertical line) gives it: an opening mark is
 * drawn in the second half of its em, a closing one in the first, and a
 * middle one between.  *face is the face of the mark (-1 when it is none).
 */
enum text_mark
text_mark_of(
	struct text_system *system,
	const struct text_font *font,
	uint32_t character,
	int *face)
{
	struct text_glyph glyph;
	struct text_glyph bracket;
	uint32_t measured;
	unsigned alternates;
	int32_t place;
	int32_t advance;
	int group;
	int upright;
	int found;
	int error;

	/* Only the full-width marks close up; nearly every character is none of them. */
	*face = -1;
	group = shape_mark_group(character);
	if (group == SHAPE_MARK_NONE)
		return TEXT_MARK_NONE;
	error = text_glyph(system, font, character, 0, &glyph);
	if (error != 0 || glyph.index == 0)
		return TEXT_MARK_NONE;

	/* A quotation mark or the ideographic space counts where the same face halves the corner bracket. */
	measured = character;
	if (group != SHAPE_MARK_MEASURED) {
		measured = 0x300cU;
		error = text_glyph(system, font, measured, 0, &bracket);
		if (error != 0 || bracket.face != glyph.face)
			return TEXT_MARK_NONE;
	} else {
		bracket = glyph;
	}

	/* What the half-width form of the mark (or of the bracket) takes off it. */
	upright = shape_stands(font, measured);
	alternates = TEXT_ALTERNATE_HALT;
	if (upright)
		alternates = TEXT_ALTERNATE_VHAL;
	found = shape_face_units(system, &bracket, alternates, upright, SHAPE_MARK_SIZE, &place, &advance);
	if (!found || advance >= 0)
		return TEXT_MARK_NONE;
	*face = glyph.face;

	/* A quotation mark and the space are of their own kinds. */
	if (group == SHAPE_MARK_QUOTE_OPEN)
		return TEXT_MARK_QUOTE_OPEN;
	if (group == SHAPE_MARK_QUOTE_CLOSE)
		return TEXT_MARK_QUOTE_CLOSE;
	if (group == SHAPE_MARK_SPACE)
		return TEXT_MARK_MIDDLE;

	/* Succeeded: the half it keeps tells an opening mark, a closing one or a middle one. */
	if (place == advance)
		return TEXT_MARK_OPEN;
	if (place == 0)
		return TEXT_MARK_CLOSE;
	return TEXT_MARK_MIDDLE;
}

/*
 * Gives a mark its half-width form where the marks beside it let it close up: an opening one after an opening, middle
 * or closing mark or an opening quotation mark, and a closing one before a closing or middle mark or a closing
 * quotation mark, both drawn by the same face.  A line may ask for the half-width form of the opening mark it starts
 * with and of the closing mark it ends with, whatever is beside them.
 */
static void
shape_trim(
	struct text_shape_walk *walk,
	const struct text_shaped *shaped,
	const struct text_font *drawn,
	int upright,
	struct text_glyph *glyph)
{
	enum text_mark kind;
	enum text_mark beside;
	unsigned alternates;
	int face;
	int other;
	int forced;

	/* Only an opening or a closing mark closes up. */
	kind = text_mark_of(walk->system, walk->font, shaped->character, &face);
	if (kind != TEXT_MARK_OPEN && kind != TEXT_MARK_CLOSE)
		return;

	/* What the line asks of its first and last marks holds whatever is beside them. */
	forced = 0;
	if (kind == TEXT_MARK_OPEN && walk->beside.head == TEXT_HEAD_HALF && shaped->offset == walk->start)
		forced = 1;
	if (kind == TEXT_MARK_CLOSE && walk->beside.tail != 0U && shaped->offset + shaped->units == walk->end)
		forced = 1;

	/* Else the mark beside it must let it close up. */
	other = face;
	if (!forced && kind == TEXT_MARK_OPEN) {
		beside = shape_mark_before(walk, shaped, &other);
		if (beside != TEXT_MARK_OPEN && beside != TEXT_MARK_QUOTE_OPEN &&
		    beside != TEXT_MARK_MIDDLE && beside != TEXT_MARK_CLOSE)
			return;
	} else if (!forced) {
		beside = shape_mark_after(walk, shaped, &other);
		if (beside != TEXT_MARK_CLOSE && beside != TEXT_MARK_MIDDLE && beside != TEXT_MARK_QUOTE_CLOSE)
			return;
	}
	if (other != face || glyph->face != face)
		return;

	/* Its half-width form, along the line or down it. */
	alternates = TEXT_ALTERNATE_HALT;
	if (upright)
		alternates = TEXT_ALTERNATE_VHAL;
	shape_alternate(walk->system, drawn, alternates, upright, glyph);
}

/* The kind of mark before a glyph's character, and its face; a kind from beside the range keeps the glyph's face. */
static enum text_mark
shape_mark_before(
	struct text_shape_walk *walk,
	const struct text_shaped *shaped,
	int *face)
{
	uint32_t previous;
	enum text_mark kind;
	size_t at;
	uint16_t unit;
	int own;

	/* The first character of a line has none before it. */
	*face = -1;
	if (shaped->offset == walk->start && walk->beside.head != 0U)
		return TEXT_MARK_NONE;

	/* Past the text's start, the box before it told its kind: its face was the glyph's. */
	if (shaped->offset == 0U) {
		(void)text_mark_of(walk->system, walk->font, shaped->character, &own);
		*face = own;
		return (enum text_mark)walk->beside.before;
	}

	/* The character before in the text (a surrogate pair is one). */
	at = shaped->offset - 1U;
	unit = walk->text[at];
	if (unit >= 0xdc00U && unit <= 0xdfffU && at > 0U && walk->text[at - 1U] >= 0xd800U && walk->text[at - 1U] <= 0xdbffU)
		at--;
	(void)wb_utf16_decode(walk->text + at, walk->length - at, &previous);
	kind = text_mark_of(walk->system, walk->font, previous, face);

	/* Succeeded: its kind. */
	return kind;
}

/* The kind of mark after a glyph's characters, and its face; a kind from beside the range keeps the glyph's face. */
static enum text_mark
shape_mark_after(
	struct text_shape_walk *walk,
	const struct text_shaped *shaped,
	int *face)
{
	uint32_t next;
	enum text_mark kind;
	size_t after;
	int own;

	/* Past the text's end, the box after it told its kind: its face was the glyph's. */
	*face = -1;
	after = shaped->offset + shaped->units;
	if (after >= walk->length) {
		(void)text_mark_of(walk->system, walk->font, shaped->character, &own);
		*face = own;
		return (enum text_mark)walk->beside.after;
	}

	/* Succeeded: the next character's kind. */
	(void)wb_utf16_decode(walk->text + after, walk->length - after, &next);
	kind = text_mark_of(walk->system, walk->font, next, face);
	return kind;
}

/* Sorts a character by how it takes part in the closing up of full-width marks (SHAPE_MARK_*). */
static int
shape_mark_group(
	uint32_t character)
{
	/* Most characters are outside the few ranges the marks are in. */
	if (character < 0x2018U || (character > 0x201dU && character < 0x3000U) || (character > 0x301bU && character < 0x30fbU) ||
	    (character > 0x30fbU && character < 0xff08U) || character > 0xff63U)
		return SHAPE_MARK_NONE;

	/* The quotation marks and the space, then the brackets, the stops and the middle dots and colons. */
	switch (character) {
	case 0x2018U:
	case 0x201cU:
		return SHAPE_MARK_QUOTE_OPEN;
	case 0x2019U:
	case 0x201dU:
		return SHAPE_MARK_QUOTE_CLOSE;
	case 0x3000U:
		return SHAPE_MARK_SPACE;
	case 0x3001U:
	case 0x3002U:
	case 0x3008U:
	case 0x3009U:
	case 0x300aU:
	case 0x300bU:
	case 0x300cU:
	case 0x300dU:
	case 0x300eU:
	case 0x300fU:
	case 0x3010U:
	case 0x3011U:
	case 0x3014U:
	case 0x3015U:
	case 0x3016U:
	case 0x3017U:
	case 0x3018U:
	case 0x3019U:
	case 0x301aU:
	case 0x301bU:
	case 0x30fbU:
	case 0xff08U:
	case 0xff09U:
	case 0xff0cU:
	case 0xff0eU:
	case 0xff1aU:
	case 0xff1bU:
	case 0xff3bU:
	case 0xff3dU:
	case 0xff5bU:
	case 0xff5dU:
	case 0xff5fU:
	case 0xff60U:
		return SHAPE_MARK_MEASURED;
	default:
		return SHAPE_MARK_NONE;
	}
}

/* Gives a lying character's glyph its proportional form, when the font asks for it and its first face has one. */
static void
shape_proportional(
	struct text_shape_walk *walk,
	struct text_shaped *shaped)
{
	struct text_glyph glyph;
	unsigned index;
	int space;
	int upright;
	int error;

	/* Only a font asking for them, and not for a character standing upright or a space. */
	if ((walk->font->alternates & TEXT_ALTERNATE_PWID) == 0U)
		return;
	space = text_is_space(shaped->character);
	upright = shape_stands(walk->font, shaped->character);
	if (space || upright)
		return;

	/* Its glyph is of the first face, whose glyphs can be taken by number. */
	error = text_glyph(walk->system, walk->font, shaped->code_point, 0, &glyph);
	if (error != 0 || glyph.face != walk->font->face || glyph.index == 0)
		return;
	index = text_proportional_index(walk->system, glyph.face, glyph.index);
	if (index != glyph.index)
		shaped->code_point = TEXT_GLYPH_NUMBERED + index;
}

/* Tells whether a ligature of units units from the walk's place, past the first used of them, covers a small capital. */
static int
shape_covers_small(
	struct text_shape_walk *walk,
	size_t used,
	size_t units)
{
	uint32_t covered;
	uint32_t drawn;
	size_t at;
	size_t step;

	/* Looks at each character after the first. */
	for (at = used; at < units; at += step) {
		step = wb_utf16_decode(walk->text + walk->position + at, walk->end - walk->position - at, &covered);
		drawn = text_glyph_small(walk->font, covered);
		if (drawn != covered)
			return 1;
	}

	/* Succeeded: none of them is a small capital. */
	return 0;
}

/* Tells whether a character stands upright in the lines a font sets. */
static int
shape_stands(
	const struct text_font *font,
	uint32_t character)
{
	int orientation;

	/* A horizontal line has no upright text, and an upright one has no other. */
	if (font->line == TEXT_LINE_ACROSS)
		return 0;
	if (font->line == TEXT_LINE_UPRIGHT)
		return 1;

	/* A mixed line turns only the characters whose orientation is rotated. */
	orientation = text_orientation(character);
	if (orientation == TEXT_ORIENTATION_R)
		return 0;

	/* Succeeded: it stands. */
	return 1;
}

/*
 * Counts the glyphs a walk over length units of a text can give at most: one
 * for each unit, and the further parts of each vowel sign drawn on both sides
 * of its consonant (truetype_indic_extra).
 */
size_t
text_shape_room(
	const uint16_t *text,
	size_t length)
{
	size_t room;
	size_t index;

	/* A sign on both sides adds its further parts, up to a count no array can reach. */
	room = length;
	for (index = 0; index < length; index++) {
		if (room >= SIZE_MAX / 2U)
			break;
		if (text[index] >= TRUETYPE_INDIC_FIRST && text[index] <= TRUETYPE_INDIC_END)
			room += truetype_indic_extra(text[index]);
	}
	return room;
}

/*
 * Starts a reordered syllable at the walk's place, whose character is
 * code_point, when a vowel sign drawn before its consonant follows it in the
 * range.  Nothing is done inside a syllable already started.
 */
static void
shape_order_begin(
	struct text_shape_walk *walk,
	uint32_t code_point)
{
	uint32_t code_points[TRUETYPE_INDIC_READ];
	unsigned count;
	unsigned length;
	size_t at;

	/* A syllable is given to its end first, and only consonants of the scripts reordered start one. */
	if (walk->order_count != 0U)
		return;
	if (code_point < TRUETYPE_INDIC_FIRST)
		return;
	if (code_point > TRUETYPE_INDIC_LAST)
		return;

	/* The character and the ones after it in the range, as many as the order looks at. */
	at = walk->position;
	for (count = 0; count < TRUETYPE_INDIC_READ; count++) {
		if (at >= walk->end)
			break;
		at += wb_utf16_decode(walk->text + at, walk->end - at, &code_points[count]);
	}

	/* The order drawn, when a sign there goes first. */
	length = truetype_indic_order(code_points, count, walk->order, &walk->order_covered);
	walk->order_count = length;
	walk->order_at = 0;
}

/*
 * Gives the next glyph of the reordered syllable the walk is in, and notes in
 * shaped->tail whether the one after it covers no units; the syllable ends
 * with its last glyph.
 */
static void
shape_order_glyph(
	struct text_shape_walk *walk,
	struct text_shaped *shaped)
{
	/* The next character in the order drawn. */
	shaped->code_point = walk->order[walk->order_at];
	shaped->character = shaped->code_point;
	walk->order_at++;

	/* One after the syllable's last character belongs to this glyph. */
	if (walk->order_at < walk->order_count && walk->order_at >= walk->order_covered)
		shaped->tail = 1;

	/* The syllable is over with its last glyph. */
	if (walk->order_at == walk->order_count) {
		walk->order_count = 0;
		walk->order_at = 0;
	}
}

/*
 * Gives an Arabic letter at the walk's place the form its neighbours give it,
 * when a font has the form (a lam and alef one form, unless ligatures are not
 * formed).  Reports 1 when the glyph is the form, 0 when it is left as it is.
 */
static int
shape_arabic(
	struct text_shape_walk *walk,
	struct text_shaped *shaped,
	uint32_t code_point)
{
	struct text_glyph glyph;
	uint32_t form;
	size_t units;
	int ligate;
	int found;
	int error;

	/* Only the letters of the Arabic block have forms. */
	if (code_point < 0x0621U || code_point > 0x06d3U)
		return 0;

	/* The form its neighbours give it. */
	ligate = !walk->no_ligatures;
	found = text_arabic_form(walk->text, walk->length, walk->position, walk->end, ligate, &form, &units);
	if (!found)
		return 0;

	/* A font without the form leaves the letter as it is. */
	error = text_glyph(walk->system, walk->font, form, 0, &glyph);
	if (error != 0 || glyph.index == 0U)
		return 0;

	/* The form draws the letter (and the alef with a lam). */
	shaped->code_point = form;
	shaped->units = units;
	return 1;
}

/*
 * Has a tone mark of Thai or Lao, used units long at the walk's place, drawn
 * raised (TRUETYPE_RAISED) where a mark above its consonant would meet it.
 */
static void
shape_tone(
	struct text_shape_walk *walk,
	struct text_shaped *shaped,
	size_t used)
{
	uint32_t before;
	uint32_t after;
	int raised;

	/* The marks that decide are one unit each; an end of the text counts as none. */
	before = 0;
	if (walk->position > 0)
		before = walk->text[walk->position - 1U];
	after = 0;
	if (walk->position + used < walk->length)
		after = walk->text[walk->position + used];

	/* A raised mark is known by its own code point to the painting. */
	raised = truetype_tone_raised(before, shaped->code_point, after);
	if (raised)
		shaped->code_point += TRUETYPE_RAISED;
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
