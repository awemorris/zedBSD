/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The line pictures of the kinds of event (icons.h).  They are drawn with
 * the canvas's lines and rounded frames in a square box, in the stroke of
 * libkeiland's line pictures, whose two people stand for the family.  Every
 * coordinate below is a fraction of the box, so that a picture draws at any
 * size.
 */

#include "icons.h"

/* The stroke of every line, as a fraction of the box, and the thinnest it gets. */
#define ICONS_STROKE		0.085f
#define ICONS_STROKE_MIN	1.2f

/* How many straight pieces a curve is drawn with. */
#define ICONS_CURVE_STEPS	16

/*
 * The brightness (0..255) above which a color is too pale on a light card,
 * and how far such a color moves toward black.
 */
#define ICONS_PALE		140U
#define ICONS_DEEPEN		0.14f

/* How much larger than the others' box the library's two people are drawn, so that they weigh the same. */
#define ICONS_PEOPLE_SCALE	1.13f

/*
 * One picture's place and pen: the box's corner and side, the stroke and
 * the colour.  It lives for one call of cal_kind_icon_draw.
 */
struct icons_pen {
	struct kl_canvas *canvas;
	float x;
	float y;
	float size;
	float thickness;
	kl_color color;
};

static void icons_briefcase(const struct icons_pen *pen);
static void icons_heart(const struct icons_pen *pen);
static void icons_book(const struct icons_pen *pen);
static void icons_line(const struct icons_pen *pen, float x0, float y0, float x1, float y1);
static void icons_curve(const struct icons_pen *pen, const float *points, int mirrored);
static void icons_frame(const struct icons_pen *pen, float left, float top, float width, float height, float radius);

/*
 * Reports the color a kind's picture is drawn in for its calendar's color:
 * the color itself, deeper when it would be too pale on a light card.
 */
kl_color
cal_kind_icon_color(
	kl_color color)
{
	unsigned red;
	unsigned green;
	unsigned blue;
	unsigned brightness;
	kl_color deeper;

	/* How bright the color looks: the green counts the most, the blue the least. */
	red = (color >> 16) & 0xffU;
	green = (color >> 8) & 0xffU;
	blue = color & 0xffU;
	brightness = (red * 54U + green * 183U + blue * 19U) / 256U;

	/* A color dark enough stands out as it is. */
	if (brightness <= ICONS_PALE)
		return color;

	/* A pale one is deepened on the light card; the dark card shows it as it is. */
	deeper = kl_color_mix(color, KL_RGB(0x000000), ICONS_DEEPEN);

	/* Succeeded: the color for the appearance. */
	return kl_theme_choose(deeper, color);
}

/*
 * Draws the picture of the kind of a calendar in a square box of a size at
 * (x, y).
 */
void
cal_kind_icon_draw(
	struct kl_canvas *canvas,
	enum cal_list list,
	float x,
	float y,
	float size,
	kl_color color)
{
	struct icons_pen pen;
	float people;

	/* The pen: the box and a stroke in proportion to it. */
	pen.canvas = canvas;
	pen.x = x;
	pen.y = y;
	pen.size = size;
	pen.color = color;
	pen.thickness = size * ICONS_STROKE;
	if (pen.thickness < ICONS_STROKE_MIN)
		pen.thickness = ICONS_STROKE_MIN;

	/* Each calendar's picture. */
	switch (list) {
	case CAL_WORK:
		icons_briefcase(&pen);
		break;
	case CAL_PERSONAL:
		icons_heart(&pen);
		break;
	case CAL_STUDY:
		icons_book(&pen);
		break;
	case CAL_FAMILY:
		/* The library's two people, a little larger than the box, on its middle. */
		people = size * ICONS_PEOPLE_SCALE;
		kl_icon_draw(canvas, KL_ICON_PEOPLE, x + (size - people) * 0.5f, y + (size - people) * 0.5f, people, color);
		break;
	default:
		break;
	}
}

/* Draws a briefcase: its case, the handle over it, the line of its lid and the latch. */
static void
icons_briefcase(
	const struct icons_pen *pen)
{
	struct kl_rect above;

	/* The case. */
	icons_frame(pen, 0.07f, 0.30f, 0.86f, 0.59f, 0.10f);

	/* The handle: a round frame of which only what stands over the case shows. */
	above.x = (int)pen->x;
	above.y = (int)pen->y;
	above.width = (int)pen->size + 1;
	above.height = (int)(pen->y + 0.30f * pen->size) - above.y;
	kl_canvas_clip_push(pen->canvas, &above);
	icons_frame(pen, 0.34f, 0.14f, 0.32f, 0.30f, 0.09f);
	kl_canvas_clip_pop(pen->canvas);

	/* The lid's line and the latch on it. */
	icons_line(pen, 0.07f, 0.54f, 0.93f, 0.54f);
	icons_line(pen, 0.50f, 0.49f, 0.50f, 0.61f);
}

/* Draws a heart: a lobe and its side down to the point, on each side. */
static void
icons_heart(
	const struct icons_pen *pen)
{
	static const float lobe[] = { 0.50f, 0.27f, 0.42f, 0.09f, 0.09f, 0.09f, 0.09f, 0.39f };
	static const float side[] = { 0.09f, 0.39f, 0.09f, 0.57f, 0.30f, 0.72f, 0.50f, 0.86f };
	int mirrored;

	/* The left half, then its mirror. */
	for (mirrored = 0; mirrored < 2; mirrored++) {
		icons_curve(pen, lobe, mirrored);
		icons_curve(pen, side, mirrored);
	}
}

/* Draws an open book: two pages, curved at the top and the bottom, on one spine. */
static void
icons_book(
	const struct icons_pen *pen)
{
	static const float top[] = { 0.50f, 0.21f, 0.38f, 0.12f, 0.22f, 0.13f, 0.09f, 0.14f };
	static const float bottom[] = { 0.09f, 0.78f, 0.22f, 0.77f, 0.38f, 0.76f, 0.50f, 0.87f };
	int mirrored;

	/* The left page, then its mirror: the top, the outer edge and the bottom. */
	for (mirrored = 0; mirrored < 2; mirrored++) {
		icons_curve(pen, top, mirrored);
		if (mirrored)
			icons_line(pen, 0.91f, 0.14f, 0.91f, 0.78f);
		else
			icons_line(pen, 0.09f, 0.14f, 0.09f, 0.78f);
		icons_curve(pen, bottom, mirrored);
	}

	/* The spine. */
	icons_line(pen, 0.50f, 0.21f, 0.50f, 0.87f);
}

/* Draws a line between two points of the box. */
static void
icons_line(
	const struct icons_pen *pen,
	float x0,
	float y0,
	float x1,
	float y1)
{
	/* The points in the canvas's pixels. */
	kl_canvas_line(pen->canvas, pen->x + x0 * pen->size, pen->y + y0 * pen->size, pen->x + x1 * pen->size, pen->y + y1 * pen->size, pen->thickness, pen->color);
}

/*
 * Draws a cubic curve of the box (four points, x and y each), or its mirror
 * across the box's middle, as straight pieces.
 */
static void
icons_curve(
	const struct icons_pen *pen,
	const float *points,
	int mirrored)
{
	float t;
	float u;
	float x;
	float y;
	float from_x;
	float from_y;
	int step;

	/* The curve's start. */
	from_x = points[0];
	from_y = points[1];
	if (mirrored)
		from_x = 1.0f - from_x;

	/* A piece to each further point along it. */
	for (step = 1; step <= ICONS_CURVE_STEPS; step++) {
		/* The point, by the weights of the four at this step. */
		t = (float)step / (float)ICONS_CURVE_STEPS;
		u = 1.0f - t;
		x = u * u * u * points[0] + 3.0f * u * u * t * points[2] + 3.0f * u * t * t * points[4] + t * t * t * points[6];
		y = u * u * u * points[1] + 3.0f * u * u * t * points[3] + 3.0f * u * t * t * points[5] + t * t * t * points[7];
		if (mirrored)
			x = 1.0f - x;

		/* The piece from the last point. */
		icons_line(pen, from_x, from_y, x, y);
		from_x = x;
		from_y = y;
	}
}

/* Draws a rounded frame of the box, the stroke centred on its edge. */
static void
icons_frame(
	const struct icons_pen *pen,
	float left,
	float top,
	float width,
	float height,
	float radius)
{
	float thickness;

	/* The rectangle in the canvas's pixels. */
	thickness = pen->thickness;
	kl_canvas_round_border(pen->canvas, pen->x + left * pen->size - thickness * 0.5f, pen->y + top * pen->size - thickness * 0.5f, width * pen->size + thickness, height * pen->size + thickness, radius * pen->size + thickness * 0.5f, thickness, pen->color);
}
