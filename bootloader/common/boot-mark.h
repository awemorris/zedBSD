/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The mark at the top left of the loader's text screen, kept as a picture
 * over white (boot-mark.c is made by mk/tools/loader-mark.c).
 */

#ifndef ZBL_BOOT_MARK_H
#define ZBL_BOOT_MARK_H

#include <stdint.h>

/* The mark over white: a square of size pixels, each a place in colors (0x00RRGGBB). */
struct zbl_boot_mark {
	unsigned size;
	const uint32_t *colors;
	const uint8_t *pixels;
};

/* The mark for text of one and of two times its size. */
extern const struct zbl_boot_mark zbl_boot_marks[2];

#endif
