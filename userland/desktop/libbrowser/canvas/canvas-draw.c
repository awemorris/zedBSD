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
 *
 * That holds while the drawing is not turned: when the transform has no
 * rotation or skew, and the clip is none or a rectangle of whole pixels, the
 * rectangle is mapped to the canvas, cut by the clip's box, and drawn as it
 * is.  Otherwise it is a shape of the path (canvas-path.c) and its coverage
 * is composited here too, cut by the clip, with the global alpha.
 */

#include "canvas/canvas.h"

#include <math.h>
#include <stdint.h>
#include <string.h>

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
static double canvas_overlap(double low, double high, int pixel);
static double canvas_clamp(double value, double low, double high);
static int canvas_rect_normalize(double *x, double *y, double *width, double *height);
static void canvas_clamp_box(struct canvas_edges *edges, const int box[4]);
static void canvas_map_edges(const struct vec_matrix *matrix, const double rect[4], struct canvas_edges *edges);
static void canvas_composite_pixels(struct canvas_surface *surface, enum canvas_operation operation, uint32_t color, canvas_shader shader, void *shader_context, int left, int top, int right, int bottom, const unsigned char *alpha, int stride);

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
	double rect[4];
	int usable;

	/* The rectangle's edges, when it has any area. */
	*note = CANVAS_NOTE_NONE;
	usable = canvas_rect_normalize(&x, &y, &width, &height);
	if (!usable)
		return;
	rect[0] = x;
	rect[1] = y;
	rect[2] = x + width;
	rect[3] = y + height;

	/* A turned or clipped drawing, or one painted from a gradient or a pattern, is a shape of the path. */
	if (!canvas_is_axis_aligned(&surface->state) || surface->state.fill.source != NULL) {
		canvas_paint_rects(surface, CANVAS_OPERATION_PAINT, &surface->state.fill, rect, NULL, note);
		return;
	}

	/* The paint, over the pixels. */
	canvas_map_edges(&surface->state.matrix, rect, &outer);
	canvas_draw_shape(surface, CANVAS_OPERATION_PAINT, canvas_fade(surface->state.fill.color, surface->state.global_alpha), &outer, NULL, note);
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
	double rect[4];
	int usable;

	/* The rectangle's edges, when it has any area. */
	*note = CANVAS_NOTE_NONE;
	usable = canvas_rect_normalize(&x, &y, &width, &height);
	if (!usable)
		return;
	rect[0] = x;
	rect[1] = y;
	rect[2] = x + width;
	rect[3] = y + height;

	/* A turned or clipped drawing is a shape of the path (an opaque canvas paints black over, as below). */
	if (!canvas_is_axis_aligned(&surface->state)) {
		canvas_paint_rects(surface, CANVAS_OPERATION_CLEAR, NULL, rect, NULL, note);
		return;
	}
	canvas_map_edges(&surface->state.matrix, rect, &outer);

	/* An opaque canvas has no transparency to clear to: it paints black over. */
	if (surface->opaque) {
		canvas_draw_shape(surface, CANVAS_OPERATION_PAINT, 0xff000000U, &outer, NULL, note);
		return;
	}

	/* Taken away from the pixels. */
	canvas_draw_shape(surface, CANVAS_OPERATION_CLEAR, 0, &outer, NULL, note);
}

/*
 * Strokes the outline of a rectangle with the stroke color and the line's
 * style (strokeRect).  The plain style (mitered corners, no dashes) is a
 * rectangle less a smaller one, painted at once; another is the
 * stroker's shape.  A rectangle with one side of no length is a line
 * of the line's width, which has the other side's length; one with both
 * draws nothing.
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
	struct canvas_edges mapped_outer;
	struct canvas_edges mapped_inner;
	double user_outer[4];
	double user_inner[4];
	double half;
	int has_inner;
	int finite;

	/* A value that is not a number, or both sides of no length, draws nothing. */
	*note = CANVAS_NOTE_NONE;
	finite = isfinite(x) && isfinite(y) && isfinite(width) && isfinite(height);
	if (!finite)
		return;
	if (width == 0.0 && height == 0.0)
		return;

	/* A style with corners that are not mitered, or with dashes, is the stroker's shape of the outline. */
	if (!canvas_stroke_is_plain(&surface->state)) {
		canvas_stroke_rect_shape(surface, x, y, width, height, note);
		return;
	}
	if (width < 0.0) {
		x += width;
		width = -width;
	}
	if (height < 0.0) {
		y += height;
		height = -height;
	}

	/* Half the line's width lies on each side of the path. */
	half = (double)surface->state.line_width / 2.0;
	has_inner = 0;
	inner.left = 0.0;
	inner.top = 0.0;
	inner.right = 0.0;
	inner.bottom = 0.0;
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

	/* A turned or clipped drawing is a shape of the path: the outer rectangle with the inner one taken out. */
	user_outer[0] = outer.left;
	user_outer[1] = outer.top;
	user_outer[2] = outer.right;
	user_outer[3] = outer.bottom;
	user_inner[0] = inner.left;
	user_inner[1] = inner.top;
	user_inner[2] = inner.right;
	user_inner[3] = inner.bottom;
	if (!canvas_is_axis_aligned(&surface->state) || surface->state.stroke.source != NULL) {
		canvas_paint_rects(surface, CANVAS_OPERATION_PAINT, &surface->state.stroke, user_outer, has_inner ? user_inner : NULL, note);
		return;
	}

	/* The paint, over the pixels. */
	canvas_map_edges(&surface->state.matrix, user_outer, &mapped_outer);
	if (has_inner)
		canvas_map_edges(&surface->state.matrix, user_inner, &mapped_inner);
	canvas_draw_shape(surface, CANVAS_OPERATION_PAINT, canvas_fade(surface->state.stroke.color, surface->state.global_alpha), &mapped_outer, has_inner ? &mapped_inner : NULL, note);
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
	const struct canvas_clip *clip;
	int first_row;
	int last_row;
	int row;
	int whole;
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

	/* A clip that is a rectangle of whole pixels (the only kind this way takes) cuts the edges to it. */
	clip = surface->state.clip;
	if (clip != NULL) {
		canvas_clamp_box(&clipped_outer, clip->box);
		if (inner != NULL)
			canvas_clamp_box(&clipped_inner, clip->box);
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

	/*
	 * The pixels, the canvas's own; a canvas without any draws nothing.  A clear, or an opaque paint, of a
	 * rectangle without a hole that covers the canvas sets every pixel, unless a clip keeps some of them.
	 */
	whole = inner == NULL && (operation == CANVAS_OPERATION_CLEAR || (color >> 24) == 0xffU) && outer->left <= 0.0 && outer->top <= 0.0 &&
	    outer->right >= (double)surface->width && outer->bottom >= (double)surface->height;
	if (clip != NULL && (clip->box[0] > 0 || clip->box[1] > 0 || clip->box[2] < surface->width || clip->box[3] < surface->height))
		whole = 0;
	error = canvas_touch(surface, (int)floor(clipped_outer.left), first_row, (int)ceil(clipped_outer.right), last_row, whole, note);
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

	/*
	 * A run the shape covers fully is set at once: a clear leaves transparent black, and an opaque paint its
	 * color, as the pixel by pixel ways below would.
	 */
	pixels = surface->bitmap.pixels + (size_t)row * (size_t)surface->bitmap.width;
	if (level == 255U && operation == CANVAS_OPERATION_CLEAR) {
		memset(pixels + first, 0, (size_t)(last - first) * sizeof(*pixels));
		return;
	}
	if (level == 255U && operation == CANVAS_OPERATION_PAINT && (color >> 24) == 0xffU) {
		for (column = first; column < last; column++)
			pixels[column] = color;
		return;
	}

	/* Otherwise each pixel of the run. */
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

/* Takes coverage (0 to 255) of a pixel's alpha away; a pixel left with none is transparent black. */
uint32_t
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

/*
 * Tells whether a drawing maps a rectangle to a rectangle on the canvas's axes
 * that only a box of whole pixels may cut: no rotation or skew, and no clip or
 * one that is such a box.
 */
int
canvas_is_axis_aligned(
	const struct canvas_state *state)
{
	/* A clip of another shape cuts pixels by their coverage. */
	if (state->clip != NULL && !state->clip->plain)
		return 0;

	/* Succeeded: whether the transform turns or skews the axes. */
	return state->matrix.b == 0.0f && state->matrix.c == 0.0f;
}

/* Maps the rectangle left, top, right, bottom (an axis-aligned transform) to its edges on the canvas, the smaller first. */
static void
canvas_map_edges(
	const struct vec_matrix *matrix,
	const double rect[4],
	struct canvas_edges *edges)
{
	double first;
	double second;

	/* The columns, a stretch and a move; a negative stretch turns the sides round. */
	first = (double)matrix->a * rect[0] + (double)matrix->e;
	second = (double)matrix->a * rect[2] + (double)matrix->e;
	edges->left = first < second ? first : second;
	edges->right = first < second ? second : first;

	/* The rows. */
	first = (double)matrix->d * rect[1] + (double)matrix->f;
	second = (double)matrix->d * rect[3] + (double)matrix->f;
	edges->top = first < second ? first : second;
	edges->bottom = first < second ? second : first;
}

/* Gives a color whose alpha is scaled by a number from 0 to 1 (the global alpha). */
uint32_t
canvas_fade(
	uint32_t color,
	double alpha)
{
	unsigned scaled;

	/* Whole as it is. */
	if (alpha >= 1.0)
		return color;

	/* The alpha, scaled and rounded. */
	scaled = (unsigned)((double)(color >> 24) * alpha + 0.5);
	if (scaled > 255U)
		scaled = 255U;
	return (scaled << 24) | (color & 0x00ffffffU);
}

/*
 * Composites a shape's coverage onto the pixels: painted with a color (or
 * the colors a shader gives for each pixel), scaled by the global alpha
 * and cut by the clip, or taken away from them.  An opaque canvas has
 * nothing to take away: clearing paints black.  *note says what the page
 * must be told.
 */
void
canvas_composite_coverage(
	struct canvas_surface *surface,
	enum canvas_operation operation,
	uint32_t color,
	canvas_shader shader,
	void *shader_context,
	const struct vec_coverage *coverage,
	int *note)
{
	const struct vec_coverage *shape;
	const struct canvas_clip *clip;
	size_t index;
	int32_t row;
	int32_t column;
	int32_t first;
	int32_t last;
	int32_t box_left;
	int32_t box_top;
	int32_t box_right;
	int32_t box_bottom;
	int error;

	/* A shape that covers nothing changes nothing. */
	*note = CANVAS_NOTE_NONE;
	if (coverage->bounds.right <= coverage->bounds.left || coverage->bounds.bottom <= coverage->bounds.top)
		return;

	/* A clip of another shape leaves of the shape what it covers too; a box of pixels cuts it below. */
	shape = coverage;
	clip = surface->state.clip;
	if (clip != NULL && !clip->plain) {
		error = vec_coverage_intersect(&surface->scratch, coverage, &clip->cover);
		if (error != 0)
			return;
		shape = &surface->scratch;
		if (shape->bounds.right <= shape->bounds.left || shape->bounds.bottom <= shape->bounds.top)
			return;
	}

	/* The pixels the shape may change: its bounds, inside the clip's box. */
	box_left = shape->bounds.left;
	box_top = shape->bounds.top;
	box_right = shape->bounds.right;
	box_bottom = shape->bounds.bottom;
	if (clip != NULL && clip->plain) {
		if (box_left < clip->box[0])
			box_left = clip->box[0];
		if (box_top < clip->box[1])
			box_top = clip->box[1];
		if (box_right > clip->box[2])
			box_right = clip->box[2];
		if (box_bottom > clip->box[3])
			box_bottom = clip->box[3];
		if (box_right <= box_left || box_bottom <= box_top)
			return;
	}

	/* An opaque canvas paints black where a clear would take the color away. */
	if (operation == CANVAS_OPERATION_CLEAR && surface->opaque) {
		operation = CANVAS_OPERATION_PAINT;
		color = 0xff000000U;
	} else if (operation == CANVAS_OPERATION_PAINT && shader == NULL) {
		color = canvas_fade(color, surface->state.global_alpha);
		if ((color >> 24) == 0U)
			return;
	}

	/* The pixels, the canvas's own. */
	error = canvas_touch(surface, box_left, box_top, box_right, box_bottom, 0, note);
	if (error != 0) {
		*note = CANVAS_NOTE_NONE;
		return;
	}

	/* The output narrowed to the clip's box, which cuts the tiles. */
	if (clip != NULL && clip->plain) {
		surface->out.pixels += (size_t)box_top * (size_t)surface->out.stride + (size_t)box_left;
		surface->out.left = box_left;
		surface->out.top = box_top;
		surface->out.right = box_right;
		surface->out.bottom = box_bottom;
	}

	/* The full tiles, each as a block of its own pixels at the full coverage. */
	for (index = 0; index < shape->run_count; index++) {
		first = shape->runs[index].tx * VEC_TILE_SIZE;
		last = (shape->runs[index].tx + shape->runs[index].count) * VEC_TILE_SIZE;
		row = shape->runs[index].ty * VEC_TILE_SIZE;
		canvas_composite_pixels(surface, operation, color, shader, shader_context, first, row, last, row + VEC_TILE_SIZE, NULL, 0);
	}

	/* The tiles that are partly covered, by their alphas. */
	for (index = 0; index < shape->tile_count; index++) {
		column = shape->tiles[index].tx * VEC_TILE_SIZE;
		row = shape->tiles[index].ty * VEC_TILE_SIZE;
		canvas_composite_pixels(surface, operation, color, shader, shader_context, column, row, column + VEC_TILE_SIZE, row + VEC_TILE_SIZE, shape->tiles[index].alpha, VEC_TILE_SIZE);
	}
}

/*
 * Composites the pixels of the block left..right, top..bottom (the part in
 * the drawing's output): by the alphas, stride to a row, of a partly covered
 * tile, or wholly (alpha NULL).
 */
static void
canvas_composite_pixels(
	struct canvas_surface *surface,
	enum canvas_operation operation,
	uint32_t color,
	canvas_shader shader,
	void *shader_context,
	int left,
	int top,
	int right,
	int bottom,
	const unsigned char *alpha,
	int stride)
{
	const struct canvas_output *out;
	uint32_t *pixels;
	uint32_t source;
	unsigned level;
	int origin_left;
	int origin_top;
	int row;
	int column;

	/* The block, cut to the output; its alphas are indexed from its own corner. */
	out = &surface->out;
	origin_left = left;
	origin_top = top;
	if (left < out->left)
		left = out->left;
	if (top < out->top)
		top = out->top;
	if (right > out->right)
		right = out->right;
	if (bottom > out->bottom)
		bottom = out->bottom;
	if (right <= left || bottom <= top)
		return;

	/*
	 * A block the shape covers wholly is set at once: a clear leaves transparent black, and an opaque color
	 * itself, as the pixel by pixel way below would.
	 */
	if (alpha == NULL && operation == CANVAS_OPERATION_CLEAR) {
		for (row = top; row < bottom; row++) {
			pixels = out->pixels + (size_t)(row - out->top) * (size_t)out->stride;
			memset(pixels + (left - out->left), 0, (size_t)(right - left) * sizeof(*pixels));
		}
		return;
	}
	if (alpha == NULL && operation == CANVAS_OPERATION_PAINT && shader == NULL && (color >> 24) == 0xffU) {
		for (row = top; row < bottom; row++) {
			pixels = out->pixels + (size_t)(row - out->top) * (size_t)out->stride;
			for (column = left; column < right; column++)
				pixels[column - out->left] = color;
		}
		return;
	}

	/* Otherwise each pixel, painted or cleared by its coverage; an opaque color covering one wholly replaces it. */
	for (row = top; row < bottom; row++) {
		pixels = out->pixels + (size_t)(row - out->top) * (size_t)out->stride;
		for (column = left; column < right; column++) {
			level = 255U;
			if (alpha != NULL)
				level = alpha[(row - origin_top) * stride + (column - origin_left)];
			if (level == 0U)
				continue;
			if (operation == CANVAS_OPERATION_CLEAR) {
				pixels[column - out->left] = canvas_clear_pixel(pixels[column - out->left], level);
				continue;
			}
			source = color;
			if (shader != NULL) {
				source = canvas_fade(shader(shader_context, column, row), surface->state.global_alpha);
				if ((source >> 24) == 0U)
					continue;
			}
			if (level == 255U && (source >> 24) == 0xffU)
				pixels[column - out->left] = source;
			else
				pixels[column - out->left] = canvas_paint_pixel(pixels[column - out->left], source, level);
		}
	}
}

/* Holds the edges of a rectangle inside a box of pixels (left, top, right, bottom). */
static void
canvas_clamp_box(
	struct canvas_edges *edges,
	const int box[4])
{
	/* Each side, which leaves a rectangle outside the box without area. */
	edges->left = canvas_clamp(edges->left, (double)box[0], (double)box[2]);
	edges->top = canvas_clamp(edges->top, (double)box[1], (double)box[3]);
	edges->right = canvas_clamp(edges->right, (double)box[0], (double)box[2]);
	edges->bottom = canvas_clamp(edges->bottom, (double)box[1], (double)box[3]);
}
