/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The characters of a line of the compositor's text in the order they stand
 * from the left (line-order.c).
 */

#ifndef WAYLAND_LINE_ORDER_H
#define WAYLAND_LINE_ORDER_H

#include <stddef.h>
#include <stdint.h>

/* The most characters a line with right-to-left text is drawn with. */
#define KWL_LINE_POINTS		256U

/*
 * Writes the code points that draw a UTF-8 line with right-to-left text to
 * points (KWL_LINE_POINTS long), from the left, and returns how many; 0 for a
 * line without such text, which is drawn as it is written.
 */
unsigned kwl_line_points(const char *text, size_t length, uint32_t *points);

#endif
