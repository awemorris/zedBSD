/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * StratoHAL
 * Font outline stroking
 */

/*-
 * SPDX-License-Identifier: Zlib
 *
 * Copyright (C) 2026 Awe Morris
 *
 * This software is provided 'as-is', without any express or implied
 * warranty. In no event will the authors be held liable for any damages
 * arising from the use of this software.
 *
 * Permission is granted to anyone to use this software for any purpose,
 * including commercial applications, and to alter it and redistribute it
 * freely, subject to the following restrictions:
 *
 * 1. The origin of this software must not be misrepresented; you must not
 *      claim that you wrote the original software. If you use this software
 *      in a product, an acknowledgment in the product documentation would be
 *      appreciated but is not required.
 * 2. Altered source versions must be plainly marked as such, and must not
 *      misrepresented as being the original software.
 * 3. This notice may not be removed or altered from any source distribution.
 */

#ifndef STRATOHAL_FONTSTROKE_H
#define STRATOHAL_FONTSTROKE_H

#include <truetype/truetype.h>

#include <stddef.h>

/* Maximum width or height of a stroked glyph bitmap, in pixels. */
#define STRATO_FONT_STROKE_MAX_DIM	4096U

/*
 * Renders a glyph's outline stroke merged with its filled body.
 *
 * When bitmap is NULL, only box is computed and checked against the size limit.
 * Returns zero, or an errno value.
 */
int
strato_font_stroke(
	struct truetype_face *face,
	unsigned glyph,
	int pixels,
	float radius,
	struct truetype_glyph *box,
	unsigned char *bitmap,
	size_t stride,
	size_t size);

/*
 * Renders a stroke from an explicit outline scaled by scale into pixels.
 *
 * When body_box and body_bitmap are non-NULL, the body coverage is merged
 * using the maximum of stroke and body coverage.  When bitmap is NULL, only
 * box is computed.  Returns zero, or an errno value.
 */
int
strato_font_stroke_outline(
	const struct truetype_glyph_outline *outline,
	float scale,
	float radius,
	const struct truetype_glyph *body_box,
	const unsigned char *body_bitmap,
	size_t body_stride,
	struct truetype_glyph *box,
	unsigned char *bitmap,
	size_t stride,
	size_t size);

#endif
