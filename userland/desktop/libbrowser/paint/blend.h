/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The blending of Compositing and Blending Level 1, shared by the page's
 * painting (mix-blend-mode, software.c) and the canvas's
 * globalCompositeOperation (canvas/canvas-mode.c).
 */

#ifndef KEILAND_BROWSER_PAINT_BLEND_H
#define KEILAND_BROWSER_PAINT_BLEND_H

/* The blend of a group with what is under it (paint_item.blend): 0 is normal, and the others are a style's mix_blend_mode numbers. */
#define PAINT_BLEND_PLUS_LIGHTER	1
#define PAINT_BLEND_MULTIPLY		2
#define PAINT_BLEND_SCREEN		3
#define PAINT_BLEND_OVERLAY		4
#define PAINT_BLEND_DARKEN		5
#define PAINT_BLEND_LIGHTEN		6
#define PAINT_BLEND_COLOR_DODGE		7
#define PAINT_BLEND_COLOR_BURN		8
#define PAINT_BLEND_HARD_LIGHT		9
#define PAINT_BLEND_SOFT_LIGHT		10
#define PAINT_BLEND_DIFFERENCE		11
#define PAINT_BLEND_EXCLUSION		12
#define PAINT_BLEND_HUE			13
#define PAINT_BLEND_SATURATION		14
#define PAINT_BLEND_COLOR		15
#define PAINT_BLEND_LUMINOSITY		16

/*
 * Gives the blend of a source color with a backdrop color (red, green and
 * blue, straight, from 0 to 1) by a mode, PAINT_BLEND_MULTIPLY and up.
 */
void paint_mix_color(int mode, const float *b, const float *s, float *out);

#endif
