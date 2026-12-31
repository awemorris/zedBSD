/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Drawing the loader's text screen into pictures in memory.  Everything is
 * integer arithmetic and nothing here calls the firmware or a C library.
 */

#include "text-screen.h"

#include "boot-mark.h"
#include "gallant-font.h"

/* The colours of the screen: the background, and the characters and cursor. */
#define TEXT_BACKGROUND		0xffffffU
#define TEXT_INK		0x10141cU

/* The screen size from which the characters are drawn at twice their size. */
#define TEXT_DOUBLE_WIDTH	1920U
#define TEXT_DOUBLE_HEIGHT	1320U

/* The rows that hold the mark, counted from the banner's first row. */
#define TEXT_MARK_FIRST_ROW	(-1)
#define TEXT_MARK_LAST_ROW	3

/* How far above the banner's first row the mark's top stands, at once the size. */
#define TEXT_MARK_RISE		5U

/* The character drawn for one the font does not hold. */
#define TEXT_UNKNOWN		'?'

static void text_mark_draw(struct zbl_canvas *canvas, unsigned scale, int mark_row);
static void text_character_draw(struct zbl_canvas *canvas, unsigned scale, unsigned column, unsigned character, uint32_t color);

/*
 * Lays the grid of characters on a screen: twice the size on a large screen,
 * at most 80 columns by 34 rows, in the middle of the screen.
 */
void
zbl_text_layout_make(
	struct zbl_text_layout *layout,
	uint32_t width,
	uint32_t height)
{
	uint32_t cell_width;
	uint32_t cell_height;
	uint32_t columns;
	uint32_t rows;

	/* Twice the size only when the screen holds most of the grid at that size. */
	layout->scale = 1U;
	if (width >= TEXT_DOUBLE_WIDTH && height >= TEXT_DOUBLE_HEIGHT)
		layout->scale = 2U;

	/* As many cells as fit, up to the most. */
	cell_width = ZBL_GALLANT_WIDTH * layout->scale;
	cell_height = ZBL_GALLANT_HEIGHT * layout->scale;
	columns = width / cell_width;
	if (columns > ZBL_TEXT_COLUMNS)
		columns = ZBL_TEXT_COLUMNS;
	rows = height / cell_height;
	if (rows > ZBL_TEXT_ROWS)
		rows = ZBL_TEXT_ROWS;
	layout->columns = columns;
	layout->rows = rows;

	/* Half of what is left over is before the grid. */
	layout->left = (int)((width - columns * cell_width) / 2U);
	layout->top = (int)((height - rows * cell_height) / 2U);
}

/*
 * Draws one row: the background, the row's part of the mark, the cursor and
 * the characters.  The text is cut at the columns, and a cursor outside the
 * columns is not shown.
 */
void
zbl_text_row_draw(
	struct zbl_canvas *canvas,
	const struct zbl_text_layout *layout,
	const char *text,
	size_t length,
	int cursor,
	int mark_row)
{
	uint32_t color;
	unsigned cell_width;
	unsigned column;

	/* The background. */
	zbl_canvas_fill(canvas, 0, 0, (int)canvas->width, (int)canvas->height, TEXT_BACKGROUND);

	/* The part of the mark that crosses this row, under the characters. */
	if (mark_row >= TEXT_MARK_FIRST_ROW && mark_row <= TEXT_MARK_LAST_ROW)
		text_mark_draw(canvas, layout->scale, mark_row);

	/* The cursor's cell. */
	cell_width = ZBL_GALLANT_WIDTH * layout->scale;
	if (cursor >= 0 && (unsigned)cursor < layout->columns)
		zbl_canvas_fill(canvas,
				(int)((unsigned)cursor * cell_width),
				0,
				(int)cell_width,
				(int)(ZBL_GALLANT_HEIGHT * layout->scale),
				TEXT_INK);

	/* The characters, the one under the cursor in the background's colour. */
	for (column = 0U; column < layout->columns && column < length; column++) {
		color = TEXT_INK;
		if (cursor >= 0 && (unsigned)cursor == column)
			color = TEXT_BACKGROUND;
		text_character_draw(canvas, layout->scale, column, (unsigned char)text[column], color);
	}
}

/*
 * Copies the lines of the mark that cross the row to the left of the picture.
 * The mark's top stands above the banner's first row, so a row holds the
 * lines from the row's number times its height, moved down by that rise.
 */
static void
text_mark_draw(
	struct zbl_canvas *canvas,
	unsigned scale,
	int mark_row)
{
	const struct zbl_boot_mark *mark;
	const uint8_t *places;
	int line;
	unsigned x;
	unsigned y;

	/* The mark of the text's size. */
	mark = &zbl_boot_marks[scale - 1U];

	/* Each pixel line of the row that meets the mark. */
	for (y = 0U; y < ZBL_GALLANT_HEIGHT * scale; y++) {
		line = mark_row * (int)(ZBL_GALLANT_HEIGHT * scale) + (int)y + (int)(TEXT_MARK_RISE * scale);
		if (line < 0 || line >= (int)mark->size)
			continue;
		places = mark->pixels + (size_t)line * mark->size;
		for (x = 0U; x < mark->size; x++)
			zbl_canvas_fill(canvas, (int)x, (int)y, 1, 1, mark->colors[places[x]]);
	}
}

/* Draws one character in its column, each point of the font a square of the scale. */
static void
text_character_draw(
	struct zbl_canvas *canvas,
	unsigned scale,
	unsigned column,
	unsigned character,
	uint32_t color)
{
	const uint8_t *glyph;
	unsigned left;
	unsigned bits;
	unsigned x;
	unsigned y;

	/* One the font does not hold is shown as a question mark. */
	if (character < ZBL_GALLANT_FIRST || character >= ZBL_GALLANT_FIRST + ZBL_GALLANT_COUNT)
		character = TEXT_UNKNOWN;
	glyph = zbl_gallant_font[character - ZBL_GALLANT_FIRST];

	/* A row of the font is two bytes, its leftmost point the first byte's top bit. */
	left = column * ZBL_GALLANT_WIDTH * scale;
	for (y = 0U; y < ZBL_GALLANT_HEIGHT; y++) {
		bits = (unsigned)glyph[2U * y] << 8 | glyph[2U * y + 1U];
		for (x = 0U; x < ZBL_GALLANT_WIDTH; x++) {
			if ((bits & (0x8000U >> x)) == 0U)
				continue;
			zbl_canvas_fill(canvas,
					(int)(left + x * scale),
					(int)(y * scale),
					(int)scale,
					(int)scale,
					color);
		}
	}
}
