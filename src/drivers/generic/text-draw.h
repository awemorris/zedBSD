/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Drawing a grid of text cells on a framebuffer as the loader's text screen
 * looks: the Gallant characters in the middle of a white screen, or the VGA
 * 8x16 characters when 80 columns of the Gallant font do not fit.  A cell is
 * a character in its low byte and a VGA attribute in its high byte.  The
 * functions keep no state, take no lock, allocate nothing and call nothing
 * outside the file and the two font tables, so the early console of the HAL,
 * the kernel's console and a host test all link them.  Calls for one surface
 * are ordered by the caller, and the caller issues the memory barrier.
 */

#ifndef KERN_DRIVERS_GENERIC_TEXT_DRAW_H
#define KERN_DRIVERS_GENERIC_TEXT_DRAW_H

#include <stdint.h>

/* The most columns and rows of the grid. */
#define DRV_TEXT_COLUMNS	80U
#define DRV_TEXT_ROWS		34U

/* A cell under the loader's picture: drawn as a blank, and a space once the text moves. */
#define DRV_TEXT_PICTURE	0U

/* Where the grid stands on a screen: its characters, its scale, its columns and rows and its corner. */
struct drv_text_layout {
	int gallant;		/* 1 for the 12x22 characters, 0 for the 8x16 ones */
	unsigned scale;		/* 1 or 2 */
	unsigned columns;
	unsigned rows;
	unsigned cell_width;	/* pixels, the scale included */
	unsigned cell_height;
	unsigned left;		/* the pixel of cell 0,0 */
	unsigned top;
};

/* The memory of a screen that cells are drawn into. */
struct drv_text_surface {
	volatile uint32_t *pixels;
	unsigned width;
	unsigned height;
	unsigned stride;	/* pixels */
	uint64_t count;		/* pixels the memory holds */
	int rgbx;		/* 1 for RGBX8888, 0 for BGRX8888 */
};

/*
 * Lays the grid on a screen of width by height pixels.  Returns 1, or 0 with
 * an all zero layout when not one cell fits.
 */
int drv_text_layout_make(struct drv_text_layout *layout, unsigned width, unsigned height);

/* Gives the colours, 0xRRGGBB, of a cell's characters and of the ground behind them; a cursor swaps them. */
void drv_text_colors(uint8_t attribute, int cursor, uint32_t *letter, uint32_t *behind);

/*
 * Gives one row of pixels of a character, the leftmost pixel in bit 15.  The
 * line counts the font's rows, before the scale.  Character 0 is blank, one
 * outside 0x20 to 0x7e is a question mark, and a line past the character is
 * blank.
 */
uint16_t drv_text_glyph_line(const struct drv_text_layout *layout, unsigned character, unsigned line);

/* Paints a rectangle of the colour 0xRRGGBB, cut at the screen and at the memory's end. */
void drv_text_fill(const struct drv_text_surface *surface, unsigned x, unsigned y, unsigned width, unsigned height, uint32_t color);

/*
 * Draws count cells of a row starting at column; cells points at the first of
 * them.  Each line of pixels is written across all the cells before the next
 * one.  Nothing is drawn when any part lies outside the grid, the screen or
 * the memory.  A cursor swaps the colours of every cell drawn.
 */
void drv_text_draw(const struct drv_text_surface *surface, const struct drv_text_layout *layout, unsigned row, unsigned column, const uint16_t *cells, unsigned count, int cursor);

/*
 * Moves the grid of rows x columns cells (a row is layout->columns cells) up
 * by lines rows and fills the rows left at the bottom with blank, drawing
 * only the runs of cells that changed: the screen must show the cells as they
 * are, with no cursor drawn.  A cell of character 0 becomes a space.  With a
 * surface of NULL only the cells move.
 */
void drv_text_scroll(const struct drv_text_surface *surface, const struct drv_text_layout *layout, uint16_t *cells, uint16_t blank, unsigned lines);

#endif
