/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The palettes a style chooses for the colour layers of a font
 * (font-palette and @font-palette-values): a palette kind or number and the
 * colours changed, held once in a table of the process and named by a small
 * number, which the style, the layout's fonts and the painting carry.
 */

#ifndef KEILAND_BROWSER_TEXT_PALETTE_H
#define KEILAND_BROWSER_TEXT_PALETTE_H

#include "base/base.h"

/* The numbers of the palettes that need no rule. */
#define TEXT_PALETTE_NORMAL	0U
#define TEXT_PALETTE_LIGHT	1U
#define TEXT_PALETTE_DARK	2U

/* The kind of a palette given by its index in the font. */
#define TEXT_PALETTE_INDEX	3U

/* The most palette numbers of the process (the ones past them are drawn as normal). */
#define TEXT_PALETTES_MAX	4096U

/* One colour of a palette changed: its entry and its colour (straight 0xAARRGGBB). */
struct text_palette_color {
	uint32_t entry;
	uint32_t color;
};

/*
 * A palette as a style chooses it: a kind (TEXT_PALETTE_NORMAL, LIGHT or
 * DARK) or the font's index-th (TEXT_PALETTE_INDEX), and the colours changed.
 */
struct text_palette {
	unsigned kind;
	uint32_t index;
	const struct text_palette_color *colors;
	size_t count;
};

/* The number of a palette, the same for equal ones in the whole process; TEXT_PALETTE_NORMAL when there is no room. */
unsigned text_palette_number(const struct text_palette *palette);

/* The palette of a number; valid for the life of the program. */
const struct text_palette *text_palette_get(unsigned number);

#endif
