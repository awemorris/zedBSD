/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * StratoHAL
 * The colour slots of a pixel value
 *  - Included by drawimage.h and glyph.c
 */

/*-
 * SPDX-License-Identifier: Zlib
 *
 * Copyright (C) 1996-2026 Awe Morris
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
 *    claim that you wrote the original software. If you use this software
 *    in a product, an acknowledgment in the product documentation would be
 *    appreciated but is not required.
 * 2. Altered source versions must be plainly marked as such, and must not be
 *    misrepresented as being the original software.
 * 3. This notice may not be removed or altered from any source distribution.
 */

/*
 * A pixel value holds alpha in bits 24-31 and three colour slots below it.
 * Which slot holds red depends on the pixel order of the backend, but every
 * slot is blended alike, so the drawing code names them by their position and
 * stays free of branches on the order.  Alpha is read with hal_get_pixel_a().
 */

#ifndef STRATO_PIXELSLOT_H
#define STRATO_PIXELSLOT_H

#include <strato/strato.h>

/* Get the slot in bits 16-23. */
static INLINE uint32_t
pixel_slot_top(
	hal_pixel_t pixel)
{
	return (pixel >> 16) & 0xff;
}

/* Get the slot in bits 8-15. */
static INLINE uint32_t
pixel_slot_middle(
	hal_pixel_t pixel)
{
	return (pixel >> 8) & 0xff;
}

/* Get the slot in bits 0-7. */
static INLINE uint32_t
pixel_slot_bottom(
	hal_pixel_t pixel)
{
	return pixel & 0xff;
}

/* Put a pixel value together from its alpha and three slot values. */
static INLINE hal_pixel_t
pixel_from_slots(
	uint32_t alpha,
	uint32_t top,
	uint32_t middle,
	uint32_t bottom)
{
	return (alpha << 24) | (top << 16) | (middle << 8) | bottom;
}

#endif
