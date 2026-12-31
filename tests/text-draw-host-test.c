/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the drawing of text cells: the grid on a screen (the same as
 * the loader's text screen where the Gallant characters are used), the
 * colours of every attribute, the characters against the font tables, one row
 * against the loader's drawing pixel by pixel, that nothing outside a cell is
 * written, the scroll against drawing every cell again, and two pictures of
 * screens written as PPM files.
 *
 * The expected values are written out here or come from the loader's
 * functions and the font tables, never from the module under test.
 */

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "bootloader/common/canvas.h"
#include "bootloader/common/gallant-font.h"
#include "bootloader/common/text-screen.h"
#include "drivers/generic/text-draw.h"
#include "drivers/platform/pcat/graphics/vgafont.h"

/* The pixels kept before and after a screen's memory. */
#define GUARD		64U

/* The value of a pixel nothing has written. */
#define GUARD_VALUE	0x5a5a5a5aU

/* The colour of the screen's ground with the normal attribute. */
#define PAPER		0xffffffU

/* The most failures printed. */
#define PRINTED_FAILURES	30U

/* A screen size and the grid it must have; rows of zero mean no grid. */
struct grid_case {
	unsigned width;
	unsigned height;
	int result;
	int gallant;
	unsigned scale;
	unsigned columns;
	unsigned rows;
	unsigned left;
	unsigned top;
};

/* One attribute and the colours it must give. */
struct color_case {
	uint8_t attribute;
	uint32_t letter;
	uint32_t behind;
};

/* A screen in memory with guard pixels around it. */
struct screen {
	uint32_t *memory;
	uint32_t *pixels;
	size_t length;
	struct drv_text_surface surface;
};

/* One line of the picture screens: its text and attribute. */
struct screen_line {
	const char *text;
	uint8_t attribute;
};

/* The failures of the run. */
static unsigned failures;

/* The state of the random numbers. */
static uint32_t random_state = 0x2545f491U;

static const struct grid_case grids[] = {
	{ 1920U, 1080U, 1, 1, 1U, 80U, 34U, 480U, 166U },
	{ 2880U, 1800U, 1, 1, 2U, 80U, 34U, 480U, 152U },
	{ 2560U, 1440U, 1, 1, 2U, 80U, 32U, 320U, 16U },
	{ 1024U, 768U, 1, 1, 1U, 80U, 34U, 32U, 10U },
	{ 960U, 528U, 1, 1, 1U, 80U, 24U, 0U, 0U },
	{ 960U, 527U, 1, 0, 1U, 80U, 32U, 160U, 7U },
	{ 959U, 1080U, 1, 0, 1U, 80U, 34U, 159U, 268U },
	{ 800U, 600U, 1, 0, 1U, 80U, 34U, 80U, 28U },
	{ 640U, 480U, 1, 0, 1U, 80U, 30U, 0U, 0U },
	{ 320U, 200U, 1, 0, 1U, 40U, 12U, 0U, 4U },
	{ 7U, 100U, 0, 0, 0U, 0U, 0U, 0U, 0U },
	{ 100U, 15U, 0, 0, 0U, 0U, 0U, 0U, 0U },
	{ 0U, 0U, 0, 0, 0U, 0U, 0U, 0U, 0U }
};

static const struct color_case color_cases[] = {
	{ 0x07U, 0x10141cU, 0xffffffU },
	{ 0x70U, 0xffffffU, 0x10141cU },
	{ 0x17U, 0x10141cU, 0xd6e4ffU },
	{ 0x1cU, 0xb80012U, 0xd6e4ffU },
	{ 0x40U, 0xffffffU, 0xa3211aU },
	{ 0x00U, 0x10141cU, 0xffffffU },
	{ 0x0fU, 0x000000U, 0xffffffU }
};

/* The text of the pictures; ws tools that read them hold the same list. */
static const struct screen_line screen_lines[] = {
	{ "hal: starting the HAL", 0x07U },
	{ "kern: zedBSD 1.0 amd64, 4 processors", 0x07U },
	{ "mem: 8192 MiB of memory [ok]", 0x02U },
	{ "error: this line is red", 0x04U },
	{ "note: this line is blue", 0x01U },
	{ "reverse video line", 0x70U },
	{ "bright colours and yellow words", 0x0eU },
	{ "letters on a blue ground", 0x17U },
	{ "#!/bin/sh ~ {} [] | \\ ^ ` @ $ % & * 0123456789", 0x0fU },
	{ "login: ", 0x07U }
};

/* Records one result. */
static void
check(
	int good,
	const char *what)
{
	if (good)
		return;
	failures++;
	if (failures <= PRINTED_FAILURES)
		printf("FAIL: %s\n", what);
}

/* Gives the next of a fixed series of random numbers. */
static uint32_t
random_next(void)
{
	random_state ^= random_state << 13;
	random_state ^= random_state >> 17;
	random_state ^= random_state << 5;
	return random_state;
}

/* Allocates a screen with every pixel, guards included, holding the guard value. */
static void
screen_make(
	struct screen *screen,
	unsigned width,
	unsigned height,
	unsigned stride,
	int rgbx)
{
	size_t index;

	screen->length = (size_t)stride * height + 2U * GUARD;
	screen->memory = malloc(screen->length * sizeof(uint32_t));
	if (screen->memory == NULL) {
		printf("out of memory\n");
		exit(1);
	}
	for (index = 0U; index < screen->length; index++)
		screen->memory[index] = GUARD_VALUE;
	screen->pixels = screen->memory + GUARD;
	screen->surface.pixels = screen->pixels;
	screen->surface.width = width;
	screen->surface.height = height;
	screen->surface.stride = stride;
	screen->surface.count = (uint64_t)stride * height;
	screen->surface.rgbx = rgbx;
}

/* Frees a screen. */
static void
screen_free(
	struct screen *screen)
{
	free(screen->memory);
	screen->memory = NULL;
}

/* Reports whether no pixel of a screen, guards included, was written. */
static int
screen_untouched(
	const struct screen *screen)
{
	size_t index;

	for (index = 0U; index < screen->length; index++) {
		if (screen->memory[index] != GUARD_VALUE)
			return 0;
	}
	return 1;
}

/* Reports whether nothing outside the rectangle of a screen was written. */
static int
written_inside(
	const struct screen *screen,
	unsigned left,
	unsigned top,
	unsigned right,
	unsigned bottom)
{
	unsigned stride;
	unsigned x;
	unsigned y;
	size_t index;

	for (index = 0U; index < GUARD; index++) {
		if (screen->memory[index] != GUARD_VALUE)
			return 0;
		if (screen->memory[screen->length - 1U - index] != GUARD_VALUE)
			return 0;
	}
	stride = screen->surface.stride;
	for (y = 0U; y < screen->surface.height; y++) {
		for (x = 0U; x < stride; x++) {
			if (x >= left && x < right && y >= top && y < bottom)
				continue;
			if (screen->pixels[(size_t)y * stride + x] != GUARD_VALUE)
				return 0;
		}
	}
	return 1;
}

/* The pixel a colour 0xRRGGBB is stored as. */
static uint32_t
stored(
	uint32_t color,
	int rgbx)
{
	if (!rgbx)
		return color;
	return (color & 0x00ff00U) | ((color & 0xffU) << 16) | (color >> 16 & 0xffU);
}

/* The sizes of the table of screens. */
static void
check_grid_table(void)
{
	struct drv_text_layout layout;
	const struct grid_case *grid;
	unsigned index;
	int result;
	char what[96];

	for (index = 0U; index < sizeof(grids) / sizeof(grids[0]); index++) {
		grid = &grids[index];
		memset(&layout, 0xa5, sizeof(layout));
		result = drv_text_layout_make(&layout, grid->width, grid->height);
		snprintf(what, sizeof(what), "grid of %ux%u", grid->width, grid->height);
		check(result == grid->result, what);
		check(layout.gallant == grid->gallant, what);
		check(layout.scale == grid->scale, what);
		check(layout.columns == grid->columns, what);
		check(layout.rows == grid->rows, what);
		check(layout.left == grid->left, what);
		check(layout.top == grid->top, what);
		if (grid->result == 0) {
			check(layout.cell_width == 0U && layout.cell_height == 0U, what);
		} else if (grid->gallant) {
			check(layout.cell_width == 12U * grid->scale && layout.cell_height == 22U * grid->scale, what);
		} else {
			check(layout.cell_width == 8U && layout.cell_height == 16U, what);
		}
	}
}

/* One size: the loader's grid where the Gallant characters are used. */
static void
check_one_size(
	unsigned width,
	unsigned height)
{
	struct drv_text_layout layout;
	struct zbl_text_layout loader;
	int result;
	int good;

	result = drv_text_layout_make(&layout, width, height);
	zbl_text_layout_make(&loader, width, height);
	good = 1;
	if (width >= 8U && height >= 16U && result != 1)
		good = 0;
	if (result == 1 && layout.gallant) {
		if (layout.scale != loader.scale ||
		    layout.columns != loader.columns ||
		    layout.rows != loader.rows ||
		    layout.left != (unsigned)loader.left ||
		    layout.top != (unsigned)loader.top)
			good = 0;
	} else if (result == 1) {
		if (loader.columns >= 80U && loader.rows >= 24U)
			good = 0;
	}
	if (!good) {
		check(0, "a grid differs from the loader's");
		if (failures <= PRINTED_FAILURES)
			printf("    at %ux%u\n", width, height);
	}
}

/* Every size of screen. */
static void
check_grid_sweep(void)
{
	static const unsigned common[][2] = {
		{ 640U, 480U }, { 800U, 600U }, { 1024U, 768U }, { 1280U, 720U }, { 1280U, 800U },
		{ 1280U, 1024U }, { 1366U, 768U }, { 1440U, 900U }, { 1600U, 900U }, { 1600U, 1200U },
		{ 1680U, 1050U }, { 1920U, 1080U }, { 1920U, 1200U }, { 1920U, 1280U }, { 2048U, 1152U },
		{ 2160U, 1350U }, { 2256U, 1504U }, { 2560U, 1440U }, { 2560U, 1600U }, { 2880U, 1800U },
		{ 3200U, 2000U }, { 3440U, 1440U }, { 3840U, 2160U }, { 5120U, 2880U }, { 7680U, 4320U }
	};
	unsigned width;
	unsigned height;
	unsigned index;

	for (width = 640U; width <= 7680U; width += 7U) {
		for (height = 480U; height <= 4320U; height += 5U)
			check_one_size(width, height);
	}
	for (index = 0U; index < sizeof(common) / sizeof(common[0]); index++)
		check_one_size(common[index][0], common[index][1]);
}

/* The relative luminance of a colour, as the contrast ratio of the Web accessibility rules takes it. */
static double
luminance(
	uint32_t color)
{
	static const double weights[3] = { 0.2126, 0.7152, 0.0722 };
	double sum;
	double value;
	unsigned channel;

	sum = 0.0;
	for (channel = 0U; channel < 3U; channel++) {
		value = (double)((color >> (16U - 8U * channel)) & 0xffU) / 255.0;
		if (value <= 0.03928)
			value = value / 12.92;
		else
			value = pow((value + 0.055) / 1.055, 2.4);
		sum += weights[channel] * value;
	}
	return sum;
}

/* The colours of every attribute and of the table's ones. */
static void
check_colors(void)
{
	const struct color_case *entry;
	uint32_t letter;
	uint32_t behind;
	uint32_t swapped_letter;
	uint32_t swapped_behind;
	double first;
	double second;
	double ratio;
	double least;
	unsigned attribute;
	unsigned index;

	least = 100.0;
	for (attribute = 0U; attribute < 256U; attribute++) {
		drv_text_colors((uint8_t)attribute, 0, &letter, &behind);
		drv_text_colors((uint8_t)attribute, 1, &swapped_letter, &swapped_behind);
		check(letter != behind, "letters and ground of one colour");
		check(swapped_letter == behind && swapped_behind == letter, "a cursor does not swap the colours");
		first = luminance(letter);
		second = luminance(behind);
		if (first > second)
			ratio = (first + 0.05) / (second + 0.05);
		else
			ratio = (second + 0.05) / (first + 0.05);
		if (ratio < least)
			least = ratio;
	}
	check(least >= 4.5, "a contrast under 4.5");
	printf("least contrast: %.2f\n", least);

	for (index = 0U; index < sizeof(color_cases) / sizeof(color_cases[0]); index++) {
		entry = &color_cases[index];
		drv_text_colors(entry->attribute, 0, &letter, &behind);
		check(letter == entry->letter && behind == entry->behind, "the colours of an attribute");
		if ((letter != entry->letter || behind != entry->behind) && failures <= PRINTED_FAILURES)
			printf("    attribute %02x: %06x on %06x\n", entry->attribute, letter, behind);
	}
}

/* Every line of every character. */
static void
check_glyphs(void)
{
	struct drv_text_layout gallant;
	struct drv_text_layout vga;
	const uint8_t *glyph;
	unsigned character;
	unsigned line;
	unsigned question;
	uint16_t expected;

	drv_text_layout_make(&gallant, 1920U, 1080U);
	drv_text_layout_make(&vga, 640U, 480U);
	for (character = 0x20U; character <= 0x7eU; character++) {
		glyph = zbl_gallant_font[character - 0x20U];
		for (line = 0U; line < 22U; line++) {
			expected = (uint16_t)((unsigned)glyph[2U * line] << 8 | glyph[2U * line + 1U]);
			check(drv_text_glyph_line(&gallant, character, line) == expected, "a line of a Gallant character");
		}
		for (line = 0U; line < 16U; line++) {
			expected = (uint16_t)((unsigned)drv_pcat_vgafont16[character * 16U + line] << 8);
			check(drv_text_glyph_line(&vga, character, line) == expected, "a line of a VGA character");
		}
		check(drv_text_glyph_line(&gallant, character, 22U) == 0U, "a line past a Gallant character");
		check(drv_text_glyph_line(&vga, character, 16U) == 0U, "a line past a VGA character");
	}

	question = '?' - 0x20;
	for (line = 0U; line < 22U; line++) {
		expected = (uint16_t)((unsigned)zbl_gallant_font[question][2U * line] << 8 | zbl_gallant_font[question][2U * line + 1U]);
		check(drv_text_glyph_line(&gallant, 0x01U, line) == expected, "0x01 is not a question mark");
		check(drv_text_glyph_line(&gallant, 0x1fU, line) == expected, "0x1f is not a question mark");
		check(drv_text_glyph_line(&gallant, 0x7fU, line) == expected, "0x7f is not a question mark");
		check(drv_text_glyph_line(&gallant, 0x80U, line) == expected, "0x80 is not a question mark");
		check(drv_text_glyph_line(&gallant, 0xffU, line) == expected, "0xff is not a question mark");
		check(drv_text_glyph_line(&gallant, 0U, line) == 0U, "0 is not blank");
	}
	for (line = 0U; line < 16U; line++) {
		expected = (uint16_t)((unsigned)drv_pcat_vgafont16['?' * 16U + line] << 8);
		check(drv_text_glyph_line(&vga, 0x01U, line) == expected, "0x01 is not a question mark (VGA)");
		check(drv_text_glyph_line(&vga, 0U, line) == 0U, "0 is not blank (VGA)");
	}
}

/* Draws one row with the module and with the loader and compares the pixels. */
static void
check_row_against_loader(
	unsigned width,
	unsigned height,
	unsigned row,
	int cursor,
	int rgbx)
{
	struct drv_text_layout layout;
	struct zbl_text_layout loader;
	struct zbl_canvas canvas;
	struct screen screen;
	uint32_t *picture;
	uint16_t cells[80];
	char text[80];
	unsigned picture_width;
	unsigned picture_height;
	unsigned column;
	unsigned x;
	unsigned y;
	unsigned bad;

	drv_text_layout_make(&layout, width, height);
	zbl_text_layout_make(&loader, width, height);
	check(layout.gallant && layout.columns == 80U && row < layout.rows, "the screen of the row comparison");

	/* A row of every kind of character, some outside the font's range. */
	for (column = 0U; column < 80U; column++) {
		text[column] = (char)(0x20 + (column * 7U + row) % 95U);
		if (column == 3U)
			text[column] = (char)0x01;
		if (column == 4U)
			text[column] = (char)0xe9;
		cells[column] = (uint16_t)(0x0700U | (uint8_t)text[column]);
	}

	/* The loader's picture of the row. */
	picture_width = 80U * layout.cell_width;
	picture_height = layout.cell_height;
	picture = malloc((size_t)picture_width * picture_height * sizeof(uint32_t));
	if (picture == NULL)
		exit(1);
	zbl_canvas_init(&canvas, picture, picture_width, picture_height, picture_width);
	zbl_text_row_draw(&canvas, &loader, text, 80U, cursor, ZBL_TEXT_NO_MARK);

	/* The module's, the cursor as one more draw of one cell. */
	screen_make(&screen, width, height, width, rgbx);
	drv_text_draw(&screen.surface, &layout, row, 0U, cells, 80U, 0);
	if (cursor >= 0)
		drv_text_draw(&screen.surface, &layout, row, (unsigned)cursor, &cells[cursor], 1U, 1);

	bad = 0U;
	for (y = 0U; y < picture_height; y++) {
		for (x = 0U; x < picture_width; x++) {
			if (screen.pixels[(size_t)(layout.top + row * layout.cell_height + y) * width + layout.left + x] !=
			    stored(picture[(size_t)y * picture_width + x], rgbx))
				bad++;
		}
	}
	check(bad == 0U, "a row differs from the loader's drawing");
	if (bad != 0U && failures <= PRINTED_FAILURES)
		printf("    %ux%u row %u cursor %d: %u pixels\n", width, height, row, cursor, bad);
	check(written_inside(&screen,
			     layout.left,
			     layout.top + row * layout.cell_height,
			     layout.left + picture_width,
			     layout.top + (row + 1U) * layout.cell_height), "a row wrote outside itself");
	free(picture);
	screen_free(&screen);
}

/* The rows against the loader, at both scales. */
static void
check_rows(void)
{
	check_row_against_loader(1920U, 1080U, 0U, -1, 0);
	check_row_against_loader(1920U, 1080U, 33U, -1, 0);
	check_row_against_loader(1920U, 1080U, 2U, 10, 0);
	check_row_against_loader(2880U, 1800U, 0U, -1, 0);
	check_row_against_loader(2880U, 1800U, 33U, 79, 0);
	check_row_against_loader(1920U, 1080U, 5U, 0, 1);
	check_row_against_loader(2560U, 1440U, 31U, -1, 1);
}

/* Draws one cell and reports whether the screen stayed as it was. */
static int
draw_writes_nothing(
	struct screen *screen,
	const struct drv_text_layout *layout,
	unsigned row,
	unsigned column,
	const uint16_t *cells,
	unsigned count)
{
	drv_text_draw(&screen->surface, layout, row, column, cells, count, 0);
	return screen_untouched(screen);
}

/* That nothing outside the cells is written, and nothing at all when part of them lies outside. */
static void
check_bounds(void)
{
	struct drv_text_layout layout;
	struct screen screen;
	struct drv_text_surface surface;
	uint32_t *exact;
	uint16_t cells[80];
	uint64_t last;
	unsigned right;
	unsigned bottom;
	unsigned column;

	drv_text_layout_make(&layout, 1920U, 1080U);
	for (column = 0U; column < 80U; column++)
		cells[column] = (uint16_t)(0x0700U | ('A' + column % 26U));

	/* A run in the middle writes only its own rectangle. */
	screen_make(&screen, 1920U, 1080U, 1933U, 0);
	drv_text_draw(&screen.surface, &layout, 3U, 10U, cells, 5U, 0);
	right = layout.left + 15U * layout.cell_width;
	bottom = layout.top + 4U * layout.cell_height;
	check(written_inside(&screen,
			     layout.left + 10U * layout.cell_width,
			     layout.top + 3U * layout.cell_height,
			     right,
			     bottom), "a run wrote outside its cells");
	screen_free(&screen);

	/* Each way of lying outside. */
	screen_make(&screen, 1920U, 1080U, 1933U, 0);
	check(draw_writes_nothing(&screen, &layout, layout.rows, 0U, cells, 1U), "a row past the grid drew");
	check(draw_writes_nothing(&screen, &layout, 0U, 0U, cells, 0U), "a run of nothing drew");
	check(draw_writes_nothing(&screen, &layout, 0U, 80U, cells, 1U), "a column past the grid drew");
	check(draw_writes_nothing(&screen, &layout, 0U, 79U, cells, 2U), "a run past the last column drew");

	right = layout.left + 80U * layout.cell_width;
	bottom = layout.top + 34U * layout.cell_height;
	screen.surface.width = right - 1U;
	check(draw_writes_nothing(&screen, &layout, 0U, 0U, cells, 80U), "a run past the width drew");
	screen.surface.width = 1920U;
	screen.surface.stride = right - 1U;
	check(draw_writes_nothing(&screen, &layout, 0U, 0U, cells, 80U), "a run past the stride drew");
	screen.surface.stride = 1933U;
	screen.surface.height = bottom - 1U;
	check(draw_writes_nothing(&screen, &layout, 33U, 0U, cells, 80U), "a run past the height drew");
	screen.surface.height = 1080U;
	last = (uint64_t)(bottom - 1U) * 1933U + right - 1U;
	screen.surface.count = last;
	check(draw_writes_nothing(&screen, &layout, 33U, 0U, cells, 80U), "a run past the memory drew");
	screen.surface.pixels = NULL;
	screen.surface.count = 0xffffffffU;
	check(draw_writes_nothing(&screen, &layout, 0U, 0U, cells, 1U), "a surface with no pixels drew");
	screen.surface.pixels = screen.pixels;
	screen.surface.count = last + 1U;
	check(!draw_writes_nothing(&screen, &layout, 33U, 0U, cells, 80U), "a run that fits the memory did not draw");
	screen_free(&screen);

	/* Memory of exactly the size of the last pixel: the sanitizer sees any write past it. */
	exact = malloc((size_t)(last + 1U) * sizeof(uint32_t));
	if (exact == NULL)
		exit(1);
	surface.pixels = exact;
	surface.width = 1920U;
	surface.height = bottom;
	surface.stride = 1933U;
	surface.count = last + 1U;
	surface.rgbx = 0;
	drv_text_draw(&surface, &layout, 33U, 0U, cells, 80U, 0);
	free(exact);
}

/* The painting of rectangles, cut at the screen and the memory. */
static void
check_fill(void)
{
	struct screen screen;
	unsigned x;
	unsigned y;
	unsigned wrong;

	screen_make(&screen, 100U, 50U, 110U, 0);
	drv_text_fill(&screen.surface, 90U, 45U, 100U, 100U, 0x123456U);
	wrong = 0U;
	for (y = 45U; y < 50U; y++) {
		for (x = 90U; x < 100U; x++) {
			if (screen.pixels[y * 110U + x] != 0x123456U)
				wrong++;
		}
	}
	check(wrong == 0U, "a fill did not paint its cut rectangle");
	check(written_inside(&screen, 90U, 45U, 100U, 50U), "a fill wrote outside its cut rectangle");
	screen_free(&screen);

	screen_make(&screen, 100U, 50U, 110U, 0);
	drv_text_fill(&screen.surface, 100U, 0U, 1U, 1U, 0x123456U);
	drv_text_fill(&screen.surface, 0U, 50U, 1U, 1U, 0x123456U);
	drv_text_fill(&screen.surface, 0U, 0U, 0U, 5U, 0x123456U);
	drv_text_fill(&screen.surface, 0U, 0U, 5U, 0U, 0x123456U);
	check(screen_untouched(&screen), "an empty fill wrote");
	drv_text_fill(&screen.surface, 10U, 20U, 0xffffffffU, 0xffffffffU, 0x123456U);
	check(written_inside(&screen, 10U, 20U, 100U, 50U), "a huge fill left the screen");
	screen_free(&screen);

	screen_make(&screen, 100U, 50U, 110U, 0);
	screen.surface.count = 110U * 2U + 5U;
	drv_text_fill(&screen.surface, 0U, 0U, 100U, 50U, 0x123456U);
	check(screen.pixels[110U] == 0x123456U, "a fill did not reach the rows the memory holds");
	check(written_inside(&screen, 0U, 0U, 100U, 2U), "a fill passed the memory's end");
	screen_free(&screen);

	screen_make(&screen, 100U, 50U, 110U, 1);
	drv_text_fill(&screen.surface, 0U, 0U, 1U, 1U, 0x102030U);
	check(screen.pixels[0] == 0x302010U, "a fill for RGBX does not swap red and blue");
	screen.surface.pixels = NULL;
	drv_text_fill(&screen.surface, 1U, 1U, 1U, 1U, 0x102030U);
	screen_free(&screen);
}

/* A random cell: most of them spaces, some of the picture and some outside the font. */
static uint16_t
random_cell(void)
{
	uint32_t choice;
	uint8_t character;
	uint8_t attribute;

	choice = random_next() % 16U;
	attribute = 0x07U;
	if (random_next() % 4U == 0U)
		attribute = (uint8_t)random_next();
	if (choice < 8U)
		character = ' ';
	else if (choice == 8U)
		character = DRV_TEXT_PICTURE;
	else if (choice == 9U)
		character = (uint8_t)random_next();
	else
		character = (uint8_t)(0x21U + random_next() % 94U);
	return (uint16_t)((uint16_t)attribute << 8 | character);
}

/* Draws every cell of the grid. */
static void
draw_all(
	struct screen *screen,
	const struct drv_text_layout *layout,
	const uint16_t *cells)
{
	unsigned row;

	for (row = 0U; row < layout->rows; row++)
		drv_text_draw(&screen->surface, layout, row, 0U, cells + row * layout->columns, layout->columns, 0);
}

/* What a scroll must leave: every row the one below, the picture's cells spaces, the last row blank. */
static void
scrolled(
	uint16_t *expected,
	const uint16_t *cells,
	const struct drv_text_layout *layout,
	uint16_t blank,
	unsigned lines)
{
	unsigned index;
	unsigned count;
	uint16_t cell;

	count = layout->rows * layout->columns;
	for (index = 0U; index < count; index++) {
		cell = blank;
		if (index + lines * layout->columns < count)
			cell = cells[index + lines * layout->columns];
		if ((cell & 0xffU) == 0U)
			cell = (uint16_t)((cell & 0xff00U) | 0x20U);
		expected[index] = cell;
	}
}

/* Many scrolls against drawing every cell again. */
static void
check_scroll_random(
	unsigned width,
	unsigned height,
	int rgbx)
{
	static uint16_t cells[80U * 34U];
	static uint16_t expected[80U * 34U];
	struct drv_text_layout layout;
	struct screen moving;
	struct screen again;
	unsigned count;
	unsigned index;
	unsigned changes;
	unsigned place;
	unsigned round;
	unsigned lines;
	uint16_t blank;

	drv_text_layout_make(&layout, width, height);
	count = layout.rows * layout.columns;
	screen_make(&moving, width, height, width, rgbx);
	screen_make(&again, width, height, width, rgbx);
	for (index = 0U; index < count; index++)
		cells[index] = random_cell();
	draw_all(&moving, &layout, cells);
	for (round = 0U; round < 1000U; round++) {
		/* Some new cells, shown, so that the screen still shows the cells. */
		changes = random_next() % 64U;
		for (index = 0U; index < changes; index++) {
			place = random_next() % count;
			cells[place] = random_cell();
			drv_text_draw(&moving.surface, &layout, place / layout.columns, place % layout.columns, &cells[place], 1U, 0);
		}
		blank = (uint16_t)(0x0700U | ' ');
		if (random_next() % 4U == 0U)
			blank = random_cell();
		/* Mostly one row, sometimes eight, any number or more than the grid. */
		lines = 1U;
		if (random_next() % 4U == 0U)
			lines = 8U;
		else if (random_next() % 8U == 0U)
			lines = random_next() % (layout.rows + 4U);
		scrolled(expected, cells, &layout, blank, lines);
		drv_text_scroll(&moving.surface, &layout, cells, blank, lines);
		if (memcmp(cells, expected, count * sizeof(cells[0])) != 0) {
			check(0, "a scroll left the wrong cells");
			break;
		}
		draw_all(&again, &layout, cells);
		if (memcmp(moving.memory, again.memory, moving.length * sizeof(uint32_t)) != 0) {
			check(0, "a scroll left a different screen from drawing every cell");
			printf("    %ux%u round %u\n", width, height, round);
			break;
		}
	}
	screen_free(&moving);
	screen_free(&again);
}

/* A cell under the loader's picture leaves no picture, and cells move with no surface. */
static void
check_scroll_picture(void)
{
	static uint16_t cells[80U * 34U];
	static uint16_t expected[80U * 34U];
	static uint16_t before[80U * 34U];
	struct drv_text_layout layout;
	struct drv_text_surface nothing;
	struct screen moving;
	struct screen again;
	unsigned count;
	unsigned index;
	unsigned places[3];
	unsigned which;
	unsigned left;
	unsigned top;

	drv_text_layout_make(&layout, 1024U, 768U);
	count = layout.rows * layout.columns;
	screen_make(&moving, 1024U, 768U, 1024U, 0);
	screen_make(&again, 1024U, 768U, 1024U, 0);
	for (index = 0U; index < count; index++)
		cells[index] = (uint16_t)(0x0700U | ('a' + index % 26U));
	places[0] = 0U;
	places[1] = 5U * layout.columns + 10U;
	places[2] = count - 3U;
	for (which = 0U; which < 3U; which++)
		cells[places[which]] = DRV_TEXT_PICTURE;
	draw_all(&moving, &layout, cells);

	/* The picture's pixels over those cells. */
	for (which = 0U; which < 3U; which++) {
		left = layout.left + (places[which] % layout.columns) * layout.cell_width;
		top = layout.top + (places[which] / layout.columns) * layout.cell_height;
		drv_text_fill(&moving.surface, left, top, layout.cell_width, layout.cell_height, 0x00ff00U);
	}
	scrolled(expected, cells, &layout, 0x0720U, 1U);
	drv_text_scroll(&moving.surface, &layout, cells, 0x0720U, 1U);
	check(memcmp(cells, expected, count * sizeof(cells[0])) == 0, "the cells under the picture after a scroll");
	for (index = 0U; index < count; index++)
		check((cells[index] & 0xffU) != 0U, "a picture's cell stayed");
	draw_all(&again, &layout, cells);
	check(memcmp(moving.memory, again.memory, moving.length * sizeof(uint32_t)) == 0, "the picture stayed after a scroll");

	/* With no surface only the cells move. */
	for (index = 0U; index < count; index++)
		cells[index] = random_cell();
	memcpy(before, cells, sizeof(before));
	scrolled(expected, before, &layout, 0x0720U, 1U);
	drv_text_scroll(NULL, &layout, cells, 0x0720U, 1U);
	check(memcmp(cells, expected, count * sizeof(cells[0])) == 0, "a scroll with no surface");
	nothing = moving.surface;
	nothing.pixels = NULL;
	memcpy(cells, before, sizeof(before));
	drv_text_scroll(&nothing, &layout, cells, 0x0720U, 1U);
	check(memcmp(cells, expected, count * sizeof(cells[0])) == 0, "a scroll with no pixels");
	screen_free(&moving);
	screen_free(&again);
}

/* Writes one screen of the lines as a PPM file. */
static void
write_picture(
	const char *directory,
	unsigned width,
	unsigned height)
{
	static uint16_t cells[80U * 34U];
	struct drv_text_layout layout;
	struct screen screen;
	const struct screen_line *line;
	uint32_t letter;
	uint32_t behind;
	uint32_t pixel;
	char path[1024];
	FILE *file;
	unsigned count;
	unsigned index;
	unsigned column;
	unsigned cursor;
	unsigned x;
	unsigned y;
	unsigned rows;

	drv_text_layout_make(&layout, width, height);
	count = layout.rows * layout.columns;
	screen_make(&screen, width, height, width, 0);
	drv_text_colors(0x07U, 0, &letter, &behind);
	drv_text_fill(&screen.surface, 0U, 0U, width, height, behind);
	for (index = 0U; index < count; index++)
		cells[index] = 0x0720U;
	rows = sizeof(screen_lines) / sizeof(screen_lines[0]);
	cursor = 0U;
	for (index = 0U; index < rows; index++) {
		line = &screen_lines[index];
		for (column = 0U; line->text[column] != '\0'; column++)
			cells[index * layout.columns + column] = (uint16_t)((unsigned)line->attribute << 8 | (uint8_t)line->text[column]);
		cursor = index * layout.columns + column;
	}
	draw_all(&screen, &layout, cells);
	drv_text_draw(&screen.surface, &layout, cursor / layout.columns, cursor % layout.columns, &cells[cursor], 1U, 1);

	snprintf(path, sizeof(path), "%s/screen-%ux%u.ppm", directory, width, height);
	file = fopen(path, "wb");
	if (file == NULL) {
		check(0, "a picture could not be written");
		screen_free(&screen);
		return;
	}
	fprintf(file, "P6\n%u %u\n255\n", width, height);
	for (y = 0U; y < height; y++) {
		for (x = 0U; x < width; x++) {
			pixel = screen.pixels[(size_t)y * width + x];
			fputc((int)(pixel >> 16 & 0xffU), file);
			fputc((int)(pixel >> 8 & 0xffU), file);
			fputc((int)(pixel & 0xffU), file);
		}
	}
	fclose(file);
	printf("wrote %s\n", path);
	screen_free(&screen);
}

/* Runs every check and writes the pictures into the directory named. */
int
main(
	int argc,
	char **argv)
{
	const char *directory;

	directory = ".";
	if (argc > 1)
		directory = argv[1];
	check_grid_table();
	check_grid_sweep();
	check_colors();
	check_glyphs();
	check_rows();
	check_bounds();
	check_fill();
	check_scroll_random(1024U, 768U, 0);
	check_scroll_random(640U, 480U, 1);
	check_scroll_picture();
	write_picture(directory, 1920U, 1080U);
	write_picture(directory, 800U, 600U);
	if (failures != 0U) {
		printf("text-draw: %u failures\n", failures);
		return 1;
	}
	printf("text-draw: PASS\n");
	return 0;
}
