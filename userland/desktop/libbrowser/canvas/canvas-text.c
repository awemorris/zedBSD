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
 * alignment and baseline; and the text's drawing (fillText and strokeText).
 *
 * The glyphs are those of the walk over the text that the layout draws with
 * (text_shape_next): a ligature of the font's face is one glyph for the
 * characters it covers, unless a letterSpacing keeps the letters apart.
 * The widths are the advances of the glyphs at the font's fractional size,
 * with the context's letterSpacing after each grapheme cluster that shows
 * and its wordSpacing after each space; the ink is the boxes of the glyphs
 * (whole pixels).
 *
 * A colour emoji is not drawn from an outline: its picture is drawn as an
 * image, with the paint's alpha alone, whether the text is filled or stroked.
 *
 * A text filled with a color, put on the canvas as it is and cut by nothing
 * or by a box of pixels, is drawn glyph by glyph from the masks kept for the
 * glyphs (canvas-glyph.c), each pen at a quarter of a pixel.  Any other, and
 * a text whose glyphs overlap, is drawn as one path of all its outlines.
 * Either way, a text filled or stroked through a transform that neither
 * turns nor slants it has its baseline on a whole pixel.
 */

#include "canvas/canvas.h"
#include "css/css.h"
#include "layout/layout.h"

#include <errno.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

/* How many glyphs before it a glyph's ink is compared with, to tell whether a text overlaps itself. */
#define CANVAS_OVERLAP_REACH	8U

/* What two coverages multiplied (in 0 to 255) must pass for two glyphs to overlap. */
#define CANVAS_OVERLAP_LEVEL	24U

/* The largest size in pixels an emoji's picture is made at (the font's own pictures are an em of 109 pixels, so a larger one shows no more). */
#define CANVAS_PICTURE_PIXELS_MAX	128U

/*
 * The spacing of a text being walked, code point by code point from its
 * first: the grapheme clusters so far, whether the one at hand shows
 * anything, and the pixels put after a cluster and after a space.
 */
struct canvas_spacer {
	struct text_cluster cluster;
	int shown;
	int cursive;
	double letter;
	double word;
};

/* A glyph of a text being drawn: what text_glyph takes for it, what the text system said of it, and how far along the line from the start it stands. */
struct canvas_placed {
	uint32_t code_point;
	struct text_glyph glyph;
	double pen;
	/* The first UTF-16 unit of the characters it draws, and where the pen stands with the text in the order it is written. */
	size_t offset;
	double written;
};

static int canvas_text_run(struct canvas_surface *surface, int rtl, struct text_system *system, const struct text_font *font, const uint32_t *code_points, size_t count, double x, double y, double max_width, int stroke, int *note);
static int canvas_spacing_of(struct text_system *system, const struct text_font *font, const struct canvas_spacing *spacing, double *pixels);
static int canvas_spacer_start(struct canvas_spacer *spacer, const struct canvas_state *state, struct text_system *system, const struct text_font *font);
static int canvas_cursive_script(uint32_t code_point);
static double canvas_spacing_after(struct canvas_spacer *spacer, const uint32_t *points, size_t count, size_t index);
static size_t canvas_text_room(const uint32_t *code_points, size_t count);
static int canvas_invisible(uint32_t code_point);
static void canvas_text_baselines(struct text_system *system, const struct text_font *font, double ascent, double descent, double *hanging, double *ideographic);
static void canvas_text_anchor(const struct canvas_state *state, int rtl, double ascent, double descent, double hanging, double ideographic, double width, double *shift, double *offset);
static double canvas_text_baseline(const struct vec_matrix *matrix, double baseline);
static void canvas_text_mirror(uint16_t *units, const struct layout_bidi_run *runs, size_t run_count);
static void canvas_text_order(struct canvas_placed *placed, size_t glyphs, double width, const struct layout_bidi_run *runs, size_t run_count);
static int canvas_text_place(struct canvas_spacer *spacer, int rtl, struct text_system *system, const struct text_font *font, const uint32_t *code_points, size_t count, struct canvas_placed *placed, size_t *glyphs, double *width);
static int canvas_text_glyphs(struct canvas_surface *surface, struct text_system *system, const struct text_font *font, const struct canvas_placed *placed, size_t count, double start, double baseline, int *handled, int *note);
static size_t canvas_text_cut(struct canvas_quad *quads, size_t count, const int box[4]);
static void canvas_text_paint(struct canvas_surface *surface, const struct canvas_quad *quads, size_t count, struct canvas_mask *const *masks, size_t mask_count, int *note);
static int canvas_text_overlaps(const struct canvas_quad *quads, size_t count, const struct canvas_quad *quad, struct canvas_mask *const *masks);
static int canvas_text_outlines(struct canvas_surface *surface, struct text_system *system, const struct text_font *font, const struct canvas_placed *placed, size_t count, double start, double baseline, int stroke, int *note);
static void canvas_glyph_map_point(const struct canvas_glyph_map *map, const struct truetype_outline_point *point, double *x, double *y);
static int canvas_text_split(struct canvas_placed *placed, size_t *count, struct canvas_placed **pictures, size_t *picture_count);
static int canvas_glyph_picture(const struct text_glyph *glyph, struct img_bitmap *picture);
static int canvas_text_pictures(struct canvas_surface *surface, struct text_system *system, const struct text_font *font, const struct canvas_placed *pictures, size_t count, double start, double baseline, int stroke, int *note);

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
 * Tells whether a code point is an assigned non-combining character of one of
 * the seven cursive scripts where letter-spacing is not applied (Arabic,
 * Syriac, NKo, Mandaic, Mongolian, Phags-pa, Hanifi Rohingya).
 */
static int
canvas_cursive_script(
	uint32_t code_point)
{
	static const struct {
		uint32_t first;
		uint32_t last;
	} ranges[] = {
		/* Arabic, Syriac, Arabic Supplement, NKo, Mandaic, Syriac Supplement, Arabic Extended-B/A. */
		{ 0x0606U, 0x060fU },
		{ 0x061bU, 0x064aU },
		{ 0x0660U, 0x066fU },
		{ 0x0671U, 0x06d5U },
		{ 0x06deU, 0x06deU },
		{ 0x06e5U, 0x06e6U },
		{ 0x06e9U, 0x06e9U },
		{ 0x06eeU, 0x070dU },
		{ 0x0710U, 0x0710U },
		{ 0x0712U, 0x072fU },
		{ 0x074dU, 0x077fU },
		{ 0x07c0U, 0x07eaU },
		{ 0x07f4U, 0x07faU },
		{ 0x07feU, 0x07ffU },
		{ 0x0840U, 0x0858U },
		{ 0x085eU, 0x085eU },
		{ 0x0860U, 0x086aU },
		{ 0x0870U, 0x088fU },
		{ 0x08a0U, 0x08c9U },
		/* Mongolian and Phags-pa. */
		{ 0x1800U, 0x180aU },
		{ 0x180eU, 0x180eU },
		{ 0x1810U, 0x1819U },
		{ 0x1820U, 0x1878U },
		{ 0x1880U, 0x1884U },
		{ 0x1887U, 0x18a8U },
		{ 0x18aaU, 0x18aaU },
		{ 0xa840U, 0xa877U },
		/* Arabic Presentation Forms-A and Forms-B. */
		{ 0xfb50U, 0xfdcfU },
		{ 0xfdf0U, 0xfdffU },
		{ 0xfe70U, 0xfe74U },
		{ 0xfe76U, 0xfefcU },
		/* Hanifi Rohingya, Arabic Extended-C, Mongolian Supplement. */
		{ 0x10d00U, 0x10d23U },
		{ 0x10d30U, 0x10d39U },
		{ 0x10ec2U, 0x10ec7U },
		{ 0x10ed0U, 0x10ed8U },
		{ 0x11660U, 0x1166cU },
		/* Arabic Mathematical Alphabetic Symbols. */
		{ 0x1ee00U, 0x1ee03U },
		{ 0x1ee05U, 0x1ee1fU },
		{ 0x1ee21U, 0x1ee22U },
		{ 0x1ee24U, 0x1ee24U },
		{ 0x1ee27U, 0x1ee27U },
		{ 0x1ee29U, 0x1ee32U },
		{ 0x1ee34U, 0x1ee37U },
		{ 0x1ee39U, 0x1ee39U },
		{ 0x1ee3bU, 0x1ee3bU },
		{ 0x1ee42U, 0x1ee42U },
		{ 0x1ee47U, 0x1ee47U },
		{ 0x1ee49U, 0x1ee49U },
		{ 0x1ee4bU, 0x1ee4bU },
		{ 0x1ee4dU, 0x1ee4fU },
		{ 0x1ee51U, 0x1ee52U },
		{ 0x1ee54U, 0x1ee54U },
		{ 0x1ee57U, 0x1ee57U },
		{ 0x1ee59U, 0x1ee59U },
		{ 0x1ee5bU, 0x1ee5bU },
		{ 0x1ee5dU, 0x1ee5dU },
		{ 0x1ee5fU, 0x1ee5fU },
		{ 0x1ee61U, 0x1ee62U },
		{ 0x1ee64U, 0x1ee64U },
		{ 0x1ee67U, 0x1ee6aU },
		{ 0x1ee6cU, 0x1ee72U },
		{ 0x1ee74U, 0x1ee77U },
		{ 0x1ee79U, 0x1ee7cU },
		{ 0x1ee7eU, 0x1ee7eU },
		{ 0x1ee80U, 0x1ee89U },
		{ 0x1ee8bU, 0x1ee9bU },
		{ 0x1eea1U, 0x1eea3U },
		{ 0x1eea5U, 0x1eea9U },
		{ 0x1eeabU, 0x1eebbU },
		{ 0x1eef0U, 0x1eef1U },
	};
	size_t low;
	size_t high;
	size_t mid;

	if (code_point < 0x0606U || code_point > 0x1eef1U)
		return 0;
	low = 0U;
	high = sizeof(ranges) / sizeof(ranges[0]);
	while (low < high) {
		mid = low + (high - low) / 2U;
		if (code_point < ranges[mid].first)
			high = mid;
		else if (code_point > ranges[mid].last)
			low = mid + 1U;
		else
			return 1;
	}
	return 0;
}

/*
 * The space put after the code point at index, for which it is called in
 * order from 0: the letter spacing when the code point ends a non-cursive
 * grapheme cluster that shows something (the text's last one too), and the
 * word spacing when it is a space or a no-break space.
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
	if (!canvas_invisible(points[index])) {
		if (!spacer->shown) {
			spacer->cursive = canvas_cursive_script(points[index]);
			spacer->shown = 1;
		}
	}
	joins = 0;
	if (index + 1U < count)
		joins = text_cluster_add(&spacer->cluster, points[index + 1U]);

	/* After a word, and after the cluster that ends here. */
	space = 0.0;
	if (points[index] == ' ' || points[index] == 0xa0U)
		space += spacer->word;
	if (!joins) {
		if (spacer->shown && !spacer->cursive)
			space += spacer->letter;
		spacer->shown = 0;
		spacer->cursive = 0;
	}
	return space;
}

/*
 * Counts the glyphs a text of count code points can be placed as at most:
 * one for each, and the further parts of each vowel sign drawn on both sides
 * of its consonant (text_shape_room).
 */
static size_t
canvas_text_room(
	const uint32_t *code_points,
	size_t count)
{
	size_t room;
	size_t index;

	/* A sign on both sides adds its further parts. */
	room = count;
	for (index = 0; index < count; index++) {
		if (code_points[index] >= TRUETYPE_INDIC_FIRST && code_points[index] <= TRUETYPE_INDIC_END)
			room += truetype_indic_extra(code_points[index]);
	}
	return room;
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

/* Resolves hanging and ideographic baselines from the font's BASE table, falling back to ascent/descent heuristics. */
static void
canvas_text_baselines(
	struct text_system *system,
	const struct text_font *font,
	double ascent,
	double descent,
	double *hanging,
	double *ideographic)
{
	float base_hanging;
	float base_ideographic;
	int has_hanging;
	int has_ideographic;
	int error;

	/* Defaults match historical fallback when the font lacks BASE entries. */
	*hanging = ascent * CANVAS_HANGING_PART;
	*ideographic = -descent;
	error = text_font_baselines(system, font, &base_hanging, &base_ideographic, &has_hanging, &has_ideographic);
	if (error == 0) {
		if (has_hanging)
			*hanging = (double)base_hanging;
		if (has_ideographic)
			*ideographic = (double)base_ideographic;
	}
}

/*
 * Where a text of a width starts against the point it is drawn at (shift,
 * to add to the point's x: the start of the text at the point, its end, or
 * its middle, by the alignment and the direction) and how far the baseline
 * the text sits on (the state's textBaseline) lies above the alphabetic
 * one (offset).  ascent, descent, hanging, and ideographic are in pixels.
 */
static void
canvas_text_anchor(
	const struct canvas_state *state,
	int rtl,
	double ascent,
	double descent,
	double hanging,
	double ideographic,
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
		*offset = hanging;
		break;
	case CANVAS_BASELINE_MIDDLE:
		*offset = (ascent - descent) / 2.0;
		break;
	case CANVAS_BASELINE_IDEOGRAPHIC:
		*offset = ideographic;
		break;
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
	const struct text_glyph *glyph;
	struct canvas_spacer spacer;
	struct canvas_placed *placed;
	size_t glyphs;
	double pen;
	double width;
	double ink_left;
	double ink_right;
	double ink_ascent;
	double ink_descent;
	double edge;
	double shift;
	double ascent;
	double descent;
	double hanging;
	double ideographic;
	double offset;
	int columns;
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

	/* The glyphs, and where each stands along the line. */
	if (count >= SIZE_MAX / 2U / sizeof(*placed))
		return ENOMEM;
	placed = malloc((canvas_text_room(code_points, count) + 1U) * sizeof(*placed));
	if (placed == NULL)
		return ENOMEM;
	error = canvas_text_place(&spacer, rtl, system, font, code_points, count, placed, &glyphs, &width);
	if (error != 0) {
		free(placed);
		return error;
	}

	/* The reach of their ink. */
	has_ink = 0;
	ink_left = 0.0;
	ink_right = 0.0;
	ink_ascent = 0.0;
	ink_descent = 0.0;
	for (index = 0; index < glyphs; index++) {
		glyph = &placed[index].glyph;
		pen = placed[index].pen;
		if (glyph->width > 1 && glyph->height > 0) {
			edge = pen + (double)glyph->left;
			if (!has_ink || edge < ink_left)
				ink_left = edge;

			/* A drawn outline's box is a pixel wider than its ink; an emoji picture's is its ink's. */
			columns = glyph->width - 1;
			if (glyph->colored)
				columns = glyph->width;
			edge = pen + (double)glyph->left + (double)columns;
			if (!has_ink || edge > ink_right)
				ink_right = edge;
			if (!has_ink || (double)glyph->top > ink_ascent)
				ink_ascent = (double)glyph->top;
			if (!has_ink || (double)(glyph->height - glyph->top) > ink_descent)
				ink_descent = (double)(glyph->height - glyph->top);
			has_ink = 1;
		}
	}
	free(placed);

	/* Where the text starts against the point it is drawn at, and the baseline it sits on. */
	canvas_text_baselines(system, font, ascent, descent, &hanging, &ideographic);
	canvas_text_anchor(state, rtl, ascent, descent, hanging, ideographic, width, &shift, &offset);

	/*
	 * The twelve numbers; the vertical ones are measured from the baseline the text sits on, up positive, so a
	 * baseline above the alphabetic one (offset) takes that much from the distances above it and adds it to those below.
	 */
	metrics[0] = width;
	metrics[1] = has_ink ? -(shift + ink_left) : 0.0;
	metrics[2] = has_ink ? shift + ink_right : 0.0;
	metrics[3] = ascent - offset;
	metrics[4] = descent + offset;
	metrics[5] = has_ink ? ink_ascent - offset : 0.0;
	metrics[6] = has_ink ? ink_descent + offset : 0.0;
	metrics[7] = ascent - offset;
	metrics[8] = descent + offset;
	metrics[9] = hanging - offset;
	metrics[10] = -offset;
	metrics[11] = ideographic - offset;

	/* Succeeded: the metrics. */
	return 0;
}

/*
 * Adds one contour of a glyph's outline to a path, its points mapped by the
 * matrix: quadratic curves through the points, an off-curve point after an
 * off-curve one implying the on-curve point between them, as the glyf table
 * stores it.
 */
void
canvas_glyph_contour(
	struct vec_path *path,
	const struct vec_matrix *matrix,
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
	canvas_path_move_to(path, matrix, x, y);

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
				canvas_path_quad_to(path, matrix, cx, cy, x, y);
				pending = 0;
			} else {
				canvas_path_line_to(path, matrix, x, y);
			}
		} else if (pending) {
			middle.x = (control.x + points[index].x) / 2.0f;
			middle.y = (control.y + points[index].y) / 2.0f;
			middle.on_curve = 1U;
			canvas_glyph_map_point(map, &control, &cx, &cy);
			canvas_glyph_map_point(map, &middle, &x, &y);
			canvas_path_quad_to(path, matrix, cx, cy, x, y);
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
		canvas_path_quad_to(path, matrix, cx, cy, x, y);
	}
	canvas_path_close(path);
}

/*
 * Reads a glyph's outline into the scratch, which grows when the glyph needs
 * more than it has; *face says which face it came from.  Returns 0, ENOMEM,
 * or an error for a glyph whose outline cannot be had (it draws as nothing).
 */
int
canvas_glyph_read(
	struct text_system *system,
	const struct text_font *font,
	uint32_t code_point,
	struct canvas_glyph_scratch *scratch,
	struct truetype_glyph_outline *outline,
	unsigned *units_per_em,
	int *face)
{
	struct truetype_outline_point *points;
	unsigned *ends;
	int error;

	/* The first try with what the scratch has; the second with what the glyph said it needs. */
	for (;;) {
		memset(outline, 0, sizeof(*outline));
		outline->points = scratch->points;
		outline->point_capacity = scratch->point_capacity;
		outline->contour_ends = scratch->ends;
		outline->contour_capacity = scratch->contour_capacity;
		error = text_glyph_outline(system, font, code_point, outline, units_per_em, face);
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
 * Draws a text (fillText and strokeText) with the point (x, y) at the
 * context's alignment and baseline: filled with the fill paint, or stroked
 * with the stroke paint and the line's style, through the transform, the
 * clip and the global alpha.  A text wider than max_width (when it is above
 * 0) is squeezed across to that width, by a transform about where it starts.
 * The current path is left as it was.  rtl says the text's direction is
 * right to left (it turns start and end).
 *
 * Returns 0, or ENOMEM.  A glyph without an outline draws nothing, except a
 * colour emoji, whose picture is drawn over the other glyphs.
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
	struct canvas_apart apart;
	int drawn;
	int error;

	/* A point that is not a number is no drawing. */
	*note = CANVAS_NOTE_NONE;
	if (!isfinite(x) || !isfinite(y))
		return 0;

	/* The text as one shape, by the compositing. */
	drawn = canvas_apart_begin(surface, &apart, stroke ? &surface->state.stroke : &surface->state.fill);
	if (!drawn)
		return 0;
	error = canvas_text_run(surface, rtl, system, font, code_points, count, x, y, max_width, stroke, note);
	canvas_apart_end(surface, &apart, note);
	return error;
}

/* Draws the text of canvas_draw_text. */
static int
canvas_text_run(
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
	struct text_metrics vertical;
	struct canvas_spacer spacer;
	struct canvas_placed *placed;
	struct canvas_placed *pictures;
	struct vec_matrix matrix;
	size_t glyphs;
	size_t picture_count;
	double pen;
	double width;
	double squeeze;
	double shift;
	double hanging;
	double ideographic;
	double offset;
	double baseline;
	int handled;
	int error;

	/* The font's vertical measures, and the spacing of the text. */
	*note = CANVAS_NOTE_NONE;
	if (count == 0U || surface->width <= 0 || surface->height <= 0)
		return 0;
	error = text_font_metrics(system, font, &vertical);
	if (error != 0)
		return 0;
	error = canvas_spacer_start(&spacer, &surface->state, system, font);
	if (error != 0)
		return error == ENOMEM ? ENOMEM : 0;

	/* The glyphs, and where each stands along the line. */
	if (count > SIZE_MAX / 2U / sizeof(*placed))
		return ENOMEM;
	placed = malloc(canvas_text_room(code_points, count) * sizeof(*placed));
	if (placed == NULL)
		return ENOMEM;
	error = canvas_text_place(&spacer, rtl, system, font, code_points, count, placed, &glyphs, &pen);
	if (error != 0) {
		free(placed);
		return error == ENOMEM ? ENOMEM : 0;
	}

	/* The emoji pictures are drawn apart from the outlines. */
	error = canvas_text_split(placed, &glyphs, &pictures, &picture_count);
	if (error != 0) {
		free(placed);
		return ENOMEM;
	}

	/* A text wider than it may be is squeezed to the width, then placed by it. */
	width = pen;
	squeeze = 1.0;
	if (max_width > 0.0 && pen > max_width) {
		squeeze = max_width / pen;
		width = max_width;
	}
	canvas_text_baselines(system, font, (double)vertical.ascent, (double)vertical.descent, &hanging, &ideographic);
	canvas_text_anchor(&surface->state, rtl, (double)vertical.ascent, (double)vertical.descent, hanging, ideographic, width, &shift, &offset);

	/* A squeezed text is the text drawn through a transform that narrows it about where it starts (the stroke's width narrows too). */
	matrix = surface->state.matrix;
	if (squeeze != 1.0)
		canvas_transform_multiply(surface, squeeze, 0.0, 0.0, 1.0, (x + shift) * (1.0 - squeeze), 0.0);

	/* The baseline, which every way of drawing the text takes. */
	baseline = canvas_text_baseline(&surface->state.matrix, y + offset);

	/* Glyph by glyph from the kept masks when the text can be drawn so; else its outlines as one path. */
	handled = 0;
	error = 0;
	if (glyphs != 0U && !stroke)
		error = canvas_text_glyphs(surface, system, font, placed, glyphs, x + shift, baseline, &handled, note);
	if (error == 0 && glyphs != 0U && !handled)
		error = canvas_text_outlines(surface, system, font, placed, glyphs, x + shift, baseline, stroke, note);

	/* The emoji pictures, over the other glyphs. */
	if (error == 0 && picture_count != 0U)
		error = canvas_text_pictures(surface, system, font, pictures, picture_count, x + shift, baseline, stroke, note);
	surface->state.matrix = matrix;
	free(pictures);
	free(placed);
	return error == ENOMEM ? ENOMEM : 0;
}

/*
 * Gives the baseline, in the user's space, of a text through a transform
 * that neither turns nor slants it (flipped or not): the one that
 * stands on a whole pixel of the canvas, half a pixel going down, so that
 * the same rows of the glyphs are sharp wherever the text is put.  Another
 * transform leaves the baseline as it is.
 */
static double
canvas_text_baseline(
	const struct vec_matrix *matrix,
	double baseline)
{
	double device;

	/* Turned, slanted or flattened: as asked. */
	if (matrix->b != 0.0f || matrix->c != 0.0f || matrix->d == 0.0f)
		return baseline;

	/* The canvas's row nearest the baseline, taken back to the user's space. */
	device = (double)matrix->d * baseline + (double)matrix->f;
	return (floor(device + 0.5) - (double)matrix->f) / (double)matrix->d;
}

/*
 * Finds the glyphs of a text in order and where each stands along the line,
 * with the context's spacing: a walk over the text gives an emoji sequence
 * as one glyph and a ligature of the font's as one glyph for the characters
 * it covers, except that no ligature is formed while a letterSpacing keeps
 * the letters apart.  placed has room for canvas_text_room glyphs; *glyphs is
 * how many were used and *width the text's advance.  A text with right-to-left
 * characters, or whose direction is that (rtl), stands in the bidirectional
 * order.  Returns 0, ENOMEM, or an error of the font.
 */
static int
canvas_text_place(
	struct canvas_spacer *spacer,
	int rtl,
	struct text_system *system,
	const struct text_font *font,
	const uint32_t *code_points,
	size_t count,
	struct canvas_placed *placed,
	size_t *glyphs,
	double *width)
{
	struct text_shape_walk walk;
	struct text_shaped shaped;
	struct layout_bidi_run *runs;
	uint16_t *units;
	double pen;
	size_t run_count;
	size_t length;
	size_t index;
	size_t offset;
	size_t end;
	size_t used;
	unsigned joins;
	int more;
	int error;

	/* The walk reads the text in UTF-16 units. */
	if (count >= SIZE_MAX / 2U / sizeof(*units))
		return ENOMEM;
	units = malloc((count * 2U + 1U) * sizeof(*units));
	if (units == NULL)
		return ENOMEM;
	length = 0;
	for (index = 0; index < count; index++)
		length += wb_utf16_encode(code_points[index], units + length);

	/* The runs of one direction, in the order they show (none for a text from the left all through), with their brackets mirrored. */
	error = layout_bidi_runs(units, length, 0, length, rtl, &runs, &run_count);
	if (error != 0) {
		free(units);
		return error;
	}
	canvas_text_mirror(units, runs, run_count);

	/* Letters a spacing keeps apart are not joined by a ligature. */
	joins = 0U;
	if (spacer->letter != 0.0)
		joins = TEXT_SHAPE_NO_LIGATURES;
	text_shape_begin(&walk, system, font, units, length, 0, length, joins);

	/* Each glyph, then its advance and the spacing after the characters it covers. */
	error = 0;
	pen = 0.0;
	index = 0;
	offset = 0;
	used = 0;
	while (index < count) {
		/* The next glyph, and where in the units what it covers ends. */
		more = text_shape_next(&walk, &shaped);
		if (more <= 0)
			break;
		end = shaped.offset + shaped.units;

		/* It and those drawn for the same characters (a sign after its consonant), before the spacing after them. */
		for (;;) {
			error = text_shaped_glyph(&walk, &shaped, &placed[used].glyph);
			if (error != 0)
				break;
			placed[used].code_point = shaped.code_point;
			placed[used].pen = pen;
			placed[used].offset = shaped.offset;
			placed[used].written = pen;
			pen += (double)placed[used].glyph.advance_units / 64.0;
			used++;
			if (!shaped.tail)
				break;
			more = text_shape_next(&walk, &shaped);
			if (more <= 0)
				break;
		}
		if (error != 0)
			break;

		/* The characters covered, a code point past U+FFFF taking two units. */
		while (index < count && offset < end) {
			pen += canvas_spacing_after(spacer, code_points, count, index);
			offset++;
			if (code_points[index] > 0xffffU)
				offset++;
			index++;
		}
	}
	free(units);
	if (error != 0) {
		free(runs);
		return error;
	}
	*glyphs = used;
	*width = pen;

	/* Each run moves to where it shows. */
	canvas_text_order(placed, used, pen, runs, run_count);
	free(runs);

	/* Succeeded: the text is placed. */
	return 0;
}

/* Gives the characters of the right-to-left runs of a text their mirror images (one unit each, as the characters are). */
static void
canvas_text_mirror(
	uint16_t *units,
	const struct layout_bidi_run *runs,
	size_t run_count)
{
	size_t run;
	size_t index;

	/* A half of a surrogate pair is no character with a mirror image, and stays. */
	for (run = 0; run < run_count; run++) {
		if ((runs[run].level & 1U) == 0U)
			continue;
		for (index = runs[run].start; index < runs[run].end; index++)
			units[index] = (uint16_t)text_mirrored(units[index]);
	}
}

/*
 * Moves the glyphs of a text, placed one after another from the left over
 * width, to where its runs show: each run after the one before it, its
 * glyphs turned when it reads from the right.  A mark without an advance
 * comes to the left edge of its letter.
 */
static void
canvas_text_order(
	struct canvas_placed *placed,
	size_t glyphs,
	double width,
	const struct layout_bidi_run *runs,
	size_t run_count)
{
	double left;
	double from;
	double to;
	double next;
	size_t run;
	size_t first;
	size_t last;
	size_t index;

	/* The runs from the left. */
	left = 0.0;
	for (run = 0; run < run_count; run++) {
		/* Its glyphs, which stand in the order of the text, and the room they take. */
		first = 0;
		while (first < glyphs && placed[first].offset < runs[run].start)
			first++;
		last = first;
		while (last < glyphs && placed[last].offset < runs[run].end)
			last++;
		if (first == last)
			continue;
		from = placed[first].written;
		to = width;
		if (last < glyphs)
			to = placed[last].written;

		/* A glyph's room ends where the next one's starts; a turned run's starts are counted from its end. */
		for (index = first; index < last; index++) {
			next = to;
			if (index + 1U < last)
				next = placed[index + 1U].written;
			if ((runs[run].level & 1U) != 0U)
				placed[index].pen = left + (to - next);
			else
				placed[index].pen = left + (placed[index].written - from);
		}
		left += to - from;
	}
}

/*
 * Moves the glyphs of the colour emoji face out of a placed text into a list
 * of their own, the others moved up to stand at the front, both in the order
 * they had.  *pictures is NULL, and nothing is allocated, when there are
 * none.  Returns 0, or ENOMEM.
 */
static int
canvas_text_split(
	struct canvas_placed *placed,
	size_t *count,
	struct canvas_placed **pictures,
	size_t *picture_count)
{
	struct canvas_placed *list;
	size_t colored;
	size_t kept;
	size_t taken;
	size_t index;

	/* A text without an emoji picture stays as it is. */
	*pictures = NULL;
	*picture_count = 0;
	colored = 0;
	for (index = 0; index < *count; index++) {
		if (placed[index].glyph.colored)
			colored++;
	}
	if (colored == 0U)
		return 0;

	/* Room for the pictures. */
	list = malloc(colored * sizeof(*list));
	if (list == NULL)
		return ENOMEM;

	/* Each glyph goes to its list. */
	kept = 0;
	taken = 0;
	for (index = 0; index < *count; index++) {
		if (placed[index].glyph.colored) {
			list[taken] = placed[index];
			taken++;
		} else {
			placed[kept] = placed[index];
			kept++;
		}
	}
	*count = kept;
	*pictures = list;
	*picture_count = taken;

	/* Succeeded: the caller owns the pictures' list. */
	return 0;
}

/*
 * Draws a filled text from the masks of its glyphs, when the state allows it:
 * a color, put on as it is, through a transform that does not flatten the
 * canvas, cut by no clip or by a box of pixels, with no glyph too large and
 * none over another.  *handled says whether it was drawn (and *note what the
 * page must be told then); when not, nothing was changed.  Returns 0, or
 * ENOMEM.
 */
/* Default oblique shear tan(14 deg) for synthetic italic (CSS Fonts 4). */
#define CANVAS_OBLIQUE_SLANT	0.249328f

/* Tells whether a face in the text system was declared as italic/oblique. */
static int
canvas_face_is_italic(
	const struct text_system *system,
	int face)
{
	int index;
	int composite;

	for (index = 0; index < system->family_count; index++) {
		if (system->families[index].face != face)
			continue;
		composite = system->families[index].composite;
		if (composite >= 0 && composite < system->composite_count &&
		    system->composites[composite].italic)
			return 1;
	}
	return 0;
}

static int
canvas_text_glyphs(
	struct canvas_surface *surface,
	struct text_system *system,
	const struct text_font *font,
	const struct canvas_placed *placed,
	size_t count,
	double start,
	double baseline,
	int *handled,
	int *note)
{
	const struct canvas_state *state;
	struct canvas_inverse inverse;
	struct canvas_glyph_image image;
	struct canvas_quad *quads;
	struct canvas_quad *quad;
	struct canvas_mask **masks;
	float linear[4];
	uint32_t color;
	double along;
	double point_x;
	double point_y;
	double quarter_x;
	double quarter_y;
	int box[4];
	int column;
	int row;
	unsigned phase_x;
	unsigned phase_y;
	size_t quad_count;
	size_t painted;
	size_t index;
	int overlaps;
	int usable;
	int plain;
	int error;

	/* A text the masks cannot give: from a paint source, put on another way, cut by a shape, or flattened by the transform. */
	*handled = 0;
	state = &surface->state;
	if (surface->spares == NULL || state->fill.source != NULL)
		return 0;
	plain = canvas_state_is_plain(state);
	if (!plain)
		return 0;
	if (state->clip != NULL && !state->clip->plain)
		return 0;
	error = canvas_matrix_invert(&inverse, &state->matrix);
	if (error != 0)
		return 0;

	/* A color that is not seen paints nothing. */
	color = canvas_fade(state->fill.color, state->global_alpha);
	if ((color >> 24) == 0U) {
		*handled = 1;
		return 0;
	}

	/* The pixels the drawing may change. */
	box[0] = 0;
	box[1] = 0;
	box[2] = surface->width;
	box[3] = surface->height;
	if (state->clip != NULL) {
		box[0] = state->clip->box[0];
		box[1] = state->clip->box[1];
		box[2] = state->clip->box[2];
		box[3] = state->clip->box[3];
	}

	/* Room for a quad and a mask of every glyph. */
	quads = calloc(count, sizeof(*quads));
	if (quads == NULL)
		return ENOMEM;
	masks = calloc(count, sizeof(*masks));
	if (masks == NULL) {
		free(quads);
		return ENOMEM;
	}

	/*
	 * The quad of each glyph with ink, whole, its pen at a quarter of a pixel; the box cuts
	 * them after the overlaps are judged, so that a clip does not change how a text is drawn.
	 */
	linear[0] = state->matrix.a;
	linear[1] = state->matrix.b;
	linear[2] = state->matrix.c;
	linear[3] = state->matrix.d;
	quad_count = 0;
	usable = 1;
	error = 0;
	for (index = 0; index < count; index++) {
		/* A pen beyond what a coordinate holds is left to the path. */
		along = start + placed[index].pen;
		point_x = (double)state->matrix.a * along + (double)state->matrix.c * baseline + (double)state->matrix.e;
		point_y = (double)state->matrix.b * along + (double)state->matrix.d * baseline + (double)state->matrix.f;
		if (!(fabs(point_x) <= (double)VEC_COORD_MAX && fabs(point_y) <= (double)VEC_COORD_MAX)) {
			usable = 0;
			break;
		}

		/* The pen's pixel, and the quarter of it the pen stands at. */
		quarter_x = floor(point_x * 4.0 + 0.5);
		quarter_y = floor(point_y * 4.0 + 0.5);
		column = (int)floor(quarter_x / 4.0);
		row = (int)floor(quarter_y / 4.0);
		phase_x = (unsigned)(quarter_x - (double)column * 4.0);
		phase_y = (unsigned)(quarter_y - (double)row * 4.0);

		/* The glyph's mask, kept or drawn now (synthetically slanted when italic without an italic face). */
		if (state->font.italic && !canvas_face_is_italic(system, placed[index].glyph.face)) {
			float slanted[4];

			slanted[0] = linear[0];
			slanted[1] = linear[1];
			slanted[2] = linear[2] - linear[0] * CANVAS_OBLIQUE_SLANT;
			slanted[3] = linear[3] - linear[1] * CANVAS_OBLIQUE_SLANT;
			error = canvas_glyph_take(surface->spares->glyphs, system, font, placed[index].code_point, &placed[index].glyph, slanted, phase_x, phase_y, &image);
		} else {
			error = canvas_glyph_take(surface->spares->glyphs, system, font, placed[index].code_point, &placed[index].glyph, linear, phase_x, phase_y, &image);
		}
		if (error != 0)
			break;
		if (image.large) {
			usable = 0;
			break;
		}
		if (image.mask == NULL)
			continue;

		/* The mask's rectangle at the pen. */
		quad = &quads[quad_count];
		quad->left = column + image.left;
		quad->top = row + image.top;
		quad->right = quad->left + image.mask->width;
		quad->bottom = quad->top + image.mask->height;
		quad->color = color;
		quad->coverage = 255U;
		quad->mask_x = 0;
		quad->mask_y = 0;
		masks[quad_count] = image.mask;
		quad->mask = (uint32_t)quad_count + 1U;
		quad_count++;

		/* Glyphs over one another are one shape, which the path paints (except opaque emboldened masks, which only the mask path widens). */
		if ((color >> 24) != 255U || !placed[index].glyph.bold) {
			overlaps = canvas_text_overlaps(quads, quad_count - 1U, quad, masks);
			if (overlaps) {
				usable = 0;
				break;
			}
		}
	}

	/* The quads painted, the whole text at once. */
	if (error == 0 && usable) {
		*handled = 1;
		painted = canvas_text_cut(quads, quad_count, box);
		canvas_text_paint(surface, quads, painted, masks, quad_count, note);
	}

	/* The holds of the masks, and the lists. */
	for (index = 0; index < quad_count; index++)
		canvas_mask_release(masks[index]);
	free(masks);
	free(quads);
	return error == ENOMEM ? ENOMEM : 0;
}

/*
 * Cuts the quads of a text to the box of pixels the drawing may change and
 * drops those left empty, keeping their order; returns how many are left.
 */
static size_t
canvas_text_cut(
	struct canvas_quad *quads,
	size_t count,
	const int box[4])
{
	struct canvas_quad quad;
	size_t kept;
	size_t index;

	/* Each quad, moved up over those dropped before it. */
	kept = 0;
	for (index = 0; index < count; index++) {
		quad = quads[index];
		if (quad.left < box[0]) {
			quad.mask_x += box[0] - quad.left;
			quad.left = box[0];
		}
		if (quad.top < box[1]) {
			quad.mask_y += box[1] - quad.top;
			quad.top = box[1];
		}
		if (quad.right > box[2])
			quad.right = box[2];
		if (quad.bottom > box[3])
			quad.bottom = box[3];
		if (quad.right <= quad.left || quad.bottom <= quad.top)
			continue;
		quads[kept] = quad;
		kept++;
	}

	/* Succeeded: the quads left stand at the front. */
	return kept;
}

/*
 * Paints the quads of a text, the canvas made ready once for the rectangle
 * that holds them all.  A canvas without pixels drops them.
 */
static void
canvas_text_paint(
	struct canvas_surface *surface,
	const struct canvas_quad *quads,
	size_t count,
	struct canvas_mask *const *masks,
	size_t mask_count,
	int *note)
{
	int bounds[4];
	size_t index;
	int error;

	/* No ink on the canvas. */
	if (count == 0U)
		return;

	/* The rectangle that holds every quad. */
	bounds[0] = quads[0].left;
	bounds[1] = quads[0].top;
	bounds[2] = quads[0].right;
	bounds[3] = quads[0].bottom;
	for (index = 1; index < count; index++) {
		if (quads[index].left < bounds[0])
			bounds[0] = quads[index].left;
		if (quads[index].top < bounds[1])
			bounds[1] = quads[index].top;
		if (quads[index].right > bounds[2])
			bounds[2] = quads[index].right;
		if (quads[index].bottom > bounds[3])
			bounds[3] = quads[index].bottom;
	}

	/* The canvas ready, and the quads over it. */
	error = canvas_begin(surface, bounds[0], bounds[1], bounds[2], bounds[3], 0, note);
	if (error != 0) {
		*note = CANVAS_NOTE_NONE;
		return;
	}
	canvas_emit_quads(surface, CANVAS_RUN_OVER, quads, count, masks, mask_count);
}

/*
 * Tells whether the ink of a quad meets that of one of the quads before it
 * (the last CANVAS_OVERLAP_REACH of them), where both cover a pixel more than
 * a little.
 */
static int
canvas_text_overlaps(
	const struct canvas_quad *quads,
	size_t count,
	const struct canvas_quad *quad,
	struct canvas_mask *const *masks)
{
	const struct canvas_quad *other;
	const struct canvas_mask *mine;
	const struct canvas_mask *theirs;
	unsigned first_alpha;
	unsigned second_alpha;
	size_t index;
	size_t first;
	int left;
	int top;
	int right;
	int bottom;
	int row;
	int column;

	/* The quads near enough in the line. */
	first = 0;
	if (count > CANVAS_OVERLAP_REACH)
		first = count - CANVAS_OVERLAP_REACH;
	mine = masks[quad->mask - 1U];
	for (index = first; index < count; index++) {
		/* Where the two rectangles meet. */
		other = &quads[index];
		left = quad->left > other->left ? quad->left : other->left;
		top = quad->top > other->top ? quad->top : other->top;
		right = quad->right < other->right ? quad->right : other->right;
		bottom = quad->bottom < other->bottom ? quad->bottom : other->bottom;
		if (right <= left || bottom <= top)
			continue;

		/* A pixel both cover there. */
		theirs = masks[other->mask - 1U];
		for (row = top; row < bottom; row++) {
			for (column = left; column < right; column++) {
				first_alpha = mine->alpha[(size_t)(quad->mask_y + row - quad->top) * (size_t)mine->width + (size_t)(quad->mask_x + column - quad->left)];
				second_alpha = theirs->alpha[(size_t)(other->mask_y + row - other->top) * (size_t)theirs->width + (size_t)(other->mask_x + column - other->left)];
				if (first_alpha * second_alpha / 255U > CANVAS_OVERLAP_LEVEL)
					return 1;
			}
		}
	}

	/* Succeeded: it stands apart. */
	return 0;
}

/*
 * Draws a text as the path of its glyphs' outlines, filled or stroked: the
 * surface's path is put away meanwhile.  Returns 0, or ENOMEM.
 */
static int
canvas_text_outlines(
	struct canvas_surface *surface,
	struct text_system *system,
	const struct text_font *font,
	const struct canvas_placed *placed,
	size_t count,
	double start,
	double baseline,
	int stroke,
	int *note)
{
	struct canvas_glyph_scratch scratch;
	struct truetype_glyph_outline outline;
	struct canvas_glyph_map map;
	struct vec_path saved;
	unsigned units_per_em;
	unsigned from;
	unsigned contour;
	double size;
	size_t index;
	int face;
	int error;

	/* The glyphs' outlines as the surface's path. */
	saved = surface->path;
	vec_path_init(&surface->path);
	memset(&scratch, 0, sizeof(scratch));
	size = (double)font->size;
	error = 0;
	for (index = 0; index < count; index++) {
		units_per_em = 0U;
		error = canvas_glyph_read(system, font, placed[index].code_point, &scratch, &outline, &units_per_em, &face);
		if (error == ENOMEM)
			break;
		if (error == 0 && units_per_em != 0U) {
			struct vec_matrix glyph_matrix;

			glyph_matrix = surface->state.matrix;
			map.x = start + placed[index].pen;
			map.y = baseline;
			if (surface->state.font.italic && !canvas_face_is_italic(system, face)) {
				glyph_matrix.e = surface->state.matrix.a * (float)map.x + surface->state.matrix.c * (float)map.y + surface->state.matrix.e;
				glyph_matrix.f = surface->state.matrix.b * (float)map.x + surface->state.matrix.d * (float)map.y + surface->state.matrix.f;
				glyph_matrix.c = surface->state.matrix.c - surface->state.matrix.a * CANVAS_OBLIQUE_SLANT;
				glyph_matrix.d = surface->state.matrix.d - surface->state.matrix.b * CANVAS_OBLIQUE_SLANT;
				map.x = 0.0;
				map.y = 0.0;
			}
			map.scale_x = size / (double)units_per_em;
			map.scale_y = size / (double)units_per_em;
			from = 0U;
			for (contour = 0; contour < outline.contour_count; contour++) {
				if (outline.contour_ends[contour] >= outline.point_count)
					break;
				canvas_glyph_contour(&surface->path, &glyph_matrix, &map, outline.points + from, outline.contour_ends[contour] + 1U - from);
				from = outline.contour_ends[contour] + 1U;
			}
		}
		error = 0;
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
	return error == ENOMEM ? ENOMEM : 0;
}

/*
 * Makes a bitmap of an emoji glyph's picture, turning its premultiplied words
 * into the straight alpha a bitmap holds.  Returns 0, or an error of
 * img_bitmap_create.
 */
static int
canvas_glyph_picture(
	const struct text_glyph *glyph,
	struct img_bitmap *picture)
{
	const uint32_t *words;
	uint32_t word;
	uint32_t straight;
	uint32_t alpha;
	uint32_t channel;
	unsigned shift;
	size_t count;
	size_t index;
	int error;

	/* Makes the bitmap, transparent, of the picture's size. */
	error = img_bitmap_create(picture, glyph->width, glyph->height);
	if (error != 0)
		return error;

	/* Each pixel, its channels divided by its alpha, rounded and held at the most. */
	words = (const uint32_t *)(const void *)glyph->bitmap;
	count = (size_t)glyph->width * (size_t)glyph->height;
	for (index = 0; index < count; index++) {
		word = words[index];
		alpha = word >> 24;
		straight = 0U;
		if (alpha == 255U) {
			straight = word;
		} else if (alpha != 0U) {
			straight = alpha << 24;
			for (shift = 0U; shift < 24U; shift += 8U) {
				channel = (word >> shift) & 0xffU;
				channel = (channel * 255U + alpha / 2U) / alpha;
				if (channel > 255U)
					channel = 255U;
				straight |= channel << shift;
			}
		}
		picture->pixels[index] = straight;
	}

	/* Succeeded: the caller releases the bitmap. */
	return 0;
}

/*
 * Draws the emoji pictures of a text as images, each at its pen, through the
 * transform, the clip and the alpha of the paint the text is drawn with (its
 * color is not used, nor is a gradient or a pattern).  *note is raised to
 * what the page must be told.  The state is left as it was.  Returns 0, or
 * ENOMEM.
 */
static int
canvas_text_pictures(
	struct canvas_surface *surface,
	struct text_system *system,
	const struct text_font *font,
	const struct canvas_placed *pictures,
	size_t count,
	double start,
	double baseline,
	int stroke,
	int *note)
{
	const struct canvas_paint *paint;
	struct text_font drawn;
	struct text_font each;
	struct text_glyph glyph;
	struct img_bitmap picture;
	struct vec_matrix saved;
	float linear[4];
	uint32_t ink;
	uint32_t code_point;
	double alpha;
	double saved_alpha;
	double drawn_size;
	double reach;
	double other;
	double fit;
	double along;
	double point_x;
	double point_y;
	unsigned pixels;
	size_t index;
	int saved_smoothing;
	int uniform;
	int drawn_note;
	int error;

	/* The paint's alpha with the global one; nothing shows of a picture without any. */
	paint = &surface->state.fill;
	if (stroke)
		paint = &surface->state.stroke;
	alpha = 1.0;
	if (paint->source == NULL)
		alpha = (double)(paint->color >> 24) / 255.0;
	alpha *= surface->state.global_alpha;
	if (!(alpha > 0.0))
		return 0;

	/* A font of no size has no pictures. */
	if (font->size <= 0.0f)
		return 0;

	/* A transform that only moves and scales evenly is met by the size the pictures are made at. */
	saved = surface->state.matrix;
	uniform = 0;
	drawn_size = 0.0;
	if (saved.b == 0.0f && saved.c == 0.0f && saved.a == saved.d && saved.a > 0.0f) {
		drawn_size = floor((double)font->size * (double)saved.a + 0.5);
		if (drawn_size >= 1.0 && drawn_size <= (double)CANVAS_PICTURE_PIXELS_MAX)
			uniform = 1;
	}

	/* Any other is applied to a picture made at about the size it covers. */
	if (uniform) {
		linear[0] = 1.0f;
		linear[1] = 0.0f;
		linear[2] = 0.0f;
		linear[3] = 1.0f;
	} else {
		reach = hypot((double)saved.a, (double)saved.b);
		other = hypot((double)saved.c, (double)saved.d);
		if (other > reach)
			reach = other;
		if (!isfinite(reach) || reach == 0.0)
			return 0;
		drawn_size = floor((double)font->size * reach + 0.5);
		if (drawn_size < 1.0)
			drawn_size = 1.0;
		if (drawn_size > (double)CANVAS_PICTURE_PIXELS_MAX)
			drawn_size = (double)CANVAS_PICTURE_PIXELS_MAX;
		fit = (double)font->size / drawn_size;
		linear[0] = (float)((double)saved.a * fit);
		linear[1] = (float)((double)saved.b * fit);
		linear[2] = (float)((double)saved.c * fit);
		linear[3] = (float)((double)saved.d * fit);
	}

	/* The font the pictures are made in, at that size and with no outline. */
	pixels = (unsigned)drawn_size;
	drawn = *font;
	drawn.size = (float)pixels;
	drawn.pixels = pixels;
	drawn.stroke = 0;

	/* The colour the layers of a colour face take; a gradient or a pattern, which they are not filled with, gives black. */
	ink = 0xff000000U;
	if (paint->source == NULL)
		ink |= paint->color & 0xffffffU;

	/* A picture is smoothed whatever imageSmoothingEnabled says, as a text is. */
	saved_alpha = surface->state.global_alpha;
	saved_smoothing = surface->state.smoothing;
	surface->state.global_alpha = alpha;
	surface->state.smoothing = 1;

	/* Each picture, drawn as an image whose top left stands at its place from the pen. */
	error = 0;
	for (index = 0; index < count; index++) {
		/* The emoji face's picture by its number; another face's (one of colour layers) from that face. */
		each = drawn;
		code_point = TEXT_GLYPH_EMOJI + pictures[index].glyph.index;
		if (pictures[index].glyph.face != TEXT_FACE_EMOJI) {
			each.face = pictures[index].glyph.face;
			each.composite = 0;
			each.slant = pictures[index].glyph.slant;
			each.ink = ink;
			code_point = TEXT_GLYPH_NUMBERED + pictures[index].glyph.index;
		}
		error = text_glyph(system, &each, code_point, 1, &glyph);
		if (error == ENOMEM)
			break;
		if (error != 0 || !glyph.colored)
			continue;
		if (glyph.bitmap == NULL || glyph.width <= 0 || glyph.height <= 0)
			continue;

		/* The pen in the canvas's pixels; a transform that neither turns nor slants puts it on a whole pixel. */
		along = start + pictures[index].pen;
		point_x = (double)saved.a * along + (double)saved.c * baseline + (double)saved.e;
		point_y = (double)saved.b * along + (double)saved.d * baseline + (double)saved.f;
		if (!(fabs(point_x) <= (double)VEC_COORD_MAX && fabs(point_y) <= (double)VEC_COORD_MAX))
			continue;
		if (saved.b == 0.0f && saved.c == 0.0f) {
			point_x = floor(point_x + 0.5);
			point_y = floor(point_y + 0.5);
		}
		surface->state.matrix.a = linear[0];
		surface->state.matrix.b = linear[1];
		surface->state.matrix.c = linear[2];
		surface->state.matrix.d = linear[3];
		surface->state.matrix.e = (float)point_x;
		surface->state.matrix.f = (float)point_y;

		/* The picture, straight alpha, drawn once. */
		error = canvas_glyph_picture(&glyph, &picture);
		if (error == ENOMEM)
			break;
		if (error != 0)
			continue;
		drawn_note = CANVAS_NOTE_NONE;
		canvas_draw_image(surface, &picture, 0.0, 0.0, (double)glyph.width, (double)glyph.height, (double)glyph.left, -(double)glyph.top, (double)glyph.width, (double)glyph.height, &drawn_note);
		img_bitmap_release(&picture);
		if (drawn_note > *note)
			*note = drawn_note;
	}

	/* The state as it was. */
	surface->state.matrix = saved;
	surface->state.global_alpha = saved_alpha;
	surface->state.smoothing = saved_smoothing;
	if (error == ENOMEM)
		return ENOMEM;

	/* Succeeded: the pictures are drawn. */
	return 0;
}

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
