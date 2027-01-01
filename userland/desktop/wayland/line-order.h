/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The characters of a line of the compositor's text in the order they stand
 * from the left, and where a caret and a selection fall among them
 * (line-order.c).
 */

#ifndef WAYLAND_LINE_ORDER_H
#define WAYLAND_LINE_ORDER_H

#include <stddef.h>
#include <stdint.h>

/* The most characters a line with right-to-left text is drawn with. */
#define KWL_LINE_POINTS		256U

/* One character of a line in the order it is drawn: its code point, the bytes it was written as, its run's level, and how wide it is (the caller's). */
struct kwl_line_point {
	uint32_t code;
	size_t start;
	size_t end;
	int level;
	int32_t advance;
};

/* A part of a line, in pixels from its left end. */
struct kwl_line_span {
	int32_t left;
	int32_t right;
};

/* The most parts a selection is drawn in. */
#define KWL_LINE_SPANS		16U

/*
 * Writes the code points that draw a UTF-8 line with right-to-left text to
 * points (KWL_LINE_POINTS long), from the left, and returns how many; 0 for a
 * line without such text, which is drawn as it is written.
 */
unsigned kwl_line_points(const char *text, size_t length, uint32_t *points);

/*
 * Writes the characters that draw such a line to points (KWL_LINE_POINTS
 * long), from the left, each with no width yet, and its direction to *base
 * (0 left-to-right, 1 right-to-left); returns how many, 0 for a line drawn as
 * it is written.
 */
unsigned kwl_line_read(const char *text, size_t length, struct kwl_line_point *points, int *base);

/* Reports where a caret at a byte offset of the line stands, in pixels from its left end, by the widths the points carry. */
int32_t kwl_line_caret(const struct kwl_line_point *points, unsigned count, int base, size_t offset);

/* Writes to spans (KWL_LINE_SPANS long) the parts that show the bytes from one offset to another, from the left; returns their count. */
unsigned kwl_line_spans(const struct kwl_line_point *points, unsigned count, size_t from, size_t to, struct kwl_line_span *spans);

#endif
