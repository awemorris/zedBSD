/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The loader's text screen: a grid of characters of the Gallant font in the
 * middle of the screen, white with dark characters, with the mark beside the
 * banner.  The screen is drawn one row at a time into a picture of exactly
 * the row's size, so no picture of the whole screen is kept.
 */

#ifndef ZBL_TEXT_SCREEN_H
#define ZBL_TEXT_SCREEN_H

#include <stddef.h>
#include <stdint.h>

#include "canvas.h"

/* The most columns and rows of the text screen. */
#define ZBL_TEXT_COLUMNS	80U
#define ZBL_TEXT_ROWS		34U

/* A row that has no part of the mark, and a row without a cursor. */
#define ZBL_TEXT_NO_MARK	(-100)
#define ZBL_TEXT_NO_CURSOR	(-1)

/* Where the grid of characters stands on a screen: its scale, its columns and rows, and its corner in pixels. */
struct zbl_text_layout {
	unsigned scale;
	unsigned columns;
	unsigned rows;
	int left;
	int top;
};

void zbl_text_layout_make(struct zbl_text_layout *layout, uint32_t width, uint32_t height);

/* Draws one row into a picture of exactly its size; mark_row is its number counted from the banner's first row. */
void zbl_text_row_draw(struct zbl_canvas *canvas, const struct zbl_text_layout *layout, const char *text, size_t length, int cursor, int mark_row);

#endif
