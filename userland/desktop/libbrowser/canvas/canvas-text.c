/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The canvas's text measure (measureText): how wide a text is in a font,
 * how far the ink of its glyphs reaches from the point it is drawn at, and
 * the vertical measures of the font, all taken against the context's
 * alignment and baseline.
 *
 * The widths are the advances of the glyphs at the font's fractional size,
 * with the context's letterSpacing after each grapheme cluster that shows
 * and its wordSpacing after each space; the ink is the boxes of the glyphs
 * (whole pixels).
 */

#include "canvas/canvas.h"
#include "css/css.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <truetype/truetype.h>


/*
 * The spacing of a text being walked, code point by code point from its
 * first: the grapheme clusters so far, whether the one at hand shows
 * anything, and the pixels put after a cluster and after a space.
 */
struct canvas_spacer {
	struct text_cluster cluster;
	int shown;
	double letter;
	double word;
};

struct canvas_glyph_scratch;
struct canvas_glyph_map;

static int canvas_spacing_of(struct text_system *system, const struct text_font *font, const struct canvas_spacing *spacing, double *pixels);
static int canvas_spacer_start(struct canvas_spacer *spacer, const struct canvas_state *state, struct text_system *system, const struct text_font *font);
static double canvas_spacing_after(struct canvas_spacer *spacer, const uint32_t *points, size_t count, size_t index);
static int canvas_invisible(uint32_t code_point);
static void canvas_text_anchor(const struct canvas_state *state, int rtl, double ascent, double descent, double width, double *shift, double *offset);
static void canvas_glyph_contour(struct canvas_surface *surface, const struct canvas_glyph_map *map, const struct truetype_outline_point *points, unsigned count);
static int canvas_glyph_read(struct text_system *system, const struct text_font *font, uint32_t code_point, struct canvas_glyph_scratch *scratch, struct truetype_glyph_outline *outline, unsigned *units_per_em);

/* How far above the alphabetic baseline the hanging baseline is, as a part of the font's ascent. */
#define CANVAS_HANGING_PART 0.8

/*
 * The pixels a letterSpacing or wordSpacing stands for in a font: an em,
 * an ic (and their root forms) are the font's size, an ex its x-height, a
 * ch the advance of its "0" and a cap its ascent; a unit that depends on a
 * line or a viewport is nothing.  Returns 0, or an error when the font
 * could not be measured.
 */
static int
canvas_spacing_of(
	struct text_system *system,
	const struct text_font *font,
	const struct canvas_spacing *spacing,
	double *pixels)
{
	struct text_metrics vertical;
	struct text_glyph glyph;
	float x_height;
	double one;
	int error;

	/* An absolute unit, or none that has a size. */
	*pixels = 0.0;
	if (spacing->value == 0.0f)
		return 0;
	one = css_canvas_unit_pixels(spacing->unit);

	/* The units of the font. */
	switch (spacing->unit) {
	case CSS_CANVAS_UNIT_EM:
	case CSS_CANVAS_UNIT_REM:
	case CSS_CANVAS_UNIT_IC:
	case CSS_CANVAS_UNIT_RIC:
		one = (double)font->size;
		break;
	case CSS_CANVAS_UNIT_EX:
	case CSS_CANVAS_UNIT_REX:
		/* A font that does not say its x-height has half its size. */
		error = text_font_x_height(system, font, &x_height);
		one = (double)font->size / 2.0;
		if (error == 0)
			one = (double)x_height;
		break;
	case CSS_CANVAS_UNIT_CH:
	case CSS_CANVAS_UNIT_RCH:
		error = text_glyph(system, font, '0', 0, &glyph);
		if (error != 0)
			return error;
		one = (double)glyph.advance_units / 64.0;
		break;
	case CSS_CANVAS_UNIT_CAP:
	case CSS_CANVAS_UNIT_RCAP:
		error = text_font_metrics(system, font, &vertical);
		if (error != 0)
			return error;
		one = (double)vertical.ascent;
		break;
	default:
		break;
	}
	*pixels = (double)spacing->value * one;

	/* Succeeded: the pixels. */
	return 0;
}

/* Starts the walk of a text's spacing with a state's letterSpacing and wordSpacing in a font; returns 0, or an error of the font. */
static int
canvas_spacer_start(
	struct canvas_spacer *spacer,
	const struct canvas_state *state,
	struct text_system *system,
	const struct text_font *font)
{
	int error;

	memset(spacer, 0, sizeof(*spacer));
	error = canvas_spacing_of(system, font, &state->font.letter, &spacer->letter);
	if (error != 0)
		return error;
	error = canvas_spacing_of(system, font, &state->font.word, &spacer->word);
	return error;
}

/*
 * The space put after the code point at index, for which it is called in
 * order from 0: the letter spacing when the code point ends a grapheme
 * cluster that shows something (the text's last one too), and the word
 * spacing when it is a space or a no-break space.
 */
static double
canvas_spacing_after(
	struct canvas_spacer *spacer,
	const uint32_t *points,
	size_t count,
	size_t index)
{
	double space;
	int joins;

	/* Without either there is nothing to walk. */
	if (spacer->letter == 0.0 && spacer->word == 0.0)
		return 0.0;

	/* The walk is a code point ahead, to see where the cluster ends. */
	if (index == 0U)
		(void)text_cluster_add(&spacer->cluster, points[0]);
	if (!canvas_invisible(points[index]))
		spacer->shown = 1;
	joins = 0;
	if (index + 1U < count)
		joins = text_cluster_add(&spacer->cluster, points[index + 1U]);

	/* After a word, and after the cluster that ends here. */
	space = 0.0;
	if (points[index] == ' ' || points[index] == 0xa0U)
		space += spacer->word;
	if (!joins) {
		if (spacer->shown)
			space += spacer->letter;
		spacer->shown = 0;
	}
	return space;
}

/* Tells whether a code point is one that only controls the text around it and shows nothing of its own. */
static int
canvas_invisible(
	uint32_t code_point)
{
	/* The soft hyphen, the zero width and direction marks, the embeddings, the invisible operators and the byte order mark. */
	return code_point == 0xadU || (code_point >= 0x200bU && code_point <= 0x200fU) || (code_point >= 0x202aU && code_point <= 0x202eU) ||
	    (code_point >= 0x2060U && code_point <= 0x2064U) || code_point == 0xfeffU;
}

/*
 * Where a text of a width starts against the point it is drawn at (shift,
 * to add to the point's x: the start of the text at the point, its end, or
 * its middle, by the alignment and the direction) and how far the baseline
 * the text sits on (the state's textBaseline) lies above the alphabetic
 * one (offset).  ascent and descent are the font's, in pixels.
 */
static void
canvas_text_anchor(
	const struct canvas_state *state,
	int rtl,
	double ascent,
	double descent,
	double width,
	double *shift,
	double *offset)
{
	int at_start;
	int at_end;

	/* The text starts at the point, ends at it, or is centered on it. */
	at_start = state->align == CANVAS_ALIGN_LEFT || (state->align == CANVAS_ALIGN_START && !rtl) || (state->align == CANVAS_ALIGN_END && rtl);
	at_end = state->align == CANVAS_ALIGN_RIGHT || (state->align == CANVAS_ALIGN_END && !rtl) || (state->align == CANVAS_ALIGN_START && rtl);
	*shift = -width / 2.0;
	if (at_start)
		*shift = 0.0;
	else if (at_end)
		*shift = -width;

	/* How far the baseline the text is drawn on lies above the alphabetic one. */
	switch (state->baseline) {
	case CANVAS_BASELINE_TOP:
		*offset = ascent;
		break;
	case CANVAS_BASELINE_HANGING:
		*offset = ascent * CANVAS_HANGING_PART;
		break;
	case CANVAS_BASELINE_MIDDLE:
		*offset = (ascent - descent) / 2.0;
		break;
	case CANVAS_BASELINE_IDEOGRAPHIC:
	case CANVAS_BASELINE_BOTTOM:
		*offset = -descent;
		break;
	default:
		*offset = 0.0;
		break;
	}
}

/*
 * Measures a text, filling the twelve numbers a TextMetrics reports in the
 * order of its members: width, actualBoundingBoxLeft, actualBoundingBoxRight,
 * fontBoundingBoxAscent, fontBoundingBoxDescent, actualBoundingBoxAscent,
 * actualBoundingBoxDescent, emHeightAscent, emHeightDescent,
 * hangingBaseline, alphabeticBaseline and ideographicBaseline.  rtl says
 * the text's direction is right to left (it turns start and end).
 *
 * Returns 0, or an error when a glyph could not be measured.
 */
int
canvas_measure(
	const struct canvas_state *state,
	int rtl,
	struct text_system *system,
	const struct text_font *font,
	const uint32_t *code_points,
	size_t count,
	double metrics[CANVAS_METRICS])
{
	struct text_metrics vertical;
	struct text_glyph glyph;
	struct canvas_spacer spacer;
	double pen;
	double ink_left;
	double ink_right;
	double ink_ascent;
	double ink_descent;
	double edge;
	double shift;
	double ascent;
	double descent;
	double offset;
	int has_ink;
	size_t index;
	int error;

	/* The font's own vertical measures. */
	error = text_font_metrics(system, font, &vertical);
	if (error != 0)
		return error;
	ascent = (double)vertical.ascent;
	descent = (double)vertical.descent;
	error = canvas_spacer_start(&spacer, state, system, font);
	if (error != 0)
		return error;

	/* The glyphs in order: the pen's advance and the reach of the ink. */
	pen = 0.0;
	has_ink = 0;
	ink_left = 0.0;
	ink_right = 0.0;
	ink_ascent = 0.0;
	ink_descent = 0.0;
	for (index = 0; index < count; index++) {
		error = text_glyph(system, font, code_points[index], 0, &glyph);
		if (error != 0)
			return error;
		if (glyph.width > 1 && glyph.height > 0) {
			edge = pen + (double)glyph.left;
			if (!has_ink || edge < ink_left)
				ink_left = edge;
			edge = pen + (double)glyph.left + (double)(glyph.width - 1);
			if (!has_ink || edge > ink_right)
				ink_right = edge;
			if (!has_ink || (double)glyph.top > ink_ascent)
				ink_ascent = (double)glyph.top;
			if (!has_ink || (double)(glyph.height - glyph.top) > ink_descent)
				ink_descent = (double)(glyph.height - glyph.top);
			has_ink = 1;
		}
		pen += (double)glyph.advance_units / 64.0;
		pen += canvas_spacing_after(&spacer, code_points, count, index);
	}

	/* Where the text starts against the point it is drawn at, and the baseline it sits on. */
	canvas_text_anchor(state, rtl, ascent, descent, pen, &shift, &offset);

	/*
	 * The twelve numbers; the vertical ones are measured from the baseline the text sits on, up positive, so a
	 * baseline above the alphabetic one (offset) takes that much from the distances above it and adds it to those below.
	 */
	metrics[0] = pen;
	metrics[1] = has_ink ? -(shift + ink_left) : 0.0;
	metrics[2] = has_ink ? shift + ink_right : 0.0;
	metrics[3] = ascent - offset;
	metrics[4] = descent + offset;
	metrics[5] = has_ink ? ink_ascent - offset : 0.0;
	metrics[6] = has_ink ? ink_descent + offset : 0.0;
	metrics[7] = ascent - offset;
	metrics[8] = descent + offset;
	metrics[9] = ascent * CANVAS_HANGING_PART - offset;
	metrics[10] = -offset;
	metrics[11] = -descent - offset;

	/* Succeeded: the metrics. */
	return 0;
}

/*
 * The scratch the outlines of the glyphs are read into, grown to what the
 * largest glyph of a text needs.
 */
struct canvas_glyph_scratch {
	struct truetype_outline_point *points;
	unsigned point_capacity;
	unsigned *ends;
	unsigned contour_capacity;
};

/* Where a glyph's design units go in the user's space: the pen's place, the scale and the baseline. */
struct canvas_glyph_map {
	double x;
	double y;
	double scale_x;
	double scale_y;
};

/* Maps a point of a glyph's outline (design units, y up) to the user's space. */
static void
canvas_glyph_map_point(
	const struct canvas_glyph_map *map,
	const struct truetype_outline_point *point,
	double *x,
	double *y)
{
	*x = map->x + (double)point->x * map->scale_x;
	*y = map->y - (double)point->y * map->scale_y;
}

/*
 * Adds one contour of a glyph's outline to the surface's path: quadratic
 * curves through the points, an off-curve point after an off-curve one
 * implying the on-curve point between them, as the glyf table stores it.
 */
static void
canvas_glyph_contour(
	struct canvas_surface *surface,
	const struct canvas_glyph_map *map,
	const struct truetype_outline_point *points,
	unsigned count)
{
	struct truetype_outline_point start;
	struct truetype_outline_point middle;
	struct truetype_outline_point control;
	double x;
	double y;
	double cx;
	double cy;
	unsigned first;
	unsigned last;
	unsigned index;
	int pending;

	/* A contour of one point has no shape. */
	if (count < 2U)
		return;

	/* The start: the first point when it is on the curve, else the last, else the middle of the two. */
	first = 0U;
	last = count;
	if (points[0].on_curve) {
		start = points[0];
		first = 1U;
	} else if (points[count - 1U].on_curve) {
		start = points[count - 1U];
		last = count - 1U;
	} else {
		start.x = (points[0].x + points[count - 1U].x) / 2.0f;
		start.y = (points[0].y + points[count - 1U].y) / 2.0f;
		start.on_curve = 1U;
	}
	canvas_glyph_map_point(map, &start, &x, &y);
	canvas_path_move_to(&surface->path, &surface->state.matrix, x, y);

	/* The rest of the points. */
	pending = 0;
	control.x = 0.0f;
	control.y = 0.0f;
	control.on_curve = 0U;
	for (index = first; index < last; index++) {
		if (points[index].on_curve) {
			canvas_glyph_map_point(map, &points[index], &x, &y);
			if (pending) {
				canvas_glyph_map_point(map, &control, &cx, &cy);
				canvas_path_quad_to(&surface->path, &surface->state.matrix, cx, cy, x, y);
				pending = 0;
			} else {
				canvas_path_line_to(&surface->path, &surface->state.matrix, x, y);
			}
		} else if (pending) {
			middle.x = (control.x + points[index].x) / 2.0f;
			middle.y = (control.y + points[index].y) / 2.0f;
			middle.on_curve = 1U;
			canvas_glyph_map_point(map, &control, &cx, &cy);
			canvas_glyph_map_point(map, &middle, &x, &y);
			canvas_path_quad_to(&surface->path, &surface->state.matrix, cx, cy, x, y);
			control = points[index];
		} else {
			control = points[index];
			pending = 1;
		}
	}

	/* A curve still open ends at the start, and the contour closes. */
	if (pending) {
		canvas_glyph_map_point(map, &control, &cx, &cy);
		canvas_glyph_map_point(map, &start, &x, &y);
		canvas_path_quad_to(&surface->path, &surface->state.matrix, cx, cy, x, y);
	}
	canvas_path_close(&surface->path);
}

/*
 * Reads a glyph's outline into the scratch, which grows when the glyph needs
 * more than it has.  Returns 0, ENOMEM, or an error for a glyph whose
 * outline cannot be had (it draws as nothing).
 */
static int
canvas_glyph_read(
	struct text_system *system,
	const struct text_font *font,
	uint32_t code_point,
	struct canvas_glyph_scratch *scratch,
	struct truetype_glyph_outline *outline,
	unsigned *units_per_em)
{
	struct truetype_outline_point *points;
	unsigned *ends;
	int face;
	int error;

	/* The first try with what the scratch has; the second with what the glyph said it needs. */
	for (;;) {
		memset(outline, 0, sizeof(*outline));
		outline->points = scratch->points;
		outline->point_capacity = scratch->point_capacity;
		outline->contour_ends = scratch->ends;
		outline->contour_capacity = scratch->contour_capacity;
		error = text_glyph_outline(system, font, code_point, outline, units_per_em, &face);
		if (error != ENOSPC)
			return error;
		if (outline->point_count <= scratch->point_capacity && outline->contour_count <= scratch->contour_capacity)
			return EINVAL;
		if (outline->point_count > scratch->point_capacity) {
			points = realloc(scratch->points, (size_t)outline->point_count * sizeof(*points));
			if (points == NULL)
				return ENOMEM;
			scratch->points = points;
			scratch->point_capacity = outline->point_count;
		}
		if (outline->contour_count > scratch->contour_capacity) {
			ends = realloc(scratch->ends, (size_t)outline->contour_count * sizeof(*ends));
			if (ends == NULL)
				return ENOMEM;
			scratch->ends = ends;
			scratch->contour_capacity = outline->contour_count;
		}
	}
}

/*
 * Draws a text (fillText and strokeText): the glyphs' outlines as a path
 * with the point (x, y) at the context's alignment and baseline, filled
 * with the fill paint or stroked with the stroke paint and the line's
 * style, through the transform, the clip and the global alpha.  A text
 * wider than max_width (when it is above 0) is squeezed across to that
 * width, by a transform about where it starts.  The current path is left as it was.  rtl says the text's direction
 * is right to left (it turns start and end).
 *
 * Returns 0, or ENOMEM.  A glyph without an outline draws nothing.
 */
int
canvas_draw_text(
	struct canvas_surface *surface,
	int rtl,
	struct text_system *system,
	const struct text_font *font,
	const uint32_t *code_points,
	size_t count,
	double x,
	double y,
	double max_width,
	int stroke,
	int *note)
{
	struct canvas_glyph_scratch scratch;
	struct truetype_glyph_outline outline;
	struct canvas_glyph_map map;
	struct text_metrics vertical;
	struct text_glyph glyph;
	struct canvas_spacer spacer;
	struct vec_path saved;
	struct vec_matrix matrix;
	unsigned units_per_em;
	unsigned from;
	unsigned contour;
	double pen;
	double width;
	double squeeze;
	double shift;
	double offset;
	double size;
	size_t index;
	int error;

	/* The font's vertical measures, and the text's width. */
	*note = CANVAS_NOTE_NONE;
	if (count == 0U || surface->width <= 0 || surface->height <= 0)
		return 0;
	error = text_font_metrics(system, font, &vertical);
	if (error != 0)
		return 0;
	error = canvas_spacer_start(&spacer, &surface->state, system, font);
	if (error != 0)
		return error == ENOMEM ? ENOMEM : 0;
	pen = 0.0;
	for (index = 0; index < count; index++) {
		error = text_glyph(system, font, code_points[index], 0, &glyph);
		if (error != 0)
			return error == ENOMEM ? ENOMEM : 0;
		pen += (double)glyph.advance_units / 64.0;
		pen += canvas_spacing_after(&spacer, code_points, count, index);
	}

	/* A text wider than it may be is squeezed to the width, then placed by it. */
	width = pen;
	squeeze = 1.0;
	if (max_width > 0.0 && pen > max_width) {
		squeeze = max_width / pen;
		width = max_width;
	}
	canvas_text_anchor(&surface->state, rtl, (double)vertical.ascent, (double)vertical.descent, width, &shift, &offset);

	/* A squeezed text is the text drawn through a transform that narrows it about where it starts (the stroke's width narrows too). */
	matrix = surface->state.matrix;
	if (squeeze != 1.0)
		canvas_transform_multiply(surface, squeeze, 0.0, 0.0, 1.0, (x + shift) * (1.0 - squeeze), 0.0);

	/* The glyphs' outlines as the surface's path, which is put away meanwhile; the spacing is walked again from the start. */
	memset(&spacer.cluster, 0, sizeof(spacer.cluster));
	spacer.shown = 0;
	saved = surface->path;
	vec_path_init(&surface->path);
	memset(&scratch, 0, sizeof(scratch));
	size = (double)font->size;
	pen = 0.0;
	error = 0;
	for (index = 0; index < count; index++) {
		error = text_glyph(system, font, code_points[index], 0, &glyph);
		if (error != 0)
			break;
		units_per_em = 0U;
		error = canvas_glyph_read(system, font, code_points[index], &scratch, &outline, &units_per_em);
		if (error == ENOMEM)
			break;
		if (error == 0 && units_per_em != 0U) {
			map.x = x + shift + pen;
			map.y = y + offset;
			map.scale_x = size / (double)units_per_em;
			map.scale_y = size / (double)units_per_em;
			from = 0U;
			for (contour = 0; contour < outline.contour_count; contour++) {
				if (outline.contour_ends[contour] >= outline.point_count)
					break;
				canvas_glyph_contour(surface, &map, outline.points + from, outline.contour_ends[contour] + 1U - from);
				from = outline.contour_ends[contour] + 1U;
			}
		}
		error = 0;
		pen += (double)glyph.advance_units / 64.0;
		pen += canvas_spacing_after(&spacer, code_points, count, index);
	}
	free(scratch.points);
	free(scratch.ends);

	/* Painted, and the path given back. */
	if (error != ENOMEM) {
		if (stroke)
			canvas_path_stroke(surface, &surface->path, note);
		else
			canvas_path_fill(surface, &surface->path, VEC_FILL_NONZERO, note);
	}
	vec_path_release(&surface->path);
	surface->path = saved;
	surface->state.matrix = matrix;
	return error == ENOMEM ? ENOMEM : 0;
}
