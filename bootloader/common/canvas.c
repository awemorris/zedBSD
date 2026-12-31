/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Drawing into a picture in memory for the loader menu.
 *
 * Everything is integer arithmetic, and nothing here calls the firmware or a
 * C library or divides 64-bit numbers, so the file builds into every loader.
 * A scaled glyph point is the average of the coverage of the table's points
 * it covers, weighted by area; the corners of rounded boxes and the marks
 * are sampled 4x4 times a point.
 */

#include "canvas.h"

/* The smallest size text is drawn at. */
#define ZBL_TEXT_SMALLEST	8

/* The character drawn for one the face does not hold. */
#define ZBL_TEXT_UNKNOWN	'?'

/* The most a line of text moves the pen, in sixteenths at the em, so that positions stay in range. */
#define ZBL_TEXT_FARTHEST	(1U << 26)

/* The largest radius and mark, so that the squared distances stay in 32 bits. */
#define ZBL_SHAPE_REACH		4095

/* How many samples cross a point, each way, on a curved or slanted edge. */
#define ZBL_SAMPLES		4

/* The side of the square the marks' outlines are given in. */
#define ZBL_MARK_GRID		64

/* The most corners one mark's outline has. */
#define ZBL_MARK_CORNERS	7

/* One corner of a mark's outline, in a square of ZBL_MARK_GRID. */
struct zbl_mark_corner {
	int x;
	int y;
};

/* The outline of the check mark. */
static const struct zbl_mark_corner check_outline[6] = {
	{ 6, 34 }, { 14, 26 }, { 25, 37 }, { 50, 12 }, { 58, 20 }, { 25, 53 }
};

/* The outline of the right-pointing triangle; the left one is its mirror. */
static const struct zbl_mark_corner right_outline[3] = {
	{ 18, 10 }, { 52, 32 }, { 18, 54 }
};

/* The outline of the upward arrow; the downward one is its mirror. */
static const struct zbl_mark_corner up_outline[7] = {
	{ 32, 6 }, { 54, 30 }, { 38, 30 }, { 38, 58 }, { 26, 58 }, { 26, 30 }, { 10, 30 }
};

static int canvas_span(int start, int length, int low, int high, int *from, int *to);
static void canvas_blend(uint32_t *point, uint32_t color, unsigned coverage);
static unsigned canvas_inside(int64_t column, int64_t row, int width, int height, int radius);
static int canvas_radius(int width, int height, int radius);
static void canvas_mark(struct zbl_canvas *canvas, int left, int top, int size, const struct zbl_mark_corner *corners, unsigned count, uint32_t color);
static int canvas_mark_holds(const struct zbl_mark_corner *corners, unsigned count, int size, int x, int y);
static int text_pixels(const struct zbl_font *font, int pixels);
static const struct zbl_font_glyph *text_glyph(const struct zbl_font *font, const char *text, size_t length, size_t *taken);
static unsigned text_advance(unsigned sum, const struct zbl_font_glyph *glyph);
static int text_pen(const struct zbl_font *font, int pixels, unsigned sum);
static int text_extent(const struct zbl_font *font, int pixels, unsigned sum);
static int text_floor_divide(int number, int divisor);
static void text_glyph_draw(struct zbl_canvas *canvas, const struct zbl_font *font, const struct zbl_font_glyph *glyph, int pixels, int64_t origin_x, int64_t origin_y, uint32_t color);
static unsigned text_sample(const struct zbl_font *font, const struct zbl_font_glyph *glyph, int left, int right, int top, int bottom);

/*
 * Sets up a picture over memory the caller owns, clipped to the whole of it.
 */
void
zbl_canvas_init(
	struct zbl_canvas *canvas,
	uint32_t *pixels,
	uint32_t width,
	uint32_t height,
	uint32_t stride)
{
	/* The picture, and the whole of it as the clip. */
	canvas->pixels = pixels;
	canvas->width = width;
	canvas->height = height;
	canvas->stride = stride;
	canvas->clip_left = 0;
	canvas->clip_top = 0;
	canvas->clip_right = (int)width;
	canvas->clip_bottom = (int)height;
}

/*
 * Limits drawing to [left, right) x [top, bottom) of the picture, in place
 * of the clip before.
 */
void
zbl_canvas_clip(
	struct zbl_canvas *canvas,
	int left,
	int top,
	int right,
	int bottom)
{
	/* Cuts the box to the picture. */
	if (left < 0)
		left = 0;
	if (top < 0)
		top = 0;
	if (right > (int)canvas->width)
		right = (int)canvas->width;
	if (bottom > (int)canvas->height)
		bottom = (int)canvas->height;

	/* A box turned inside out holds nothing. */
	if (right < left)
		right = left;
	if (bottom < top)
		bottom = top;

	/* The clip the later calls draw within. */
	canvas->clip_left = left;
	canvas->clip_top = top;
	canvas->clip_right = right;
	canvas->clip_bottom = bottom;
}

/*
 * Fills a rectangle.
 */
void
zbl_canvas_fill(
	struct zbl_canvas *canvas,
	int left,
	int top,
	int width,
	int height,
	uint32_t color)
{
	uint32_t *line;
	int from_x;
	int to_x;
	int from_y;
	int to_y;
	int x;
	int y;
	int shown_x;
	int shown_y;

	/* Cuts the rectangle to the clip, leaving when nothing of it is inside. */
	shown_x = canvas_span(left, width, canvas->clip_left, canvas->clip_right, &from_x, &to_x);
	shown_y = canvas_span(top, height, canvas->clip_top, canvas->clip_bottom, &from_y, &to_y);
	if (!shown_x || !shown_y)
		return;

	/* Writes each row. */
	for (y = from_y; y < to_y; y++) {
		line = canvas->pixels + (size_t)y * canvas->stride;
		for (x = from_x; x < to_x; x++)
			line[x] = color;
	}
}

/*
 * Fills a rectangle with rounded corners; a radius of half the side gives a
 * circle.
 */
void
zbl_canvas_round(
	struct zbl_canvas *canvas,
	int left,
	int top,
	int width,
	int height,
	int radius,
	uint32_t color)
{
	uint32_t *line;
	unsigned inside;
	int from_x;
	int to_x;
	int from_y;
	int to_y;
	int x;
	int y;
	int shown_x;
	int shown_y;

	/* Cuts the box to the clip, leaving when nothing of it is inside. */
	shown_x = canvas_span(left, width, canvas->clip_left, canvas->clip_right, &from_x, &to_x);
	shown_y = canvas_span(top, height, canvas->clip_top, canvas->clip_bottom, &from_y, &to_y);
	if (!shown_x || !shown_y)
		return;
	radius = canvas_radius(width, height, radius);

	/* Blends each point by how much of it the shape covers. */
	for (y = from_y; y < to_y; y++) {
		line = canvas->pixels + (size_t)y * canvas->stride;
		for (x = from_x; x < to_x; x++) {
			inside = canvas_inside((int64_t)x - left, (int64_t)y - top, width, height, radius);
			canvas_blend(&line[x], color, (inside * 255U + 8U) / 16U);
		}
	}
}

/*
 * Draws the border, line points thick, of a rectangle with rounded corners.
 */
void
zbl_canvas_frame(
	struct zbl_canvas *canvas,
	int left,
	int top,
	int width,
	int height,
	int radius,
	int line,
	uint32_t color)
{
	uint32_t *pixels;
	unsigned outer;
	unsigned inner;
	int inner_width;
	int inner_height;
	int inner_radius;
	int from_x;
	int to_x;
	int from_y;
	int to_y;
	int x;
	int y;
	int shown_x;
	int shown_y;

	/* A line of no thickness draws nothing. */
	if (line <= 0)
		return;

	/* Cuts the box to the clip, leaving when nothing of it is inside. */
	shown_x = canvas_span(left, width, canvas->clip_left, canvas->clip_right, &from_x, &to_x);
	shown_y = canvas_span(top, height, canvas->clip_top, canvas->clip_bottom, &from_y, &to_y);
	if (!shown_x || !shown_y)
		return;
	radius = canvas_radius(width, height, radius);

	/* The hole inside the line, which is empty when the line reaches the middle. */
	inner_width = 0;
	inner_height = 0;
	if (line < width - line && line < height - line) {
		inner_width = width - 2 * line;
		inner_height = height - 2 * line;
	}
	inner_radius = radius - line;
	if (inner_radius < 0)
		inner_radius = 0;

	/* Blends each point by how much of it the line covers: the shape less the hole. */
	for (y = from_y; y < to_y; y++) {
		pixels = canvas->pixels + (size_t)y * canvas->stride;
		for (x = from_x; x < to_x; x++) {
			outer = canvas_inside((int64_t)x - left, (int64_t)y - top, width, height, radius);
			inner = 0U;
			if (inner_width > 0)
				inner = canvas_inside((int64_t)x - left - line, (int64_t)y - top - line, inner_width, inner_height, inner_radius);
			if (outer > inner)
				canvas_blend(&pixels[x], color, ((outer - inner) * 255U + 8U) / 16U);
		}
	}
}

/*
 * Draws the check mark in the square of side size.
 */
void
zbl_canvas_check(
	struct zbl_canvas *canvas,
	int left,
	int top,
	int size,
	uint32_t color)
{
	/* The mark's outline, scaled into the square. */
	canvas_mark(canvas, left, top, size, check_outline, 6U, color);
}

/*
 * Draws an arrow in the square of side size.
 */
void
zbl_canvas_arrow(
	struct zbl_canvas *canvas,
	int left,
	int top,
	int size,
	enum zbl_canvas_way way,
	uint32_t color)
{
	struct zbl_mark_corner mirrored[ZBL_MARK_CORNERS];
	unsigned index;

	/* The left and downward arrows are the mirrors of the right and upward ones. */
	switch (way) {
	case ZBL_CANVAS_RIGHT:
		canvas_mark(canvas, left, top, size, right_outline, 3U, color);
		break;
	case ZBL_CANVAS_LEFT:
		for (index = 0U; index < 3U; index++) {
			mirrored[index].x = ZBL_MARK_GRID - right_outline[index].x;
			mirrored[index].y = right_outline[index].y;
		}
		canvas_mark(canvas, left, top, size, mirrored, 3U, color);
		break;
	case ZBL_CANVAS_UP:
		canvas_mark(canvas, left, top, size, up_outline, 7U, color);
		break;
	case ZBL_CANVAS_DOWN:
		for (index = 0U; index < 7U; index++) {
			mirrored[index].x = up_outline[index].x;
			mirrored[index].y = ZBL_MARK_GRID - up_outline[index].y;
		}
		canvas_mark(canvas, left, top, size, mirrored, 7U, color);
		break;
	default:
		break;
	}
}

/*
 * Measures a text drawn at pixels, held between 8 and the face's em.
 *
 * Returns the whole pixels from the start of the text to the next character,
 * rounded up.
 */
int
zbl_text_width(
	const struct zbl_font *font,
	int pixels,
	const char *text,
	size_t length)
{
	const struct zbl_font_glyph *glyph;
	size_t offset;
	size_t taken;
	unsigned sum;

	pixels = text_pixels(font, pixels);

	/* Adds up the advances of the characters. */
	sum = 0U;
	for (offset = 0U; offset < length; offset += taken) {
		glyph = text_glyph(font, text + offset, length - offset, &taken);
		sum = text_advance(sum, glyph);
	}

	/* The width of all the characters. */
	return text_extent(font, pixels, sum);
}

/*
 * Draws a text whose pen starts at left on the baseline, at pixels held
 * between 8 and the face's em.
 *
 * Returns where the next character would start, left plus the text's width.
 */
int
zbl_text_draw(
	struct zbl_canvas *canvas,
	const struct zbl_font *font,
	int pixels,
	int left,
	int baseline,
	uint32_t color,
	const char *text,
	size_t length)
{
	const struct zbl_font_glyph *glyph;
	size_t offset;
	size_t taken;
	unsigned sum;
	int64_t origin_x;
	int64_t origin_y;
	int64_t next;

	pixels = text_pixels(font, pixels);

	/* Draws each character where the advances before it leave the pen. */
	sum = 0U;
	for (offset = 0U; offset < length; offset += taken) {
		glyph = text_glyph(font, text + offset, length - offset, &taken);
		if (glyph == NULL)
			continue;

		/* The top left corner of the glyph's box, in sixty-fourths of a pixel. */
		origin_x = (int64_t)left * 64 + text_pen(font, pixels, sum) + text_floor_divide(glyph->left * pixels * 64, font->em);
		origin_y = (int64_t)baseline * 64 - text_floor_divide(glyph->top * pixels * 64, font->em);
		text_glyph_draw(canvas, font, glyph, pixels, origin_x, origin_y, color);
		sum = text_advance(sum, glyph);
	}

	/* Where the text ends, held to what an int holds. */
	next = (int64_t)left + text_extent(font, pixels, sum);
	if (next > 2147483647)
		next = 2147483647;
	return (int)next;
}

/* Cuts [start, start + length) to [low, high); returns whether anything is left. */
static int
canvas_span(
	int start,
	int length,
	int low,
	int high,
	int *from,
	int *to)
{
	int64_t end;

	/* A box of no size holds nothing. */
	if (length <= 0)
		return 0;

	end = (int64_t)start + length;
	*from = start;
	if (*from < low)
		*from = low;
	*to = high;
	if (end < high)
		*to = (int)end;

	/* Nothing is left between the ends. */
	if (*from >= *to)
		return 0;

	/* Succeeded: [from, to) is the part inside. */
	return 1;
}

/* Mixes a colour into a point by a coverage of 0 to 255. */
static void
canvas_blend(
	uint32_t *point,
	uint32_t color,
	unsigned coverage)
{
	uint32_t behind;
	uint32_t mixed;
	uint32_t front;
	uint32_t back;
	unsigned shift;

	/* Nothing covered leaves the point, and all covered takes the colour. */
	if (coverage == 0U)
		return;
	if (coverage >= 255U) {
		*point = color & 0xffffffU;
		return;
	}

	/* Mixes red, green and blue one at a time. */
	behind = *point;
	mixed = 0U;
	for (shift = 0U; shift < 24U; shift += 8U) {
		front = (color >> shift) & 0xffU;
		back = (behind >> shift) & 0xffU;
		mixed |= ((front * coverage + back * (255U - coverage) + 127U) / 255U) << shift;
	}
	*point = mixed;
}

/* How many of the 16 samples of the point (column, row) of a rounded box lie inside it. */
static unsigned
canvas_inside(
	int64_t column,
	int64_t row,
	int width,
	int height,
	int radius)
{
	uint32_t limit;
	uint32_t square;
	unsigned count;
	int corner_x;
	int corner_y;
	int across;
	int down;
	int i;
	int j;

	/* Points outside the box are outside the shape. */
	if (column < 0 || row < 0 || column >= width || row >= height)
		return 0U;

	/* Only the corner squares are curved; the rest of the box is inside. */
	if (column >= radius && column < width - radius)
		return ZBL_SAMPLES * ZBL_SAMPLES;
	if (row >= radius && row < height - radius)
		return ZBL_SAMPLES * ZBL_SAMPLES;

	/* The distance, in eighths of a point, from the point's left and top to the corner's centre. */
	if (column < radius)
		corner_x = (radius - (int)column) * 8;
	else
		corner_x = ((int)(column - (width - radius))) * -8;
	if (row < radius)
		corner_y = (radius - (int)row) * 8;
	else
		corner_y = ((int)(row - (height - radius))) * -8;

	/* Counts the samples, at the eighths 1, 3, 5 and 7 of the point, within the radius. */
	limit = (uint32_t)(radius * 8) * (uint32_t)(radius * 8);
	count = 0U;
	for (j = 0; j < ZBL_SAMPLES; j++) {
		down = corner_y - (2 * j + 1);
		for (i = 0; i < ZBL_SAMPLES; i++) {
			across = corner_x - (2 * i + 1);
			square = (uint32_t)(across * across) + (uint32_t)(down * down);
			if (square <= limit)
				count++;
		}
	}

	return count;
}

/* Holds a radius to what the box can take. */
static int
canvas_radius(
	int width,
	int height,
	int radius)
{
	/* A radius reaches at most half of each side, and no farther than the arithmetic takes. */
	if (radius > width / 2)
		radius = width / 2;
	if (radius > height / 2)
		radius = height / 2;
	if (radius > ZBL_SHAPE_REACH)
		radius = ZBL_SHAPE_REACH;
	if (radius < 0)
		radius = 0;

	/* The radius drawn. */
	return radius;
}

/* Blends an outline scaled into the square of side size at (left, top). */
static void
canvas_mark(
	struct zbl_canvas *canvas,
	int left,
	int top,
	int size,
	const struct zbl_mark_corner *corners,
	unsigned count,
	uint32_t color)
{
	uint32_t *line;
	unsigned inside;
	int from_x;
	int to_x;
	int from_y;
	int to_y;
	int x;
	int y;
	int column;
	int row;
	int i;
	int j;
	int holds;
	int shown_x;
	int shown_y;

	/* Holds the size to what the outline's arithmetic takes. */
	if (size > ZBL_SHAPE_REACH)
		size = ZBL_SHAPE_REACH;

	/* Cuts the square to the clip, leaving when nothing of it is inside. */
	shown_x = canvas_span(left, size, canvas->clip_left, canvas->clip_right, &from_x, &to_x);
	shown_y = canvas_span(top, size, canvas->clip_top, canvas->clip_bottom, &from_y, &to_y);
	if (!shown_x || !shown_y)
		return;

	/* Samples each point 4x4 times and blends it by how many samples the outline holds. */
	for (y = from_y; y < to_y; y++) {
		line = canvas->pixels + (size_t)y * canvas->stride;
		row = y - top;
		for (x = from_x; x < to_x; x++) {
			column = x - left;
			inside = 0U;
			for (j = 0; j < ZBL_SAMPLES; j++) {
				for (i = 0; i < ZBL_SAMPLES; i++) {
					holds = canvas_mark_holds(corners, count, size, (column * 8 + 2 * i + 1) * 8, (row * 8 + 2 * j + 1) * 8);
					if (holds)
						inside++;
				}
			}
			canvas_blend(&line[x], color, (inside * 255U + 8U) / 16U);
		}
	}
}

/*
 * Whether the sample (x, y), in 64ths of a point, lies inside an outline
 * scaled to a side of size points (a grid corner is then at corner * size).
 */
static int
canvas_mark_holds(
	const struct zbl_mark_corner *corners,
	unsigned count,
	int size,
	int x,
	int y)
{
	const struct zbl_mark_corner *from;
	const struct zbl_mark_corner *to;
	int64_t left_side;
	int64_t right_side;
	unsigned index;
	int inside;
	int from_x;
	int from_y;
	int to_x;
	int to_y;

	/* Counts the edges a ray to the right of the sample crosses; odd is inside. */
	inside = 0;
	for (index = 0U; index < count; index++) {
		from = &corners[index];
		to = &corners[(index + 1U) % count];
		from_x = from->x * size;
		from_y = from->y * size;
		to_x = to->x * size;
		to_y = to->y * size;
		if ((from_y > y) == (to_y > y))
			continue;

		/* The sample is left of the edge when the cross product says so, without dividing. */
		left_side = (int64_t)(x - from_x) * (to_y - from_y);
		right_side = (int64_t)(y - from_y) * (to_x - from_x);
		if (to_y > from_y) {
			if (left_side < right_side)
				inside = !inside;
		} else {
			if (left_side > right_side)
				inside = !inside;
		}
	}

	return inside;
}

/* Holds the size of text between the smallest and the face's em. */
static int
text_pixels(
	const struct zbl_font *font,
	int pixels)
{
	if (pixels > (int)font->em)
		pixels = (int)font->em;
	if (pixels < ZBL_TEXT_SMALLEST)
		pixels = ZBL_TEXT_SMALLEST;

	return pixels;
}

/* Reads one character and finds its glyph, or the unknown one's; NULL when the face has neither. */
static const struct zbl_font_glyph *
text_glyph(
	const struct zbl_font *font,
	const char *text,
	size_t length,
	size_t *taken)
{
	const struct zbl_font_glyph *glyph;
	uint32_t character;

	*taken = zbl_font_decode(text, length, &character);
	glyph = zbl_font_find(font, character);
	if (glyph == NULL)
		glyph = zbl_font_find(font, ZBL_TEXT_UNKNOWN);

	return glyph;
}

/* Adds a character's advance to the pen's way, in sixteenths at the em. */
static unsigned
text_advance(
	unsigned sum,
	const struct zbl_font_glyph *glyph)
{
	if (glyph == NULL)
		return sum;
	sum += glyph->advance;
	if (sum > ZBL_TEXT_FARTHEST)
		sum = ZBL_TEXT_FARTHEST;

	return sum;
}

/* The pen's distance from the start, in sixty-fourths of a pixel at the size drawn. */
static int
text_pen(
	const struct zbl_font *font,
	int pixels,
	unsigned sum)
{
	unsigned em;
	unsigned whole;
	unsigned rest;

	/* Splits the way so that the multiplication stays within 32 bits: sum / em * pixels * 4, rounded. */
	em = font->em;
	whole = sum / em;
	rest = sum % em;

	return (int)(whole * (unsigned)pixels * 4U + (rest * (unsigned)pixels * 4U + em / 2U) / em);
}

/* The width in whole pixels, rounded up, of a way of the pen. */
static int
text_extent(
	const struct zbl_font *font,
	int pixels,
	unsigned sum)
{
	unsigned unit;
	unsigned whole;
	unsigned rest;

	/* A pixel at the size drawn is 16 em / pixels of the way. */
	unit = 16U * font->em;
	whole = sum / unit;
	rest = sum % unit;

	return (int)(whole * (unsigned)pixels + (rest * (unsigned)pixels + unit - 1U) / unit);
}

/* The largest whole number not above number / divisor, for a positive divisor. */
static int
text_floor_divide(
	int number,
	int divisor)
{
	if (number >= 0)
		return number / divisor;

	return -((-number + divisor - 1) / divisor);
}

/*
 * Blends one glyph scaled from the face's em to pixels, its box's top left
 * corner at (origin_x, origin_y) in sixty-fourths of a pixel.
 */
static void
text_glyph_draw(
	struct zbl_canvas *canvas,
	const struct zbl_font *font,
	const struct zbl_font_glyph *glyph,
	int pixels,
	int64_t origin_x,
	int64_t origin_y,
	uint32_t color)
{
	uint32_t *line;
	int64_t first_x;
	int64_t first_y;
	int phase_x;
	int phase_y;
	int size_x;
	int size_y;
	int em;
	int from_x;
	int to_x;
	int from_y;
	int to_y;
	int x;
	int y;
	int step;
	int left;
	int right;
	int top;
	int bottom;
	int clipped_left;
	int clipped_right;
	int clipped_top;
	int clipped_bottom;
	unsigned total;
	unsigned area;
	unsigned coverage;
	int shown_x;
	int shown_y;

	/* A blank character has no box. */
	if (glyph->width == 0U || glyph->height == 0U)
		return;
	em = (int)font->em;

	/* The box of whole pixels the scaled glyph reaches into. */
	first_x = origin_x >> 6;
	first_y = origin_y >> 6;
	phase_x = (int)(origin_x - first_x * 64);
	phase_y = (int)(origin_y - first_y * 64);
	size_x = (phase_x + (glyph->width * pixels * 64 + em - 1) / em + 63) / 64;
	size_y = (phase_y + (glyph->height * pixels * 64 + em - 1) / em + 63) / 64;

	/* Leaves a glyph wholly outside the clip alone. */
	if (first_x >= canvas->clip_right || first_x + size_x <= canvas->clip_left)
		return;
	if (first_y >= canvas->clip_bottom || first_y + size_y <= canvas->clip_top)
		return;

	/* The pixels of the box inside the clip. */
	shown_x = canvas_span((int)first_x, size_x, canvas->clip_left, canvas->clip_right, &from_x, &to_x);
	shown_y = canvas_span((int)first_y, size_y, canvas->clip_top, canvas->clip_bottom, &from_y, &to_y);
	if (!shown_x || !shown_y)
		return;

	/*
	 * Blends each pixel by the average of the source it covers.  The source
	 * is in 65536ths of its points: the edge of pixel step of the box is at
	 * (step * 64 - phase) / 64 pixels, which is em / pixels source points
	 * each.
	 */
	for (y = from_y; y < to_y; y++) {
		line = canvas->pixels + (size_t)y * canvas->stride;
		step = y - (int)first_y;
		top = ((step * 64 - phase_y) * em * 1024) / pixels;
		bottom = (((step + 1) * 64 - phase_y) * em * 1024) / pixels;
		clipped_top = top;
		if (clipped_top < 0)
			clipped_top = 0;
		clipped_bottom = bottom;
		if (clipped_bottom > (int)glyph->height * 65536)
			clipped_bottom = (int)glyph->height * 65536;
		for (x = from_x; x < to_x; x++) {
			step = x - (int)first_x;
			left = ((step * 64 - phase_x) * em * 1024) / pixels;
			right = (((step + 1) * 64 - phase_x) * em * 1024) / pixels;
			clipped_left = left;
			if (clipped_left < 0)
				clipped_left = 0;
			clipped_right = right;
			if (clipped_right > (int)glyph->width * 65536)
				clipped_right = (int)glyph->width * 65536;
			if (clipped_left >= clipped_right || clipped_top >= clipped_bottom)
				continue;

			/* The area of the pixel, in 256ths of a source point each way. */
			area = (unsigned)((right - left + 128) / 256) * (unsigned)((bottom - top + 128) / 256);
			total = text_sample(font, glyph, clipped_left, clipped_right, clipped_top, clipped_bottom);
			coverage = (total * 17U + area / 2U) / area;
			canvas_blend(&line[x], color, coverage);
		}
	}
}

/*
 * The coverage (0 to 15) of the source over [left, right) x [top, bottom),
 * in 65536ths of a source point and inside the glyph, times its area in
 * 256ths of a point each way.
 */
static unsigned
text_sample(
	const struct zbl_font *font,
	const struct zbl_font_glyph *glyph,
	int left,
	int right,
	int top,
	int bottom)
{
	const uint8_t *bits;
	unsigned total;
	unsigned across;
	unsigned level;
	int row_bytes;
	int column;
	int row;
	int low;
	int high;
	int width;
	int height;

	row_bytes = (glyph->width + 1) / 2;
	total = 0U;

	/* Each row of the source the pixel covers, weighted by how much of it. */
	for (row = top >> 16; row < glyph->height && row * 65536 < bottom; row++) {
		low = row * 65536;
		if (low < top)
			low = top;
		high = (row + 1) * 65536;
		if (high > bottom)
			high = bottom;
		height = high - low;

		/* Each point of the row the pixel covers, weighted likewise. */
		bits = font->bits + glyph->offset + (size_t)row * row_bytes;
		across = 0U;
		for (column = left >> 16; column < glyph->width && column * 65536 < right; column++) {
			low = column * 65536;
			if (low < left)
				low = left;
			high = (column + 1) * 65536;
			if (high > right)
				high = right;
			width = high - low;
			level = bits[column / 2];
			if ((column & 1) == 0)
				level >>= 4;
			across += (level & 0xfU) * (unsigned)width;
		}
		total += ((across + 128U) >> 8) * (unsigned)((height + 128) >> 8);
	}

	return total;
}
