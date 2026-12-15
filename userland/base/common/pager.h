/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Declares shared userland pager support.
 */

#ifndef KERN_USERLAND_PAGER_H
#define KERN_USERLAND_PAGER_H

#include <stddef.h>

/* The attributes a line's overstrike marks a character with. */
#define PAGER_ATTRIBUTE_BOLD 0x1U
#define PAGER_ATTRIBUTE_UNDERLINE 0x2U

enum pager_style { PAGER_MORE, PAGER_LESS };
int pager_main(enum pager_style, int, char **);
void pager_measure_character(const unsigned char *bytes, size_t length, size_t at, size_t *used, unsigned *width);
unsigned pager_fold_overstrike(const unsigned char *bytes, size_t length, size_t *at, size_t *used, unsigned *width);
int pager_set_attributes(unsigned *drawn, unsigned wanted);
size_t pager_strip_overstrike(unsigned char *bytes, size_t length);
#endif
