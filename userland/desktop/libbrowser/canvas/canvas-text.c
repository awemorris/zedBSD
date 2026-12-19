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
 * The widths are the advances of the glyphs at the font's fractional size;
 * the ink is the boxes of the glyphs (whole pixels).
 */

#include "canvas/canvas.h"


/* How far above the alphabetic baseline the hanging baseline is, as a part of the font's ascent. */
#define CANVAS_HANGING_PART 0.8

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
	int at_start;
	int at_end;
	size_t index;
	int error;

	/* The font's own vertical measures. */
	error = text_font_metrics(system, font, &vertical);
	if (error != 0)
		return error;
	ascent = (double)vertical.ascent;
	descent = (double)vertical.descent;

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
	}

	/* Where the text starts against the point it is drawn at: its start, its end or its middle. */
	at_start = state->align == CANVAS_ALIGN_LEFT || (state->align == CANVAS_ALIGN_START && !rtl) || (state->align == CANVAS_ALIGN_END && rtl);
	at_end = state->align == CANVAS_ALIGN_RIGHT || (state->align == CANVAS_ALIGN_END && !rtl) || (state->align == CANVAS_ALIGN_START && rtl);
	shift = -pen / 2.0;
	if (at_start)
		shift = 0.0;
	else if (at_end)
		shift = -pen;

	/* How far the baseline the text is drawn on lies above the alphabetic one. */
	switch (state->baseline) {
	case CANVAS_BASELINE_TOP:
		offset = ascent;
		break;
	case CANVAS_BASELINE_HANGING:
		offset = ascent * CANVAS_HANGING_PART;
		break;
	case CANVAS_BASELINE_MIDDLE:
		offset = (ascent - descent) / 2.0;
		break;
	case CANVAS_BASELINE_IDEOGRAPHIC:
	case CANVAS_BASELINE_BOTTOM:
		offset = -descent;
		break;
	default:
		offset = 0.0;
		break;
	}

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
