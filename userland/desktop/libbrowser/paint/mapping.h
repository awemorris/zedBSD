/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The arithmetic of a transformed group's map (paint.h), which the CPU and the
 * GPU renderers share.  A map is eight numbers a, b, c, d, e, f, g, h, which
 * take a point (x, y) measured from the map's point to (x', y') with
 * w = 1 + g x + h y, x' = (a x + c y + e) / w and y' = (b x + d y + f) / w.
 * e to h are 0 but under a perspective.  The unit is the caller's (pixels in
 * the renderers).  A rectangle is left, top, right and bottom from the point.
 */

#ifndef KEILAND_BROWSER_PAINT_MAPPING_H
#define KEILAND_BROWSER_PAINT_MAPPING_H

#include "paint/paint.h"

/* Fills a group's map in pixels: the layout units of e to h turned. */
void paint_map_pixels(const struct paint_item *group, float *map);
/* Whether a map has a perspective (e to h not all 0): then the rectangle it maps is cut first, and each point divided. */
int paint_map_divides(const float *map);
/* Cuts a rectangle to what is before the viewer; 0 when nothing is. */
int paint_map_cut(const float *map, float *rect);
/* The bounds of where a rectangle goes, already cut. */
void paint_map_bounds(const float *map, const float *rect, float *bounds);
/* Fills the nine numbers of the inverse (rows: x = (i0 x' + i1 y' + i2) / (i6 x' + i7 y' + i8)); 0 when there is none. */
int paint_map_inverse(const float *map, float *inverse);

#endif
