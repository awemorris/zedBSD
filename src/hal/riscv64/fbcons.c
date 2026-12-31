/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The riscv64 early console's drawing.
 *
 * A board hands over the screen it has, the virt board's RAM framebuffer
 * or the one the firmware left on, and the console's grid of text cells is
 * drawn in the middle of it as the loader's text screen looks
 * (drivers/generic/text-draw.h): the Gallant characters, or the VGA 8x16
 * ones where 80 Gallant columns do not fit.  The grid is drawn
 * from the console's copy of the text, never read back from the screen,
 * so a screen the processor reaches uncached costs nothing to read.  A
 * board whose display does not see the processor's caches passes a flush,
 * which is called on each range drawn.
 */

#include <hal/hal.h>
#include <kern/boot.h>
#include "drivers/generic/text-draw.h"
#include "cons.h"
#include "fbcons.h"

/* The bytes of one pixel: the only depth the console draws. */
#define FBCONS_PIXEL_BYTES	4U

/* The smallest screen the console draws on. */
#define FBCONS_LEAST_WIDTH	640U
#define FBCONS_LEAST_HEIGHT	400U

/*
 * The screen the console draws on.  It and the variable below are
 * written once by riscv64_fbcons_attach() on the boot hart before any
 * other hart runs and read only afterwards, under the console's lock;
 * riscv64_fbcons_move() changes the address once, on the boot hart too.
 */
static struct riscv64_fbcons_screen fbcons_screen;

/* Where the grid stands on the screen, and with which characters. */
static struct drv_text_layout fbcons_layout;

/*
 * Nonzero once a screen was attached; until then nothing is drawn and the
 * console only keeps its text.  Set with fbcons_screen, and cleared for
 * good under the console's lock once the kernel's console takes the
 * screen over (riscv64_fbcons_detach()).
 */
static int fbcons_on;

static int check_screen(const struct riscv64_fbcons_screen *screen);
static uint32_t colour_value(uint32_t colour, uint32_t format);
static uint32_t *row_pixels(uint32_t y);
static void flush_span(uint32_t x, uint32_t y, uint32_t width);

/*
 * Attaches the early console to a board's screen and draws what it holds.
 *
 * Returns HAL_OK, or HAL_ERR_INVALID for a description the console cannot
 * draw on: no address, a format it does not know, a screen smaller than
 * 640x400 or rows shorter than the width.  A refused screen leaves the
 * console on the firmware's output alone.
 */
int
riscv64_fbcons_attach(
	const struct riscv64_fbcons_screen *screen)
{
	int error;
	int fits;

	/* Refuses a screen the console cannot draw on. */
	error = check_screen(screen);
	if (error != HAL_OK)
		return error;

	/* Lays the grid on the screen. */
	fits = drv_text_layout_make(&fbcons_layout, screen->width, screen->height);
	if (!fits)
		return HAL_ERR_INVALID;

	/*
	 * Keeps the screen and lets every later drawing reach it, then paints it
	 * with the text printed before it was attached.
	 */
	fbcons_screen = *screen;
	fbcons_on = 1;
	riscv64_cons_redraw();

	/* Succeeded: drawing reaches the screen. */
	return HAL_OK;
}

/*
 * Reports whether a screen is attached.
 */
int
riscv64_fbcons_ready(
	void)
{
	/* Succeeded: whether riscv64_fbcons_attach() succeeded. */
	return fbcons_on;
}

/*
 * Draws the attached screen through a new address from now on: the early
 * console's window of it.  Called on the boot hart, before any other hart
 * runs, once the kernel's tables hold the window.
 */
void
riscv64_fbcons_move(
	uintptr_t address)
{
	/* Nothing to move without a screen. */
	if (!fbcons_on)
		return;

	/* The same pixels at the window's address. */
	fbcons_screen.address = address;
}

/*
 * Forgets the screen for good: nothing is drawn on it again.  The caller
 * holds the console's lock.
 */
void
riscv64_fbcons_detach(
	void)
{
	/* No drawing reaches the screen from now on. */
	fbcons_on = 0;
}

/*
 * Reports where the grid stands on the attached screen, or NULL before a
 * screen was attached.
 */
const struct drv_text_layout *
riscv64_fbcons_layout(
	void)
{
	/* A grid with no row was never laid out. */
	if (fbcons_layout.rows == 0U)
		return NULL;

	/* Succeeded: the layout, which does not change once made. */
	return &fbcons_layout;
}

/*
 * Reports the attached screen's size in pixels; zero before a screen was
 * attached.
 */
void
riscv64_fbcons_size(
	uint32_t *width,
	uint32_t *height)
{
	/* The size the board described. */
	*width = fbcons_screen.width;
	*height = fbcons_screen.height;
}

/*
 * Paints every pixel of the screen with one colour, 0xRRGGBB, and writes it
 * through.
 */
void
riscv64_fbcons_clear(
	uint32_t color)
{
	uint32_t *pixels;
	uint32_t value;
	uint32_t y;
	uint32_t x;

	/* Nothing to paint before a screen is attached. */
	if (!fbcons_on)
		return;

	/* Paints each row's visible pixels, then writes the row through. */
	value = colour_value(color, fbcons_screen.format);
	for (y = 0; y < fbcons_screen.height; y++) {
		pixels = row_pixels(y);
		for (x = 0; x < fbcons_screen.width; x++)
			pixels[x] = value;

		/* A display that does not see the caches gets the row written through. */
		if (fbcons_screen.flush != NULL)
			fbcons_screen.flush((uintptr_t)pixels, (size_t)fbcons_screen.width * FBCONS_PIXEL_BYTES);
	}
}

/*
 * Draws one text cell in the attribute's colours; a cursor swaps them.
 *
 * The caller flushes what it drew.
 */
void
riscv64_fbcons_cell(
	unsigned row,
	unsigned column,
	int character,
	uint8_t attribute,
	int cursor)
{
	uint32_t *pixels;
	uint32_t letter;
	uint32_t behind;
	uint32_t value;
	uint32_t x;
	uint32_t y;
	unsigned line;
	unsigned point;
	uint16_t bits;

	/* Nothing to draw before a screen is attached, or off the grid. */
	if (!fbcons_on)
		return;
	if (row >= fbcons_layout.rows || column >= fbcons_layout.columns)
		return;

	/* The cell's two colours as pixels of the screen, and its corner. */
	drv_text_colors(attribute, cursor, &letter, &behind);
	letter = colour_value(letter, fbcons_screen.format);
	behind = colour_value(behind, fbcons_screen.format);
	x = fbcons_layout.left + (uint32_t)column * fbcons_layout.cell_width;
	y = fbcons_layout.top + (uint32_t)row * fbcons_layout.cell_height;

	/* Each line of pixels, a point of the character as wide and as tall as the scale. */
	for (line = 0; line < fbcons_layout.cell_height; line++) {
		/* Takes the screen row and the character's row, its leftmost point in bit 15. */
		pixels = row_pixels(y + line);
		bits = drv_text_glyph_line(&fbcons_layout, (unsigned)character & 0xffU, line / fbcons_layout.scale);

		/* A set bit is the character's ink, a clear one its ground. */
		for (point = 0; point < fbcons_layout.cell_width; point++) {
			value = behind;
			if ((bits & (0x8000U >> (point / fbcons_layout.scale))) != 0U)
				value = letter;
			pixels[x + point] = value;
		}
	}
}

/*
 * Writes one drawn cell through to the display: each of its pixel rows.
 */
void
riscv64_fbcons_flush_cell(
	unsigned row,
	unsigned column)
{
	uint32_t x;
	uint32_t y;
	unsigned line;

	/* A screen the display sees directly, or none, needs nothing. */
	if (!fbcons_on || fbcons_screen.flush == NULL)
		return;
	if (row >= fbcons_layout.rows || column >= fbcons_layout.columns)
		return;

	/* Each pixel row of the cell is one range of the screen. */
	x = fbcons_layout.left + (uint32_t)column * fbcons_layout.cell_width;
	y = fbcons_layout.top + (uint32_t)row * fbcons_layout.cell_height;
	for (line = 0; line < fbcons_layout.cell_height; line++)
		flush_span(x, y + line, fbcons_layout.cell_width);
}

/*
 * Writes the whole drawn grid through to the display: each of its pixel
 * rows, once.
 */
void
riscv64_fbcons_flush_grid(
	void)
{
	uint32_t line;

	/* A screen the display sees directly, or none, needs nothing. */
	if (!fbcons_on || fbcons_screen.flush == NULL)
		return;

	/* Each pixel row of the grid is one range of the screen. */
	for (line = 0; line < fbcons_layout.rows * fbcons_layout.cell_height; line++)
		flush_span(fbcons_layout.left, fbcons_layout.top + line, fbcons_layout.columns * fbcons_layout.cell_width);
}

/* Reports whether the console can draw on a described screen. */
static int
check_screen(
	const struct riscv64_fbcons_screen *screen)
{
	/* Refuses a missing description or one without memory. */
	if (screen == NULL || screen->address == 0)
		return HAL_ERR_INVALID;

	/* Refuses a pixel layout the console does not spell. */
	if (screen->format != KERN_BOOT_FRAMEBUFFER_RGBX8888 &&
	    screen->format != KERN_BOOT_FRAMEBUFFER_BGRX8888)
		return HAL_ERR_INVALID;

	/* Refuses a screen too small for the console. */
	if (screen->width < FBCONS_LEAST_WIDTH || screen->height < FBCONS_LEAST_HEIGHT)
		return HAL_ERR_INVALID;

	/* Refuses rows shorter than the width or not whole pixels. */
	if ((uint64_t)screen->pitch < (uint64_t)screen->width * FBCONS_PIXEL_BYTES)
		return HAL_ERR_INVALID;
	if ((screen->pitch % FBCONS_PIXEL_BYTES) != 0)
		return HAL_ERR_INVALID;

	/* Succeeded: the console can draw on the screen. */
	return HAL_OK;
}

/*
 * Spells a colour 0xRRGGBB as a pixel of the screen's format, read as a
 * little-endian word: blue first is the colour's own order, red first has
 * red and blue exchanged.
 */
static uint32_t
colour_value(
	uint32_t colour,
	uint32_t format)
{
	uint32_t red;
	uint32_t green;
	uint32_t blue;

	/* A blue-first screen stores the colour as it is. */
	if (format == KERN_BOOT_FRAMEBUFFER_BGRX8888)
		return colour;

	/* A red-first screen holds red in the lowest byte. */
	red = (colour >> 16) & 0xffU;
	green = (colour >> 8) & 0xffU;
	blue = colour & 0xffU;

	/* Succeeded: the red-first pixel. */
	return (blue << 16) | (green << 8) | red;
}

/* Reports the first pixel of a row of the screen. */
static uint32_t *
row_pixels(
	uint32_t y)
{
	uintptr_t address;

	/* Each row starts one pitch after the one above. */
	address = fbcons_screen.address + (uintptr_t)y * fbcons_screen.pitch;

	/* Succeeded: the row's pixels. */
	return (uint32_t *)address;
}

/* Writes a run of pixels of one row through to the display. */
static void
flush_span(
	uint32_t x,
	uint32_t y,
	uint32_t width)
{
	uintptr_t start;

	/* The run starts at its first pixel and is width pixels long. */
	start = (uintptr_t)row_pixels(y) + (uintptr_t)x * FBCONS_PIXEL_BYTES;
	fbcons_screen.flush(start, (size_t)width * FBCONS_PIXEL_BYTES);
}
