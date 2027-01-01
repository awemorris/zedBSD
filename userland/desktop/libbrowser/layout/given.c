/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What a box is given besides its style, its content, its room and the height
 * of its containing block: the things its parents write on it or hold for it
 * that its layout reads.  Each kept layout of a box (the record of an item's
 * layouts, flex.c; the max-content and the min-content widths, position.c) is
 * kept under the number made here, so that something more that a layout reads
 * of its surroundings is added in this one place.
 */

#include "layout/layout.h"

#include <stddef.h>
#include <stdint.h>

/* The folding of what a grid's repeated tracks read of the box it is in. */
static uint64_t given_grid_limits(const struct layout_tree *tree, const struct layout_box *box, uint64_t hash);

/*
 * Makes a number of what a layout of a box reads of its surroundings besides
 * its room and its containing block's height: two layouts of the box in one
 * style and the same room and height come out alike when the numbers are the
 * same.  The box's style is the one it is laid out with.
 */
uint64_t
layout_given_around(
	const struct layout_tree *tree,
	const struct layout_box *box)
{
	uint64_t hash;

	/* The coordinates it is laid out in, and the height a table around it keeps for it. */
	hash = 0;
	hash = layout_trace_fold(hash, (uint64_t)tree->logical_mode);
	hash = layout_trace_fold(hash, (uint64_t)(int64_t)box->table_wrapper_height);

	/* An item laid out along its row has the row's room. */
	hash = layout_trace_fold(hash, (uint64_t)box->grid_orthogonal);
	if (box->grid_orthogonal)
		hash = layout_trace_fold(hash, (uint64_t)(int64_t)box->grid_room);

	/* A width limit set aside still bounds the repeated tracks of a grid. */
	hash = layout_trace_fold(hash, (uint64_t)box->max_width_hidden);
	if (box->max_width_hidden)
		hash = layout_trace_fold(hash, (uint64_t)(int64_t)box->max_width_aside);

	/* The same of the minimum. */
	hash = layout_trace_fold(hash, (uint64_t)box->min_width_hidden);
	if (box->min_width_hidden)
		hash = layout_trace_fold(hash, (uint64_t)(int64_t)box->min_width_aside);

	/* A grid's own percentage limits. */
	if (box->style->display == CSS_DISPLAY_GRID || box->style->display == CSS_DISPLAY_INLINE_GRID)
		hash = given_grid_limits(tree, box, hash);
	return hash;
}

/*
 * Folds what the repeated tracks of a grid read for the percentage limits of
 * the grid: the width of the box it is in, which may not be the grid's room,
 * and that box's height as its style has it, which a container may have
 * overridden for this layout and which the containing height does not say.
 */
static uint64_t
given_grid_limits(
	const struct layout_tree *tree,
	const struct layout_box *box,
	uint64_t hash)
{
	const struct css_style *style;
	layout_unit basis;
	int widths;
	int heights;
	int found;

	/* Which limits are percentages. */
	style = box->style;
	widths = css_length_relative(&style->min_width) || css_length_relative(&style->max_width);
	heights = css_length_relative(&style->min_height) || css_length_relative(&style->max_height);
	if (!widths && !heights)
		return hash;

	/* The height they are of. */
	basis = 0;
	found = layout_grid_parent_height(tree, box, &basis);
	hash = layout_trace_fold(hash, (uint64_t)found);
	hash = layout_trace_fold(hash, (uint64_t)(int64_t)basis);

	/* The width (the limits of a vertical grid's height are the ones of its width once it has its logical style). */
	if (box->parent != NULL && (widths || style->writing_mode != CSS_WRITING_HORIZONTAL_TB))
		hash = layout_trace_fold(hash, (uint64_t)(int64_t)box->parent->width);
	return hash;
}
