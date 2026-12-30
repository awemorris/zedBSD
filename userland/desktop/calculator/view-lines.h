/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The expression broken into lines: where the parts of a frame go, how wide
 * each item is, where each line begins, and the edges between items.
 */

#ifndef CALCULATOR_VIEW_LINES_H
#define CALCULATOR_VIEW_LINES_H

#include "view.h"

/*
 * Where the parts of one frame go, and how wide each item of the expression is.
 */
struct calc_view_frame {
	struct kl_rect expression;	/* The lines' viewport. */
	struct kl_rect answer;		/* The line under them. */
	int right;			/* Where the lines end. */
	int room;			/* How wide a line may be. */
	int origin;			/* The first line's top. */
	unsigned pixels;		/* The expression's text size. */
	int line_height;
	int widths[CALC_ITEMS_MAX];	/* Each item's. */
	int trims[CALC_ITEMS_MAX];	/* The part of it that is space at its end. */
	int marks[CALC_ITEMS_MAX];	/* The part of it that is a group mark at its start. */
	unsigned char binary[CALC_ITEMS_MAX];	/* It may not start a line. */
};

/* Measures each item of the expression at the frame's text size. */
void calc_view_measure(const struct calc_view *view, const struct kl_style *style, const struct calc_expression *expression, struct calc_view_frame *frame);

/* Breaks the measured expression into the view's lines. */
void calc_view_break(struct calc_view *view, const struct calc_expression *expression, const struct calc_view_frame *frame);

/* The line the caret is shown on. */
int calc_view_caret_line(const struct calc_view *view, const struct calc_expression *expression);

/* The x of the edge before item index of a line, of count items in all. */
int calc_view_boundary_x(const struct calc_view *view, const struct calc_view_frame *frame, int count, int line, int index);

/* How wide an item is on a line that starts at item first. */
int calc_view_item_width(const struct calc_view_frame *frame, int first, int index);

#endif
