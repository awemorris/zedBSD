/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The keyboard's XKB keymap (ws035-p078, keymap.c).
 */

#ifndef KWL_KEYMAP_H
#define KWL_KEYMAP_H

#include <stdint.h>

#define KWL_KEYMAP_LAYOUT_US		0
#define KWL_KEYMAP_LAYOUT_US_INTL	1
#define KWL_KEYMAP_LAYOUT_FR		2
#define KWL_KEYMAP_LAYOUT_ES		3
#define KWL_KEYMAP_LAYOUT_DE		4
#define KWL_KEYMAP_LAYOUT_JIS		5
#define KWL_KEYMAP_LAYOUT_COUNT		6

int kwl_keymap_open(void);
int kwl_keymap_set_layout(int layout);
int kwl_keymap_has_altgr(void);
int kwl_keymap_descriptor(uint32_t *size);
const char *kwl_keymap_text(void);

#endif
