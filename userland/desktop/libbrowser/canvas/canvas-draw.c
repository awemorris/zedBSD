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
 * is.  A stroked path of horizontal and vertical lines is a set of such
 * rectangles, and is drawn the same way where drawing them one by one gives
 * what painting their union at once would.  Otherwise it is a shape of the path (canvas-path.c) and its coverage
 * is composited here too, cut by the clip, with the global alpha.
 */

#include "canvas/canvas.h"

#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/*
 * The most columns (or rows) where the pixels of a shape change coverage:
 * the two sides of the outer and of the inner rectangle, each rounded down
 * and up, and so the most quads it is cut into.
 */
#define CANVAS_SHAPE_CUTS	8U
#define CANVAS_SHAPE_QUADS	((CANVAS_SHAPE_CUTS - 1U) * (CANVAS_SHAPE_CUTS - 1U))

/* The most quads a rectangle without a hole is cut into: three columns by three rows. */
#define CANVAS_RECT_QUADS	9U

/* The most lines a stroke is drawn as rectangles with, and the most pairs of them looked at for one. */
#define CANVAS_SEGMENTS_MAX	4096U
#define CANVAS_SEGMENT_PAIRS	65536U

/*
 * The largest number of a gradient a GPU computes well enough in single
 * precision, and how near a pixel's centre (on each axis, in pixels) a radial
 * gradient's point of radius 0 may not be.
 */
#define CANVAS_GRADIENT_LIMIT	1.0e6f

/* The most a sampled picture's coordinates may be for single precision to read it as double precision does. */
#define CANVAS_SAMPLING_NEAR	65536.0f
#define CANVAS_APEX_NEAR	0.01

/* A rectangle by its edges, in canvas pixels (left <= right, top <= bottom). */
struct canvas_edges {
	double left;
	double top;
	double right;
	double bottom;
};

/*
 * The rectangle of a stroked line that is horizontal or vertical: its edges,
 * held near the canvas and cut by the clip's box, and the pixels of the
 * canvas they touch (left, top, right, bottom).
 */
struct canvas_segment {
	struct canvas_edges edges;
	int box[4];
	int vertical;
};

static void canvas_fill_rect_shape(struct canvas_surface *surface, double x, double y, double width, double height, int *note);
static void canvas_back_shading(struct canvas_surface *surface, const double rect[4], int *note);
static void canvas_stroke_rect_outline(struct canvas_surface *surface, double x, double y, double width, double height, int *note);
static void canvas_hold_edges(const struct canvas_surface *surface, const struct canvas_edges *edges, struct canvas_edges *held);
static int canvas_edges_box(const struct canvas_surface *surface, const struct canvas_edges *edges, int box[4]);
static size_t canvas_segment_count(const struct vec_path *path);
static int canvas_segments_read(const struct canvas_surface *surface, const struct vec_path *path, struct canvas_segment *segments, size_t *count);
static int canvas_segments_apart(struct canvas_segment *segments, size_t count, int opaque);
static int canvas_segment_order(const void *first, const void *second);
static int canvas_segment_end_apart(const struct canvas_segment *segment, const struct canvas_segment *other);
static int canvas_boxes_meet(const int first[4], const int second[4]);
static int canvas_edges_whole(const struct canvas_edges *edges);
static void canvas_draw_shape(struct canvas_surface *surface, enum canvas_operation operation, uint32_t color, const struct canvas_edges *outer, const struct canvas_edges *inner, int *note);
static size_t canvas_shape_quads(const struct canvas_surface *surface, uint32_t color, const struct canvas_edges *outer, const struct canvas_edges *inner, struct canvas_quad quads[CANVAS_SHAPE_QUADS]);
static size_t canvas_shape_cuts(const double *sides, size_t count, int first, int last, int cuts[CANVAS_SHAPE_CUTS]);
static uint32_t canvas_paint_pixel(uint32_t destination, uint32_t color, unsigned coverage);
static double canvas_overlap(double low, double high, int pixel);
static double canvas_clamp(double value, double low, double high);
static int canvas_rect_normalize(double *x, double *y, double *width, double *height);
static void canvas_clamp_box(struct canvas_edges *edges, const int box[4]);
static void canvas_map_edges(const struct vec_matrix *matrix, const double rect[4], struct canvas_edges *edges);
static int canvas_gradient_single(const struct vec_gradient *gradient);
static int canvas_record_shading(struct canvas_surface *surface, const struct canvas_shading *shading, const struct vec_coverage *shape);
static void canvas_composite_pixels(struct canvas_surface *surface, enum canvas_operation operation, uint32_t color, canvas_shader shader, void *shader_context, int left, int top, int right, int bottom, const unsigned char *alpha, int stride);

/*
 * Fills a rectangle with the fill color (fillRect).  A rectangle with a
 * side of no length paints nothing, which a compositing that changes every
 * pixel of the clip takes as a drawing; one with a value that is not a
 * number is no drawing.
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
	struct canvas_apart apart;
	int finite;
	int drawn;

	/* The values are numbers. */
	*note = CANVAS_NOTE_NONE;
	finite = isfinite(x) && isfinite(y) && isfinite(width) && isfinite(height);
	if (!finite)
		return;

	/* The rectangle, by the compositing. */
	drawn = canvas_apart_begin(surface, &apart, &surface->state.fill);
	if (!drawn)
		return;
	canvas_fill_rect_shape(surface, x, y, width, height, note);
	canvas_apart_end(surface, &apart, note);
}

/* Fills the rectangle of fillRect. */
static void
canvas_fill_rect_shape(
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
	int backed;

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
		canvas_back_shading(surface, rect, &backed);
		canvas_paint_rects(surface, CANVAS_OPERATION_PAINT, &surface->state.fill, rect, NULL, note);
		if (backed > *note)
			*note = backed;
		return;
	}

	/* The paint, over the pixels. */
	canvas_map_edges(&surface->state.matrix, rect, &outer);
	canvas_draw_shape(surface, CANVAS_OPERATION_PAINT, canvas_fade(surface->state.fill.color, surface->state.global_alpha), &outer, NULL, note);
}

/*
 * Where a gradient or a pattern is about to fill the whole of a canvas that
 * keeps a record, opaque: paints the canvas opaque black first, which starts the
 * record there (or drops what it held, or counts down the wait after a
 * settling), the fill going over it.  The pixels end the same.  *note is
 * what that painting changed (CANVAS_NOTE_NONE when nothing was painted).
 */
static void
canvas_back_shading(
	struct canvas_surface *surface,
	const double rect[4],
	int *note)
{
	struct canvas_source *source;
	const struct canvas_clip *clip;
	struct canvas_shading shading;
	struct canvas_edges outer;
	canvas_shader shader;
	int painted;
	int repeats;
	int may;
	int error;

	/* Gradients and patterns kept, drawn on the canvas as they are, over every pixel of it (a radial gradient may miss some). */
	*note = CANVAS_NOTE_NONE;
	source = surface->state.fill.source;
	if (source == NULL || source->kind == CANVAS_SOURCE_RADIAL)
		return;
	repeats = source->repeat_x && source->repeat_y;
	if (source->kind == CANVAS_SOURCE_PATTERN && !repeats)
		return;
	if (surface->spares == NULL || !surface->spares->fills || surface->apart != NULL)
		return;
	if (!canvas_is_axis_aligned(&surface->state) || !(surface->state.global_alpha >= 1.0))
		return;
	canvas_map_edges(&surface->state.matrix, rect, &outer);
	if (!(outer.left <= 0.0 && outer.top <= 0.0 && outer.right >= (double)surface->width && outer.bottom >= (double)surface->height))
		return;
	clip = surface->state.clip;
	if (clip != NULL && (!clip->plain || clip->box[0] > 0 || clip->box[1] > 0 || clip->box[2] < surface->width || clip->box[3] < surface->height))
		return;
	may = canvas_may_record(surface);
	if (!may)
		return;

	/* One whose every color is opaque, that the record keeps as it is. */
	canvas_shading_init(&shading);
	error = canvas_paint_shader(surface, &surface->state.fill, &shading, &shader);
	painted = 0;
	if (error == 0 && !shading.empty) {
		if (source->kind == CANVAS_SOURCE_PATTERN) {
			painted = canvas_source_opaque(source);
			if (painted)
				painted = canvas_picture_fits(surface, &source->image, shading.sampling.part);
			if (painted)
				painted = canvas_sampling_near(surface, &shading.sampling);
		} else if (shading.ramp != NULL && shading.ramp->opaque) {
			painted = canvas_gradient_single(&shading.gradient);
		}
	}
	canvas_shading_release(&shading);
	if (!painted)
		return;

	/* The black under it, over the whole canvas. */
	canvas_draw_shape(surface, CANVAS_OPERATION_PAINT, 0xff000000U, &outer, NULL, note);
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
	struct canvas_apart apart;
	int finite;
	int drawn;

	/* A value that is not a number, or both sides of no length, is no drawing. */
	*note = CANVAS_NOTE_NONE;
	finite = isfinite(x) && isfinite(y) && isfinite(width) && isfinite(height);
	if (!finite)
		return;
	if (width == 0.0 && height == 0.0)
		return;

	/* The outline, by the compositing. */
	drawn = canvas_apart_begin(surface, &apart, &surface->state.stroke);
	if (!drawn)
		return;
	canvas_stroke_rect_outline(surface, x, y, width, height, note);
	canvas_apart_end(surface, &apart, note);
}

/* Strokes the outline of strokeRect. */
static void
canvas_stroke_rect_outline(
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
 * Draws the stroke of a path of horizontal and vertical lines as the
 * rectangles the lines are, the way fillRect draws them, when that gives what
 * the stroke of the path as one shape gives.  Returns 1 when the stroke has
 * been drawn (or there is nothing to draw), 0 when it must be drawn as a
 * shape of the path, with the surface unchanged.
 */
int
canvas_stroke_segments(
	struct canvas_surface *surface,
	const struct vec_path *path,
	int *note)
{
	const struct canvas_state *state;
	struct canvas_segment *segments;
	struct canvas_quad quads[CANVAS_SHAPE_QUADS];
	struct canvas_quad *all;
	uint32_t color;
	size_t lines;
	size_t count;
	size_t made;
	size_t total;
	size_t index;
	int box[4];
	int usable;
	int apart;
	int error;

	/* A color, unbroken, over axes the transform does not turn, with ends that add nothing but length. */
	state = &surface->state;
	*note = CANVAS_NOTE_NONE;
	if (!canvas_is_axis_aligned(state) || state->stroke.source != NULL || state->dash_count != 0U)
		return 0;
	if (state->line_cap != VEC_CAP_BUTT && state->line_cap != VEC_CAP_SQUARE)
		return 0;
	if (!(state->line_width > 0.0f) || !isfinite(state->line_width))
		return 0;
	if (state->matrix.a == 0.0f || state->matrix.d == 0.0f)
		return 0;
	if (!isfinite(state->matrix.a) || !isfinite(state->matrix.d) || !isfinite(state->matrix.e) || !isfinite(state->matrix.f))
		return 0;

	/* The path is moves, each with one line at most. */
	lines = canvas_segment_count(path);
	if (lines == 0U || lines > CANVAS_SEGMENTS_MAX)
		return 0;
	color = canvas_fade(state->stroke.color, state->global_alpha);

	/* The rectangles of the lines, and the room for their quads. */
	segments = malloc(lines * sizeof(*segments));
	all = malloc(lines * CANVAS_RECT_QUADS * sizeof(*all));
	if (segments == NULL || all == NULL) {
		free(segments);
		free(all);
		return 0;
	}
	count = 0;
	usable = canvas_segments_read(surface, path, segments, &count);
	if (!usable) {
		free(segments);
		free(all);
		return 0;
	}

	/* A color that shows nothing, or lines that all lie beside the canvas, draw nothing. */
	if (count == 0U || (color >> 24) == 0U) {
		free(segments);
		free(all);
		return 1;
	}

	/* The quads, in the path's order, and the box of them all. */
	total = 0;
	box[0] = segments[0].box[0];
	box[1] = segments[0].box[1];
	box[2] = segments[0].box[2];
	box[3] = segments[0].box[3];
	for (index = 0; index < count; index++) {
		made = canvas_shape_quads(surface, color, &segments[index].edges, NULL, quads);
		memcpy(all + total, quads, made * sizeof(*all));
		total += made;
		if (segments[index].box[0] < box[0])
			box[0] = segments[index].box[0];
		if (segments[index].box[1] < box[1])
			box[1] = segments[index].box[1];
		if (segments[index].box[2] > box[2])
			box[2] = segments[index].box[2];
		if (segments[index].box[3] > box[3])
			box[3] = segments[index].box[3];
	}

	/* Painted one by one only where that gives what the union painted once would. */
	apart = canvas_segments_apart(segments, count, (color >> 24) == 0xffU);
	free(segments);
	if (!apart) {
		free(all);
		return 0;
	}

	/* The canvas ready, and all the quads at once; a canvas without pixels draws nothing. */
	error = canvas_begin(surface, box[0], box[1], box[2], box[3], 0, note);
	if (error != 0) {
		*note = CANVAS_NOTE_NONE;
		free(all);
		return 1;
	}
	canvas_emit_quads(surface, CANVAS_RUN_OVER, all, total, NULL, 0);
	free(all);
	return 1;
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

	/* The edges as they are drawn. */
	canvas_hold_edges(surface, outer, &clipped_outer);
	if (inner != NULL)
		canvas_hold_edges(surface, inner, &clipped_inner);
	clip = surface->state.clip;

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
 * Holds a rectangle's edges near the canvas (what is beyond a pixel outside it
 * makes no difference inside) and cuts them by the clip, a box of whole pixels
 * being the only kind the rectangles' way takes.
 */
static void
canvas_hold_edges(
	const struct canvas_surface *surface,
	const struct canvas_edges *edges,
	struct canvas_edges *held)
{
	const struct canvas_clip *clip;

	/* Near the canvas. */
	held->left = canvas_clamp(edges->left, -1.0, (double)surface->width + 1.0);
	held->right = canvas_clamp(edges->right, -1.0, (double)surface->width + 1.0);
	held->top = canvas_clamp(edges->top, -1.0, (double)surface->height + 1.0);
	held->bottom = canvas_clamp(edges->bottom, -1.0, (double)surface->height + 1.0);

	/* Inside the clip's box. */
	clip = surface->state.clip;
	if (clip != NULL)
		canvas_clamp_box(held, clip->box);
}

/*
 * Gives the pixels of the canvas a rectangle's held edges touch.  Returns 0
 * when they touch none.
 */
static int
canvas_edges_box(
	const struct canvas_surface *surface,
	const struct canvas_edges *edges,
	int box[4])
{
	/* A rectangle without area touches no pixel. */
	if (edges->right <= edges->left || edges->bottom <= edges->top)
		return 0;

	/* The pixels, cut to the canvas. */
	box[0] = (int)floor(edges->left);
	box[1] = (int)floor(edges->top);
	box[2] = (int)ceil(edges->right);
	box[3] = (int)ceil(edges->bottom);
	if (box[0] < 0)
		box[0] = 0;
	if (box[1] < 0)
		box[1] = 0;
	if (box[2] > surface->width)
		box[2] = surface->width;
	if (box[3] > surface->height)
		box[3] = surface->height;
	return box[0] < box[2] && box[1] < box[3];
}

/*
 * Counts the lines of a path that is moves each with one line at most, without
 * curves or closes.  Returns 0 for any other path and for one without lines.
 */
static size_t
canvas_segment_count(
	const struct vec_path *path)
{
	size_t lines;
	size_t index;
	unsigned verb;
	unsigned before;

	/* A path that failed is nothing to draw from. */
	if (path->error != 0)
		return 0;

	/* Each line right after a move. */
	lines = 0;
	before = VEC_VERB_CLOSE;
	for (index = 0; index < path->verb_count; index++) {
		verb = path->verbs[index];
		if (verb == VEC_VERB_LINE && before == VEC_VERB_MOVE)
			lines++;
		else if (verb != VEC_VERB_MOVE)
			return 0;
		before = verb;
	}

	/* Succeeded: the lines. */
	return lines;
}

/*
 * Reads the rectangles of the path's lines (canvas_segment_count has checked
 * the verbs) into segments, leaving out those of no length and those beside
 * the canvas.  Returns 0 when a line is neither horizontal nor vertical.
 */
static int
canvas_segments_read(
	const struct canvas_surface *surface,
	const struct vec_path *path,
	struct canvas_segment *segments,
	size_t *count)
{
	struct canvas_segment *segment;
	struct canvas_edges edges;
	const struct vec_point *start;
	const struct vec_point *end;
	double across_x;
	double across_y;
	double along_x;
	double along_y;
	size_t index;
	size_t point;
	int usable;

	/* How far the line's width reaches to the side, and how far a square end reaches past the line. */
	across_x = (double)surface->state.line_width * fabs((double)surface->state.matrix.a) / 2.0;
	across_y = (double)surface->state.line_width * fabs((double)surface->state.matrix.d) / 2.0;
	along_x = surface->state.line_cap == VEC_CAP_SQUARE ? across_x : 0.0;
	along_y = surface->state.line_cap == VEC_CAP_SQUARE ? across_y : 0.0;

	/* Each line: its start is the point before it. */
	*count = 0;
	point = 0;
	for (index = 0; index < path->verb_count; index++) {
		if (path->verbs[index] != VEC_VERB_LINE) {
			point++;
			continue;
		}
		start = &path->points[point - 1U];
		end = &path->points[point];
		point++;
		if (!isfinite(start->x) || !isfinite(start->y) || !isfinite(end->x) || !isfinite(end->y))
			return 0;
		if (start->x != end->x && start->y != end->y)
			return 0;
		if (start->x == end->x && start->y == end->y)
			continue;

		/* The rectangle: the width across the line, the square ends along it. */
		segment = &segments[*count];
		segment->vertical = start->x == end->x;
		if (segment->vertical) {
			edges.left = (double)start->x - across_x;
			edges.right = (double)start->x + across_x;
			edges.top = (double)(start->y < end->y ? start->y : end->y) - along_y;
			edges.bottom = (double)(start->y < end->y ? end->y : start->y) + along_y;
		} else {
			edges.left = (double)(start->x < end->x ? start->x : end->x) - along_x;
			edges.right = (double)(start->x < end->x ? end->x : start->x) + along_x;
			edges.top = (double)start->y - across_y;
			edges.bottom = (double)start->y + across_y;
		}

		/* A line beside the canvas draws nothing. */
		canvas_hold_edges(surface, &edges, &segment->edges);
		usable = canvas_edges_box(surface, &segment->edges, segment->box);
		if (usable)
			(*count)++;
	}

	/* Succeeded: the rectangles. */
	return 1;
}

/*
 * Tells whether painting the lines one by one gives what painting their union
 * once would (the lines are sorted here).  Where two rectangles share a pixel,
 * an opaque color painted twice covers the union only when the two cross at
 * right angles with no end of either inside the pixel, or when both are of
 * whole pixels; a color with transparency never does.  A stroke whose pairs
 * are too many to look at counts as one that does not.
 */
static int
canvas_segments_apart(
	struct canvas_segment *segments,
	size_t count,
	int opaque)
{
	const struct canvas_segment *segment;
	const struct canvas_segment *other;
	size_t pairs;
	size_t across;
	size_t index;
	size_t next;
	int meet;
	int apart;

	/* The horizontal lines first and then the vertical ones, each in order of the first row or column they touch. */
	qsort(segments, count, sizeof(*segments), canvas_segment_order);
	for (across = 0; across < count && !segments[across].vertical; across++)
		continue;

	/* Lines along one another: only those that start before one ends can share a pixel with it. */
	pairs = 0;
	for (index = 0; index < count; index++) {
		segment = &segments[index];
		for (next = index + 1U; next < count; next++) {
			other = &segments[next];
			if (other->vertical != segment->vertical)
				break;
			if (segment->vertical && other->box[0] >= segment->box[2])
				break;
			if (!segment->vertical && other->box[1] >= segment->box[3])
				break;
			if (++pairs > CANVAS_SEGMENT_PAIRS)
				return 0;
			meet = canvas_boxes_meet(segment->box, other->box);
			if (!meet)
				continue;
			if (!opaque || !canvas_edges_whole(&segment->edges) || !canvas_edges_whole(&other->edges))
				return 0;
		}
	}

	/* Lines across one another: a color with transparency must not share a pixel at all. */
	if (!opaque) {
		for (index = 0; index < across; index++) {
			for (next = across; next < count; next++) {
				if (++pairs > CANVAS_SEGMENT_PAIRS)
					return 0;
				meet = canvas_boxes_meet(segments[index].box, segments[next].box);
				if (meet)
					return 0;
			}
		}
		return 1;
	}

	/* An opaque color: a line that ends inside a pixel must not meet a line across it there. */
	for (index = 0; index < count; index++) {
		segment = &segments[index];
		if (segment->vertical) {
			if (segment->edges.top == floor(segment->edges.top) && segment->edges.bottom == floor(segment->edges.bottom))
				continue;
			next = 0;
		} else {
			if (segment->edges.left == floor(segment->edges.left) && segment->edges.right == floor(segment->edges.right))
				continue;
			next = across;
		}
		for (; next < count && segments[next].vertical != segment->vertical; next++) {
			if (++pairs > CANVAS_SEGMENT_PAIRS)
				return 0;
			apart = canvas_segment_end_apart(segment, &segments[next]);
			if (!apart)
				return 0;
		}
	}

	/* Succeeded: one by one is the same. */
	return 1;
}

/* Orders the horizontal lines before the vertical ones, each by the first row or column they touch. */
static int
canvas_segment_order(
	const void *first,
	const void *second)
{
	const struct canvas_segment *one;
	const struct canvas_segment *two;
	int start_one;
	int start_two;

	/* By direction, then by where they start. */
	one = first;
	two = second;
	if (one->vertical != two->vertical)
		return one->vertical - two->vertical;
	start_one = one->vertical ? one->box[0] : one->box[1];
	start_two = two->vertical ? two->box[0] : two->box[1];
	return (start_one > start_two) - (start_one < start_two);
}

/*
 * Tells whether a line across another keeps clear of the other's ends: no
 * pixel they share holds an end that lies inside it.
 */
static int
canvas_segment_end_apart(
	const struct canvas_segment *segment,
	const struct canvas_segment *other)
{
	double ends[2];
	int low;
	int high;
	int pixel;
	int meet;
	unsigned end;

	/* Lines that share no pixel need no look at their ends. */
	meet = canvas_boxes_meet(segment->box, other->box);
	if (!meet)
		return 1;

	/* The line's two ends along its length, and the columns or rows of the other. */
	if (segment->vertical) {
		ends[0] = segment->edges.top;
		ends[1] = segment->edges.bottom;
		low = other->box[1];
		high = other->box[3];
	} else {
		ends[0] = segment->edges.left;
		ends[1] = segment->edges.right;
		low = other->box[0];
		high = other->box[2];
	}

	/* An end inside a pixel the other touches. */
	for (end = 0; end < 2U; end++) {
		if (ends[end] == floor(ends[end]))
			continue;
		pixel = (int)floor(ends[end]);
		if (pixel >= low && pixel < high)
			return 0;
	}

	/* Succeeded: the ends are clear. */
	return 1;
}

/* Tells whether two boxes of pixels share one. */
static int
canvas_boxes_meet(
	const int first[4],
	const int second[4])
{
	return first[0] < second[2] && second[0] < first[2] && first[1] < second[3] && second[1] < first[3];
}

/* Tells whether a rectangle's edges all lie on sides of pixels. */
static int
canvas_edges_whole(
	const struct canvas_edges *edges)
{
	return edges->left == floor(edges->left) && edges->top == floor(edges->top) && edges->right == floor(edges->right) && edges->bottom == floor(edges->bottom);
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
	struct canvas_fill *fill,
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
	int drawn;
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

	/* A picture the caller made a fill of: a record keeps the fill in place of its colors, or becomes pixels drawn into. */
	if (fill != NULL && surface->log != NULL) {
		error = canvas_emit_fill(surface, fill, shape);
		if (error == 0)
			return;
		(void)canvas_settle(surface);
	}

	/* A gradient or a pattern, for a record that keeps them: what it paints from, not its colors. */
	if (surface->log != NULL && shader == canvas_shading_color) {
		drawn = canvas_record_shading(surface, shader_context, shape);
		if (drawn)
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
 * Tells whether a sampled picture's numbers are small enough for single
 * precision to read it as double precision does: the points the centres of
 * the canvas's corner pixels map to (the map is linear, so that the others
 * are between them).
 */
int
canvas_sampling_near(
	const struct canvas_surface *surface,
	const struct canvas_sampling *sampling)
{
	struct vec_point point;
	double u;
	double v;
	int corner;

	/* Each corner pixel's centre in the picture's pixels. */
	for (corner = 0; corner < 4; corner++) {
		point.x = 0.5f;
		if ((corner & 1) != 0)
			point.x = (float)surface->width - 0.5f;
		point.y = 0.5f;
		if ((corner >> 1) != 0)
			point.y = (float)surface->height - 0.5f;
		point = vec_matrix_apply(&sampling->inverse, point);
		u = (double)point.x;
		v = (double)point.y;

		/* A picture drawn in a rectangle: the point of the user's space taken into the picture. */
		if (sampling->held) {
			u = sampling->sx + (u - sampling->dx) / sampling->scale_x;
			v = sampling->sy + (v - sampling->dy) / sampling->scale_y;
		}

		if (!(fabs(u) <= (double)CANVAS_SAMPLING_NEAR) || !(fabs(v) <= (double)CANVAS_SAMPLING_NEAR))
			return 0;
	}

	/* Succeeded: every point is near. */
	return 1;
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
 * Tells whether a gradient's colors come out the same in the single precision
 * a GPU computes them in: its numbers are not too large, and a radial one's
 * cone has no point of radius 0 at a pixel's centre (there the radius rounds
 * to 0 and the pixel would not be painted).
 */
static int
canvas_gradient_single(
	const struct vec_gradient *gradient)
{
	const struct vec_matrix *matrix;
	float numbers[12];
	double change;
	double turn;
	double apex_x;
	double apex_y;
	double determinant;
	double x;
	double y;
	size_t count;
	size_t index;

	/* Its numbers, of the matrix and of the kind. */
	matrix = &gradient->to_gradient;
	numbers[0] = matrix->a;
	numbers[1] = matrix->b;
	numbers[2] = matrix->c;
	numbers[3] = matrix->d;
	numbers[4] = matrix->e;
	numbers[5] = matrix->f;
	count = 6U;
	if (gradient->kind == VEC_GRADIENT_LINEAR) {
		numbers[count++] = gradient->start.x;
		numbers[count++] = gradient->start.y;
		numbers[count++] = gradient->end.x;
		numbers[count++] = gradient->end.y;
	} else if (gradient->kind == VEC_GRADIENT_RADIAL) {
		numbers[count++] = gradient->focal.x;
		numbers[count++] = gradient->focal.y;
		numbers[count++] = gradient->focal_radius;
		numbers[count++] = gradient->center.x;
		numbers[count++] = gradient->center.y;
		numbers[count++] = gradient->radius;
	} else {
		numbers[count++] = gradient->center.x;
		numbers[count++] = gradient->center.y;
		numbers[count++] = gradient->start_angle;
	}
	for (index = 0; index < count; index++) {
		if (!(fabsf(numbers[index]) <= CANVAS_GRADIENT_LIMIT))
			return 0;
	}

	/* The cone's point of radius 0, when it has one, taken back to the canvas's pixels. */
	if (gradient->kind != VEC_GRADIENT_RADIAL)
		return 1;
	change = (double)gradient->radius - (double)gradient->focal_radius;
	determinant = (double)matrix->a * (double)matrix->d - (double)matrix->b * (double)matrix->c;
	if (change == 0.0 || determinant == 0.0)
		return 1;
	turn = -(double)gradient->focal_radius / change;
	apex_x = (double)gradient->focal.x + turn * ((double)gradient->center.x - (double)gradient->focal.x) - (double)matrix->e;
	apex_y = (double)gradient->focal.y + turn * ((double)gradient->center.y - (double)gradient->focal.y) - (double)matrix->f;
	x = ((double)matrix->d * apex_x - (double)matrix->c * apex_y) / determinant;
	y = ((double)matrix->a * apex_y - (double)matrix->b * apex_x) / determinant;
	if (fabs(x - floor(x) - 0.5) < CANVAS_APEX_NEAR && fabs(y - floor(y) - 0.5) < CANVAS_APEX_NEAR)
		return 0;

	/* Succeeded: single precision paints it. */
	return 1;
}

/*
 * Records a shape painted by a gradient or a pattern as what it paints from,
 * when the canvases of the page keep them so: 1 when the record holds it (or
 * it paints nowhere), 0 when the caller is to draw it (not kept, one a GPU
 * would paint otherwise, or a record that could not take it and was drawn
 * into pixels).
 */
static int
canvas_record_shading(
	struct canvas_surface *surface,
	const struct canvas_shading *shading,
	const struct vec_coverage *shape)
{
	const struct canvas_source *source;
	struct canvas_fill *fill;
	int single;
	int fits;
	int near;
	int error;

	/* Only where the page keeps them. */
	if (surface->spares == NULL || !surface->spares->fills)
		return 0;
	source = shading->source;
	if (source == NULL)
		return 0;

	/* A gradient that paints nowhere adds nothing. */
	if (shading->empty)
		return 1;

	/* The fill of a pattern's picture, or of a gradient; one a GPU would paint otherwise is drawn apart. */
	if (source->kind == CANVAS_SOURCE_PATTERN) {
		fits = canvas_picture_fits(surface, &source->image, shading->sampling.part);
		if (!fits)
			return 0;
		near = canvas_sampling_near(surface, &shading->sampling);
		if (!near)
			return 0;
		fill = canvas_fill_create_picture(&source->image, source->image.width, source->image.height, &shading->sampling, surface->state.global_alpha);
	} else {
		single = canvas_gradient_single(&shading->gradient);
		if (!single)
			return 0;
		fill = canvas_fill_create(&shading->gradient, surface->state.global_alpha, shading->ramp);
	}

	/* The fill into the record. */
	if (fill != NULL) {
		error = canvas_emit_fill(surface, fill, shape);
		canvas_fill_release(fill);
		if (error == 0)
			return 1;
	}

	/* Out of memory: the record into pixels, which the caller draws into. */
	(void)canvas_settle(surface);
	return 0;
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
	const struct canvas_shading *gradient;
	uint32_t colors[CANVAS_GRADIENT_SPAN];
	uint32_t *pixels;
	uint32_t source;
	unsigned level;
	int origin_left;
	int origin_top;
	int row;
	int column;
	int place;
	int count;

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

	/* A gradient gives its colors a run of pixels at a time, which costs less than each alone. */
	gradient = NULL;
	if (shader == canvas_shading_color) {
		gradient = shader_context;
		if (gradient->empty || gradient->ramp == NULL)
			gradient = NULL;
	}

	/* Otherwise each pixel, painted or cleared by its coverage; an opaque color covering one wholly replaces it. */
	for (row = top; row < bottom; row++) {
		pixels = out->pixels + (size_t)(row - out->top) * (size_t)out->stride;
		for (column = left; column < right; column++) {
			/* The colors of the next run. */
			place = (column - left) % CANVAS_GRADIENT_SPAN;
			if (gradient != NULL && place == 0) {
				count = right - column;
				if (count > CANVAS_GRADIENT_SPAN)
					count = CANVAS_GRADIENT_SPAN;
				canvas_gradient_colors(&gradient->gradient, gradient->ramp, column, row, count, colors);
			}

			/* How much of the pixel is covered, and its color over it. */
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
				if (gradient != NULL)
					source = colors[place];
				else
					source = shader(shader_context, column, row);
				source = canvas_fade(source, surface->state.global_alpha);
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
