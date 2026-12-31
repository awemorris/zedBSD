/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The arithmetic of a transformed group's map (paint/mapping.h says what a map
 * is).  Points at or behind the viewer (w under LAYOUT_MAP_NEAR) are not
 * drawn: a rectangle is cut at the line where w reaches it when the line runs
 * along a side of the rectangle (a turn about one axis), and left out whole
 * when it does not.
 */

#include "paint/mapping.h"

#include <math.h>

/* How much of w one factor may change over the rectangle and still be left out of the line that cuts it. */
#define MAP_LEVEL	1e-4f

static float map_weight(const float *map, float x, float y);

/*
 * Fills a group's map in pixels: a to d as they are, and the layout units of
 * e to h turned.
 */
void
paint_map_pixels(
	const struct paint_item *group,
	float *map)
{
	map[0] = group->map[0];
	map[1] = group->map[1];
	map[2] = group->map[2];
	map[3] = group->map[3];
	map[4] = group->map[4] / (float)LAYOUT_UNIT;
	map[5] = group->map[5] / (float)LAYOUT_UNIT;
	map[6] = group->map[6] * (float)LAYOUT_UNIT;
	map[7] = group->map[7] * (float)LAYOUT_UNIT;
}

/*
 * Tells whether a map has a perspective: a move about the eye (e, f) or a
 * division (g, h).
 */
int
paint_map_divides(
	const float *map)
{
	if (map[4] != 0.0f || map[5] != 0.0f || map[6] != 0.0f || map[7] != 0.0f)
		return 1;

	/* Succeeded: a map of the plane alone. */
	return 0;
}

/*
 * Cuts a rectangle to what is before the viewer.  Reports 0 when nothing of it
 * is drawn.
 */
int
paint_map_cut(
	const float *map,
	float *rect)
{
	float g;
	float h;
	float least;
	float weight;
	float line;
	int corner;

	g = map[6];
	h = map[7];

	/* A map with no division keeps the whole rectangle. */
	if (g == 0.0f && h == 0.0f)
		return 1;

	/* The corner nearest the viewer. */
	least = 0.0f;
	for (corner = 0; corner < 4; corner++) {
		weight = map_weight(map, rect[(corner & 1) != 0 ? 2 : 0], rect[(corner & 2) != 0 ? 3 : 1]);
		if (corner == 0 || weight < least)
			least = weight;
	}

	/* A rectangle wholly before the viewer is kept. */
	if (least >= LAYOUT_MAP_NEAR)
		return 1;

	/* The line where w is the nearest depth drawn runs along a side when one factor hardly changes w over the rectangle. */
	if (fabsf(h) * (rect[3] - rect[1]) < MAP_LEVEL && g != 0.0f) {
		line = (LAYOUT_MAP_NEAR - 1.0f) / g;
		if (g > 0.0f && line > rect[0])
			rect[0] = line;
		else if (g < 0.0f && line < rect[2])
			rect[2] = line;
	} else if (fabsf(g) * (rect[2] - rect[0]) < MAP_LEVEL && h != 0.0f) {
		line = (LAYOUT_MAP_NEAR - 1.0f) / h;
		if (h > 0.0f && line > rect[1])
			rect[1] = line;
		else if (h < 0.0f && line < rect[3])
			rect[3] = line;
	} else {
		/* A slanting line: the whole box is left out. */
		return 0;
	}

	/* Nothing left is nothing drawn. */
	if (!(rect[2] > rect[0]) || !(rect[3] > rect[1]))
		return 0;

	/* Succeeded: what is left is before the viewer. */
	return 1;
}

/*
 * Gives the bounds of where a rectangle, already cut, goes: its corners, each
 * divided by its w.
 */
void
paint_map_bounds(
	const float *map,
	const float *rect,
	float *bounds)
{
	float x;
	float y;
	float weight;
	float mapped_x;
	float mapped_y;
	int corner;

	/* Each corner; a w under the nearest depth drawn (by the cut's rounding) is held at it. */
	for (corner = 0; corner < 4; corner++) {
		x = rect[(corner & 1) != 0 ? 2 : 0];
		y = rect[(corner & 2) != 0 ? 3 : 1];
		weight = map_weight(map, x, y);
		if (weight < LAYOUT_MAP_NEAR)
			weight = LAYOUT_MAP_NEAR;
		mapped_x = (map[0] * x + map[2] * y + map[4]) / weight;
		mapped_y = (map[1] * x + map[3] * y + map[5]) / weight;
		if (corner == 0 || mapped_x < bounds[0])
			bounds[0] = mapped_x;
		if (corner == 0 || mapped_y < bounds[1])
			bounds[1] = mapped_y;
		if (corner == 0 || mapped_x > bounds[2])
			bounds[2] = mapped_x;
		if (corner == 0 || mapped_y > bounds[3])
			bounds[3] = mapped_y;
	}
}

/*
 * Fills the nine numbers of the inverse of a map, rows first.  A point before
 * the viewer has a positive i6 x' + i7 y' + i8.  Reports 0 when there is none
 * (the map flattens the rectangle).
 */
int
paint_map_inverse(
	const float *map,
	float *inverse)
{
	double a;
	double b;
	double c;
	double d;
	double e;
	double f;
	double g;
	double h;
	double determinant;

	a = (double)map[0];
	b = (double)map[1];
	c = (double)map[2];
	d = (double)map[3];
	e = (double)map[4];
	f = (double)map[5];
	g = (double)map[6];
	h = (double)map[7];

	/* The determinant of [a c e; b d f; g h 1]. */
	determinant = a * (d - f * h) - c * (b - f * g) + e * (b * h - d * g);
	if (!(fabs(determinant) >= 1e-6))
		return 0;

	/* Its cofactors, transposed, over the determinant. */
	inverse[0] = (float)((d - f * h) / determinant);
	inverse[1] = (float)((e * h - c) / determinant);
	inverse[2] = (float)((c * f - e * d) / determinant);
	inverse[3] = (float)((f * g - b) / determinant);
	inverse[4] = (float)((a - e * g) / determinant);
	inverse[5] = (float)((e * b - a * f) / determinant);
	inverse[6] = (float)((b * h - d * g) / determinant);
	inverse[7] = (float)((c * g - a * h) / determinant);
	inverse[8] = (float)((a * d - c * b) / determinant);

	/* Succeeded: the inverse is filled. */
	return 1;
}

/* Tells the w of a point measured from the map's point. */
static float
map_weight(
	const float *map,
	float x,
	float y)
{
	return 1.0f + map[6] * x + map[7] * y;
}
