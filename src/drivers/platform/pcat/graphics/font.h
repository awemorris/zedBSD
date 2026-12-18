/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * PC/AT VGA 8x16 ASCII font preservation.
 */

#ifndef KERN_DRIVERS_GRAPHICS_PCAT_FONT_H
#define KERN_DRIVERS_GRAPHICS_PCAT_FONT_H

#include <stdint.h>

void drv_pcat_font_init(void);
void drv_pcat_font_restore_ascii(void);
int drv_pcat_font_get_glyph(uint32_t, uint8_t[32], unsigned *, unsigned *);

/*
 * Reports 1 when the font is the built-in VGA 8x16 font (drv_pcat_vgafont16),
 * the one the hardware layer's early console draws with; 0 when the BIOS font
 * was handed over.
 */
int drv_pcat_font_builtin(void);

#endif
