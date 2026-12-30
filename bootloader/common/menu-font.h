/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The fonts of the loader menu: tables of characters drawn at one size
 * each, four bits a pixel, which the canvas scales down to the size it
 * draws at.  The tables are made by mk/tools/loader-font.c.
 */

#ifndef ZBL_MENU_FONT_H
#define ZBL_MENU_FONT_H

#include <stddef.h>
#include <stdint.h>

/* One character of a font table: its box and its place in the bits. */
struct zbl_font_glyph {
	uint16_t character;
	uint16_t advance;	/* in sixteenths of a pixel at the em size */
	uint32_t offset;	/* of its first row in bits */
	uint8_t width;
	uint8_t height;
	int8_t left;		/* from the pen to the box, rightwards */
	int8_t top;		/* from the baseline to the box's top, upwards */
};

/*
 * A face drawn at one size, four bits a pixel, each row starting a byte.
 * The left pixel of a pair is in the high half of its byte.
 */
struct zbl_font {
	uint16_t em;
	int16_t ascent;
	int16_t descent;
	uint16_t count;
	const struct zbl_font_glyph *glyphs;	/* in the order of character */
	const uint8_t *bits;
};

/* The face of the titles, the rows and the text. */
extern const struct zbl_font zbl_font_regular;

/* The face of the key names in the key guide. */
extern const struct zbl_font zbl_font_bold;

/* The face of the settings line and the command line. */
extern const struct zbl_font zbl_font_mono;

const struct zbl_font_glyph *zbl_font_find(const struct zbl_font *font, uint32_t character);
size_t zbl_font_decode(const char *text, size_t length, uint32_t *character);

#endif
