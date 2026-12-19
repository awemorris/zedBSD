/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The canvas's rectangles: fillRect, clearRect and strokeRect, composited
 * onto the surface's pixels.
 *
 * A rectangle with its sides on the pixel grid's axes covers each pixel by
 * the exact area of their overlap, so a pixel's coverage is the width of
 * the rectangle's overlap with the pixel's column times the height of its
 * overlap with the pixel's row.  A stroked rectangle is the outer
 * rectangle less the inner one (the line's width is split about the
 * path), whose coverage is the difference of the two.  Both are painted
 * source-over on straight-alpha pixels (clearRect takes the coverage
 * away), pixel by pixel: where the source is opaque and covers the pixel
 * the color is written as it is.
 */

#include "canvas/canvas.h"

#include <math.h>
#include <stdint.h>

/* How a shape's coverage changes the pixels: painted over them, or taken away from them. */
enum canvas_operation {
	CANVAS_OPERATION_PAINT,
	CANVAS_OPERATION_CLEAR
};

/* A rectangle by its edges, in canvas pixels (left <= right, top <= bottom). */
struct canvas_edges {
	double left;
	double top;
	double right;
	double bottom;
};

static void canvas_draw_shape(struct canvas_surface *surface, enum canvas_operation operation, uint32_t color, const struct canvas_edges *outer, const struct canvas_edges *inner, int *note);
static void canvas_draw_row(struct canvas_surface *surface, enum canvas_operation operation, uint32_t color, int row, const struct canvas_edges *outer, const struct canvas_edges *inner);
static void canvas_draw_pixels(struct canvas_surface *surface, enum canvas_operation operation, uint32_t color, int row, int first, int last, const struct canvas_edges *outer, const struct canvas_edges *inner, double outer_row, double inner_row);
static void canvas_draw_run(struct canvas_surface *surface, enum canvas_operation operation, uint32_t color, int row, int first, int last, double coverage);
static uint32_t canvas_paint_pixel(uint32_t destination, uint32_t color, unsigned coverage);
static uint32_t canvas_clear_pixel(uint32_t destination, unsigned coverage);
static double canvas_overlap(double low, double high, int pixel);
static double canvas_clamp(double value, double low, double high);
static int canvas_rect_normalize(double *x, double *y, double *width, double *height);

/*
 * Fills a rectangle with the fill color (fillRect).  A rectangle with a
 * side of no length or one that is not a number paints nothing.
 */
void
canvas_fill_rect(
	struct canvas_surface *surface,
	double x,
	double y,
	double width,
	double height,
	int *note)
{
	struct canvas_edges outer;
	int usable;

	/* The rectangle's edges, when it has any area. */
	*note = CANVAS_NOTE_NONE;
	usable = canvas_rect_normalize(&x, &y, &width, &height);
	if (!usable)
		return;
	outer.left = x;
	outer.top = y;
	outer.right = x + width;
	outer.bottom = y + height;

	/* The paint, over the pixels. */
	canvas_draw_shape(surface, CANVAS_OPERATION_PAINT, surface->state.fill.color, &outer, NULL, note);
}

/*
 * Makes a rectangle transparent black (clearRect); an opaque canvas goes
 * black instead.
 */
void
canvas_clear_rect(
	struct canvas_surface *surface,
	double x,
	double y,
	double width,
	double height,
	int *note)
{
	struct canvas_edges outer;
	int usable;

	/* The rectangle's edges, when it has any area. */
	*note = CANVAS_NOTE_NONE;
	usable = canvas_rect_normalize(&x, &y, &width, &height);
	if (!usable)
		return;
	outer.left = x;
	outer.top = y;
	outer.right = x + width;
	outer.bottom = y + height;

	/* An opaque canvas has no transparency to clear to: it paints black over. */
	if (surface->opaque) {
		canvas_draw_shape(surface, CANVAS_OPERATION_PAINT, 0xff000000U, &outer, NULL, note);
		return;
	}

	/* Taken away from the pixels. */
	canvas_draw_shape(surface, CANVAS_OPERATION_CLEAR, 0, &outer, NULL, note);
}

/*
 * Strokes the outline of a rectangle with the stroke color and the line
 * width (strokeRect).  The corners are mitered (the corners are right
 * angles, so the miter is never cut).  A rectangle with one side of no
 * length is a line of the line's width, which has the other side's
 * length; one with both draws nothing.
 */
void
canvas_stroke_rect(
	struct canvas_surface *surface,
	double x,
	double y,
	double width,
	double height,
	int *note)
{
	struct canvas_edges outer;
	struct canvas_edges inner;
	double half;
	int has_inner;
	int finite;

	/* A value that is not a number, or both sides of no length, draws nothing. */
	*note = CANVAS_NOTE_NONE;
	finite = isfinite(x) && isfinite(y) && isfinite(width) && isfinite(height);
	if (!finite)
		return;
	if (width < 0.0) {
		x += width;
		width = -width;
	}
	if (height < 0.0) {
		y += height;
		height = -height;
	}
	if (width == 0.0 && height == 0.0)
		return;

	/* Half the line's width lies on each side of the path. */
	half = (double)surface->state.line_width / 2.0;
	has_inner = 0;
	if (width == 0.0) {
		/* A vertical line. */
		outer.left = x - half;
		outer.right = x + half;
		outer.top = y;
		outer.bottom = y + height;
	} else if (height == 0.0) {
		/* A horizontal line. */
		outer.left = x;
		outer.right = x + width;
		outer.top = y - half;
		outer.bottom = y + half;
	} else {
		/* The outline: the rectangle grown by half the width, less the one shrunk by it, when anything is left of that. */
		outer.left = x - half;
		outer.top = y - half;
		outer.right = x + width + half;
		outer.bottom = y + height + half;
		inner.left = x + half;
		inner.top = y + half;
		inner.right = x + width - half;
		inner.bottom = y + height - half;
		if (inner.right > inner.left && inner.bottom > inner.top)
			has_inner = 1;
	}

	/* The paint, over the pixels. */
	canvas_draw_shape(surface, CANVAS_OPERATION_PAINT, surface->state.stroke.color, &outer, has_inner ? &inner : NULL, note);
}

/*
 * Draws the shape that is the outer rectangle less the inner one (NULL for
 * none): makes the pixels ready when some of the shape is on the canvas,
 * and goes over the rows it touches.
 */
static void
canvas_draw_shape(
	struct canvas_surface *surface,
	enum canvas_operation operation,
	uint32_t color,
	const struct canvas_edges *outer,
	const struct canvas_edges *inner,
	int *note)
{
	struct canvas_edges clipped_outer;
	struct canvas_edges clipped_inner;
	int first_row;
	int last_row;
	int row;
	int error;

	/* What is beyond a pixel outside the canvas makes no difference inside it, so the edges are held near it. */
	clipped_outer.left = canvas_clamp(outer->left, -1.0, (double)surface->width + 1.0);
	clipped_outer.right = canvas_clamp(outer->right, -1.0, (double)surface->width + 1.0);
	clipped_outer.top = canvas_clamp(outer->top, -1.0, (double)surface->height + 1.0);
	clipped_outer.bottom = canvas_clamp(outer->bottom, -1.0, (double)surface->height + 1.0);
	if (inner != NULL) {
		clipped_inner.left = canvas_clamp(inner->left, -1.0, (double)surface->width + 1.0);
		clipped_inner.right = canvas_clamp(inner->right, -1.0, (double)surface->width + 1.0);
		clipped_inner.top = canvas_clamp(inner->top, -1.0, (double)surface->height + 1.0);
		clipped_inner.bottom = canvas_clamp(inner->bottom, -1.0, (double)surface->height + 1.0);
	}

	/* The rows the outer rectangle touches on the canvas. */
	first_row = (int)floor(clipped_outer.top);
	if (first_row < 0)
		first_row = 0;
	last_row = (int)ceil(clipped_outer.bottom);
	if (last_row > surface->height)
		last_row = surface->height;
	if (last_row <= first_row || clipped_outer.right <= clipped_outer.left)
		return;
	if (clipped_outer.right <= 0.0 || clipped_outer.left >= (double)surface->width)
		return;

	/* The pixels, the canvas's own; a canvas without any draws nothing. */
	error = canvas_touch(surface, note);
	if (error != 0) {
		*note = CANVAS_NOTE_NONE;
		return;
	}

	/* Each row of the shape. */
	for (row = first_row; row < last_row; row++)
		canvas_draw_row(surface, operation, color, row, &clipped_outer, inner != NULL ? &clipped_inner : NULL);
}

/*
 * Draws one row of a shape.  The pixels fully inside the shape in this
 * row have one coverage (the row's), and are drawn as a run; the pixels
 * at the sides, where the columns only partly overlap, one by one.
 */
static void
canvas_draw_row(
	struct canvas_surface *surface,
	enum canvas_operation operation,
	uint32_t color,
	int row,
	const struct canvas_edges *outer,
	const struct canvas_edges *inner)
{
	double outer_row;
	double inner_row;
	int first;
	int last;
	int run_first;
	int run_last;

	/* How much of the row the outer rectangle takes, and the inner. */
	outer_row = canvas_overlap(outer->top, outer->bottom, row);
	if (outer_row <= 0.0)
		return;
	inner_row = 0.0;
	if (inner != NULL)
		inner_row = canvas_overlap(inner->top, inner->bottom, row);

	/* The pixels the outer rectangle touches in the row. */
	first = (int)floor(outer->left);
	if (first < 0)
		first = 0;
	last = (int)ceil(outer->right);
	if (last > surface->width)
		last = surface->width;
	if (last <= first)
		return;

	/* The pixels whose whole columns are inside the shape: the outer's, or the inner's when this row meets the hole. */
	run_first = (int)ceil(outer->left);
	run_last = (int)floor(outer->right);
	if (inner_row > 0.0) {
		run_first = (int)ceil(inner->left);
		run_last = (int)floor(inner->right);
	}
	if (run_first < first)
		run_first = first;
	if (run_last > last)
		run_last = last;
	if (run_last < run_first) {
		run_first = first;
		run_last = first;
	}

	/* The pixels before the run, the run, and those after. */
	canvas_draw_pixels(surface, operation, color, row, first, run_first, outer, inner, outer_row, inner_row);
	canvas_draw_run(surface, operation, color, row, run_first, run_last, outer_row - inner_row);
	canvas_draw_pixels(surface, operation, color, row, run_last, last, outer, inner, outer_row, inner_row);
}

/* Draws the pixels of a row from first up to last (not included), each by its own coverage. */
static void
canvas_draw_pixels(
	struct canvas_surface *surface,
	enum canvas_operation operation,
	uint32_t color,
	int row,
	int first,
	int last,
	const struct canvas_edges *outer,
	const struct canvas_edges *inner,
	double outer_row,
	double inner_row)
{
	uint32_t *pixels;
	double coverage;
	unsigned level;
	int column;

	/* Each pixel: the outer's overlap with it, less the inner's. */
	pixels = surface->bitmap.pixels + (size_t)row * (size_t)surface->bitmap.width;
	for (column = first; column < last; column++) {
		coverage = canvas_overlap(outer->left, outer->right, column) * outer_row;
		if (inner != NULL && inner_row > 0.0)
			coverage -= canvas_overlap(inner->left, inner->right, column) * inner_row;
		if (coverage <= 0.0)
			continue;
		level = (unsigned)(coverage * 255.0 + 0.5);
		if (level > 255U)
			level = 255U;
		if (level == 0U)
			continue;
		if (operation == CANVAS_OPERATION_CLEAR)
			pixels[column] = canvas_clear_pixel(pixels[column], level);
		else
			pixels[column] = canvas_paint_pixel(pixels[column], color, level);
	}
}

/* Draws the pixels of a row from first up to last (not included), all with one coverage. */
static void
canvas_draw_run(
	struct canvas_surface *surface,
	enum canvas_operation operation,
	uint32_t color,
	int row,
	int first,
	int last,
	double coverage)
{
	uint32_t *pixels;
	unsigned level;
	int column;

	/* A coverage that rounds to nothing leaves the pixels. */
	if (last <= first || coverage <= 0.0)
		return;
	level = (unsigned)(coverage * 255.0 + 0.5);
	if (level > 255U)
		level = 255U;
	if (level == 0U)
		return;

	/* Each pixel of the run. */
	pixels = surface->bitmap.pixels + (size_t)row * (size_t)surface->bitmap.width;
	for (column = first; column < last; column++) {
		if (operation == CANVAS_OPERATION_CLEAR)
			pixels[column] = canvas_clear_pixel(pixels[column], level);
		else
			pixels[column] = canvas_paint_pixel(pixels[column], color, level);
	}
}

/*
 * Paints a color over a pixel (both straight alpha) with the shape
 * covering coverage (0 to 255) of it: the Porter-Duff source-over.
 */
static uint32_t
canvas_paint_pixel(
	uint32_t destination,
	uint32_t color,
	unsigned coverage)
{
	float source_alpha;
	float destination_alpha;
	float out_alpha;
	float source_part;
	float destination_part;
	float red;
	float green;
	float blue;
	unsigned alpha;
	unsigned scaled;

	/* The source's alpha, less what the coverage leaves out. */
	scaled = (color >> 24) & 0xffU;
	if (coverage != 255U)
		scaled = (scaled * coverage + 127U) / 255U;
	if (scaled == 0U)
		return destination;

	/* An opaque source covering the pixel replaces it. */
	if (scaled == 255U)
		return color | 0xff000000U;

	/* Over a transparent pixel the color stands with the alpha. */
	alpha = (destination >> 24) & 0xffU;
	if (alpha == 0U)
		return (scaled << 24) | (color & 0x00ffffffU);

	/* Otherwise the colors are mixed by how much of the result each makes. */
	source_alpha = (float)scaled / 255.0f;
	destination_alpha = (float)alpha / 255.0f;
	out_alpha = source_alpha + destination_alpha * (1.0f - source_alpha);
	source_part = source_alpha / out_alpha;
	destination_part = destination_alpha * (1.0f - source_alpha) / out_alpha;
	red = (float)((color >> 16) & 0xffU) * source_part + (float)((destination >> 16) & 0xffU) * destination_part;
	green = (float)((color >> 8) & 0xffU) * source_part + (float)((destination >> 8) & 0xffU) * destination_part;
	blue = (float)(color & 0xffU) * source_part + (float)(destination & 0xffU) * destination_part;

	/* Rounded to 8 bits. */
	alpha = (unsigned)(out_alpha * 255.0f + 0.5f);
	if (alpha > 255U)
		alpha = 255U;
	if (alpha == 0U)
		return 0;
	return (alpha << 24) | ((unsigned)(red + 0.5f) << 16) | ((unsigned)(green + 0.5f) << 8) | (unsigned)(blue + 0.5f);
}

/* Takes coverage (0 to 255) of a pixel's alpha away; a pixel left with none is transparent black. */
static uint32_t
canvas_clear_pixel(
	uint32_t destination,
	unsigned coverage)
{
	unsigned alpha;

	/* What stays of the alpha. */
	alpha = (destination >> 24) & 0xffU;
	alpha = (alpha * (255U - coverage) + 127U) / 255U;
	if (alpha == 0U)
		return 0;
	return (alpha << 24) | (destination & 0x00ffffffU);
}

/* Measures how much of the pixel starting at pixel (one unit long) a span from low to high covers: 0 to 1. */
static double
canvas_overlap(
	double low,
	double high,
	int pixel)
{
	double start;
	double end;

	/* The span cut to the pixel. */
	start = low;
	if (start < (double)pixel)
		start = (double)pixel;
	end = high;
	if (end > (double)pixel + 1.0)
		end = (double)pixel + 1.0;
	if (end <= start)
		return 0.0;
	return end - start;
}

/* Holds a value between two limits. */
static double
canvas_clamp(
	double value,
	double low,
	double high)
{
	if (value < low)
		return low;
	if (value > high)
		return high;
	return value;
}

/*
 * Makes a rectangle's size positive (a negative width or height moves the
 * origin the other way).  Returns 0 for one that has no area or a value
 * that is not a number, which paints nothing.
 */
static int
canvas_rect_normalize(
	double *x,
	double *y,
	double *width,
	double *height)
{
	int finite;

	/* Every value is a number. */
	finite = isfinite(*x) && isfinite(*y) && isfinite(*width) && isfinite(*height);
	if (!finite)
		return 0;

	/* The sizes are positive. */
	if (*width < 0.0) {
		*x += *width;
		*width = -*width;
	}
	if (*height < 0.0) {
		*y += *height;
		*height = -*height;
	}

	/* No area, no paint. */
	if (*width == 0.0 || *height == 0.0)
		return 0;
	return 1;
}

/*
 * Paints a color over a pixel (both straight alpha) with the shape
 * covering coverage (0 to 255) of it, for the drawings of other files.
 */
uint32_t
canvas_composite_pixel(
	uint32_t destination,
	uint32_t color,
	unsigned coverage)
{
	return canvas_paint_pixel(destination, color, coverage);
}
