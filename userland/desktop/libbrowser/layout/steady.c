/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Whether a box keeps its size while only what is in it changes.
 *
 * A script often asks for the size of an element right after it changed
 * something inside it.  When the element's width (or height) is made of its
 * own style and of its containing block alone, and so is each containing
 * block's above it up to one that nothing inside it can move, the answer of
 * the tree that stands is the one a new layout would give.
 *
 * The walk goes up from the box through the blocks its size is measured
 * from.  It ends well at a size in pixels, at a box out of the flow whose
 * size is not its content's (what is in such a box moves nothing outside
 * it), and at the root (the viewport).  It ends badly at anything else that
 * may take a size from its content or from its siblings: the walk names what
 * it knows to be steady, and leaves the rest to the layout.
 *
 * What each thing means for a box on the way up (the size asked about first):
 *
 *   width or height in pixels           ends well (in the flow or out of it)
 *   a percentage or a calc() of one     goes on to the containing block
 *   an auto width of a block in the     goes on (it fills its containing
 *     flow                              block)
 *   an auto height; an auto width of a  ends badly (made of the content)
 *     float or an atomic inline
 *   min- and max- sizes                 as the size; none and auto add nothing
 *   min-content, max-content,           ends badly
 *     fit-content, stretch, anchor-size
 *   a percentage padding                goes on to the containing block's width
 *   out of the flow, with a size or     ends well
 *     both insets and a stretching
 *     alignment
 *   the root                            ends well (the viewport)
 *   a flex or grid item, a table's      ends badly (the siblings and the
 *     part, a child of columns            tracks share the room)
 *   a replaced box, a form control,     ends badly
 *     button, fieldset, legend, ruby,
 *     summary, a pseudo-element's box,
 *     an inline, an SVG foreignObject
 *   aspect-ratio, a vertical writing    ends badly
 *     mode (of the box or its parent),
 *     position-area, position-try,
 *     an anchored box, a view
 *     transition's box, content that
 *     content-visibility skips
 *
 * The styles read are the ones the engine keeps, current by then: a box's own
 * copy may have been written by the layout.
 */

#include "layout/layout.h"

#include <stddef.h>

/* What a size is made of. */
enum steady_basis {
	/* Nothing but the style. */
	STEADY_OWN,
	/* The style and the containing block's size. */
	STEADY_CONTAINING,
	/* The content, or something not looked at. */
	STEADY_NOT
};

static const struct css_style *steady_style(struct css_engine *css, const struct layout_box *box);
static int steady_width(struct css_engine *css, const struct layout_box *box);
static int steady_height(struct css_engine *css, const struct layout_box *box);
static enum steady_basis steady_length(const struct css_length *length);
static enum steady_basis steady_limit(const struct css_length *length);
static int steady_in_flow(const struct layout_box *box);
static int steady_stretches(int align);

/*
 * Tells whether a box's width (LAYOUT_STEADY_WIDTH) and height
 * (LAYOUT_STEADY_HEIGHT), as axes asks, its border and padding included, stay
 * what they are in the tree whatever changes inside the box, as long as
 * nothing else changes.
 */
int
layout_size_steady(
	struct css_engine *css,
	const struct layout_box *box,
	unsigned axes)
{
	if ((axes & LAYOUT_STEADY_WIDTH) != 0U && !steady_width(css, box))
		return 0;
	if ((axes & LAYOUT_STEADY_HEIGHT) != 0U && !steady_height(css, box))
		return 0;
	return 1;
}

/*
 * Gives the kept style of a box the walk may look at: an ordinary block of an
 * element, laid out in horizontal lines.  NULL for any other box: a replaced
 * one, a control's, a table's part, a box of no element, an inline cut around
 * its blocks, one sized by a ratio or placed by an anchor.
 */
static const struct css_style *
steady_style(
	struct css_engine *css,
	const struct layout_box *box)
{
	const struct dom_element *element;
	const struct css_style *style;

	/* The box: a block of an element of HTML. */
	if (box->kind != LAYOUT_BLOCK || box->replaced || box->control != DOM_CONTROL_NONE || box->pseudo != 0 || box->continuation != 0 ||
	    box->vt_tree != 0 || box->ruby_text || box->svg_foreign || box->svg_fo != NULL || box->unskipped || box->auto_skipped || box->made_summary ||
	    box->logical_root || box->physical_style != NULL || layout_inline_split(box) || box->split_of != NULL)
		return NULL;
	if (box->node == NULL || !box->node_element)
		return NULL;
	element = (const struct dom_element *)box->node;
	if (element->ns != DOM_NS_HTML || element->tag == DOM_TAG_BUTTON || element->tag == DOM_TAG_FIELDSET || element->tag == DOM_TAG_LEGEND)
		return NULL;

	/* The style: current, and of a display whose own size is a block's. */
	style = css_engine_kept_style(css, element);
	if (style == NULL)
		return NULL;
	switch (style->display) {
	case CSS_DISPLAY_BLOCK:
	case CSS_DISPLAY_LIST_ITEM:
	case CSS_DISPLAY_INLINE_BLOCK:
	case CSS_DISPLAY_FLEX:
	case CSS_DISPLAY_INLINE_FLEX:
	case CSS_DISPLAY_GRID:
	case CSS_DISPLAY_INLINE_GRID:
		break;
	default:
		/* An inline that floats or is out of the flow is a block of an auto width there: left to the layout. */
		return NULL;
	}
	if (style->math || style->ruby != 0 || style->writing_mode != CSS_WRITING_HORIZONTAL_TB || style->aspect_ratio > 0.0f)
		return NULL;
	if (style->position_area >= 0 || style->position_try != NULL || box->anchored)
		return NULL;
	return style;
}

/* Tells whether a box's width stays (layout_size_steady). */
static int
steady_width(
	struct css_engine *css,
	const struct layout_box *box)
{
	const struct css_style *style;
	enum steady_basis basis;
	enum steady_basis limit;

	for (; box != NULL; box = box->parent) {
		/* An anonymous block in the flow is as wide as the block it is in. */
		if (box->node == NULL && box->kind == LAYOUT_BLOCK && !box->out_of_flow && box->floating == CSS_FLOAT_NONE && !box->atomic &&
		    box->pseudo == 0 && box->parent != NULL && box->style->display == CSS_DISPLAY_BLOCK && steady_in_flow(box))
			continue;
		style = steady_style(css, box);
		if (style == NULL)
			return 0;

		/* The width, its limits and the paddings it adds up with. */
		basis = steady_length(&style->width);
		limit = steady_limit(&style->min_width);
		if (limit == STEADY_NOT)
			return 0;
		if (basis == STEADY_OWN)
			basis = limit;
		limit = steady_limit(&style->max_width);
		if (limit == STEADY_NOT)
			return 0;
		if (basis == STEADY_OWN)
			basis = limit;
		if (basis == STEADY_OWN && (css_length_relative(&style->padding[CSS_LEFT]) || css_length_relative(&style->padding[CSS_RIGHT])))
			basis = STEADY_CONTAINING;

		/* Out of the flow: between two insets an auto width is the room there. */
		if (box->out_of_flow) {
			if (basis != STEADY_NOT)
				return 1;
			return style->width.unit == CSS_UNIT_AUTO && steady_length(&style->offset[CSS_LEFT]) != STEADY_NOT &&
			    steady_length(&style->offset[CSS_RIGHT]) != STEADY_NOT && steady_stretches(style->justify_self);
		}

		/* The root is measured from the viewport (a width made of its content is not). */
		if (box->parent == NULL)
			return basis != STEADY_NOT || style->width.unit == CSS_UNIT_AUTO;

		/* In the flow, but not one a flex container, a grid or a table sizes. */
		if (!steady_in_flow(box))
			return 0;
		if (basis == STEADY_OWN)
			return 1;
		if (basis == STEADY_NOT) {
			/* An auto width fills the containing block, but for a float and an atomic inline, which fit their content. */
			if (style->width.unit != CSS_UNIT_AUTO || box->floating != CSS_FLOAT_NONE || box->atomic)
				return 0;
		}
	}
	return 0;
}

/* Tells whether a box's height stays (layout_size_steady). */
static int
steady_height(
	struct css_engine *css,
	const struct layout_box *box)
{
	const struct css_style *style;
	enum steady_basis basis;
	enum steady_basis limit;

	for (; box != NULL; box = box->parent) {
		style = steady_style(css, box);
		if (style == NULL)
			return 0;

		/* The height, its limits, and the paddings (of the containing block's width). */
		basis = steady_length(&style->height);
		limit = steady_limit(&style->min_height);
		if (limit == STEADY_NOT)
			return 0;
		if (basis == STEADY_OWN)
			basis = limit;
		limit = steady_limit(&style->max_height);
		if (limit == STEADY_NOT)
			return 0;
		if (basis == STEADY_OWN)
			basis = limit;

		/* Out of the flow: between two insets an auto height is the room there. */
		if (box->out_of_flow) {
			if (basis != STEADY_NOT)
				return 1;
			return style->height.unit == CSS_UNIT_AUTO && steady_length(&style->offset[CSS_TOP]) != STEADY_NOT &&
			    steady_length(&style->offset[CSS_BOTTOM]) != STEADY_NOT && steady_stretches(style->align_self);
		}
		if (basis == STEADY_NOT)
			return 0;
		if (box->parent == NULL)
			return 1;
		if (!steady_in_flow(box))
			return 0;
		if ((css_length_relative(&style->padding[CSS_TOP]) || css_length_relative(&style->padding[CSS_BOTTOM])) && !steady_width(css, box->parent))
			return 0;
		if (basis == STEADY_OWN)
			return 1;
	}
	return 0;
}

/* Tells what a width, a height or an inset is made of (an auto one is not a length: STEADY_NOT). */
static enum steady_basis
steady_length(
	const struct css_length *length)
{
	if (length->unit == CSS_UNIT_PX)
		return STEADY_OWN;
	if (css_length_relative(length))
		return STEADY_CONTAINING;
	return STEADY_NOT;
}

/* Tells what a minimum or a maximum is made of: an auto minimum and no maximum are nothing for a box that is no flex or grid item. */
static enum steady_basis
steady_limit(
	const struct css_length *length)
{
	if (length->unit == CSS_UNIT_AUTO || length->unit == CSS_UNIT_NONE)
		return STEADY_OWN;
	return steady_length(length);
}

/* Tells whether a box in the flow is sized as a block, a float or an atomic inline of a block container (not an item, nor in columns or an inline). */
static int
steady_in_flow(
	const struct layout_box *box)
{
	const struct layout_box *parent;

	parent = box->parent;
	if (parent == NULL || parent->kind != LAYOUT_BLOCK || layout_multicol_wanted(parent))
		return 0;

	/* A box of a vertical parent is laid out along the parent's axes. */
	if (parent->logical_root || parent->style->writing_mode != CSS_WRITING_HORIZONTAL_TB)
		return 0;
	return parent->style->display == CSS_DISPLAY_BLOCK || parent->style->display == CSS_DISPLAY_INLINE_BLOCK ||
	    parent->style->display == CSS_DISPLAY_LIST_ITEM;
}

/* Tells whether a self-alignment lets an auto size fill the room between two insets. */
static int
steady_stretches(
	int align)
{
	return align == CSS_ALIGN_AUTO || align == CSS_ALIGN_NORMAL || align == CSS_ALIGN_STRETCH;
}
