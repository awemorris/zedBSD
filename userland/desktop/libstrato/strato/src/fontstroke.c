/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * StratoHAL
 * Font outline stroking
 */

/*-
 * SPDX-License-Identifier: Zlib
 *
 * Copyright (C) 2026 Awe Morris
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
 *      claim that you wrote the original software. If you use this software
 *      in a product, an acknowledgment in the product documentation would be
 *      appreciated but is not required.
 * 2. Altered source versions must be plainly marked as such, and must not
 *      misrepresented as being the original software.
 * 3. This notice may not be removed or altered from any source distribution.
 */

/*
 * Distance-field stroke rasterizer for TrueType and CFF glyph outlines.
 *
 * Every contour is flattened into line segments, and each pixel stores the
 * minimum squared distance from its center to any segment within an expanded
 * bounding rectangle.  Coverage is clamp(radius - d + 0.5, 0, 1), then
 * combined with the filled glyph body by taking the maximum at each pixel.
 */

#include "fontstroke.h"

#include <errno.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

/* Maximum number of line segments emitted for a single quadratic curve. */
#define STROKE_QUADRATIC_MAX_STEPS	16U

/* Maximum deviation permitted between a quadratic curve and its segments, in pixels. */
#define STROKE_FLATNESS_TOLERANCE	0.1f

/* Maximum coordinate reach accepted from an outline before overflow guard triggers. */
#define STROKE_COORD_LIMIT		1073741824.0f

static int validate_outline_contours(const struct truetype_glyph_outline *outline);
static int compute_outline_box(const struct truetype_glyph_outline *outline, float scale, unsigned pad, struct truetype_glyph *box);
static int compute_body_padded_box(const struct truetype_glyph *body_box, unsigned pad, struct truetype_glyph *box);
static void rasterize_outline_distances(const struct truetype_glyph_outline *outline, float scale, float radius, const struct truetype_glyph *box, float *min_dist2);
static void trace_contour_distances(const struct truetype_outline_point *points, unsigned first, unsigned last, float scale, float radius, const struct truetype_glyph *box, float *min_dist2);
static void emit_quadratic_distances(struct truetype_outline_point start, struct truetype_outline_point control, struct truetype_outline_point end, float radius, const struct truetype_glyph *box, float *min_dist2);
static void update_segment_dist2(float *min_dist2, const struct truetype_glyph *box, float radius, float ax, float ay, float bx, float by);
static void write_stroke_bitmap(const float *min_dist2, float radius, const struct truetype_glyph *box, const struct truetype_glyph *body_box, const unsigned char *body_bitmap, size_t body_stride, unsigned char *bitmap, size_t stride);

/*
 * Renders a glyph's outline stroke merged with its filled body.
 *
 * When bitmap is NULL, only box is computed and validated.
 */
int
strato_font_stroke(
	struct truetype_face *face,
	unsigned glyph,
	int pixels,
	float radius,
	struct truetype_glyph *box,
	unsigned char *bitmap,
	size_t stride,
	size_t size)
{
	struct truetype_design_metrics dm;
	struct truetype_glyph body_box;
	struct truetype_glyph_outline outline;
	unsigned char *body_bitmap;
	size_t body_size;
	float scale;
	unsigned pad;
	int error;

	/* Rejects invalid parameters and non-finite or out-of-range radii. */
	if (face == NULL || box == NULL || pixels <= 0)
		return EINVAL;
	if (radius < 0.0f || radius != radius ||
	    radius > (float)STRATO_FONT_STROKE_MAX_DIM)
		return EINVAL;

	/* Selects the requested pixel size on the face. */
	error = truetype_set_pixel_size(face, (unsigned)pixels);
	if (error != 0)
		return error;

	/* Reads the font's units per em to scale design coordinates to pixels. */
	error = truetype_design_metrics(face, &dm);
	if (error != 0)
		return error;

	if (dm.units_per_em == 0U)
		return EINVAL;

	scale = (float)pixels / (float)dm.units_per_em;

	/* Measures the unstroked glyph box to expand it by the stroke radius. */
	error = truetype_glyph_metrics(face, glyph, &body_box);
	if (error != 0)
		return error;

	/* Handles a glyph with no visible area, such as a space. */
	if (body_box.width == 0U || body_box.height == 0U) {
		box->width = 0U;
		box->height = 0U;
		box->left = 0;
		box->top = 0;
		box->advance = body_box.advance;
		return 0;
	}

	/* Computes the padded output box and checks the 4096 px limit. */
	pad = (unsigned)ceilf(radius);
	error = compute_body_padded_box(&body_box, pad, box);
	if (error != 0)
		return error;

	/* Returns the box alone when no output bitmap is supplied. */
	if (bitmap == NULL)
		return 0;

	/* Validates the caller's bitmap stride and capacity against the output box. */
	if (stride < (size_t)box->width ||
	    size / stride < (size_t)box->height)
		return EINVAL;

	/* Queries the outline's point and contour counts first. */
	memset(&outline, 0, sizeof(outline));
	error = truetype_glyph_outline(face, glyph, &outline);
	if (error != 0 && error != ENOSPC)
		return error;

	/* Handles an outline that unexpectedly reports no points. */
	if (outline.point_count == 0U || outline.contour_count == 0U) {
		box->width = 0U;
		box->height = 0U;
		box->left = 0;
		box->top = 0;
		box->advance = body_box.advance;
		return 0;
	}

	/* Allocates exact buffers for the outline points and contour endpoints. */
	outline.points = malloc((size_t)outline.point_count * sizeof(*outline.points));
	if (outline.points == NULL)
		return ENOMEM;

	outline.contour_ends = malloc((size_t)outline.contour_count * sizeof(*outline.contour_ends));
	if (outline.contour_ends == NULL) {
		free(outline.points);
		return ENOMEM;
	}

	outline.point_capacity = outline.point_count;
	outline.contour_capacity = outline.contour_count;

	/* Reads the outline points and contour endpoints. */
	error = truetype_glyph_outline(face, glyph, &outline);
	if (error != 0) {
		free(outline.contour_ends);
		free(outline.points);
		return error;
	}

	/* Allocates and rasterizes the glyph body for max compositing. */
	body_size = (size_t)body_box.width * (size_t)body_box.height;
	body_bitmap = malloc(body_size);
	if (body_bitmap == NULL) {
		free(outline.contour_ends);
		free(outline.points);
		return ENOMEM;
	}

	error = truetype_render_glyph(face,
				      glyph,
				      &body_box,
				      body_bitmap,
				      (size_t)body_box.width,
				      body_size);
	if (error != 0) {
		free(body_bitmap);
		free(outline.contour_ends);
		free(outline.points);
		return error;
	}

	/* Rasterizes the stroke distance field and merges it with the body. */
	error = strato_font_stroke_outline(&outline,
					   scale,
					   radius,
					   &body_box,
					   body_bitmap,
					   (size_t)body_box.width,
					   box,
					   bitmap,
					   stride,
					   size);

	free(body_bitmap);
	free(outline.contour_ends);
	free(outline.points);

	/* Reports the stroke rasterization result. */
	return error;
}

/*
 * Renders a stroke from an explicit outline scaled by scale into pixels.
 *
 * When body_box and body_bitmap are non-NULL, the body coverage is merged
 * using the maximum of stroke and body coverage.
 */
int
strato_font_stroke_outline(
	const struct truetype_glyph_outline *outline,
	float scale,
	float radius,
	const struct truetype_glyph *body_box,
	const unsigned char *body_bitmap,
	size_t body_stride,
	struct truetype_glyph *box,
	unsigned char *bitmap,
	size_t stride,
	size_t size)
{
	float *min_dist2;
	size_t pixel_count;
	size_t i;
	float limit2;
	unsigned pad;
	int error;

	/* Rejects invalid pointers, non-positive scales, and invalid radii. */
	if (outline == NULL || box == NULL)
		return EINVAL;
	if (scale <= 0.0f || scale != scale)
		return EINVAL;
	if (radius < 0.0f || radius != radius ||
	    radius > (float)STRATO_FONT_STROKE_MAX_DIM)
		return EINVAL;
	if (outline->contour_count > 0U && outline->contour_ends == NULL)
		return EINVAL;
	if (outline->point_count > 0U && outline->points == NULL)
		return EINVAL;
	if (body_bitmap != NULL && body_box == NULL)
		return EINVAL;

	/* Handles an empty outline with no contours or points. */
	if (outline->point_count == 0U || outline->contour_count == 0U) {
		box->width = 0U;
		box->height = 0U;
		box->left = 0;
		box->top = 0;
		if (body_box != NULL)
			box->advance = body_box->advance;
		else
			box->advance = (int)floorf((float)outline->advance * scale + 0.5f);
		return 0;
	}

	/* Validates that every contour's end index is monotonically in range. */
	error = validate_outline_contours(outline);
	if (error != 0)
		return error;

	/* Computes the output bounding box from the body box or outline bounds. */
	pad = (unsigned)ceilf(radius);
	if (body_box != NULL) {
		if (body_box->width == 0U || body_box->height == 0U) {
			box->width = 0U;
			box->height = 0U;
			box->left = 0;
			box->top = 0;
			box->advance = body_box->advance;
			return 0;
		}
		error = compute_body_padded_box(body_box, pad, box);
	} else {
		error = compute_outline_box(outline, scale, pad, box);
	}

	/* Propagates box computation or size-limit errors. */
	if (error != 0)
		return error;

	/* Returns the box alone when no output bitmap is supplied. */
	if (bitmap == NULL)
		return 0;

	/* Handles a zero-area output box. */
	if (box->width == 0U || box->height == 0U)
		return 0;

	/* Validates the caller's bitmap stride and capacity. */
	if (stride < (size_t)box->width ||
	    size / stride < (size_t)box->height)
		return EINVAL;

	/* Allocates the per-pixel minimum squared distance buffer. */
	pixel_count = (size_t)box->width * (size_t)box->height;
	min_dist2 = malloc(pixel_count * sizeof(*min_dist2));
	if (min_dist2 == NULL)
		return ENOMEM;

	/* Initializes every pixel's squared distance past the stroke cutoff. */
	limit2 = (radius + 1.0f) * (radius + 1.0f);
	for (i = 0; i < pixel_count; i++)
		min_dist2[i] = limit2;

	/* Computes minimum squared distances from every contour segment. */
	rasterize_outline_distances(outline, scale, radius, box, min_dist2);

	/* Converts distances to coverage and merges the glyph body if provided. */
	write_stroke_bitmap(min_dist2,
			    radius,
			    box,
			    body_box,
			    body_bitmap,
			    body_stride,
			    bitmap,
			    stride);

	free(min_dist2);

	/* Reports successful stroke rasterization. */
	return 0;
}

/* Validates that contour end indices are non-empty and within point_count. */
static int
validate_outline_contours(
	const struct truetype_glyph_outline *outline)
{
	unsigned contour;
	unsigned first;
	unsigned last;

	/* Checks each contour's endpoint bounds in order. */
	first = 0U;
	for (contour = 0U; contour < outline->contour_count; contour++) {
		last = outline->contour_ends[contour];
		if (last < first || last >= outline->point_count)
			return EINVAL;
		first = last + 1U;
	}

	/* Reports valid contour endpoints. */
	return 0;
}

/* Computes the padded glyph box from a body box while checking for overflow. */
static int
compute_body_padded_box(
	const struct truetype_glyph *body_box,
	unsigned pad,
	struct truetype_glyph *box)
{
	/* Rejects body boxes or padded dimensions exceeding 4096 pixels. */
	if (body_box->width > STRATO_FONT_STROKE_MAX_DIM ||
	    body_box->height > STRATO_FONT_STROKE_MAX_DIM)
		return EINVAL;
	if (pad > STRATO_FONT_STROKE_MAX_DIM ||
	    2U * pad > STRATO_FONT_STROKE_MAX_DIM - body_box->width ||
	    2U * pad > STRATO_FONT_STROKE_MAX_DIM - body_box->height)
		return EINVAL;

	/* Expands the body box outward by pad on all four sides. */
	box->width = body_box->width + 2U * pad;
	box->height = body_box->height + 2U * pad;
	box->left = body_box->left - (int)pad;
	box->top = body_box->top + (int)pad;
	box->advance = body_box->advance;

	/* Reports a valid padded box. */
	return 0;
}

/* Computes the padded bounding box directly from a scaled outline's points. */
static int
compute_outline_box(
	const struct truetype_glyph_outline *outline,
	float scale,
	unsigned pad,
	struct truetype_glyph *box)
{
	float min_x;
	float min_y;
	float max_x;
	float max_y;
	float px;
	float py;
	double raw_w;
	double raw_h;
	int left;
	int bottom;
	int right;
	int top;
	unsigned i;

	/* Finds the tight coordinate bounds across all scaled outline points. */
	min_x = outline->points[0].x * scale;
	max_x = min_x;
	min_y = outline->points[0].y * scale;
	max_y = min_y;
	for (i = 0U; i < outline->point_count; i++) {
		px = outline->points[i].x * scale;
		py = outline->points[i].y * scale;
		if (px != px || py != py ||
		    fabsf(px) > STROKE_COORD_LIMIT ||
		    fabsf(py) > STROKE_COORD_LIMIT)
			return EINVAL;
		if (px < min_x)
			min_x = px;
		if (px > max_x)
			max_x = px;
		if (py < min_y)
			min_y = py;
		if (py > max_y)
			max_y = py;
	}

	/* Rounds outward to integer pixel boundaries and pads by the stroke radius. */
	left = (int)floorf(min_x);
	bottom = (int)floorf(min_y);
	right = (int)ceilf(max_x);
	top = (int)ceilf(max_y);
	raw_w = (double)right - (double)left;
	raw_h = (double)top - (double)bottom;
	if (raw_w < 0.0 || raw_h < 0.0 ||
	    raw_w + 2.0 * (double)pad > (double)STRATO_FONT_STROKE_MAX_DIM ||
	    raw_h + 2.0 * (double)pad > (double)STRATO_FONT_STROKE_MAX_DIM)
		return EINVAL;

	/* Records the padded box with top positive upward from the baseline. */
	box->width = (unsigned)raw_w + 2U * pad;
	box->height = (unsigned)raw_h + 2U * pad;
	box->left = left - (int)pad;
	box->top = top + (int)pad;
	box->advance = (int)floorf((float)outline->advance * scale + 0.5f);

	/* Reports a valid outline box. */
	return 0;
}

/* Traces every contour in the outline to update minimum squared pixel distances. */
static void
rasterize_outline_distances(
	const struct truetype_glyph_outline *outline,
	float scale,
	float radius,
	const struct truetype_glyph *box,
	float *min_dist2)
{
	unsigned contour;
	unsigned first;
	unsigned last;

	/* Processes each closed contour in sequence. */
	first = 0U;
	for (contour = 0U; contour < outline->contour_count; contour++) {
		last = outline->contour_ends[contour];
		trace_contour_distances(outline->points,
					first,
					last,
					scale,
					radius,
					box,
					min_dist2);
		first = last + 1U;
	}
}

/* Traces one TrueType quadratic contour into line segments and updates distances. */
static void
trace_contour_distances(
	const struct truetype_outline_point *points,
	unsigned first,
	unsigned last,
	float scale,
	float radius,
	const struct truetype_glyph *box,
	float *min_dist2)
{
	struct truetype_outline_point start;
	struct truetype_outline_point previous;
	struct truetype_outline_point current;
	struct truetype_outline_point control;
	struct truetype_outline_point implied;
	unsigned count;
	unsigned index;
	unsigned started;
	unsigned have_control;

	count = last - first + 1U;

	/* Handles a single-point contour as a zero-length segment. */
	if (count == 1U) {
		update_segment_dist2(min_dist2,
				     box,
				     radius,
				     points[first].x * scale,
				     points[first].y * scale,
				     points[first].x * scale,
				     points[first].y * scale);
		return;
	}

	/* Chooses an on-curve start point, synthesizing one between two control points. */
	if (points[first].on_curve != 0U) {
		start.x = points[first].x * scale;
		start.y = points[first].y * scale;
		start.on_curve = 1U;
		index = 1U;
	} else if (points[last].on_curve != 0U) {
		start.x = points[last].x * scale;
		start.y = points[last].y * scale;
		start.on_curve = 1U;
		index = 0U;
	} else {
		start.x = (points[first].x + points[last].x) * 0.5f * scale;
		start.y = (points[first].y + points[last].y) * 0.5f * scale;
		start.on_curve = 1U;
		index = 0U;
	}

	/* Walks every point in the contour, closing back to the starting point. */
	previous = start;
	have_control = 0U;
	memset(&control, 0, sizeof(control));
	for (started = 0U; started < count; started++) {
		current.x = points[first + ((index + started) % count)].x * scale;
		current.y = points[first + ((index + started) % count)].y * scale;
		current.on_curve = points[first + ((index + started) % count)].on_curve;

		if (current.on_curve != 0U) {
			if (have_control != 0U) {
				emit_quadratic_distances(previous,
							 control,
							 current,
							 radius,
							 box,
							 min_dist2);
				have_control = 0U;
			} else {
				update_segment_dist2(min_dist2,
						     box,
						     radius,
						     previous.x,
						     previous.y,
						     current.x,
						     current.y);
			}
			previous = current;
			continue;
		}

		/* Synthesizes the midpoint on-curve point between consecutive control points. */
		if (have_control != 0U) {
			implied.x = (control.x + current.x) * 0.5f;
			implied.y = (control.y + current.y) * 0.5f;
			implied.on_curve = 1U;
			emit_quadratic_distances(previous,
						 control,
						 implied,
						 radius,
						 box,
						 min_dist2);
			previous = implied;
		}

		control = current;
		have_control = 1U;
	}

	/* Closes the contour back to its start by a curve or straight line. */
	if (have_control != 0U) {
		emit_quadratic_distances(previous,
					 control,
					 start,
					 radius,
					 box,
					 min_dist2);
	} else {
		update_segment_dist2(min_dist2,
				     box,
				     radius,
				     previous.x,
				     previous.y,
				     start.x,
				     start.y);
	}
}

/* Splits a quadratic Bezier curve into at most 16 segments within 0.1 px error. */
static void
emit_quadratic_distances(
	struct truetype_outline_point start,
	struct truetype_outline_point control,
	struct truetype_outline_point end,
	float radius,
	const struct truetype_glyph *box,
	float *min_dist2)
{
	float dx;
	float dy;
	float dist;
	float prev_x;
	float prev_y;
	float next_x;
	float next_y;
	float t;
	float u;
	unsigned steps;
	unsigned step;

	/* Computes the control point's deviation from the chord midpoint. */
	dx = control.x - 0.5f * (start.x + end.x);
	dy = control.y - 0.5f * (start.y + end.y);
	dist = sqrtf(dx * dx + dy * dy);

	/*
	 * A quadratic Bezier flattened into N uniform segments has max chord
	 * error dist / (2 * N^2).  Choosing N >= sqrt(dist / (2 * tol)) keeps
	 * the deviation within 0.1 px, capped at 16 segments.
	 */
	if (dist <= 2.0f * STROKE_FLATNESS_TOLERANCE) {
		steps = 1U;
	} else {
		steps = (unsigned)ceilf(sqrtf(dist / (2.0f * STROKE_FLATNESS_TOLERANCE)));
		if (steps < 1U)
			steps = 1U;
		if (steps > STROKE_QUADRATIC_MAX_STEPS)
			steps = STROKE_QUADRATIC_MAX_STEPS;
	}

	/* Evaluates each flattened segment and updates nearby pixel distances. */
	prev_x = start.x;
	prev_y = start.y;
	for (step = 1U; step <= steps; step++) {
		t = (float)step / (float)steps;
		u = 1.0f - t;
		next_x = u * u * start.x + 2.0f * u * t * control.x + t * t * end.x;
		next_y = u * u * start.y + 2.0f * u * t * control.y + t * t * end.y;
		update_segment_dist2(min_dist2,
				     box,
				     radius,
				     prev_x,
				     prev_y,
				     next_x,
				     next_y);
		prev_x = next_x;
		prev_y = next_y;
	}
}

/* Updates min_dist2 inside the bounding rectangle expanded by radius + 1 around AB. */
static void
update_segment_dist2(
	float *min_dist2,
	const struct truetype_glyph *box,
	float radius,
	float ax,
	float ay,
	float bx,
	float by)
{
	float min_x;
	float max_x;
	float min_y;
	float max_y;
	float margin;
	float abx;
	float aby;
	float len2;
	float px;
	float py;
	float t;
	float cx;
	float cy;
	float dx;
	float dy;
	float dist2;
	int col_min;
	int col_max;
	int row_min;
	int row_max;
	int col;
	int row;
	size_t idx;

	/* Determines the segment's bounding rectangle in pixel coordinates. */
	min_x = ax < bx ? ax : bx;
	max_x = ax > bx ? ax : bx;
	min_y = ay < by ? ay : by;
	max_y = ay > by ? ay : by;
	margin = radius + 1.0f;

	col_min = (int)floorf(min_x - margin - (float)box->left);
	col_max = (int)ceilf(max_x + margin - (float)box->left);
	row_min = (int)floorf((float)box->top - (max_y + margin));
	row_max = (int)ceilf((float)box->top - (min_y - margin));

	/* Clamps the rectangle to the output bitmap dimensions. */
	if (col_max < 0 || row_max < 0 ||
	    col_min >= (int)box->width || row_min >= (int)box->height)
		return;
	if (col_min < 0)
		col_min = 0;
	if (col_max >= (int)box->width)
		col_max = (int)box->width - 1;
	if (row_min < 0)
		row_min = 0;
	if (row_max >= (int)box->height)
		row_max = (int)box->height - 1;

	/* Precomputes the segment vector and squared length. */
	abx = bx - ax;
	aby = by - ay;
	len2 = abx * abx + aby * aby;

	/* Scans every pixel center inside the clamped bounding rectangle. */
	for (row = row_min; row <= row_max; row++) {
		py = (float)box->top - ((float)row + 0.5f);
		idx = (size_t)row * (size_t)box->width + (size_t)col_min;
		for (col = col_min; col <= col_max; col++) {
			px = (float)box->left + (float)col + 0.5f;
			if (len2 <= 1.0e-12f) {
				dx = px - ax;
				dy = py - ay;
			} else {
				t = ((px - ax) * abx + (py - ay) * aby) / len2;
				if (t < 0.0f)
					t = 0.0f;
				else if (t > 1.0f)
					t = 1.0f;
				cx = ax + t * abx;
				cy = ay + t * aby;
				dx = px - cx;
				dy = py - cy;
			}
			dist2 = dx * dx + dy * dy;
			if (dist2 < min_dist2[idx])
				min_dist2[idx] = dist2;
			idx++;
		}
	}
}

/* Converts squared distances to 8-bit coverage and takes the max with the body. */
static void
write_stroke_bitmap(
	const float *min_dist2,
	float radius,
	const struct truetype_glyph *box,
	const struct truetype_glyph *body_box,
	const unsigned char *body_bitmap,
	size_t body_stride,
	unsigned char *bitmap,
	size_t stride)
{
	float cutoff;
	float cutoff2;
	float d2;
	float d;
	float alpha;
	unsigned row;
	unsigned col;
	int bcol;
	int brow;
	unsigned char cov;
	unsigned char body_val;
	size_t src_idx;

	cutoff = radius + 0.5f;
	cutoff2 = cutoff * cutoff;

	/* Computes stroke coverage and composites the optional body bitmap. */
	for (row = 0U; row < box->height; row++) {
		src_idx = (size_t)row * (size_t)box->width;
		for (col = 0U; col < box->width; col++) {
			d2 = min_dist2[src_idx + (size_t)col];
			if (d2 >= cutoff2) {
				cov = 0U;
			} else {
				d = sqrtf(d2);
				alpha = radius - d + 0.5f;
				if (alpha < 0.0f)
					alpha = 0.0f;
				else if (alpha > 1.0f)
					alpha = 1.0f;
				cov = (unsigned char)(alpha * 255.0f + 0.5f);
			}

			if (body_bitmap != NULL && body_box != NULL) {
				bcol = (int)col + (box->left - body_box->left);
				brow = (int)row + (body_box->top - box->top);
				if (bcol >= 0 && (unsigned)bcol < body_box->width &&
				    brow >= 0 && (unsigned)brow < body_box->height) {
					body_val = body_bitmap[(size_t)brow * body_stride + (size_t)bcol];
					if (body_val > cov)
						cov = body_val;
				}
			}

			bitmap[(size_t)row * stride + (size_t)col] = cov;
		}
	}
}
