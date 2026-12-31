/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The 12x22 font of the loader's text screen.  The table's characters and
 * their license are in gallant-font.c.
 */

#ifndef ZBL_GALLANT_FONT_H
#define ZBL_GALLANT_FONT_H

#include <stdint.h>

/* The size of one character, the first character and how many there are. */
#define ZBL_GALLANT_WIDTH	12U
#define ZBL_GALLANT_HEIGHT	22U
#define ZBL_GALLANT_FIRST	0x20U
#define ZBL_GALLANT_COUNT	95U

/* The characters 0x20 to 0x7e, 22 rows of two bytes each; the leftmost pixel is bit 7 of the first byte. */
extern const uint8_t zbl_gallant_font[ZBL_GALLANT_COUNT][44];

#endif
