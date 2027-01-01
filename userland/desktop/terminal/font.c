/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The glyphs of terminal: a monospaced TrueType font drawn with
 * libtruetype into an atlas of cell-sized slots.
 *
 * A character is drawn into a free slot the first time the grid shows it
 * and stays there; the renderer samples the slot as the coverage between a
 * cell's background and foreground.  When the atlas is full, a new
 * character shows the replacement glyph's slot instead.
 *
 * A character the grid gives two cells (East Asian wide, or Ambiguous with
 * View > Treat Ambiguous-Width Characters as Wide) is drawn
 * into two slots side by side, in a frame two cells wide: a glyph made for
 * two cells fills it, a narrower one is centred in it, and box drawing and
 * block elements are drawn twice as wide so their lines still meet the
 * next cell's.  A character the font has no glyph for is drawn from its
 * companion, the monospaced fallback (the signs and the box
 * drawing Mahora Mono lacks), and one neither has (CJK) from the fallback
 * font when there is one.  The cell's line is fixed (FONT_LINE_*), not the
 * font's.
 *
 * A character of Arabic, Hebrew, Thai or Hangul takes its script's font
 * before the bundled fallback (a fallback the user chose comes before the
 * scripts' fonts), and a sign or a letter no other font has takes the
 * font of signs or of another script that has it (libtruetype's
 * truetype_script_of and truetype_script_last); each is read the first time
 * a character needs it and drawn in the grid's cells like the fallback's.
 *
 * A character none of them has is drawn from the colour emoji font when
 * there is one (opened the first time it is needed): its colour image,
 * scaled to fit the cell or the two cells and centred in them, goes into
 * the slots as premultiplied colours, and the slots are marked as colour so
 * that the drawing shows them in their own colours over the background.
 *
 * A character with combining characters (marks.h) takes the composed
 * character when there is one and a font has it.  Otherwise it has a slot
 * of its own: the base's glyph, then each combining character's glyph laid
 * over it, the larger coverage winning.  A mark with no advance is centred
 * over the base (Thai and Lao stay where the font puts them after the base)
 * and is moved up or down off the base and the marks before it.  One with
 * ink more than one and a half times as wide as the base's cells is not
 * drawn.  Such slots take at most a quarter of the atlas; after that the
 * base shows alone, so that many combinations cannot use up the slots of
 * plain characters.
 */

#include "terminal.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <truetype/truetype.h>
#include <unistd.h>

#include "../picture/color-glyph.h"

/*
 * A cell's line, in thousandths of the size: how far it reaches above the
 * baseline and below it.  It is the line JetBrains Mono gave the terminal
 * before Mahora Mono, kept whatever fonts are installed, so
 * that the grid keeps its spacing and the fallback's box drawing fills
 * its cells.
 */
#define FONT_LINE_ASCENT	1020U
#define FONT_LINE_DESCENT	300U

/* The largest font file read, and the largest glyph drawn. */
#define FONT_FILE_MAX		(32U * 1024U * 1024U)
#define FONT_GLYPH_MAX		128U

/* The mark of an empty place in the code point table. */
#define FONT_EMPTY		UINT64_MAX

/* The bit that makes a code point the key of its glyph drawn two cells wide (no code point has it). */
#define FONT_WIDE_KEY		0x80000000U

/* Box drawing and block elements, which a wide cell draws stretched so their lines join the next cell's. */
#define FONT_STRETCH_FIRST	0x2500U
#define FONT_STRETCH_LAST	0x259fU

/* The replacement character, shown for what cannot be drawn. */
#define FONT_REPLACEMENT	0xfffdU

/* The Thai and Lao characters, whose marks the fonts place themselves after the base. */
#define FONT_THAI_FIRST		0x0e00U
#define FONT_THAI_LAST		0x0effU

/* The cedilla and the ogonek, which hang from the base and so are not moved below it. */
#define FONT_CEDILLA		0x0327U
#define FONT_OGONEK		0x0328U

/*
 * The flags of a font file's open.  The Windows C runtime has no
 * close-on-exec and opens a file in text mode (turning CR LF into LF and
 * stopping at a ^Z) unless told O_BINARY; a system without one of the
 * flags gets 0 for it.
 */
#ifndef O_CLOEXEC
#define O_CLOEXEC	0
#endif
#ifndef O_BINARY
#define O_BINARY	0
#endif

/*
 * Where a base character's glyph lies in its frame: how far right of the
 * frame it is drawn, the advance the font gives it, and the top and bottom
 * of its ink above the baseline (negative below).  All zero for a glyph not
 * drawn.
 */
struct font_ink {
	int shift;
	int advance;
	int top;
	int bottom;
};

/*
 * How far the marks over one base already reach: the top of the highest mark
 * above and the bottom of the lowest mark below, each when there is one.
 */
struct font_stack {
	int above_set;
	int above;
	int below_set;
	int below;
};

/*
 * The coverage of the combining character's glyph rendered last
 * (font_mark_render); only the run loop draws into the atlas.
 */
static uint8_t font_mark_bitmap[FONT_GLYPH_MAX * FONT_GLYPH_MAX];

static int font_read(const char *path, void **data, size_t *size);
static int font_measure(struct terminal_font *font, unsigned pixels);
static unsigned font_lookup(struct terminal_font *font, uint64_t key, unsigned *slot);
static unsigned font_outline_index(struct terminal_font *font, uint32_t codepoint, struct truetype_face **face);
static int font_has(struct terminal_font *font, uint32_t codepoint);
static int font_mark_hidden(uint32_t codepoint);
static int font_mark_render(struct terminal_font *font, uint32_t mark, struct truetype_glyph *glyph);
static unsigned font_shared_slot(struct terminal_font *font, uint64_t key, uint32_t codepoint, unsigned cells);
static void font_draw(struct terminal_font *font, unsigned slot, uint32_t codepoint, unsigned cells, struct font_ink *ink);
static void font_draw_mark(struct terminal_font *font, unsigned slot, uint32_t mark, unsigned cells, const struct font_ink *base, struct font_stack *stack);
static unsigned font_base_slot(struct terminal_font *font, uint32_t codepoint, unsigned cells);
static unsigned font_emoji_index(struct terminal_font *font, uint32_t codepoint);
static unsigned font_script_index(struct terminal_font *font, enum truetype_script script, uint32_t codepoint, struct truetype_face **face);
static unsigned font_fallback_index(struct terminal_font *font, uint32_t codepoint, struct truetype_face **face);
static int font_draw_colour(struct terminal_font *font, unsigned slot, unsigned index, unsigned cells);
static void font_mark(struct terminal_font *font, unsigned x, unsigned y, unsigned width, unsigned height);
static void font_slot_origin(const struct terminal_font *font, unsigned slot, unsigned *x, unsigned *y);

/*
 * Reads a font file and measures its cells at a size in pixels; its
 * companion, the monospaced font that draws the signs and the box drawing
 * it lacks, is another file (NULL for none).
 *
 * Returns 0, or an errno value when the file cannot be read or is not a
 * TrueType font.
 */
int
terminal_font_open(
	struct terminal_font *font,
	const char *path,
	const char *companion,
	unsigned pixels)
{
	int error;

	/* Nothing is held until the file is read; the padding is the one at 100 % until the caller sets another. */
	memset(font, 0, sizeof(*font));
	font->padding = TERMINAL_PADDING;

	/* The whole file, which the face reads from for as long as it is open. */
	error = font_read(path, &font->data, &font->size);
	if (error != 0)
		return error;

	/* The face over it. */
	error = truetype_open(font->data, font->size, 0U, &font->face);
	if (error != 0) {
		terminal_font_close(font);
		return error;
	}

	/* Its companion, the monospaced fallback, for the signs and the box drawing it lacks (no bold is drawn). */
	if (companion != NULL)
		(void)truetype_open_companions(font->face, NULL, companion);

	/* The cell's size at the size every glyph is drawn at. */
	error = font_measure(font, pixels);
	if (error != 0) {
		terminal_font_close(font);
		return error;
	}

	/* Succeeded: the font is open. */
	return 0;
}

/*
 * Changes the size glyphs are drawn at (zooming): the cell is measured
 * again and the atlas starts over with nothing but the cursor's block.
 *
 * Returns 0, or an errno value with the font as it was when the size could
 * not be measured, or ENOMEM when the atlas's table could not be made again.
 */
int
terminal_font_resize(
	struct terminal_font *font,
	unsigned pixels)
{
	unsigned old_pixels;
	int error;

	/* The new cell; a size the font cannot give keeps the old one. */
	old_pixels = font->pixels_size;
	error = font_measure(font, pixels);
	if (error != 0) {
		(void)font_measure(font, old_pixels);
		return error;
	}

	/* A font with no atlas yet has only its cell; attaching the atlas draws at the new size. */
	if (font->pixels == NULL)
		return 0;

	/* The table of drawn characters goes; every glyph is drawn again at the new size. */
	free(font->keys);
	free(font->values);
	free(font->colours);
	font->keys = NULL;
	font->values = NULL;
	font->colours = NULL;
	error = terminal_font_attach(font, font->pixels, font->row_pitch, font->atlas_width, font->atlas_height);
	if (error != 0)
		return error;

	/* Succeeded: the next frame draws at the new size. */
	return 0;
}

/*
 * Opens the fallback font, which draws the characters the font has no
 * glyph for, at the font's size.  It is opened before the atlas is
 * attached, so that every glyph drawn can use it.
 *
 * Returns 0, or an errno value with no fallback when the file cannot be
 * read or is not a TrueType font.
 */
int
terminal_font_fallback(
	struct terminal_font *font,
	const char *path)
{
	int error;

	/* The whole file, which the fallback face reads from for as long as it is open. */
	error = font_read(path, &font->fallback_data, &font->fallback_size);
	if (error != 0)
		return error;

	/* The face over it. */
	error = truetype_open(font->fallback_data, font->fallback_size, 0U, &font->fallback_face);
	if (error != 0) {
		free(font->fallback_data);
		font->fallback_data = NULL;
		font->fallback_face = NULL;
		return error;
	}

	/* Drawn at the font's size. */
	error = truetype_set_pixel_size(font->fallback_face, font->pixels_size);
	if (error != 0) {
		truetype_close(font->fallback_face);
		free(font->fallback_data);
		font->fallback_data = NULL;
		font->fallback_face = NULL;
		return error;
	}

	/* Succeeded: characters missing from the font come from the fallback. */
	return 0;
}

/*
 * Names the colour emoji font, which draws in colour the characters
 * neither the font nor the fallback has (NULL for none).  The path is the
 * caller's and must last as long as the font; the file is read the first
 * time such a character is drawn.
 */
void
terminal_font_emoji(
	struct terminal_font *font,
	const char *path)
{
	/* The font is not tried until a character needs it. */
	font->emoji_path = path;
	font->emoji_tried = 0;
}

/*
 * Tells whether a slot holds a colour glyph (its premultiplied colours)
 * rather than a coverage; for a character two cells wide, the first of its
 * two slots says.
 */
int
terminal_font_colour(
	const struct terminal_font *font,
	unsigned slot)
{
	/* An atlas without its table of colour slots, or a slot past it, holds coverage. */
	if (font->colours == NULL)
		return 0;
	if (slot >= font->slots)
		return 0;

	/* A slot marked when its glyph was drawn holds colours. */
	if (font->colours[slot] != 0U)
		return 1;

	/* Any other slot holds coverage. */
	return 0;
}

/*
 * Gives the atlas its pixels, draws the cursor's solid block into slot 0
 * and the replacement character two cells wide into slots 1 and 2, and
 * prepares the table of drawn characters.
 *
 * Returns 0, or ENOMEM.
 */
int
terminal_font_attach(
	struct terminal_font *font,
	unsigned char *pixels,
	size_t row_pitch,
	unsigned width,
	unsigned height)
{
	uint32_t *row;
	unsigned index;
	unsigned x;
	unsigned y;

	/* The image the renderer made for the atlas, and how many cells fit in it. */
	font->pixels = pixels;
	font->row_pitch = row_pitch;
	font->atlas_width = width;
	font->atlas_height = height;
	font->slots = (width / font->cell_width) * (height / font->cell_height);
	font->used = 3U;
	font->cluster_used = 0U;
	font->shared_used = 0U;
	font->wide_replacement = 1U;

	/* The table of drawn characters, twice as large as the slots so that it never fills. */
	font->table_size = font->slots * 2U;
	font->keys = malloc((size_t)font->table_size * sizeof(font->keys[0]));
	if (font->keys == NULL)
		return ENOMEM;

	/* And the slot each of those characters is in. */
	font->values = malloc((size_t)font->table_size * sizeof(font->values[0]));
	if (font->values == NULL)
		return ENOMEM;

	/* Which slots hold colour glyphs: none yet. */
	font->colours = calloc((size_t)font->slots, sizeof(font->colours[0]));
	if (font->colours == NULL)
		return ENOMEM;

	/* Every place of the table empty. */
	for (index = 0U; index < font->table_size; index++)
		font->keys[index] = FONT_EMPTY;

	/* The atlas starts with no coverage anywhere. */
	for (y = 0U; y < height; y++)
		memset(pixels + (size_t)y * row_pitch, 0, (size_t)width * 4U);

	/* Slot 0 is full coverage: the cursor is a cell drawn in the foreground. */
	for (y = 0U; y < font->cell_height; y++) {
		row = (uint32_t *)(pixels + (size_t)y * row_pitch);
		for (x = 0U; x < font->cell_width; x++)
			row[x] = 0xffffffffU;
	}

	/*
	 * The first row of slots goes to the GPU's image again; the slots below
	 * it are taken there as they are drawn (no frame samples a slot that
	 * has not been drawn).
	 */
	font->dirty_right = 0U;
	font_mark(font, 0U, 0U, width, font->cell_height);

	/* Slots 1 and 2 are the replacement character two cells wide, for a wide character a full atlas cannot draw. */
	font_draw(font, font->wide_replacement, FONT_REPLACEMENT, 2U, NULL);

	/* Succeeded: characters can be drawn into the atlas. */
	return 0;
}

/*
 * Returns the slot a character is drawn in, one cell wide, drawing it
 * first if the atlas has not got it.
 */
unsigned
terminal_font_slot(
	struct terminal_font *font,
	uint32_t codepoint)
{
	unsigned place;
	unsigned slot;
	uint64_t found;

	/* A character drawn before keeps its slot. */
	place = font_lookup(font, codepoint, &slot);
	found = font->keys[place];
	if (found == codepoint)
		return slot;

	/* A full atlas draws nothing more: the replacement character's slot, or the block, stands in. */
	if (font->used >= font->slots) {
		if (codepoint == FONT_REPLACEMENT)
			return 0U;
		slot = terminal_font_slot(font, FONT_REPLACEMENT);
		return slot;
	}

	/* A new slot for the character, drawn now and remembered. */
	slot = font->used;
	font->used++;
	font_draw(font, slot, codepoint, 1U, NULL);
	font->keys[place] = codepoint;
	font->values[place] = slot;

	/* Succeeded: the character's new slot. */
	return slot;
}

/*
 * Returns the first of the two slots side by side a character is drawn in,
 * two cells wide, drawing it first if the atlas has not got it.
 */
unsigned
terminal_font_wide_slot(
	struct terminal_font *font,
	uint32_t codepoint)
{
	unsigned per_row;
	unsigned place;
	unsigned slot;
	uint64_t found;
	uint64_t key;

	/* A character drawn wide before keeps its slots. */
	key = codepoint | FONT_WIDE_KEY;
	place = font_lookup(font, key, &slot);
	found = font->keys[place];
	if (found == key)
		return slot;

	/* Two slots side by side must be on one row of the atlas: a row's last slot is passed over. */
	per_row = font->atlas_width / font->cell_width;
	if (font->used % per_row == per_row - 1U)
		font->used++;

	/* A full atlas draws nothing more: the wide replacement character stands in. */
	if (font->used + 2U > font->slots)
		return font->wide_replacement;

	/* Two new slots for the character, drawn now and remembered. */
	slot = font->used;
	font->used += 2U;
	font_draw(font, slot, codepoint, 2U, NULL);
	font->keys[place] = key;
	font->values[place] = slot;

	/* Succeeded: the first of the character's new slots. */
	return slot;
}

/*
 * Returns the first slot of a character with its combining characters (the
 * list marks, marks.h), one cell wide or two, drawing it first if the atlas
 * has not got it.
 *
 * Pairs that compose are composed when a font has the composed character; a
 * character left with no combining characters to show is the plain one's
 * slot.  Slots of its own are made only while they take at most a quarter of
 * the atlas; after that it is the plain one's slot too.
 */
unsigned
terminal_font_cluster_slot(
	struct terminal_font *font,
	uint32_t codepoint,
	unsigned marks,
	unsigned cells)
{
	uint32_t list[TERMINAL_MARKS_MAX];
	uint32_t rest[TERMINAL_MARKS_MAX];
	struct truetype_glyph glyph;
	struct font_ink ink;
	struct font_stack stack;
	uint32_t composed;
	uint32_t paired;
	uint64_t key;
	uint64_t found;
	unsigned count;
	unsigned rest_count;
	unsigned index;
	unsigned place;
	unsigned slot;
	unsigned per_row;
	unsigned shown;
	unsigned plain;
	int has;
	int colour;
	int hidden;
	int drawn;

	/* A character drawn with these marks before keeps its slots, with no font looked at. */
	key = codepoint;
	if (cells == 2U)
		key |= FONT_WIDE_KEY;
	key |= (uint64_t)marks << 32;
	place = font_lookup(font, key, &slot);
	found = font->keys[place];
	if (found == key)
		return slot;

	/* Composes the pairs that make one character, keeping the others. */
	count = terminal_marks_read(marks, list);
	composed = codepoint;
	rest_count = 0U;
	for (index = 0U; index < count; index++) {
		paired = terminal_marks_pair(composed, list[index]);
		if (paired != 0U) {
			composed = paired;
		} else {
			rest[rest_count] = list[index];
			rest_count++;
		}
	}

	/* A composed character no font has stays the base and its marks. */
	if (composed != codepoint) {
		has = font_has(font, composed);
		if (!has) {
			composed = codepoint;
			for (index = 0U; index < count; index++)
				rest[index] = list[index];
			rest_count = count;
		}
	}

	/*
	 * The marks that draw something: not the invisible ones, only those a
	 * font has, and not one whose ink is more than one and a half times as
	 * wide as the cells, which would be cut and cover the base.
	 */
	shown = 0U;
	for (index = 0U; index < rest_count; index++) {
		hidden = font_mark_hidden(rest[index]);
		if (hidden)
			continue;
		drawn = font_mark_render(font, rest[index], &glyph);
		if (!drawn)
			continue;
		if (glyph.width * 2U > cells * font->cell_width * 3U)
			continue;
		rest[shown] = rest[index];
		shown++;
	}

	/* Nothing to lay over the base shares the plain (or composed) character's slot. */
	if (shown == 0U) {
		plain = font_shared_slot(font, key, composed, cells);
		return plain;
	}

	/* Past a quarter of the atlas only the base is shown, so that marks cannot use up the slots of plain characters. */
	if (font->cluster_used + cells > font->slots / 4U) {
		plain = font_shared_slot(font, key, composed, cells);
		return plain;
	}

	/* Two slots side by side must be on one row of the atlas: a row's last slot is passed over. */
	if (cells == 2U) {
		per_row = font->atlas_width / font->cell_width;
		if (font->used % per_row == per_row - 1U)
			font->used++;
	}

	/* The atlas may be full of plain characters. */
	if (font->used + cells > font->slots) {
		plain = font_shared_slot(font, key, composed, cells);
		return plain;
	}

	/* The new slots: the base, then each mark over it unless the base is a colour picture. */
	slot = font->used;
	font->used += cells;
	font->cluster_used += cells;
	font_draw(font, slot, composed, cells, &ink);
	colour = terminal_font_colour(font, slot);
	if (!colour) {
		memset(&stack, 0, sizeof(stack));
		for (index = 0U; index < shown; index++)
			font_draw_mark(font, slot, rest[index], cells, &ink, &stack);
	}

	/* Remembers the slots for this character and its marks. */
	font->keys[place] = key;
	font->values[place] = slot;

	/* Succeeded: the first of the new slots. */
	return slot;
}

/*
 * Releases the face, the file and the table (not the atlas's pixels, which
 * are the renderer's).
 */
void
terminal_font_close(
	struct terminal_font *font)
{
	int script;

	/* The faces read from the files, so they go first. */
	if (font->face != NULL)
		truetype_close(font->face);

	/* The fallback face, when one was opened. */
	if (font->fallback_face != NULL)
		truetype_close(font->fallback_face);

	/* The colour emoji face, when one was opened. */
	if (font->emoji_face != NULL)
		truetype_close(font->emoji_face);

	/* The scripts' faces and their files, those that were opened. */
	for (script = 0; script < TRUETYPE_SCRIPTS; script++) {
		if (font->script_faces[script] != NULL)
			truetype_close(font->script_faces[script]);
		free(font->script_data[script]);
	}

	/* The files and the tables. */
	free(font->data);
	free(font->fallback_data);
	free(font->emoji_data);
	free(font->keys);
	free(font->values);
	free(font->colours);
	memset(font, 0, sizeof(*font));
}

/* Reads a whole font file into memory a face keeps using. */
static int
font_read(
	const char *path,
	void **data,
	size_t *size)
{
	struct stat status;
	ssize_t count;
	size_t done;
	int descriptor;
	int error;

	/* Opens the file. */
	descriptor = open(path, O_RDONLY | O_CLOEXEC | O_BINARY);
	if (descriptor < 0)
		return errno;

	/* Its size, which must be sensible for a font. */
	error = fstat(descriptor, &status);
	if (error != 0) {
		error = errno;
		close(descriptor);
		return error;
	}

	/* A file too short or too long to be a font is refused. */
	if (status.st_size <= 0 || (unsigned long)status.st_size > FONT_FILE_MAX) {
		close(descriptor);
		return EFBIG;
	}

	/* The memory for all of it. */
	*size = (size_t)status.st_size;
	*data = malloc(*size);
	if (*data == NULL) {
		close(descriptor);
		return ENOMEM;
	}

	/* Reads it to the end. */
	done = 0U;
	while (done < *size) {
		count = read(descriptor, (char *)*data + done, *size - done);
		if (count <= 0) {
			error = EIO;
			if (count < 0)
				error = errno;
			close(descriptor);
			free(*data);
			*data = NULL;
			return error;
		}

		/* What was read counts towards the whole. */
		done += (size_t)count;
	}

	/* Succeeded: the font is in memory. */
	close(descriptor);
	return 0;
}

/* Sets the size glyphs are drawn at and measures the cell and the baseline at it. */
static int
font_measure(
	struct terminal_font *font,
	unsigned pixels)
{
	struct truetype_glyph glyph;
	unsigned ascent;
	unsigned descent;
	unsigned index;
	int script;
	int error;

	/* The size every glyph is drawn at. */
	error = truetype_set_pixel_size(font->face, pixels);
	if (error != 0)
		return error;

	/* The line's reach above and below the baseline at the size, in whole pixels rounded out. */
	ascent = (pixels * FONT_LINE_ASCENT + 999U) / 1000U;
	descent = (pixels * FONT_LINE_DESCENT + 999U) / 1000U;

	/* The cell is as wide as an M advances. */
	index = truetype_glyph_index(font->face, 'M');
	error = truetype_glyph_metrics(font->face, index, &glyph);
	if (error != 0)
		return error;

	/* A font with no width is not usable for a grid. */
	if (glyph.advance <= 0)
		return EINVAL;

	/* The fallback is drawn at the same size; one that cannot be leaves its glyphs at the old size. */
	if (font->fallback_face != NULL) {
		error = truetype_set_pixel_size(font->fallback_face, pixels);
		if (error != 0)
			printf("ZTERM FONT fallback-size=%u error=%d\n", pixels, error);
	}

	/* The scripts' fonts opened so far likewise. */
	for (script = 0; script < TRUETYPE_SCRIPTS; script++) {
		if (font->script_faces[script] == NULL)
			continue;
		error = truetype_set_pixel_size(font->script_faces[script], pixels);
		if (error != 0)
			printf("ZTERM FONT script-size=%u error=%d\n", pixels, error);
	}

	/* Succeeded: the cell's size and baseline. */
	font->pixels_size = pixels;
	font->cell_width = (unsigned)glyph.advance;
	font->cell_height = ascent + descent;
	font->baseline = (int)ascent;
	return 0;
}

/*
 * Looks a key up in the table of drawn characters, probing from its hash
 * until it or an empty place is found.  Returns the place, and the key's
 * slot in *slot when the place holds the key.
 */
static unsigned
font_lookup(
	struct terminal_font *font,
	uint64_t key,
	unsigned *slot)
{
	unsigned place;

	/* Nothing found yet. */
	*slot = 0U;

	/* The probe starts at the key's hash and stops at the key or at an empty place. */
	place = (unsigned)(((uint32_t)key * 2654435761U + (uint32_t)(key >> 32) * 40503U) % font->table_size);
	while (font->keys[place] != FONT_EMPTY) {
		/* The key's own place. */
		if (font->keys[place] == key) {
			*slot = font->values[place];
			return place;
		}

		/* Another key's place: the probe goes on to the next one. */
		place = (place + 1U) % font->table_size;
	}

	/* The empty place where the key would go. */
	return place;
}

/*
 * Finds the glyph a character is drawn with in the fonts whose glyphs are
 * outlines: the font's, else the chosen fallback's, else its script's, else
 * the bundled fallback's.  Returns the glyph and names the face in *face, or
 * returns 0 with *face the font's.
 */
static unsigned
font_outline_index(
	struct terminal_font *font,
	uint32_t codepoint,
	struct truetype_face **face)
{
	unsigned index;

	/* Each in turn, until one has it. */
	*face = font->face;
	index = truetype_glyph_index(font->face, codepoint);
	if (index == 0U && font->fallback_chosen)
		index = font_fallback_index(font, codepoint, face);
	if (index == 0U)
		index = font_script_index(font, truetype_script_of(codepoint), codepoint, face);
	if (index == 0U && !font->fallback_chosen)
		index = font_fallback_index(font, codepoint, face);

	/* Succeeded: the glyph, or 0. */
	return index;
}

/* Tells whether a font that draws outlines has a character. */
static int
font_has(
	struct terminal_font *font,
	uint32_t codepoint)
{
	struct truetype_face *face;
	unsigned index;

	/* The fonts in their order, then the one of signs and other scripts that has it. */
	index = font_outline_index(font, codepoint, &face);
	if (index == 0U)
		index = font_script_index(font, truetype_script_last(codepoint), codepoint, &face);

	/* No font has it. */
	if (index == 0U)
		return 0;

	/* Succeeded: a font has it. */
	return 1;
}

/*
 * Tells whether a combining character draws nothing: the joiners and the
 * controls of direction and of format, the variation selectors, the tags and
 * the fillers.
 */
static int
font_mark_hidden(
	uint32_t codepoint)
{
	/* The grapheme joiner and the Arabic letter mark. */
	if (codepoint == 0x034fU || codepoint == 0x061cU)
		return 1;

	/* The Hangul fillers of the jamo. */
	if (codepoint >= 0x115fU && codepoint <= 0x1160U)
		return 1;

	/* The Khmer inherent vowels and the Mongolian selectors. */
	if (codepoint >= 0x17b4U && codepoint <= 0x17b5U)
		return 1;
	if (codepoint >= 0x180bU && codepoint <= 0x180fU)
		return 1;

	/* The zero width space and joiners, the direction marks and the direction controls. */
	if (codepoint >= 0x200bU && codepoint <= 0x200fU)
		return 1;
	if (codepoint >= 0x202aU && codepoint <= 0x202eU)
		return 1;
	if (codepoint >= 0x2060U && codepoint <= 0x206fU)
		return 1;

	/* The Hangul filler of compatibility jamo and its halfwidth form. */
	if (codepoint == 0x3164U || codepoint == 0xffa0U)
		return 1;

	/* The variation selectors and the byte order mark. */
	if (codepoint >= 0xfe00U && codepoint <= 0xfe0fU)
		return 1;
	if (codepoint == 0xfeffU)
		return 1;

	/* The reserved ignorables below the specials, and the shorthand and musical format controls. */
	if (codepoint >= 0xfff0U && codepoint <= 0xfff8U)
		return 1;
	if (codepoint >= 0x1bca0U && codepoint <= 0x1bca3U)
		return 1;
	if (codepoint >= 0x1d173U && codepoint <= 0x1d17aU)
		return 1;

	/* The tags and the supplementary variation selectors. */
	if (codepoint >= 0xe0000U && codepoint <= 0xe0fffU)
		return 1;

	/* Any other combining character draws its glyph. */
	return 0;
}

/*
 * Renders a combining character's glyph, from the same fonts as a base, into
 * font_mark_bitmap and gives its measures in *glyph.  Returns 0 for a
 * character no font has and for a glyph too large or empty, which draws
 * nothing.
 */
static int
font_mark_render(
	struct terminal_font *font,
	uint32_t mark,
	struct truetype_glyph *glyph)
{
	struct truetype_face *face;
	unsigned index;
	int error;

	/* The fonts in their order, then the one of signs and other scripts that has it. */
	index = font_outline_index(font, mark, &face);
	if (index == 0U)
		index = font_script_index(font, truetype_script_last(mark), mark, &face);
	if (index == 0U)
		return 0;

	/* The glyph's coverage. */
	error = truetype_render_glyph(face, index, glyph, font_mark_bitmap, FONT_GLYPH_MAX, sizeof(font_mark_bitmap));
	if (error != 0)
		return 0;
	if (glyph->width == 0U || glyph->height == 0U)
		return 0;

	/* Succeeded: the glyph is in the bitmap. */
	return 1;
}

/*
 * Returns the base's slot for a character whose combining characters get no
 * slot of their own, and remembers it under the character's key while such
 * entries are few, so that the table always has empty places.
 */
static unsigned
font_shared_slot(
	struct terminal_font *font,
	uint64_t key,
	uint32_t codepoint,
	unsigned cells)
{
	unsigned place;
	unsigned slot;
	unsigned kept;

	/* The base's own slot, drawn now if it has not been yet. */
	slot = font_base_slot(font, codepoint, cells);

	/* A quarter of the slots' number of these entries, beside each slot's own, leaves the table with room. */
	if (font->shared_used >= font->slots / 4U)
		return slot;

	/* The base may have taken the key's place, so it is looked for again. */
	place = font_lookup(font, key, &kept);
	font->keys[place] = key;
	font->values[place] = slot;
	font->shared_used++;

	/* Succeeded: the base's slot, remembered. */
	return slot;
}

/* Returns the slot of a character with nothing over it, one cell wide or two. */
static unsigned
font_base_slot(
	struct terminal_font *font,
	uint32_t codepoint,
	unsigned cells)
{
	unsigned slot;

	/* Two slots side by side for two cells. */
	if (cells == 2U) {
		slot = terminal_font_wide_slot(font, codepoint);
		return slot;
	}

	/* Succeeded: one slot. */
	slot = terminal_font_slot(font, codepoint);
	return slot;
}

/*
 * Draws a character's glyph into a frame of one cell or of two (two slots
 * side by side), on the baseline, as white coverage, and tells where it lies
 * in *ink (NULL for no report).
 */
static void
font_draw(
	struct terminal_font *font,
	unsigned slot,
	uint32_t codepoint,
	unsigned cells,
	struct font_ink *ink)
{
	static uint8_t bitmap[FONT_GLYPH_MAX * FONT_GLYPH_MAX];
	struct truetype_face *face;
	struct truetype_glyph glyph;
	uint32_t *row;
	uint32_t value;
	unsigned origin_x;
	unsigned origin_y;
	unsigned index;
	unsigned emoji_index;
	unsigned frame_width;
	unsigned copies;
	unsigned copy;
	unsigned x;
	unsigned y;
	int shift;
	int stretch;
	int target_x;
	int target_y;
	int error;

	/* Nothing is drawn yet. */
	if (ink != NULL)
		memset(ink, 0, sizeof(*ink));

	/* The slot's cells go to the GPU's image, drawn or left blank. */
	font_slot_origin(font, slot, &origin_x, &origin_y);
	font_mark(font, origin_x, origin_y, cells * font->cell_width, font->cell_height);

	/* The font's glyph, else the chosen fallback's, else its script's, else the bundled fallback's. */
	index = font_outline_index(font, codepoint, &face);

	/* Neither has it: the colour emoji font's glyph, drawn in its colours when it has one. */
	if (index == 0U) {
		emoji_index = font_emoji_index(font, codepoint);
		if (emoji_index != 0U) {
			error = font_draw_colour(font, slot, emoji_index, cells);
			if (error == 0)
				return;
		}
	}

	/* A sign or a letter none of them has takes the one font that has it. */
	if (index == 0U)
		index = font_script_index(font, truetype_script_last(codepoint), codepoint, &face);

	/* The glyph and how big it is; a glyph too large for the buffer is left blank. */
	error = truetype_render_glyph(face, index, &glyph, bitmap, FONT_GLYPH_MAX, sizeof(bitmap));
	if (error != 0)
		return;

	/*
	 * Where the glyph goes across the frame.  One cell draws it as the font
	 * places it.  Two cells draw box drawing and block elements twice as
	 * wide, each pixel twice, so a line runs from edge to edge; any other
	 * glyph narrower than the frame is centred in it.
	 */
	frame_width = cells * font->cell_width;
	shift = 0;
	stretch = 0;
	if (cells == 2U &&
	    codepoint >= FONT_STRETCH_FIRST &&
	    codepoint <= FONT_STRETCH_LAST) {
		/* A line or a block that must meet the next cell's. */
		stretch = 1;
	} else if (cells == 2U && glyph.advance < (int)frame_width) {
		/* A glyph made for one cell, in the middle of two. */
		shift = ((int)frame_width - glyph.advance) / 2;
	}

	/* A stretched pixel is written twice. */
	copies = 1U;
	if (stretch)
		copies = 2U;

	/* Where the glyph lies, for the combining characters laid over it. */
	if (ink != NULL) {
		ink->shift = shift;
		ink->advance = glyph.advance * (int)copies;
		ink->top = glyph.top;
		ink->bottom = glyph.top - (int)glyph.height;
	}

	/* Copies the coverage into the slot, clipped to the frame. */
	font_slot_origin(font, slot, &origin_x, &origin_y);
	for (y = 0U; y < glyph.height; y++) {
		/* The row of the cell this glyph row lands on, if any (top counts up from the baseline). */
		target_y = font->baseline - glyph.top + (int)y;
		if (target_y < 0 || target_y >= (int)font->cell_height)
			continue;
		row = (uint32_t *)(font->pixels + (size_t)(origin_y + (unsigned)target_y) * font->row_pitch);

		/* Each pixel of the glyph row, once or twice, where it lands in the frame. */
		for (x = 0U; x < glyph.width; x++) {
			/* The glyph pixel's coverage. */
			value = bitmap[y * FONT_GLYPH_MAX + x];

			/* Writes it once, or twice side by side for a stretched glyph, where it lands in the frame. */
			for (copy = 0U; copy < copies; copy++) {
				target_x = shift + (glyph.left + (int)x) * (int)copies + (int)copy;
				if (target_x < 0 || target_x >= (int)frame_width)
					continue;
				row[origin_x + (unsigned)target_x] = (value << 24) | (value << 16) | (value << 8) | value;
			}
		}
	}
}

/*
 * Lays a combining character's glyph over the base in a frame, keeping the
 * larger coverage of each pixel.  A character with an advance goes where the
 * base does; one with none is centred on the base's advance (a Thai or Lao
 * one goes after the base, where its font places it), and one above or below
 * is moved off the base and the marks before it, within the cell.
 */
static void
font_draw_mark(
	struct terminal_font *font,
	unsigned slot,
	uint32_t mark,
	unsigned cells,
	const struct font_ink *base,
	struct font_stack *stack)
{
	struct truetype_glyph glyph;
	uint32_t *row;
	uint32_t value;
	unsigned origin_x;
	unsigned origin_y;
	unsigned x;
	unsigned y;
	int frame_width;
	int pixels;
	int left;
	int top;
	int bottom;
	int limit;
	int limited;
	int thai;
	int above;
	int below;
	int target_x;
	int target_y;
	int drawn;

	/* The mark's glyph and its coverage. */
	drawn = font_mark_render(font, mark, &glyph);
	if (!drawn)
		return;

	/* A Thai or Lao mark keeps the font's place across. */
	thai = 0;
	if (mark >= FONT_THAI_FIRST && mark <= FONT_THAI_LAST)
		thai = 1;

	/* Across: at the base's origin, after it, or centred on its advance, within the frame. */
	frame_width = (int)(cells * font->cell_width);
	if (glyph.advance > 0) {
		left = base->shift + glyph.left;
	} else if (thai) {
		left = base->shift + base->advance + glyph.left;
	} else {
		left = base->shift + (base->advance - (int)glyph.width) / 2;
	}

	if (left + (int)glyph.width > frame_width)
		left = frame_width - (int)glyph.width;
	if (left < 0)
		left = 0;

	/* Up and down: as the font places it, unless a mark with no advance has to move. */
	top = glyph.top;
	bottom = glyph.top - (int)glyph.height;
	pixels = (int)font->pixels_size;
	if (glyph.advance <= 0) {
		/* A mark whose ink starts two fifths of the size up is above; one that ends a tenth up or lower is below. */
		above = 0;
		below = 0;
		if (bottom * 5 >= pixels * 2)
			above = 1;
		else if (top * 10 <= pixels)
			below = 1;

		/* A mark above goes over the mark above before it, or else over the base, one pixel clear. */
		if (above) {
			limited = 0;
			limit = 0;
			if (stack->above_set) {
				limited = 1;
				limit = stack->above;
			} else if (!thai) {
				limited = 1;
				limit = base->top;
			}

			if (limited && bottom < limit + 1) {
				top += limit + 1 - bottom;
				bottom = limit + 1;
			}
		} else if (below) {
			/* A mark below goes under the mark below before it, or else under the base (the hanging ones stay). */
			limited = 0;
			limit = 0;
			if (stack->below_set) {
				limited = 1;
				limit = stack->below;
			} else if (!thai &&
				   mark != FONT_CEDILLA &&
				   mark != FONT_OGONEK) {
				limited = 1;
				limit = base->bottom;
			}

			if (limited && top > limit - 1) {
				top = limit - 1;
				bottom = top - (int)glyph.height;
			}
		}

		/* The cell's top and bottom hold it. */
		if (top > font->baseline) {
			top = font->baseline;
			bottom = top - (int)glyph.height;
		}
		if (bottom < font->baseline - (int)font->cell_height) {
			bottom = font->baseline - (int)font->cell_height;
			top = bottom + (int)glyph.height;
		}

		/* Where the next marks above or below start from. */
		if (above) {
			stack->above_set = 1;
			stack->above = top;
		} else if (below) {
			stack->below_set = 1;
			stack->below = bottom;
		}
	}

	/* Lays the coverage over the slot's pixels, clipped to the frame, the larger one kept. */
	font_slot_origin(font, slot, &origin_x, &origin_y);
	for (y = 0U; y < glyph.height; y++) {
		/* The row of the cell this glyph row lands on, if any. */
		target_y = font->baseline - top + (int)y;
		if (target_y < 0 || target_y >= (int)font->cell_height)
			continue;
		row = (uint32_t *)(font->pixels + (size_t)(origin_y + (unsigned)target_y) * font->row_pitch);

		/* Each pixel of the glyph row where it lands in the frame. */
		for (x = 0U; x < glyph.width; x++) {
			target_x = left + (int)x;
			if (target_x < 0 || target_x >= frame_width)
				continue;
			value = font_mark_bitmap[y * FONT_GLYPH_MAX + x];
			if (value > row[origin_x + (unsigned)target_x] >> 24)
				row[origin_x + (unsigned)target_x] = (value << 24) | (value << 16) | (value << 8) | value;
		}
	}
}

/*
 * Finds a character's glyph in the colour emoji font, reading the font the
 * first time one is asked for.  Returns the glyph, or 0 when there is no
 * such font or it has no glyph for the character.
 */
static unsigned
font_emoji_index(
	struct terminal_font *font,
	uint32_t codepoint)
{
	unsigned index;
	int error;

	/* The font is read once, the first time a character needs it; a font that cannot be read is not tried again. */
	if (font->emoji_face == NULL &&
	    font->emoji_path != NULL &&
	    !font->emoji_tried) {
		font->emoji_tried = 1;

		/* The whole file, which the face reads from for as long as it is open. */
		error = font_read(font->emoji_path, &font->emoji_data, &font->emoji_size);
		if (error != 0) {
			printf("ZTERM FONT emoji=none error=%d\n", error);
			return 0U;
		}

		/* The face over it. */
		error = truetype_open(font->emoji_data, font->emoji_size, 0U, &font->emoji_face);
		if (error != 0) {
			printf("ZTERM FONT emoji=none error=%d\n", error);
			free(font->emoji_data);
			font->emoji_data = NULL;
			font->emoji_face = NULL;
			return 0U;
		}
	}

	/* Without the font, no character has a glyph there. */
	if (font->emoji_face == NULL)
		return 0U;

	/* The character's glyph, 0 when the font has none. */
	index = truetype_glyph_index(font->emoji_face, codepoint);

	/* Succeeded: the glyph, or 0. */
	return index;
}

/*
 * Finds a character's glyph in the fallback font.  Returns the glyph and
 * names the face in *face, or returns 0 with *face unchanged (also without
 * a fallback).
 */
static unsigned
font_fallback_index(
	struct terminal_font *font,
	uint32_t codepoint,
	struct truetype_face **face)
{
	unsigned index;

	/* Without a fallback there is nothing to look in. */
	if (font->fallback_face == NULL)
		return 0U;

	/* The fallback's glyph, used when it has one. */
	index = truetype_glyph_index(font->fallback_face, codepoint);
	if (index != 0U)
		*face = font->fallback_face;

	/* Succeeded: the glyph, or 0. */
	return index;
}

/*
 * Finds a character's glyph in the font of a script, reading the file the
 * first time one needs it.  Returns the glyph and names the face in *face,
 * or returns 0 with *face unchanged (also for TRUETYPE_SCRIPT_NONE and
 * without the font).
 */
static unsigned
font_script_index(
	struct terminal_font *font,
	enum truetype_script script,
	uint32_t codepoint,
	struct truetype_face **face)
{
	char *path;
	const char *name;
	size_t length;
	size_t size;
	uint64_t bit;
	unsigned index;
	int place;
	int error;

	/* A character of no script with a font of its own, or a program without the fonts. */
	if (script == TRUETYPE_SCRIPT_NONE || font->script_directory == NULL)
		return 0U;

	/* The script's file is read once; one that cannot be read is not tried again. */
	place = (int)script - 1;
	bit = (uint64_t)1 << place;
	if ((font->scripts_tried & bit) == 0U) {
		font->scripts_tried |= bit;
		name = truetype_script_font(script);
		length = strlen(font->script_directory) + strlen(name) + 2U;
		path = malloc(length);
		if (path == NULL)
			return 0U;
		(void)snprintf(path, length, "%s/%s", font->script_directory, name);

		/* The whole file, which the face reads from for as long as it is open. */
		error = font_read(path, &font->script_data[place], &size);
		free(path);
		if (error != 0) {
			printf("ZTERM FONT script=%d none error=%d\n", (int)script, error);
			return 0U;
		}

		/* The face over it, at the font's size. */
		error = truetype_open(font->script_data[place], size, 0U, &font->script_faces[place]);
		if (error == 0)
			error = truetype_set_pixel_size(font->script_faces[place], font->pixels_size);
		if (error != 0) {
			printf("ZTERM FONT script=%d none error=%d\n", (int)script, error);
			if (font->script_faces[place] != NULL)
				truetype_close(font->script_faces[place]);
			free(font->script_data[place]);
			font->script_faces[place] = NULL;
			font->script_data[place] = NULL;
			return 0U;
		}
	}

	/* Without the font, no character has a glyph there. */
	if (font->script_faces[place] == NULL)
		return 0U;

	/* The character's glyph, and the face that has it. */
	index = truetype_glyph_index(font->script_faces[place], codepoint);
	if (index != 0U)
		*face = font->script_faces[place];
	return index;
}

/*
 * Draws a colour glyph of the emoji font into a frame of one cell or of
 * two: its image at the font's size, or smaller so that it fits the frame,
 * centred in it as premultiplied 0xAARRGGBB words, and the frame's slots
 * marked as colour.  Returns 0, or an errno value with the slots as they
 * were (ENOENT when the glyph has no colour image).
 */
static int
font_draw_colour(
	struct terminal_font *font,
	unsigned slot,
	unsigned index,
	unsigned cells)
{
	struct kl_color_image image;
	uint32_t *row;
	unsigned frame_width;
	unsigned pixels;
	unsigned scaled;
	unsigned origin_x;
	unsigned origin_y;
	unsigned cell;
	int left;
	int top;
	int x;
	int y;
	int target_x;
	int target_y;
	int error;

	/* The image's box at the font's size, from its header alone. */
	frame_width = cells * font->cell_width;
	error = kl_color_glyph_metrics(font->emoji_face, index, font->pixels_size, &image);
	if (error != 0)
		return error;

	/* A size at which the image fits the frame across. */
	pixels = font->pixels_size;
	if ((unsigned)image.width > frame_width) {
		scaled = pixels * frame_width / (unsigned)image.width;
		if (scaled < pixels)
			pixels = scaled;
	}

	/* And a size at which it fits the frame down, whichever is smaller. */
	if ((unsigned)image.height > font->cell_height) {
		scaled = font->pixels_size * font->cell_height / (unsigned)image.height;
		if (scaled < pixels)
			pixels = scaled;
	}

	/* A size of at least one pixel. */
	if (pixels == 0U)
		pixels = 1U;

	/* The image at that size, decoded. */
	error = kl_color_glyph(font->emoji_face, index, pixels, &image);
	if (error != 0)
		return error;

	/* Where it goes: in the middle of the frame (an image a pixel too large from rounding is clipped). */
	left = ((int)frame_width - image.width) / 2;
	top = ((int)font->cell_height - image.height) / 2;

	/* Copies the colours into the slots, clipped to the frame. */
	font_slot_origin(font, slot, &origin_x, &origin_y);
	for (y = 0; y < image.height; y++) {
		/* The row of the frame this image row lands on, if any. */
		target_y = top + y;
		if (target_y < 0 || target_y >= (int)font->cell_height)
			continue;
		row = (uint32_t *)(font->pixels + (size_t)(origin_y + (unsigned)target_y) * font->row_pitch);

		/* Each pixel of the image row where it lands in the frame. */
		for (x = 0; x < image.width; x++) {
			target_x = left + x;
			if (target_x < 0 || target_x >= (int)frame_width)
				continue;
			row[origin_x + (unsigned)target_x] = image.pixels[(size_t)y * (size_t)image.width + (size_t)x];
		}
	}

	/* The glyph's picture is in the atlas now. */
	free(image.pixels);

	/* The frame's slots hold colours: the quads that show them say so. */
	for (cell = 0U; cell < cells; cell++)
		font->colours[slot + cell] = 1U;

	/* Succeeded: the glyph is in the slots. */
	return 0;
}

/* Adds a box of the atlas's pixels to the box the renderer copies to the GPU's image. */
static void
font_mark(
	struct terminal_font *font,
	unsigned x,
	unsigned y,
	unsigned width,
	unsigned height)
{
	/* An empty box becomes this one. */
	if (font->dirty_right == 0U) {
		font->dirty_left = x;
		font->dirty_top = y;
		font->dirty_right = x + width;
		font->dirty_bottom = y + height;
		return;
	}

	/* Otherwise the box grows to hold both. */
	if (x < font->dirty_left)
		font->dirty_left = x;
	if (y < font->dirty_top)
		font->dirty_top = y;
	if (x + width > font->dirty_right)
		font->dirty_right = x + width;
	if (y + height > font->dirty_bottom)
		font->dirty_bottom = y + height;
}

/* Finds where a slot's cell starts in the atlas. */
static void
font_slot_origin(
	const struct terminal_font *font,
	unsigned slot,
	unsigned *x,
	unsigned *y)
{
	unsigned per_row;

	/* The slots fill the atlas row by row. */
	per_row = font->atlas_width / font->cell_width;
	*x = (slot % per_row) * font->cell_width;
	*y = (slot / per_row) * font->cell_height;
}
