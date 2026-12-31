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

static uint32_t text_color_convert(uint32_t color, int rgbx);
static void text_run_draw(const struct drv_text_surface *surface, const struct drv_text_layout *layout, unsigned row, unsigned column, const uint16_t *cells, unsigned count);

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

/*
 * Paints a rectangle of the screen with one colour, cut at the screen's edges
 * and at the last whole row the memory holds.
 */
void
drv_text_fill(
	const struct drv_text_surface *surface,
	unsigned x,
	unsigned y,
	unsigned width,
	unsigned height,
	uint32_t color)
{
	uint32_t pixel;
	unsigned row;
	unsigned column;
	uint64_t row_end;

	/* Nothing is painted with no memory or outside the screen. */
	if (surface->pixels == NULL)
		return;
	if (x >= surface->width || y >= surface->height)
		return;

	/* The part of the rectangle on the screen. */
	if (width > surface->width - x)
		width = surface->width - x;
	if (height > surface->height - y)
		height = surface->height - y;

	/* One row after another, up to the last the memory holds whole. */
	pixel = text_color_convert(color, surface->rgbx);
	for (row = y; row < y + height; row++) {
		row_end = ((uint64_t)row + 1U) * surface->stride;
		if (row_end > surface->count)
			break;
		for (column = x; column < x + width; column++)
			surface->pixels[(uint64_t)row * surface->stride + column] = pixel;
	}
}

/*
 * Draws a run of cells of one row.  Each line of pixels runs across all the
 * cells, left to right, which suits write-combining memory.  A run any part
 * of which lies outside the grid, the screen or the memory is not drawn.
 */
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
	uint32_t letter;
	uint32_t behind;
	uint32_t color;
	uint64_t right;
	uint64_t bottom;
	uint64_t last;
	uint64_t line_start;
	uint64_t place;
	unsigned attribute;
	unsigned character;
	unsigned colored;
	unsigned glyph_width;
	unsigned glyph_row;
	unsigned line;
	unsigned index;
	unsigned point;
	unsigned step;
	uint16_t bits;

	/* The cells must lie in the grid. */
	if (surface->pixels == NULL)
		return;
	if (row >= layout->rows || count == 0U)
		return;
	if (column >= layout->columns || count > layout->columns - column)
		return;

	/* And their pixels on the screen and in the memory. */
	right = (uint64_t)layout->left + (uint64_t)(column + count) * layout->cell_width;
	bottom = (uint64_t)layout->top + (uint64_t)(row + 1U) * layout->cell_height;
	if (right > surface->width || right > surface->stride)
		return;
	if (bottom > surface->height)
		return;
	last = (bottom - 1U) * surface->stride + right - 1U;
	if (last >= surface->count)
		return;

	/* The width of a character before the scale. */
	glyph_width = layout->cell_width / layout->scale;

	/* Each line of pixels across every cell, the next line after the last cell. */
	letter = 0U;
	behind = 0U;
	colored = 0x100U;
	line_start = (uint64_t)(layout->top + row * layout->cell_height) * surface->stride +
	    layout->left + (uint64_t)column * layout->cell_width;
	for (line = 0U; line < layout->cell_height; line++) {
		/* The character's row this line of pixels shows. */
		glyph_row = line / layout->scale;
		place = line_start;
		for (index = 0U; index < count; index++) {
			character = cells[index] & 0xffU;
			attribute = (unsigned)cells[index] >> 8;

			/* The colours change only where the attribute does. */
			if (attribute != colored) {
				drv_text_colors((uint8_t)attribute, cursor, &letter, &behind);
				letter = text_color_convert(letter, surface->rgbx);
				behind = text_color_convert(behind, surface->rgbx);
				colored = attribute;
			}

			/* Each point of the character's row, a run of the scale's pixels. */
			bits = drv_text_glyph_line(layout, character, glyph_row);
			for (point = 0U; point < glyph_width; point++) {
				color = behind;
				if ((bits & (0x8000U >> point)) != 0U)
					color = letter;
				for (step = 0U; step < layout->scale; step++) {
					surface->pixels[place] = color;
					place++;
				}
			}
		}
		line_start += surface->stride;
	}
}

/*
 * Moves the grid up by lines rows and fills the rows left at the bottom with
 * blank, drawing only the runs of cells that changed; the screen must show the
 * cells as they are.
 * A cell of the loader's picture becomes a space, so no part of the picture
 * moves or stays.
 */
void
drv_text_scroll(
	const struct drv_text_surface *surface,
	const struct drv_text_layout *layout,
	uint16_t *cells,
	uint16_t blank,
	unsigned lines)
{
	uint16_t *line;
	uint16_t cell;
	unsigned row;
	unsigned column;
	unsigned first;
	unsigned run;

	/* Each row takes the one lines below it, those at the bottom the blank. */
	for (row = 0U; row < layout->rows; row++) {
		line = cells + (size_t)row * layout->columns;
		first = 0U;
		run = 0U;
		for (column = 0U; column < layout->columns; column++) {
			cell = blank;
			if (lines < layout->rows - row)
				cell = line[(size_t)lines * layout->columns + column];
			if ((cell & 0xffU) == DRV_TEXT_PICTURE)
				cell = (uint16_t)((cell & 0xff00U) | ' ');

			/* A cell that stays ends the run of changed ones before it. */
			if (cell == line[column]) {
				text_run_draw(surface, layout, row, first, line + first, run);
				run = 0U;
				continue;
			}

			line[column] = cell;
			if (run == 0U)
				first = column;
			run++;
		}

		/* The run that reaches the end of the row. */
		text_run_draw(surface, layout, row, first, line + first, run);
	}
}

/* Draws the changed cells of a scroll, if there is a screen and any cell. */
static void
text_run_draw(
	const struct drv_text_surface *surface,
	const struct drv_text_layout *layout,
	unsigned row,
	unsigned column,
	const uint16_t *cells,
	unsigned count)
{
	/* With no screen only the cells move. */
	if (surface == NULL || count == 0U)
		return;
	drv_text_draw(surface, layout, row, column, cells, count, 0);
}

/* Gives the pixel of a colour 0xRRGGBB in the screen's byte order. */
static uint32_t
text_color_convert(
	uint32_t color,
	int rgbx)
{
	/* BGRX memory holds the colour as it is written. */
	if (!rgbx)
		return color;

	/* Succeeded: RGBX memory holds red and blue the other way round. */
	return (color & 0x0000ff00U) | ((color & 0xffU) << 16) | ((color >> 16) & 0xffU);
}
