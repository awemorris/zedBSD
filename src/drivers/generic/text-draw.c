/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The drawing of the text cells of the consoles (text-draw.h): the loader's
 * grid, the colours of the VGA attributes over white paper, and the cells of
 * the Gallant and VGA fonts written to a framebuffer.  Everything is integer
 * arithmetic with no state of its own, so it may run at any time, a fatal
 * stop included.
 */

#include <stddef.h>
#include <stdint.h>

#include "drivers/generic/text-draw.h"
#include "bootloader/common/gallant-font.h"
#include "drivers/platform/pcat/graphics/vgafont.h"

/* The screen size from which the characters are drawn at twice their size. */
#define TEXT_DOUBLE_WIDTH	1920U
#define TEXT_DOUBLE_HEIGHT	1320U

/* The fewest rows the grid of Gallant characters is used with. */
#define TEXT_GALLANT_LEAST_ROWS	24U

/* The size of a VGA character. */
#define TEXT_VGA_WIDTH		8U

/* The character drawn for one the fonts do not hold. */
#define TEXT_UNKNOWN		'?'

/* The colour of the letters on a reversed cell. */
#define TEXT_REVERSED_LETTER	0xffffffU

/*
 * The colours of the letters for the sixteen VGA foregrounds, darkened to be
 * read on white: the eight plain ones, then the eight bright ones.
 */
static const uint32_t text_letters[16] = {
	0x10141cU, 0x1b4aa6U, 0x1a6126U, 0x0a5b68U,
	0xa3211aU, 0x7f2787U, 0x6e4b00U, 0x10141cU,
	0x565d68U, 0x0a3bd0U, 0x006618U, 0x005f70U,
	0xb80012U, 0x9a0a9eU, 0x7a4a00U, 0x000000U
};

/* The pale grounds behind the letters for the eight VGA backgrounds; black is white paper. */
static const uint32_t text_grounds[8] = {
	0xffffffU, 0xd6e4ffU, 0xd2f0d4U, 0xcdeff3U,
	0xffdedbU, 0xf8def9U, 0xfcebb4U, 0xe3e6ebU
};

/*
 * Lays the grid of cells on a screen: the Gallant characters when 80 columns
 * and at least 24 rows of them fit, at twice their size on a large screen as
 * the loader does, else the VGA characters; at most 80 columns by 34 rows,
 * in the middle of the screen.
 */
int
drv_text_layout_make(
	struct drv_text_layout *layout,
	unsigned width,
	unsigned height)
{
	unsigned scale;
	unsigned columns;
	unsigned rows;
	unsigned cell_width;
	unsigned cell_height;
	int gallant;

	/* Nothing is laid out until a cell is known to fit. */
	layout->gallant = 0;
	layout->scale = 0U;
	layout->columns = 0U;
	layout->rows = 0U;
	layout->cell_width = 0U;
	layout->cell_height = 0U;
	layout->left = 0U;
	layout->top = 0U;

	/* Twice the size only when the screen holds most of the grid at that size. */
	scale = 1U;
	if (width >= TEXT_DOUBLE_WIDTH && height >= TEXT_DOUBLE_HEIGHT)
		scale = 2U;

	/* The Gallant characters, as many cells as fit up to the most. */
	cell_width = ZBL_GALLANT_WIDTH * scale;
	cell_height = ZBL_GALLANT_HEIGHT * scale;
	columns = width / cell_width;
	if (columns > DRV_TEXT_COLUMNS)
		columns = DRV_TEXT_COLUMNS;
	rows = height / cell_height;
	if (rows > DRV_TEXT_ROWS)
		rows = DRV_TEXT_ROWS;
	gallant = 0;
	if (columns == DRV_TEXT_COLUMNS && rows >= TEXT_GALLANT_LEAST_ROWS)
		gallant = 1;

	/* A screen too small for them takes the VGA characters instead. */
	if (!gallant) {
		scale = 1U;
		cell_width = TEXT_VGA_WIDTH;
		cell_height = PCAT_VGAFONT_HEIGHT;
		columns = width / cell_width;
		if (columns > DRV_TEXT_COLUMNS)
			columns = DRV_TEXT_COLUMNS;
		rows = height / cell_height;
		if (rows > DRV_TEXT_ROWS)
			rows = DRV_TEXT_ROWS;
	}

	/* A screen that holds not one cell has no grid. */
	if (columns == 0U || rows == 0U)
		return 0;

	layout->gallant = gallant;
	layout->scale = scale;
	layout->columns = columns;
	layout->rows = rows;
	layout->cell_width = cell_width;
	layout->cell_height = cell_height;

	/* Half of what is left over is before the grid. */
	layout->left = (width - columns * cell_width) / 2U;
	layout->top = (height - rows * cell_height) / 2U;

	/* Succeeded: the grid fits the screen. */
	return 1;
}

/*
 * Gives the colours of a cell by its VGA attribute on white paper.  A colour
 * background with black letters, which is how a terminal shows reverse video,
 * becomes white letters on the background's darker colour.  Blinking does not
 * exist: the attribute's top bit is not looked at.
 */
void
drv_text_colors(
	uint8_t attribute,
	int cursor,
	uint32_t *letter,
	uint32_t *behind)
{
	unsigned foreground;
	unsigned background;
	uint32_t letter_color;
	uint32_t behind_color;

	foreground = attribute & 15U;
	background = (attribute >> 4) & 7U;

	/* Black letters on a colour are reverse video: white letters on that colour. */
	if (background != 0U && (foreground & 7U) == 0U) {
		letter_color = TEXT_REVERSED_LETTER;
		behind_color = text_letters[background];
	} else {
		letter_color = text_letters[foreground];
		behind_color = text_grounds[background];
	}

	/* A cursor is the two colours swapped. */
	if (cursor) {
		*letter = behind_color;
		*behind = letter_color;
	} else {
		*letter = letter_color;
		*behind = behind_color;
	}
}

/*
 * Gives one row of a character of the layout's font, the leftmost pixel in
 * bit 15.
 */
uint16_t
drv_text_glyph_line(
	const struct drv_text_layout *layout,
	unsigned character,
	unsigned line)
{
	const uint8_t *glyph;
	unsigned bits;

	/* The picture's cell is blank. */
	if (character == DRV_TEXT_PICTURE)
		return 0U;

	/* One the fonts do not hold is shown as a question mark. */
	if (character < ZBL_GALLANT_FIRST || character >= ZBL_GALLANT_FIRST + ZBL_GALLANT_COUNT)
		character = TEXT_UNKNOWN;

	/* A VGA row is one byte, a Gallant row two, both with the leftmost pixel first. */
	if (!layout->gallant) {
		if (line >= PCAT_VGAFONT_HEIGHT)
			return 0U;
		bits = (unsigned)drv_pcat_vgafont16[character * PCAT_VGAFONT_HEIGHT + line] << 8;
	} else {
		if (line >= ZBL_GALLANT_HEIGHT)
			return 0U;
		glyph = zbl_gallant_font[character - ZBL_GALLANT_FIRST];
		bits = (unsigned)glyph[2U * line] << 8 | glyph[2U * line + 1U];
	}

	/* Succeeded: the row's pixels. */
	return (uint16_t)bits;
}

void
drv_text_fill(
	const struct drv_text_surface *surface,
	unsigned x,
	unsigned y,
	unsigned width,
	unsigned height,
	uint32_t color)
{
	(void)surface;
	(void)x;
	(void)y;
	(void)width;
	(void)height;
	(void)color;
}

void
drv_text_draw(
	const struct drv_text_surface *surface,
	const struct drv_text_layout *layout,
	unsigned row,
	unsigned column,
	const uint16_t *cells,
	unsigned count,
	int cursor)
{
	(void)surface;
	(void)layout;
	(void)row;
	(void)column;
	(void)cells;
	(void)count;
	(void)cursor;
}

void
drv_text_scroll(
	const struct drv_text_surface *surface,
	const struct drv_text_layout *layout,
	uint16_t *cells,
	uint16_t blank)
{
	(void)surface;
	(void)layout;
	(void)cells;
	(void)blank;
}
