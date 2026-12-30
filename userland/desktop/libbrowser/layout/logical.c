/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Writing modes: a box whose writing mode differs from the coordinate
 * system its parent is laid out in is laid out in its own logical
 * coordinates, with the horizontal algorithms.
 *
 * The coordinate system of a layout is the tree's logical_mode (horizontal
 * at the root).  A vertical box starts a domain: it and its descendants of
 * the same writing mode get logical styles (width and height swapped,
 * block-start on top and line-left on the left, the writing mode
 * horizontal), the block, inline, flex and grid layouts run unchanged, and
 * the domain's geometry is turned back into physical coordinates (vertical-lr
 * transposes, vertical-rl also mirrors the block axis) before the physical
 * styles come back.  Lines keep their logical coordinates and are painted
 * vertical.  A descendant of another writing mode is the root of a domain
 * of its own; the outer domain moves only its box.  A horizontal item of a
 * vertical flex or grid container carries, in the container's coordinates,
 * the style of a vertical item seen from there (turned), so that the flex and
 * grid layouts place it as an orthogonal item; it has its physical style back
 * only while it is laid out itself.  An orthogonal root's
 * inline size is its containing block's block size when that is definite,
 * otherwise the viewport's.
 * https://drafts.csswg.org/css-writing-modes-4/#abstract-box
 * https://drafts.csswg.org/css-writing-modes-4/#orthogonal-flows
 */

#include "layout/layout.h"

#include <errno.h>
#include <string.h>

/*
 * sideways-lr is laid out like vertical-lr with the inline axis turned the
 * other way (its line starts at the bottom): a mode of its own here, next to
 * the three writing modes of the style.
 */
#define LOGICAL_SIDEWAYS_LR	LAYOUT_SIDEWAYS_LR

static int logical_mode_of(const struct css_style *style);

static int logical_vertical(int mode);
static layout_unit logical_containing_extent(const struct layout_tree *tree, const struct layout_box *box, int own);
static int logical_fits_content(const struct layout_box *box, int room_definite);
static int logical_grid_orthogonal(const struct layout_box *box);
static int logical_grid_container(const struct layout_box *box);
static int logical_subgrid_kept(const struct layout_box *box);
static void logical_keep_widths(struct layout_box *box, const struct layout_kept_width *most, const struct layout_kept_narrow *least, int asked);
static int logical_lay(struct layout_tree *tree, struct layout_box *box, layout_unit containing_width, layout_unit room, int outer);
static int logical_keep_style(struct layout_tree *tree, struct layout_box *box);
static int logical_turn(struct layout_tree *tree, struct layout_box *box, int mode);
static void logical_turn_style(struct css_style *style, int mode);
static void logical_unturn_style(struct css_style *style, const struct css_style *kept, int mode);
static void logical_sizes_swap(struct css_style *style);
static void logical_sides_to_logical(struct css_length *sides, int mode);
static void logical_floats_to_logical(float *sides, int mode);
static void logical_ints_to_logical(int *sides, int mode);
static void logical_colors_to_logical(uint32_t *sides, int mode);
static void logical_units_to_physical(layout_unit *sides, int mode);
static void logical_units_to_logical(layout_unit *sides, int mode);
static void logical_style(struct css_style *style, int mode);
static int logical_convert(struct layout_tree *tree, struct layout_box *box, int mode);
static void logical_unflip(struct layout_box *box, int mode, layout_unit parent_width, layout_unit parent_height, int root);
static void logical_box_to_physical(struct layout_box *box, int mode, layout_unit parent_width, layout_unit parent_height, int place);
static void logical_box_to_logical(struct layout_box *box, int mode);
static void logical_static_to_physical(struct layout_box *child, int mode, layout_unit width, layout_unit height);
static void logical_static_mirror_down(struct layout_box *child, layout_unit height);
static int logical_restore(struct layout_tree *tree, struct layout_box *box);

/* Reports the mode a style lays its box out in (sideways-lr is its own). */
static int
logical_mode_of(
	const struct css_style *style)
{
	/* sideways-lr is vertical-lr flowing the other way along its lines. */
	if (style->writing_mode == CSS_WRITING_VERTICAL_LR && style->writing_sideways == 1)
		return LOGICAL_SIDEWAYS_LR;
	return style->writing_mode;
}

/* Reports a style's writing mode as position-area reads it: sideways-lr is the mode 3. */
int
position_area_mode(
	const struct css_style *style)
{
	return logical_mode_of(style);
}

/*
 * Reports the writing mode a box was given (its physical style's, when a
 * domain has its logical style in place).
 */
int
layout_physical_mode(
	const struct layout_box *box)
{
	/* The style the page gave the box. */
	if (box->physical_style != NULL)
		return box->physical_style->writing_mode;

	/* Succeeded: the box's own style is physical. */
	return box->style->writing_mode;
}

/*
 * Tells whether a box is being laid out in coordinates of its own, whose lines run across those of the block that holds
 * it in its flow (a flex or grid container gives its items their margins).
 */
int
layout_logical_across(
	const struct layout_box *box)
{
	int display;
	int own;
	int outer;

	/* Only the root of a domain, in the flow of a block. */
	if (!box->logical_root || box->parent == NULL || box->out_of_flow)
		return 0;
	display = box->parent->style->display;
	if (display == CSS_DISPLAY_FLEX || display == CSS_DISPLAY_INLINE_FLEX ||
	    display == CSS_DISPLAY_GRID || display == CSS_DISPLAY_INLINE_GRID)
		return 0;

	/* One of the two is vertical, and the other is not. */
	own = logical_vertical(layout_physical_mode(box));
	outer = logical_vertical(layout_physical_mode(box->parent));
	return own != outer;
}

/*
 * Tells whether a box is laid out in a coordinate system of its own: its
 * writing mode is not the one its parent is laid out in.
 */
int
layout_logical_wanted(
	const struct layout_tree *tree,
	const struct layout_box *box)
{
	int display;
	int mode;
	int kept;

	/* A box of the domain being laid out uses the domain's coordinates (a turned item has its own again). */
	if (box->physical_style != NULL)
		return box->turned;

	/* Otherwise its writing mode against the system it is laid out in. */
	mode = logical_mode_of(box->style);
	if (mode == tree->logical_mode)
		return 0;

	/* A vertical subgrid with horizontal items places them in physical coordinates. */
	if (tree->logical_mode == CSS_WRITING_HORIZONTAL_TB) {
		kept = logical_subgrid_kept(box);
		if (kept)
			return 0;
	}

	/*
	 * The items of a horizontal flex or grid container keep the container's
	 * own handling of their writing modes.
	 */
	if (tree->logical_mode == CSS_WRITING_HORIZONTAL_TB && box->parent != NULL && !box->out_of_flow) {
		display = box->parent->style->display;
		if ((display == CSS_DISPLAY_GRID || display == CSS_DISPLAY_INLINE_GRID) && !logical_grid_orthogonal(box))
			return 0;

		/* A replaced item is sized by its image's ratio, whatever its writing mode. */
		if (box->replaced && (display == CSS_DISPLAY_FLEX || display == CSS_DISPLAY_INLINE_FLEX))
			return 0;
	}

	/* Succeeded: the box needs its own coordinates. */
	return 1;
}

/*
 * Tells whether an item of a horizontal grid is laid out in its own
 * (vertical) coordinates: a vertical item of a horizontal grid whose
 * size the grid lays out as a block (not a replaced or atomic one).
 */
static int
logical_grid_orthogonal(
	const struct layout_box *box)
{
	/* Only a vertical item of a horizontal grid is orthogonal to it. */
	if (box->parent->style->writing_mode != CSS_WRITING_HORIZONTAL_TB ||
	    box->style->writing_mode == CSS_WRITING_HORIZONTAL_TB)
		return 0;

	/* Replaced and atomic items keep the grid's own handling. */
	if (box->replaced || box->atomic)
		return 0;

	/* Succeeded: the item is orthogonal. */
	return 1;
}

/* Tells whether a box is a grid container (NULL is none). */
static int
logical_grid_container(
	const struct layout_box *box)
{
	/* A box's display says what lays its children out. */
	if (box == NULL)
		return 0;

	/* Succeeded: the answer. */
	return box->style->display == CSS_DISPLAY_GRID || box->style->display == CSS_DISPLAY_INLINE_GRID;
}

/*
 * Tells whether a box is a subgrid that keeps placing its items in physical
 * coordinates: a subgrid of a grid with a horizontal item in its flow.
 */
static int
logical_subgrid_kept(
	const struct layout_box *box)
{
	const struct layout_box *child;
	int display;

	/* Only a grid inside a grid. */
	display = box->style->display;
	if (display != CSS_DISPLAY_GRID && display != CSS_DISPLAY_INLINE_GRID)
		return 0;
	if (box->parent == NULL)
		return 0;
	display = box->parent->style->display;
	if (display != CSS_DISPLAY_GRID && display != CSS_DISPLAY_INLINE_GRID)
		return 0;

	/* Only one that subgrids an axis. */
	if (box->style->column_subgrid == NULL && box->style->row_subgrid == NULL)
		return 0;

	/* A grid places its absolute children by its logical lines, so only its items count. */
	for (child = box->first_child; child != NULL; child = child->next) {
		if (child->style->writing_mode == CSS_WRITING_HORIZONTAL_TB &&
		    child->style->position != CSS_POSITION_ABSOLUTE)
			return 1;
	}

	/* The subgrid has no horizontal item. */
	return 0;
}

/*
 * Lays out a box in its own writing mode's coordinates (layout_block's
 * job) and leaves its box in the coordinates of the system its parent is
 * laid out in.  room is what floats beside the box leave of the containing
 * width, for a box whose inline axis is its parent's.  A turned item has its
 * physical style back while it is laid out.
 */
int
layout_logical(
	struct layout_tree *tree,
	struct layout_box *box,
	layout_unit containing_width,
	layout_unit room)
{
	struct layout_kept_width most[LAYOUT_KEPT_WIDTHS];
	struct layout_kept_narrow least[LAYOUT_KEPT_NARROW];
	struct css_style *kept;
	struct css_style *style;
	int asked;
	int mode;
	int error;

	/* The widths its container measured of it, in the container's coordinates, hold after a layout: the content is the same. */
	memcpy(most, box->max_content, sizeof(most));
	memcpy(least, box->min_content, sizeof(least));
	asked = box->min_content_asked;

	/* A box of its own writing mode, in the system being laid out. */
	if (!box->turned) {
		error = logical_lay(tree, box, containing_width, room, tree->logical_mode);
		if (error != 0)
			return error;
		logical_keep_widths(box, most, least, asked);

		/* Succeeded: the box is laid out. */
		return 0;
	}

	/* A turned item goes back to its physical style, as the root of a domain in the container's coordinates. */
	kept = box->physical_style;
	mode = box->turned_mode;
	style = layout_style_w(tree, box);
	if (style == NULL)
		return ENOMEM;
	logical_unturn_style(style, kept, mode);
	layout_forget_widths(box);
	box->turned = 0;
	box->physical_style = NULL;

	/* The layout. */
	error = logical_lay(tree, box, containing_width, room, mode);

	/* Turned again whatever happened: the container's layout goes on with it, and the restore knows it by this. */
	box->physical_style = kept;
	box->turned = 1;
	style = layout_style_w(tree, box);
	if (style == NULL)
		return ENOMEM;
	logical_turn_style(style, mode);
	layout_forget_widths(box);
	if (error != 0)
		return error;
	logical_keep_widths(box, most, least, asked);

	/* Succeeded: the item is laid out. */
	return 0;
}

/*
 * Puts back the widths measured of a box in its parent's coordinates, which
 * the styles changed for its layout made it forget (the widths the layout
 * itself measured are in other coordinates and go).
 */
static void
logical_keep_widths(
	struct layout_box *box,
	const struct layout_kept_width *most,
	const struct layout_kept_narrow *least,
	int asked)
{
	/* The max-content and min-content widths, and whether the narrowest one was asked for. */
	memcpy(box->max_content, most, sizeof(box->max_content));
	memcpy(box->min_content, least, sizeof(box->min_content));
	box->min_content_asked = (unsigned char)asked;
}

/*
 * Lays out a box in its own writing mode's coordinates (see layout_logical)
 * in the system of the mode outer.
 */
static int
logical_lay(
	struct layout_tree *tree,
	struct layout_box *box,
	layout_unit containing_width,
	layout_unit room,
	int outer)
{
	layout_unit saved_containing_height;
	layout_unit available;
	layout_unit beside;
	struct css_length margin[4];
	struct css_style *style;
	int across;
	int saved_definite;
	int saved_mode;
	int own;
	int fit;
	int restored;
	int error;

	/* The box's system (outer is its parent's). */
	own = logical_mode_of(box->style);

	/* A vertical box's domain gets its logical styles. */
	if (logical_vertical(own)) {
		error = logical_convert(tree, box, own);
		if (error != 0)
			return error;
	}

	/*
	 * The room along the box's inline axis: the containing block's size in
	 * that direction when it is known (its block size in the parent's
	 * system when the two are orthogonal), otherwise the viewport's.
	 */
	beside = room;
	available = containing_width;
	if (logical_vertical(own) != logical_vertical(outer)) {
		if (box->out_of_flow) {
			available = logical_containing_extent(tree, box, own);
		} else if (tree->containing_height_definite) {
			available = tree->containing_height;
		} else if (box->grid_orthogonal && box->grid_room < 0 && logical_grid_container(box->parent)) {
			/* The lines of a grid item run down a row not yet sized, which is as tall as they are: none is broken. */
			available = LAYOUT_ROOM_UNBOUNDED;
		} else if (logical_vertical(own)) {
			available = tree->viewport_height;
		} else {
			available = tree->viewport_width;
		}
		room = available;
	}

	/* The parent's inline size is the box's block-axis containing size when they are orthogonal. */
	saved_containing_height = tree->containing_height;
	saved_definite = tree->containing_height_definite;
	saved_mode = tree->logical_mode;
	if (logical_vertical(own) != logical_vertical(outer)) {
		tree->containing_height = containing_width;
		tree->containing_height_definite = 1;
	}
	tree->logical_mode = own;

	/*
	 * The layout in the box's own coordinates (as the root of a domain it
	 * owns a formatting context).  An orthogonal block in a block container
	 * is as wide as its content (fit-content in the room) rather than the
	 * whole room.
	 */
	box->logical_root = 1;
	fit = 0;
	if (logical_vertical(own) != logical_vertical(outer) && box->parent != NULL)
		fit = logical_fits_content(box, saved_definite);
	if (fit) {
		error = layout_shrink_to_fit(tree, box, available);
	} else {
		error = layout_block_beside(tree, box, available, room);
	}
	across = layout_logical_across(box);
	box->logical_root = 0;
	tree->logical_mode = saved_mode;
	tree->containing_height = saved_containing_height;
	tree->containing_height_definite = saved_definite;

	/* The domain back to physical coordinates, and its styles back. */
	if (logical_vertical(own)) {
		logical_unflip(box, own, 0, 0, 1);
		restored = logical_restore(tree, box);
		if (error == 0)
			error = restored;
	}
	if (error != 0)
		return error;

	/* The box in its parent's system, whose domain moves it as one box. */
	if (logical_vertical(outer))
		logical_box_to_logical(box, outer);

	/* A box across its parent's lines stands along them by its margins there, which are read in the parent's coordinates. */
	if (across) {
		style = layout_style_w(tree, box);
		if (style == NULL)
			return ENOMEM;
		memcpy(margin, style->margin, sizeof(margin));
		if (logical_vertical(outer))
			logical_sides_to_logical(style->margin, outer);
		layout_auto_margins(box, beside);
		memcpy(style->margin, margin, sizeof(margin));
	}

	/* An orthogonal root's margins do not collapse with its parent's. */
	box->collapsed_top = layout_margin_from(box->margin[CSS_TOP]);
	box->collapsed_bottom = layout_margin_from(box->margin[CSS_BOTTOM]);

	/* Succeeded: the box is laid out. */
	return 0;
}

/*
 * Tells whether an orthogonal box's auto inline size fits its content: a
 * float, an inline block, a box out of the flow, a flex item, or a block-level box of a
 * block container or a flex container (a grid item is sized by its container).
 */
static int
logical_fits_content(
	const struct layout_box *box,
	int room_definite)
{
	int display;
	int align;

	/* An inline size of its own is kept. */
	if (box->style->width.unit != CSS_UNIT_AUTO)
		return 0;

	/* A replaced box has its own size. */
	if (box->replaced)
		return 0;

	/* Floats, inline blocks and boxes out of the flow shrink to fit their content. */
	if (box->floating != CSS_FLOAT_NONE || box->out_of_flow || box->atomic)
		return 1;

	/* Grid items are sized by their containers (a flex item's inline size is its content's until the line stretches it). */
	display = box->parent->style->display;
	if (display == CSS_DISPLAY_GRID || display == CSS_DISPLAY_INLINE_GRID) {
		/* A grid item stretches across its row when the row's size is known (its align-self is stretch, its physical height auto). */
		align = box->style->align_self;
		if (align == CSS_ALIGN_AUTO || align == CSS_ALIGN_NORMAL)
			align = box->parent->style->align_items;
		if (align == CSS_ALIGN_NORMAL || align == CSS_ALIGN_AUTO || align == CSS_ALIGN_STRETCH)
			return !room_definite;
		return 1;
	}

	/* Succeeded: the box fits its content. */
	return 1;
}

/*
 * The size along an orthogonal box's inline axis of the containing block a
 * box out of the flow is placed in: its grid area, the padding box of its
 * nearest positioned ancestor, or the viewport's.
 */
static layout_unit
logical_containing_extent(
	const struct layout_tree *tree,
	const struct layout_box *box,
	int own)
{
	const struct layout_box *ancestor;
	int positioned;

	/* A grid area that gives the box its containing block. */
	if (box->cb_set && logical_vertical(own) && !box->cb_top_auto && !box->cb_bottom_auto)
		return box->cb_bottom - box->cb_top;
	if (box->cb_set && !logical_vertical(own) && !box->cb_left_auto && !box->cb_right_auto)
		return box->cb_right - box->cb_left;

	/* The nearest positioned ancestor's padding box. */
	for (ancestor = layout_above(box); ancestor != NULL; ancestor = layout_above(ancestor)) {
		positioned = layout_is_positioned(ancestor);
		if (!positioned)
			continue;
		if (logical_vertical(own))
			return ancestor->padding[CSS_TOP] + ancestor->height + ancestor->padding[CSS_BOTTOM];
		return ancestor->padding[CSS_LEFT] + ancestor->width + ancestor->padding[CSS_RIGHT];
	}

	/* Otherwise the viewport. */
	if (logical_vertical(own))
		return tree->viewport_height;
	return tree->viewport_width;
}

/* Tells whether a writing mode lays lines out vertically. */
static int
logical_vertical(
	int mode)
{
	/* Only horizontal-tb is horizontal. */
	if (mode == CSS_WRITING_HORIZONTAL_TB)
		return 0;

	/* vertical-lr and vertical-rl (and the sideways modes, laid out as they are). */
	return 1;
}

/*
 * Gives a box and the descendants of its writing mode their logical
 * styles, keeping the physical ones in the tree's arena.
 */
static int
logical_convert(
	struct layout_tree *tree,
	struct layout_box *box,
	int mode)
{
	struct layout_box *child;
	const struct css_style *kept;
	struct css_style *style;
	int error;
	int own;
	int column;
	int turns;
	int display;

	/* The physical style, kept. */
	error = logical_keep_style(tree, box);
	if (error != 0)
		return error;
	kept = box->physical_style;

	/* The logical one in its place (a max-content or min-content width measured in physical coordinates no longer holds). */
	style = layout_style_w(tree, box);
	if (style == NULL)
		return ENOMEM;
	logical_style(style, mode);
	layout_forget_widths(box);

	/*
	 * A box of the other vertical mode has its own block start at its
	 * parent's block end, which align-self names in a grid and across a row
	 * flex container (a column one aligns it along the inline axis).
	 */
	column = box->parent != NULL &&
	    (box->parent->style->display == CSS_DISPLAY_FLEX || box->parent->style->display == CSS_DISPLAY_INLINE_FLEX) &&
	    (box->parent->style->flex_direction == CSS_FLEX_COLUMN || box->parent->style->flex_direction == CSS_FLEX_COLUMN_REVERSE);
	if (logical_mode_of(kept) != mode && !column) {
		if (style->align_self == CSS_ALIGN_SELF_START)
			style->align_self = CSS_ALIGN_SELF_END;
		else if (style->align_self == CSS_ALIGN_SELF_END)
			style->align_self = CSS_ALIGN_SELF_START;
	}

	/*
	 * The children of the box's own writing mode or the other vertical one
	 * (whose box the box's mode places, and whose contents run their own
	 * way); an orthogonal one starts a domain of its own, but a horizontal
	 * item of a vertical flex or grid container is turned.
	 */
	own = logical_mode_of(kept);
	display = kept->display;
	turns = 0;
	if (logical_vertical(own) &&
	    (display == CSS_DISPLAY_FLEX || display == CSS_DISPLAY_INLINE_FLEX ||
	    display == CSS_DISPLAY_GRID || display == CSS_DISPLAY_INLINE_GRID))
		turns = 1;
	for (child = box->first_child; child != NULL; child = child->next) {
		/* A grid outside gives a child out of the flow its area again after this layout: the one it gave before is in other coordinates. */
		if (child->out_of_flow)
			child->cb_set = 0;
		if (child->physical_style != NULL)
			continue;
		if (turns && child->style->writing_mode == CSS_WRITING_HORIZONTAL_TB && !child->out_of_flow) {
			error = logical_turn(tree, child, own);
			if (error != 0)
				return error;
			continue;
		}
		if (logical_mode_of(child->style) != own &&
		    (!logical_vertical(child->style->writing_mode) || !logical_vertical(own)))
			continue;
		error = logical_convert(tree, child, own);
		if (error != 0)
			return error;
	}

	/* Succeeded: the domain has its logical styles. */
	return 0;
}

/* Keeps a box's physical style in the tree's arena, before its style is changed.  Returns 0 or ENOMEM. */
static int
logical_keep_style(
	struct layout_tree *tree,
	struct layout_box *box)
{
	struct css_style *kept;
	int error;

	/* The copy. */
	kept = wb_arena_alloc(&tree->arena, sizeof(*kept));
	if (kept == NULL)
		return ENOMEM;
	memcpy(kept, box->style, sizeof(*kept));

	/* The kept style has tracks of its own, which the layout of the box does not write. */
	error = layout_style_keep_tracks(tree, kept, box);
	if (error != 0)
		return error;
	box->physical_style = kept;

	/* Succeeded: the style is kept. */
	return 0;
}

/*
 * Turns a horizontal item of a container laid out in a vertical mode's
 * logical coordinates: its style becomes the one of a vertical item seen
 * from there.  Its descendants keep theirs.  Returns 0 or ENOMEM.
 */
static int
logical_turn(
	struct layout_tree *tree,
	struct layout_box *box,
	int mode)
{
	struct css_style *style;
	int error;

	/* The physical style, kept. */
	error = logical_keep_style(tree, box);
	if (error != 0)
		return error;

	/* The turned one in its place (a width measured in physical coordinates no longer holds). */
	style = layout_style_w(tree, box);
	if (style == NULL)
		return ENOMEM;
	logical_turn_style(style, mode);
	layout_forget_widths(box);
	box->turned = 1;
	box->turned_mode = mode;

	/* Succeeded: the item is turned. */
	return 0;
}

/*
 * Turns the style of a horizontal box into the one it has seen from the
 * logical coordinates of a vertical mode: a vertical box whose lines run
 * across the coordinates'.
 */
static void
logical_turn_style(
	struct css_style *style,
	int mode)
{
	/* The sides, sizes and ratio, as for a box of the domain. */
	logical_style(style, mode);

	/* The item's block axis runs across the coordinates, so does its inline one; in sideways-lr it runs the other way. */
	if (mode == LOGICAL_SIDEWAYS_LR) {
		style->writing_mode = CSS_WRITING_VERTICAL_RL;
		return;
	}
	style->writing_mode = CSS_WRITING_VERTICAL_LR;

	/* Vertical-rl's top is the physical right: a left-to-right item starts at the bottom of the frame. */
	if (mode == CSS_WRITING_VERTICAL_RL) {
		if (style->direction == CSS_DIRECTION_RTL)
			style->direction = CSS_DIRECTION_LTR;
		else
			style->direction = CSS_DIRECTION_RTL;
	}
}

/*
 * Turns a turned style back into the physical one, keeping what the layout
 * of the container wrote into it (sizes and margins given to the item).
 * kept is the physical style the item was turned from.
 */
static void
logical_unturn_style(
	struct css_style *style,
	const struct css_style *kept,
	int mode)
{
	float ratio;
	int turns;
	int turn;

	/* The sizes and the overflow back. */
	logical_sizes_swap(style);

	/* The sides: vertical-lr's reordering is its own inverse, the other two take three more turns to come round. */
	turns = 3;
	if (mode == CSS_WRITING_VERTICAL_LR)
		turns = 1;
	for (turn = 0; turn < turns; turn++) {
		logical_sides_to_logical(style->margin, mode);
		logical_sides_to_logical(style->padding, mode);
		logical_sides_to_logical(style->offset, mode);
		logical_floats_to_logical(style->border_width, mode);
		logical_ints_to_logical(style->border_style, mode);
		logical_colors_to_logical(style->border_color, mode);
	}

	/* The ratio: the kept one where the layout did not change it. */
	if (style->aspect_ratio > 0.0f) {
		ratio = 1.0f / kept->aspect_ratio;
		if (style->aspect_ratio == ratio)
			style->aspect_ratio = kept->aspect_ratio;
		else
			style->aspect_ratio = 1.0f / style->aspect_ratio;
	}

	/* A horizontal box again. */
	style->writing_mode = CSS_WRITING_HORIZONTAL_TB;
	if (mode == CSS_WRITING_VERTICAL_RL) {
		if (style->direction == CSS_DIRECTION_RTL)
			style->direction = CSS_DIRECTION_LTR;
		else
			style->direction = CSS_DIRECTION_RTL;
	}
}

/* Swaps a style's widths with its heights, and its overflow of one axis with the other. */
static void
logical_sizes_swap(
	struct css_style *style)
{
	struct css_length length;
	uint8_t remembered;
	int keyword;

	/* The sizes: the inline size is the height, the block size the width. */
	length = style->width;
	style->width = style->height;
	style->height = length;
	length = style->min_width;
	style->min_width = style->min_height;
	style->min_height = length;
	length = style->max_width;
	style->max_width = style->max_height;
	style->max_height = length;

	/* Overflow per axis. */
	keyword = style->overflow_x;
	style->overflow_x = style->overflow_y;
	style->overflow_y = keyword;

	/* The sizes that stand for the content's under size containment, each with its auto. */
	length = style->contain_intrinsic[0];
	style->contain_intrinsic[0] = style->contain_intrinsic[1];
	style->contain_intrinsic[1] = length;
	remembered = style->contain_intrinsic_auto[0];
	style->contain_intrinsic_auto[0] = style->contain_intrinsic_auto[1];
	style->contain_intrinsic_auto[1] = remembered;
}

/* Turns a physical style into the logical one of a vertical writing mode. */
static void
logical_style(
	struct css_style *style,
	int mode)
{
	/* The sizes and the overflow. */
	logical_sizes_swap(style);

	/* The four sides of the margins, paddings, insets and borders. */
	logical_sides_to_logical(style->margin, mode);
	logical_sides_to_logical(style->padding, mode);
	logical_sides_to_logical(style->offset, mode);
	logical_floats_to_logical(style->border_width, mode);
	logical_ints_to_logical(style->border_style, mode);
	logical_colors_to_logical(style->border_color, mode);

	/* The ratio is block over inline now. */
	if (style->aspect_ratio > 0.0f)
		style->aspect_ratio = 1.0f / style->aspect_ratio;

	/* The layouts see a horizontal box. */
	style->writing_mode = CSS_WRITING_HORIZONTAL_TB;
}

/*
 * Reorders four physical sides (top, right, bottom, left) into logical
 * ones in the same order: block-start, line-right, block-end, line-left.
 * Vertical-lr's block-start is the left, vertical-rl's the right; the
 * line-left is the top for both.
 */
static void
logical_sides_to_logical(
	struct css_length *sides,
	int mode)
{
	struct css_length physical[4];

	/* The physical sides, then each logical one from its side. */
	memcpy(physical, sides, sizeof(physical));
	sides[CSS_LEFT] = physical[CSS_TOP];
	sides[CSS_RIGHT] = physical[CSS_BOTTOM];
	if (mode == LOGICAL_SIDEWAYS_LR) {
		sides[CSS_LEFT] = physical[CSS_BOTTOM];
		sides[CSS_RIGHT] = physical[CSS_TOP];
	}
	if (mode != CSS_WRITING_VERTICAL_RL) {
		sides[CSS_TOP] = physical[CSS_LEFT];
		sides[CSS_BOTTOM] = physical[CSS_RIGHT];
	} else {
		sides[CSS_TOP] = physical[CSS_RIGHT];
		sides[CSS_BOTTOM] = physical[CSS_LEFT];
	}
}

/* Reorders four physical border widths into logical ones (as logical_sides_to_logical). */
static void
logical_floats_to_logical(
	float *sides,
	int mode)
{
	float physical[4];

	/* The physical sides, then each logical one from its side. */
	memcpy(physical, sides, sizeof(physical));
	sides[CSS_LEFT] = physical[CSS_TOP];
	sides[CSS_RIGHT] = physical[CSS_BOTTOM];
	if (mode == LOGICAL_SIDEWAYS_LR) {
		sides[CSS_LEFT] = physical[CSS_BOTTOM];
		sides[CSS_RIGHT] = physical[CSS_TOP];
	}
	if (mode != CSS_WRITING_VERTICAL_RL) {
		sides[CSS_TOP] = physical[CSS_LEFT];
		sides[CSS_BOTTOM] = physical[CSS_RIGHT];
	} else {
		sides[CSS_TOP] = physical[CSS_RIGHT];
		sides[CSS_BOTTOM] = physical[CSS_LEFT];
	}
}

/* Reorders four physical border styles into logical ones (as logical_sides_to_logical). */
static void
logical_ints_to_logical(
	int *sides,
	int mode)
{
	int physical[4];

	/* The physical sides, then each logical one from its side. */
	memcpy(physical, sides, sizeof(physical));
	sides[CSS_LEFT] = physical[CSS_TOP];
	sides[CSS_RIGHT] = physical[CSS_BOTTOM];
	if (mode == LOGICAL_SIDEWAYS_LR) {
		sides[CSS_LEFT] = physical[CSS_BOTTOM];
		sides[CSS_RIGHT] = physical[CSS_TOP];
	}
	if (mode != CSS_WRITING_VERTICAL_RL) {
		sides[CSS_TOP] = physical[CSS_LEFT];
		sides[CSS_BOTTOM] = physical[CSS_RIGHT];
	} else {
		sides[CSS_TOP] = physical[CSS_RIGHT];
		sides[CSS_BOTTOM] = physical[CSS_LEFT];
	}
}

/* Reorders four physical border colors into logical ones (as logical_sides_to_logical). */
static void
logical_colors_to_logical(
	uint32_t *sides,
	int mode)
{
	uint32_t physical[4];

	/* The physical sides, then each logical one from its side. */
	memcpy(physical, sides, sizeof(physical));
	sides[CSS_LEFT] = physical[CSS_TOP];
	sides[CSS_RIGHT] = physical[CSS_BOTTOM];
	if (mode == LOGICAL_SIDEWAYS_LR) {
		sides[CSS_LEFT] = physical[CSS_BOTTOM];
		sides[CSS_RIGHT] = physical[CSS_TOP];
	}
	if (mode != CSS_WRITING_VERTICAL_RL) {
		sides[CSS_TOP] = physical[CSS_LEFT];
		sides[CSS_BOTTOM] = physical[CSS_RIGHT];
	} else {
		sides[CSS_TOP] = physical[CSS_RIGHT];
		sides[CSS_BOTTOM] = physical[CSS_LEFT];
	}
}

/* Reorders four laid out logical sides back into physical ones (the inverse of logical_sides_to_logical). */
static void
logical_units_to_physical(
	layout_unit *sides,
	int mode)
{
	layout_unit logical[4];

	/* The logical sides, then each physical one from its side. */
	memcpy(logical, sides, sizeof(logical));
	sides[CSS_TOP] = logical[CSS_LEFT];
	sides[CSS_BOTTOM] = logical[CSS_RIGHT];
	if (mode == LOGICAL_SIDEWAYS_LR) {
		sides[CSS_TOP] = logical[CSS_RIGHT];
		sides[CSS_BOTTOM] = logical[CSS_LEFT];
	}
	if (mode != CSS_WRITING_VERTICAL_RL) {
		sides[CSS_LEFT] = logical[CSS_TOP];
		sides[CSS_RIGHT] = logical[CSS_BOTTOM];
	} else {
		sides[CSS_RIGHT] = logical[CSS_TOP];
		sides[CSS_LEFT] = logical[CSS_BOTTOM];
	}
}

/* Reorders four sides of a box laid out in a mode's coordinates (the horizontal ones are already physical) into physical ones. */
void
layout_sides_physical(
	const layout_unit logical[4],
	int mode,
	layout_unit physical[4])
{
	memcpy(physical, logical, 4U * sizeof(layout_unit));
	if (mode != CSS_WRITING_HORIZONTAL_TB)
		logical_units_to_physical(physical, mode);
}

/* Reorders four laid out physical sides into logical ones. */
static void
logical_units_to_logical(
	layout_unit *sides,
	int mode)
{
	layout_unit physical[4];

	/* The physical sides, then each logical one from its side. */
	memcpy(physical, sides, sizeof(physical));
	sides[CSS_LEFT] = physical[CSS_TOP];
	sides[CSS_RIGHT] = physical[CSS_BOTTOM];
	if (mode == LOGICAL_SIDEWAYS_LR) {
		sides[CSS_LEFT] = physical[CSS_BOTTOM];
		sides[CSS_RIGHT] = physical[CSS_TOP];
	}
	if (mode != CSS_WRITING_VERTICAL_RL) {
		sides[CSS_TOP] = physical[CSS_LEFT];
		sides[CSS_BOTTOM] = physical[CSS_RIGHT];
	} else {
		sides[CSS_TOP] = physical[CSS_RIGHT];
		sides[CSS_BOTTOM] = physical[CSS_LEFT];
	}
}

/*
 * Turns a laid out domain back into physical coordinates, from its root
 * down: each box's size, sides and (except the root's, which its parent
 * places) position, its lines painted vertical, and the static places of
 * its children out of the flow.  parent_width is the physical width of
 * the parent's content box (vertical-rl mirrors against it) and parent_height
 * its physical height (sideways-lr mirrors its inline axis against it).
 */
static void
logical_unflip(
	struct layout_box *box,
	int mode,
	layout_unit parent_width,
	layout_unit parent_height,
	int root)
{
	struct layout_box *child;
	layout_unit logical_height;
	layout_unit inner_width;
	layout_unit inner_height;
	size_t index;
	int own;

	/* The block size the lines and the children are laid out in, before it becomes the width. */
	logical_height = box->height;

	/* The box itself, placed by its parent's mode; its contents run by its own. */
	logical_box_to_physical(box, mode, parent_width, parent_height, !root);
	own = logical_mode_of(box->physical_style);

	/*
	 * The content box the children are placed in.  An inline box's children
	 * (inline blocks, floats, the static places of boxes out of the flow) are
	 * placed in its block's content box, by the block's lines.
	 */
	inner_width = box->width;
	inner_height = box->height;
	if (box->kind == LAYOUT_INLINE) {
		inner_width = parent_width;
		inner_height = parent_height;
		own = mode;
	}

	/* Its lines are drawn down the page; vertical-rl stacks them from the right. */
	if (box->children_inline && box->line_count > 0) {
		box->vertical_inline = own == LOGICAL_SIDEWAYS_LR ? 2 : 1;
		if (own == CSS_WRITING_VERTICAL_RL) {
			for (index = 0; index < box->line_count; index++)
				box->lines[index].y = logical_height - box->lines[index].y - box->lines[index].height;
		}
	}

	/* Each child: one of the domain wholly, another domain's root (already physical inside) as one box. */
	for (child = box->first_child; child != NULL; child = child->next) {
		/* A child out of the flow is placed later: the place an earlier layout left it is not turned again. */
		if (child->out_of_flow) {
			child->x = 0;
			child->y = 0;
		}
		if (child->physical_style != NULL && !child->turned) {
			logical_unflip(child, own, inner_width, inner_height, 0);
		} else if (!child->out_of_flow) {
			logical_box_to_physical(child, own, inner_width, inner_height, 1);
		}

		/* A child out of the flow keeps its static place and the area its parent gave it. */
		if (child->out_of_flow)
			logical_static_to_physical(child, own, inner_width, inner_height);
	}
}

/*
 * Turns the static place a child out of the flow got in a vertical
 * domain into physical coordinates in its parent's content box (width
 * wide and height high): the point or the area a grid gave it, the area's alignment, and
 * the containing block a grid's lines give it.
 */
static void
logical_static_to_physical(
	struct layout_box *child,
	int mode,
	layout_unit width,
	layout_unit height)
{
	layout_unit left;
	layout_unit top;
	layout_unit area_width;
	layout_unit area_height;
	layout_unit edge;
	int flag;
	int align;
	int safe;

	/* The static area (a point when it has no size): from the logical one, across then down. */
	area_width = child->static_x_area_width;
	area_height = child->static_y_area_height;
	left = child->static_x;
	if (child->static_x_from_right)
		left -= area_width;

	/* A grid's lines give the area's block size when the static area does not. */
	if (area_height == 0 && child->cb_set && !child->cb_top_auto && !child->cb_bottom_auto)
		area_height = child->cb_bottom - child->cb_top;
	top = child->static_y;
	child->static_x = top;
	child->static_x_from_right = 0;
	if (mode == CSS_WRITING_VERTICAL_RL) {
		/* Vertical-rl starts its blocks at the right: the place names the area's right edge. */
		child->static_x = width - top;
		child->static_x_from_right = 1;
	}
	child->static_y = left;
	child->static_x_area_width = area_height;
	child->static_y_area_height = area_width;

	/*
	 * The alignments change axes.  A block-end alignment goes to the right
	 * in vertical-lr (aligned from the right edge); in vertical-rl the place
	 * already names the right edge, where a start goes.
	 */
	align = child->static_x_align;
	if (align == CSS_ALIGN_RIGHT)
		align = CSS_ALIGN_END;
	else if (align == CSS_ALIGN_LEFT)
		align = CSS_ALIGN_START;
	else if (align == CSS_ALIGN_SELF_START || align == CSS_ALIGN_SELF_END)
		align = child->static_x_align_from_right ? CSS_ALIGN_END : CSS_ALIGN_START;
	child->static_x_align = child->static_y_align;
	child->static_y_align = align;
	child->static_x_align_from_right = 0;
	if (mode != CSS_WRITING_VERTICAL_RL &&
	    (child->static_x_align == CSS_ALIGN_END || child->static_x_align == CSS_ALIGN_SELF_END))
		child->static_x_align_from_right = 1;
	safe = child->static_x_safe;
	child->static_x_safe = child->static_y_safe;
	child->static_y_safe = safe;

	/* A safe overflow falls back to the block start: the right edge in vertical-rl. */
	if (mode == CSS_WRITING_VERTICAL_RL && child->static_x_safe != 0)
		child->static_x_safe = child->static_x_safe == 1 ? 2 : 1;

	/* The containing block from the grid's lines. */
	if (!child->cb_set) {
		if (mode == LOGICAL_SIDEWAYS_LR)
			logical_static_mirror_down(child, height);
		return;
	}
	left = child->cb_left;
	top = child->cb_top;
	edge = child->cb_right;
	child->cb_left = top;
	child->cb_right = child->cb_bottom;
	child->cb_top = left;
	child->cb_bottom = edge;
	flag = child->cb_left_auto;
	child->cb_left_auto = child->cb_top_auto;
	child->cb_top_auto = flag;
	flag = child->cb_right_auto;
	child->cb_right_auto = child->cb_bottom_auto;
	child->cb_bottom_auto = flag;
	if (mode == CSS_WRITING_VERTICAL_RL) {
		edge = child->cb_left;
		child->cb_left = width - child->cb_right;
		child->cb_right = width - edge;
		flag = child->cb_left_auto;
		child->cb_left_auto = child->cb_right_auto;
		child->cb_right_auto = flag;
	}

	/* sideways-lr starts its lines at the bottom. */
	if (mode == LOGICAL_SIDEWAYS_LR)
		logical_static_mirror_down(child, height);
}

/*
 * Mirrors down the page the static place and containing block of a child out
 * of the flow of a sideways-lr domain, whose inline axis starts at the bottom
 * of its parent's content box (height high).
 */
static void
logical_static_mirror_down(
	struct layout_box *child,
	layout_unit height)
{
	layout_unit edge;
	int flag;

	/* The area, and the side of it the box is aligned to. */
	child->static_y = height - child->static_y - child->static_y_area_height;
	if (child->static_y_align == CSS_ALIGN_END || child->static_y_align == CSS_ALIGN_SELF_END)
		child->static_y_align = CSS_ALIGN_AUTO;
	else if (child->static_y_align != CSS_ALIGN_CENTER)
		child->static_y_align = CSS_ALIGN_END;
	if (child->static_y_safe != 0)
		child->static_y_safe = child->static_y_safe == 1 ? 2 : 1;

	/* The containing block from the grid's lines. */
	if (!child->cb_set)
		return;
	edge = child->cb_top;
	child->cb_top = height - child->cb_bottom;
	child->cb_bottom = height - edge;
	flag = child->cb_top_auto;
	child->cb_top_auto = child->cb_bottom_auto;
	child->cb_bottom_auto = flag;
}

/*
 * Turns one laid out box's own geometry from a vertical writing mode's
 * logical coordinates into physical ones: its size and sides, and with
 * place its position in its parent's content box (parent_width wide).
 */
static void
logical_box_to_physical(
	struct layout_box *box,
	int mode,
	layout_unit parent_width,
	layout_unit parent_height,
	int place)
{
	layout_unit x;
	layout_unit y;
	layout_unit outer_height;
	layout_unit outer_width;
	layout_unit size;

	/* The logical position and the logical border-box block size. */
	x = box->x;
	y = box->y;
	outer_height = box->border[CSS_TOP] + box->padding[CSS_TOP] + box->height + box->padding[CSS_BOTTOM] + box->border[CSS_BOTTOM];
	outer_width = box->border[CSS_LEFT] + box->padding[CSS_LEFT] + box->width + box->padding[CSS_RIGHT] + box->border[CSS_RIGHT];

	/* The size: the inline size is the height. */
	size = box->width;
	box->width = box->height;
	box->height = size;

	/* The sides. */
	logical_units_to_physical(box->margin, mode);
	logical_units_to_physical(box->border, mode);
	logical_units_to_physical(box->padding, mode);

	/* The position: the block axis across, the inline axis down. */
	if (!place)
		return;
	box->y = x;
	box->x = y;
	if (mode == CSS_WRITING_VERTICAL_RL)
		box->x = parent_width - y - outer_height;

	/* sideways-lr starts its lines at the bottom. */
	if (mode == LOGICAL_SIDEWAYS_LR)
		box->y = parent_height - x - outer_width;
}

/*
 * Puts a laid out box (physical inside) into the logical coordinates of
 * the vertical domain around it, so that the domain's layout places it as
 * one box: its size and sides (its position is the domain's to give).
 */
static void
logical_box_to_logical(
	struct layout_box *box,
	int mode)
{
	layout_unit size;

	/* The size: the height is the inline size. */
	size = box->width;
	box->width = box->height;
	box->height = size;

	/* The sides. */
	logical_units_to_logical(box->margin, mode);
	logical_units_to_logical(box->border, mode);
	logical_units_to_logical(box->padding, mode);
}

/* Gives a domain its physical styles back.  Returns 0 or ENOMEM. */
static int
logical_restore(
	struct layout_tree *tree,
	struct layout_box *box)
{
	struct layout_box *child;
	struct css_style *style;
	int error;
	int turned;

	/* The box's own style. */
	if (box->physical_style == NULL)
		return 0;
	style = layout_style_w(tree, box);
	if (style == NULL)
		return ENOMEM;
	*style = *box->physical_style;

	/* The box's tracks are its own copies again, with what the kept style had in them. */
	error = layout_box_put_tracks(tree, box, box->physical_style);
	if (error != 0)
		return error;
	box->physical_style = NULL;
	layout_forget_widths(box);

	/* A turned item's descendants were not converted with the domain. */
	turned = box->turned;
	box->turned = 0;
	if (turned)
		return 0;

	/* The children of the domain. */
	for (child = box->first_child; child != NULL; child = child->next) {
		error = logical_restore(tree, child);
		if (error != 0)
			return error;
	}
	return 0;
}
