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
 * Such a rectangle is cut into quads of whole pixels whose pixels all have
 * one coverage, which go to the canvas's pixels or to its record alike.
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

/*
 * The most columns (or rows) where the pixels of a shape change coverage:
 * the two sides of the outer and of the inner rectangle, each rounded down
 * and up, and so the most quads it is cut into.
 */
#define CANVAS_SHAPE_CUTS	8U
#define CANVAS_SHAPE_QUADS	((CANVAS_SHAPE_CUTS - 1U) * (CANVAS_SHAPE_CUTS - 1U))

/* A rectangle by its edges, in canvas pixels (left <= right, top <= bottom). */
struct canvas_edges {
	double left;
	double top;
	double right;
	double bottom;
};

static void canvas_draw_shape(struct canvas_surface *surface, enum canvas_operation operation, uint32_t color, const struct canvas_edges *outer, const struct canvas_edges *inner, int *note);
static size_t canvas_shape_quads(const struct canvas_surface *surface, uint32_t color, const struct canvas_edges *outer, const struct canvas_edges *inner, struct canvas_quad quads[CANVAS_SHAPE_QUADS]);
static size_t canvas_shape_cuts(const double *sides, size_t count, int first, int last, int cuts[CANVAS_SHAPE_CUTS]);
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
 * none): makes the canvas ready when some of the shape is on it, and draws
 * the quads it is cut into.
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
	struct canvas_quad quads[CANVAS_SHAPE_QUADS];
	const struct canvas_clip *clip;
	size_t count;
	int first_row;
	int last_row;
	int whole;
	int kind;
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
	 * The canvas ready; a canvas without pixels draws nothing.  A clear, or an opaque paint, of a
	 * rectangle without a hole that covers the canvas sets every pixel, unless a clip keeps some of them.
	 */
	whole = inner == NULL && (operation == CANVAS_OPERATION_CLEAR || (color >> 24) == 0xffU) && outer->left <= 0.0 && outer->top <= 0.0 &&
	    outer->right >= (double)surface->width && outer->bottom >= (double)surface->height;
	if (clip != NULL && (clip->box[0] > 0 || clip->box[1] > 0 || clip->box[2] < surface->width || clip->box[3] < surface->height))
		whole = 0;
	error = canvas_begin(surface, (int)floor(clipped_outer.left), first_row, (int)ceil(clipped_outer.right), last_row, whole, note);
	if (error != 0) {
		*note = CANVAS_NOTE_NONE;
		return;
	}

	/* The shape's quads, all drawn at once. */
	count = canvas_shape_quads(surface, color, &clipped_outer, inner != NULL ? &clipped_inner : NULL, quads);
	kind = operation == CANVAS_OPERATION_CLEAR ? CANVAS_RUN_CLEAR : CANVAS_RUN_OVER;
	canvas_emit_quads(surface, kind, quads, count, NULL, 0);
}

/*
 * Cuts a shape into quads of whole pixels on the canvas, each with the one
 * coverage its pixels have: how much of a pixel's column times how much of
 * its row the outer rectangle takes, less what the inner takes.  The cuts
 * are at the sides of both rectangles, rounded down and up, so that the
 * pixels of a quad share both.  Quads of no coverage are left out.
 */
static size_t
canvas_shape_quads(
	const struct canvas_surface *surface,
	uint32_t color,
	const struct canvas_edges *outer,
	const struct canvas_edges *inner,
	struct canvas_quad quads[CANVAS_SHAPE_QUADS])
{
	struct canvas_quad *quad;
	int columns[CANVAS_SHAPE_CUTS];
	int rows[CANVAS_SHAPE_CUTS];
	double sides[4];
	double outer_row;
	double inner_row;
	double coverage;
	size_t column_count;
	size_t row_count;
	size_t side_count;
	size_t count;
	size_t column;
	size_t row;
	unsigned level;
	int first;
	int last;

	/* Where the columns change, within the columns of the canvas the outer rectangle touches. */
	first = (int)floor(outer->left);
	if (first < 0)
		first = 0;
	last = (int)ceil(outer->right);
	if (last > surface->width)
		last = surface->width;
	sides[0] = outer->left;
	sides[1] = outer->right;
	side_count = 2U;
	if (inner != NULL) {
		sides[2] = inner->left;
		sides[3] = inner->right;
		side_count = 4U;
	}
	column_count = canvas_shape_cuts(sides, side_count, first, last, columns);

	/* Where the rows change. */
	first = (int)floor(outer->top);
	if (first < 0)
		first = 0;
	last = (int)ceil(outer->bottom);
	if (last > surface->height)
		last = surface->height;
	sides[0] = outer->top;
	sides[1] = outer->bottom;
	if (inner != NULL) {
		sides[2] = inner->top;
		sides[3] = inner->bottom;
	}
	row_count = canvas_shape_cuts(sides, side_count, first, last, rows);

	/* A quad for each cell of the two, whose coverage its first pixel tells. */
	count = 0;
	for (row = 0; row + 1U < row_count; row++) {
		outer_row = canvas_overlap(outer->top, outer->bottom, rows[row]);
		if (outer_row <= 0.0)
			continue;
		inner_row = 0.0;
		if (inner != NULL)
			inner_row = canvas_overlap(inner->top, inner->bottom, rows[row]);
		for (column = 0; column + 1U < column_count; column++) {
			coverage = canvas_overlap(outer->left, outer->right, columns[column]) * outer_row;
			if (inner != NULL && inner_row > 0.0)
				coverage -= canvas_overlap(inner->left, inner->right, columns[column]) * inner_row;
			if (coverage <= 0.0)
				continue;
			level = (unsigned)(coverage * 255.0 + 0.5);
			if (level > 255U)
				level = 255U;
			if (level == 0U)
				continue;
			quad = &quads[count];
			memset(quad, 0, sizeof(*quad));
			quad->left = columns[column];
			quad->top = rows[row];
			quad->right = columns[column + 1U];
			quad->bottom = rows[row + 1U];
			quad->color = color;
			quad->coverage = level;
			count++;
		}
	}

	/* Succeeded: the quads of the shape. */
	return count;
}

/*
 * Gives, in order and once each, the pixel sides where a row of pixels may
 * change its coverage: each side of the sides rounded down and up, held
 * from first to last (at most CANVAS_SHAPE_CUTS of them).
 */
static size_t
canvas_shape_cuts(
	const double *sides,
	size_t count,
	int first,
	int last,
	int cuts[CANVAS_SHAPE_CUTS])
{
	int value;
	size_t made;
	size_t side;
	size_t place;
	unsigned end;

	/* Each side, down and up, put in its place among the cuts unless it is there. */
	made = 0;
	for (side = 0; side < count; side++) {
		for (end = 0; end < 2U; end++) {
			value = end == 0U ? (int)floor(sides[side]) : (int)ceil(sides[side]);
			if (value < first)
				value = first;
			if (value > last)
				value = last;
			for (place = 0; place < made && cuts[place] < value; place++)
				continue;
			if (place < made && cuts[place] == value)
				continue;
			memmove(cuts + place + 1U, cuts + place, (made - place) * sizeof(*cuts));
			cuts[place] = value;
			made++;
		}
	}

	/* Succeeded: the cuts. */
	return made;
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
	struct canvas_layer layer;
	int32_t box_left;
	int32_t box_top;
	int32_t box_right;
	int32_t box_bottom;
	int kind;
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

	/* The canvas ready. */
	error = canvas_begin(surface, box_left, box_top, box_right, box_bottom, 0, note);
	if (error != 0) {
		*note = CANVAS_NOTE_NONE;
		return;
	}

	/* A color, or the colors taken away: the coverage itself. */
	if (shader == NULL) {
		kind = operation == CANVAS_OPERATION_CLEAR ? CANVAS_RUN_CLEAR : CANVAS_RUN_OVER;
		canvas_emit_coverage(surface, kind, color, shape);
		return;
	}

	/* A gradient or a pattern: its colors, drawn apart when the surface keeps a record. */
	error = canvas_layer_begin(surface, box_left, box_top, box_right, box_bottom, &layer);
	if (error != 0)
		return;
	canvas_output_clip(surface);
	canvas_composite_tiles(surface, operation, color, shader, shader_context, shape);
	canvas_layer_end(surface, &layer);
}

/*
 * Narrows the output to the box of a clip that is a rectangle of whole
 * pixels, which cuts the tiles of a shape.
 */
void
canvas_output_clip(
	struct canvas_surface *surface)
{
	const struct canvas_clip *clip;
	struct canvas_output *out;
	int left;
	int top;

	/* Another clip cut the shape itself; no clip cuts nothing. */
	clip = surface->state.clip;
	if (clip == NULL || !clip->plain)
		return;

	/* The output's corner moved into the box, and its far sides held in it. */
	out = &surface->out;
	left = out->left > clip->box[0] ? out->left : clip->box[0];
	top = out->top > clip->box[1] ? out->top : clip->box[1];
	out->pixels += (size_t)(top - out->top) * (size_t)out->stride + (size_t)(left - out->left);
	out->left = left;
	out->top = top;
	if (out->right > clip->box[2])
		out->right = clip->box[2];
	if (out->bottom > clip->box[3])
		out->bottom = clip->box[3];
}

/* Composites a shape's coverage into the output, the full tiles and the partly covered ones. */
void
canvas_composite_tiles(
	struct canvas_surface *surface,
	enum canvas_operation operation,
	uint32_t color,
	canvas_shader shader,
	void *shader_context,
	const struct vec_coverage *shape)
{
	size_t index;
	int32_t row;
	int32_t column;
	int32_t first;
	int32_t last;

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
