/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

#include <stddef.h>
#include <stdint.h>

#include "drivers/generic/text-draw.h"

int
drv_text_layout_make(
	struct drv_text_layout *layout,
	unsigned width,
	unsigned height)
{
	(void)layout;
	(void)width;
	(void)height;
	return 0;
}

void
drv_text_colors(
	uint8_t attribute,
	int cursor,
	uint32_t *letter,
	uint32_t *behind)
{
	(void)attribute;
	(void)cursor;
	*letter = 0U;
	*behind = 0U;
}

uint16_t
drv_text_glyph_line(
	const struct drv_text_layout *layout,
	unsigned character,
	unsigned line)
{
	(void)layout;
	(void)character;
	(void)line;
	return 0U;
}

void
drv_text_fill(
	const struct drv_text_surface *surface,
	unsigned x,
	unsigned y,
	unsigned width,
	unsigned height,
	uint32_t color)
{
	(void)surface;
	(void)x;
	(void)y;
	(void)width;
	(void)height;
	(void)color;
}

void
drv_text_draw(
	const struct drv_text_surface *surface,
	const struct drv_text_layout *layout,
	unsigned row,
	unsigned column,
	const uint16_t *cells,
	unsigned count,
	int cursor)
{
	(void)surface;
	(void)layout;
	(void)row;
	(void)column;
	(void)cells;
	(void)count;
	(void)cursor;
}

void
drv_text_scroll(
	const struct drv_text_surface *surface,
	const struct drv_text_layout *layout,
	uint16_t *cells,
	uint16_t blank)
{
	(void)surface;
	(void)layout;
	(void)cells;
	(void)blank;
}
