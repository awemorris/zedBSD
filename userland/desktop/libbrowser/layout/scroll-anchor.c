/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Scroll anchoring: what a scroller shows stays where it is while content
 * above it comes, goes or changes its size.  After each layout the element
 * nearest to the top of what a scrolled container shows is noted with its
 * place in the content (layout_anchor_note), and the next layout moves the
 * scroll by as much as that place moved (layout_anchor_moved), unless the page
 * itself moved or sized the element or one around it.  The notes are the
 * document's, by the container's element, or by the document itself for the
 * viewport of a frame.
 * https://drafts.csswg.org/css-scroll-anchoring-1/
 */

#include "layout/layout.h"

#include <stdlib.h>
#include <string.h>

static int anchor_own_place(const struct layout_box *box);
static uint64_t anchor_mix(uint64_t hash, const void *bytes, size_t count);
static const struct layout_box *anchor_first_box(const struct layout_box *box, const struct dom_node *node, int depth);

/*
 * Finds the first element in tree order whose box meets a view (left, top, right, bottom) among the boxes below a box; one
 * that crosses the top gives way to the first one inside it that meets the view.  Reports 1 once one is found.
 */
int
layout_anchor_find(
	const struct layout_box *box,
	const layout_unit view[4],
	int depth,
	const struct layout_box **found)
{
	const struct layout_box *child;
	layout_unit right;
	layout_unit bottom;
	int own;
	int met;
	int ended;

	/* A tree deeper than the layout builds to has no more. */
	if (box == NULL || depth > LAYOUT_DEPTH_MAX)
		return 0;

	/* Each child, but for what stays with the viewport and what opts out of anchoring (overflow-anchor: none, and all inside). */
	for (child = box->first_child; child != NULL; child = child->next) {
		if (child->style == NULL || child->style->position == CSS_POSITION_FIXED || child->style->position == CSS_POSITION_STICKY)
			continue;
		if (child->node_element && child->style->overflow_anchor == CSS_OVERFLOW_ANCHOR_NONE)
			continue;

		/* An element's own box that meets the view is the one unless one inside it is nearer (not one whose content is skipped: its size is a guess). */
		met = 0;
		own = child->node != NULL && !child->auto_skipped && anchor_own_place(child);
		if (own) {
			right = child->x + child->border[CSS_LEFT] + child->padding[CSS_LEFT] + child->width + child->padding[CSS_RIGHT] + child->border[CSS_RIGHT];
			bottom = child->y + child->border[CSS_TOP] + child->padding[CSS_TOP] + child->height + child->padding[CSS_BOTTOM] + child->border[CSS_BOTTOM];
			if (right > child->x && bottom > child->y && child->x < view[2] && right > view[0] && child->y < view[3] && bottom > view[1]) {
				*found = child;
				if (child->y >= view[1])
					return 1;
				met = 1;
			}
		}

		/* What a box of clipped overflow holds moves with its own scroll, not this one alone (one only contained in its painting does not scroll). */
		ended = 0;
		if (!layout_clips(child))
			ended = layout_anchor_find(child, view, depth + 1, found);
		if (met || ended)
			return 1;
	}

	/* None here. */
	return 0;
}

/*
 * Mixes what places or sizes an element and each one around it, up to a box and with it (NULL: the root's), into one
 * value, which is another one when the page changed any of that (css-scroll-anchoring, the suppression triggers).
 */
uint64_t
layout_anchor_path(
	const struct layout_box *box,
	const struct layout_box *last)
{
	const struct css_style *style;
	const struct layout_box *up;
	uint64_t hash;

	/* The FNV-1a offset basis. */
	hash = UINT64_C(14695981039346656037);

	/* Each element's box from the anchor's on (an anonymous box has no element of its own). */
	for (up = box; up != NULL; up = up == last ? NULL : up->parent) {
		if (!up->node_element || up->style == NULL)
			continue;
		style = up->style;

		/* Which element it is, and how it is positioned. */
		hash = anchor_mix(hash, &up->node, sizeof(up->node));
		hash = anchor_mix(hash, &style->position, sizeof(style->position));
		hash = anchor_mix(hash, style->offset, sizeof(style->offset));

		/* Its sizes and their bounds. */
		hash = anchor_mix(hash, &style->width, sizeof(style->width));
		hash = anchor_mix(hash, &style->height, sizeof(style->height));
		hash = anchor_mix(hash, &style->min_width, sizeof(style->min_width));
		hash = anchor_mix(hash, &style->max_width, sizeof(style->max_width));
		hash = anchor_mix(hash, &style->min_height, sizeof(style->min_height));
		hash = anchor_mix(hash, &style->max_height, sizeof(style->max_height));

		/* The space around it and inside it. */
		hash = anchor_mix(hash, style->margin, sizeof(style->margin));
		hash = anchor_mix(hash, style->padding, sizeof(style->padding));

		/* Its transform, whose moves the boxes' places show, with the individual properties and the origin. */
		hash = anchor_mix(hash, &style->transform_set, sizeof(style->transform_set));
		hash = anchor_mix(hash, style->transform_ops, (size_t)style->transform_op_count * sizeof(*style->transform_ops));
		hash = anchor_mix(hash, &style->transform_own, sizeof(style->transform_own));
		hash = anchor_mix(hash, style->translate_own, sizeof(style->translate_own));
		hash = anchor_mix(hash, style->rotate_own, sizeof(style->rotate_own));
		hash = anchor_mix(hash, style->scale_own, sizeof(style->scale_own));
		hash = anchor_mix(hash, style->transform_origin, sizeof(style->transform_origin));

		/* The scale its places are measured in. */
		hash = anchor_mix(hash, &style->zoom_base, sizeof(style->zoom_base));

		/* Whether it opts out: an anchor found before it did holds no more. */
		hash = anchor_mix(hash, &style->overflow_anchor, sizeof(style->overflow_anchor));
	}

	/* The hash of the whole path. */
	return hash;
}

/*
 * Notes the anchor of a scroller in a new list of notes (count of them so far, room for one more): scroller is its
 * element, or the document for a viewport; box holds the content, view is what it shows, and base is where the content's
 * places count from, which is where the scroll puts it.
 */
void
layout_anchor_note(
	struct dom_scroll_anchor *notes,
	size_t *count,
	const struct dom_node *scroller,
	const struct layout_box *box,
	const layout_unit view[4],
	layout_unit base)
{
	const struct layout_box *found;
	struct dom_scroll_anchor *note;

	/* None may be anchored to. */
	if (box->style->overflow_anchor == CSS_OVERFLOW_ANCHOR_NONE)
		return;
	found = NULL;
	(void)layout_anchor_find(box, view, 0, &found);
	if (found == NULL)
		return;

	/* Its place, and what of the page's own places it. */
	note = &notes[*count];
	note->scroller = scroller;
	note->node = found->node;
	note->top = found->y - base;
	note->path = layout_anchor_path(found, scroller->type == DOM_DOCUMENT ? NULL : box);
	*count += 1;
}

/* Tells how far the anchor noted for a scroller moved in the content (0 without one, or when the page itself moved it). */
layout_unit
layout_anchor_moved(
	const struct dom_document *document,
	const struct dom_node *scroller,
	const struct layout_box *box,
	layout_unit base)
{
	const struct dom_scroll_anchor *note;
	const struct layout_box *at;
	uint64_t path;
	size_t index;

	/* The scroller's note. */
	note = NULL;
	for (index = 0; index < document->scroll_anchor_count; index++) {
		if (document->scroll_anchors[index].scroller == scroller)
			note = &document->scroll_anchors[index];
	}
	if (note == NULL)
		return 0;

	/* The box its element has now (the element is compared, and never read: it may be gone). */
	at = anchor_first_box(box, note->node, 0);
	if (at == NULL || at->y - base == note->top)
		return 0;
	path = layout_anchor_path(at, scroller->type == DOM_DOCUMENT ? NULL : box);
	if (path != note->path)
		return 0;

	/* Succeeded: the way it went. */
	return at->y - base - note->top;
}

/* Notes the anchor of a frame's viewport as its document is scrolled now (zoom layout pixels are one of its), for its next layout. */
void
layout_anchor_frame_note(
	struct dom_document *document,
	const struct layout_tree *tree,
	double zoom)
{
	struct dom_scroll_anchor *notes;
	layout_unit view[4];
	size_t count;
	size_t index;

	/* The containers' notes stay, and the viewport's before goes. */
	count = 0;
	for (index = 0; index < document->scroll_anchor_count; index++) {
		if (document->scroll_anchors[index].scroller != &document->node)
			document->scroll_anchors[count++] = document->scroll_anchors[index];
	}
	document->scroll_anchor_count = count;
	if (tree->root == NULL || !(document->scroll_y > 0.0))
		return;

	/* Room for one more; without it the frame is not held. */
	notes = realloc(document->scroll_anchors, (count + 1) * sizeof(*notes));
	if (notes == NULL)
		return;
	document->scroll_anchors = notes;

	/* What the viewport shows. */
	view[0] = layout_place_from_px((float)(document->scroll_x * zoom));
	view[1] = layout_place_from_px((float)(document->scroll_y * zoom));
	view[2] = view[0] + tree->viewport_width;
	view[3] = view[1] + tree->viewport_height;
	layout_anchor_note(notes, &document->scroll_anchor_count, &document->node, tree->root, view, 0);
}

/* Tells whether a box is an element's own block, or a replaced one that stands as a block. */
static int
anchor_own_place(
	const struct layout_box *box)
{
	if (box->kind == LAYOUT_BLOCK)
		return !layout_inline_split(box);
	return box->kind == LAYOUT_REPLACED && (box->parent == NULL || !box->parent->children_inline);
}

/* Mixes bytes into a 64-bit FNV-1a hash. */
static uint64_t
anchor_mix(
	uint64_t hash,
	const void *bytes,
	size_t count)
{
	const unsigned char *byte;
	size_t index;

	/* Each byte, taken in and multiplied by the FNV prime. */
	byte = bytes;
	for (index = 0; index < count; index++) {
		hash ^= byte[index];
		hash *= UINT64_C(1099511628211);
	}
	return hash;
}

/* Finds the first box of an element below a box. */
static const struct layout_box *
anchor_first_box(
	const struct layout_box *box,
	const struct dom_node *node,
	int depth)
{
	const struct layout_box *child;
	const struct layout_box *found;

	/* A tree deeper than the layout builds to has no more. */
	if (depth > LAYOUT_DEPTH_MAX)
		return NULL;
	for (child = box->first_child; child != NULL; child = child->next) {
		if (child->node == node && child->node_element)
			return child;
		found = anchor_first_box(child, node, depth + 1);
		if (found != NULL)
			return found;
	}

	/* The element has no box here. */
	return NULL;
}
