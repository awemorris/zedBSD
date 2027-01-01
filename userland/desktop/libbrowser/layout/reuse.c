/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Using the boxes of the previous tree again.
 *
 * When a page changes a little and is laid out again, most of its boxes come
 * out as they did.  A block whose element and everything below it did not
 * change, whose style the engine still holds as it was computed, and that
 * stands in the flow of a block, is not built again: the box of the previous
 * tree, with all it holds, is put under its new parent as it is.  The new tree
 * then owns the memory of the previous one (its arena), as the boxes lie in it.
 *
 * A box taken does not pass through the counters and quotes of the walk that
 * builds the tree.  So each box keeps whether its own part set a counter or
 * moved a quote (ordered), and such a box is built again; the others are taken
 * on a page with counters too.  The box's own counter properties are set again
 * when it is taken, so they alone do not mark it.  A box whose content reads
 * counters keeps what they were (counter_reads), and is taken only where they
 * read the same.  A box whose text gave its first letter to the ::first-letter
 * of an element above it is marked as ordered too: taken, it would have the
 * text without the letter.
 *
 * Such a block is laid out again where its place or the sizes it is given
 * changed.  A block that starts a formatting context of its own is laid out
 * from its containing block's width and height alone: given the same ones
 * again it keeps what it has, and the final pass, which makes the positions
 * absolute, moves its content to where the block is now.
 *
 * A tree with scrolled or stuck content is taken from as well: what a scroll
 * or a sticky box moves, its content box (abs) moves with it, so the content
 * is put again by the difference and the old moves drop out.
 *
 * Only blocks whose whole content is plain flow are shared: blocks, inline
 * boxes, text, line breaks, images, floats and inline blocks, none of them
 * positioned, transformed, scrolled, in columns or with a first line of its
 * own.  A ::before or ::after is shared with its element: what it shows is
 * made of the element's attributes and of the rules that match the element,
 * which the element's style tells (a new set of them, or new values the
 * pseudo-element inherits, make the element's style differ), unless it is
 * animated.  Anything else is built and laid out as it always was, but a
 * list box built again takes the rows of its previous box when nothing under
 * its select changed (layout_reuse_list_rows).
 * What a block was laid out with, and whether all below it is plain, is
 * recorded with the block (layout_reuse_record) for the next tree.
 *
 * The previous tree is not read as a whole: the boxes of the elements whose
 * boxes the new tree builds are searched for the ones they hold.
 *
 * An element of a box in the previous tree may have been freed by the collector
 * since that tree was made (a page keeps the nodes of its layout and of a whole
 * previous one, not those a previous tree some boxes were taken from still
 * names, and not every tree is a page's): the index only compares its address
 * and never reads it.  An element made later at the same address that finds
 * such a box does not take it: an element that entered the document carries a
 * change bit, and an element with no style held has its layout bit set when its
 * style is computed.
 * This is an invariant to keep: no code may read the node of a box of the
 * previous tree.
 */

#include "layout/layout.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

/*
 * How many trees the arena of a tree may hold besides its own, and how many bytes in all, before the next tree is built
 * whole.  It also is when the arena holds more than twice what the last tree built whole took (what dead boxes keep) and
 * the caller's slack besides (layout_build_reusing).
 */
#define REUSE_AGE_MAX		512U
#define REUSE_BYTES_MAX		((size_t)1 << 30)

/*
 * One element's box in the previous tree, whether the element has more than one box there, and whether the new tree took it.
 * When the new tree built the element again, spares are the anonymous blocks its box held (spare_count of them, the next one
 * to give at spare_next), whose line stores the element's new anonymous blocks take (layout_reuse_store).
 */
struct reuse_entry {
	const struct dom_node *node;
	struct layout_box *box;
	int ambiguous;
	int taken;
	struct layout_box **spares;
	size_t spare_count;
	size_t spare_next;
};

/* The boxes of the previous tree found so far, by element. */
struct layout_reuse {
	struct reuse_entry *table;
	size_t capacity;
	size_t used;
};

static int reuse_note(struct layout_reuse *reuse, struct layout_box *box);
static void reuse_spares(struct reuse_entry *entry);
static void reuse_note_children(struct layout_reuse *reuse, const struct layout_box *box, int depth);
static int reuse_local_ok(const struct layout_box *box);
static int reuse_plain_below(const struct layout_box *box, int depth);
static int reuse_sealed_local(const struct layout_box *box);
static int reuse_refers_elsewhere(const struct css_style *style);
static int reuse_sealed_below(const struct layout_box *box, int depth, int placed_later, int *escape, int *oof);
static int reuse_whole(const struct layout_box *box);
static void reuse_auto_take(struct layout_tree *tree, struct layout_tree *previous);
static void reuse_mask_take(struct layout_tree *tree, struct layout_tree *previous);
static size_t reuse_slot(const struct reuse_entry *table, size_t capacity, const struct dom_node *node);
static struct reuse_entry *reuse_find(const struct layout_reuse *reuse, const struct dom_node *node);
static unsigned reuse_inputs(const struct layout_tree *tree, const struct layout_box *box, int own_context, int recording);
static const struct layout_box *reuse_replaced(const struct layout_tree *tree, const struct layout_box *box);
static int reuse_allowed(const struct layout_tree *tree, const struct layout_box *box);
static void reuse_shift_blocks(struct layout_box *box, layout_unit x, layout_unit y, int depth);
static void reuse_shift_inlines(struct layout_box *first, layout_unit x, layout_unit y, int depth);
static size_t reuse_hash(const void *pointer);

/*
 * Starts the search of the previous tree: its root's box is known.  Without
 * memory, or when the previous tree holds too much (slack: how many bytes it
 * may hold beyond twice what the last tree built whole took), the tree is
 * built whole (the tree has no index).
 */
int
layout_reuse_open(
	struct layout_tree *tree,
	const struct layout_tree *previous,
	size_t slack)
{
	struct layout_reuse *reuse;
	size_t bytes;

	/* Nothing to take from a tree without boxes, or from one that carries too much. */
	tree->reuse = NULL;
	if (previous->root == NULL)
		return 0;
	bytes = wb_arena_bytes(&previous->arena);
	if (previous->reuse_age >= REUSE_AGE_MAX || bytes > REUSE_BYTES_MAX)
		return 0;
	if (previous->reuse_age != 0 && bytes > previous->reuse_base * 2U + slack)
		return 0;

	/* The index, with the root's box in it. */
	reuse = calloc(1, sizeof(*reuse));
	if (reuse == NULL)
		return ENOMEM;
	reuse->capacity = 256;
	reuse->table = calloc(reuse->capacity, sizeof(*reuse->table));
	if (reuse->table == NULL) {
		free(reuse);
		return ENOMEM;
	}
	if (reuse_note(reuse, previous->root) != 0) {
		free(reuse->table);
		free(reuse);
		return ENOMEM;
	}
	tree->reuse = reuse;
	tree->reuse_sealed_ok = previous->viewport_width == tree->viewport_width && previous->viewport_height == tree->viewport_height;
	return 0;
}

/* Frees the index of the previous tree. */
void
layout_reuse_close(
	struct layout_tree *tree)
{
	size_t index;

	if (tree->reuse == NULL)
		return;
	for (index = 0; index < tree->reuse->capacity; index++)
		free(tree->reuse->table[index].spares);
	free(tree->reuse->table);
	free(tree->reuse);
	tree->reuse = NULL;
}

/*
 * Makes the new tree the owner of the boxes it took from the previous one:
 * their memory is the previous tree's, which has none of its own afterwards.
 * A tree that took nothing leaves the previous one to its owner.
 */
int
layout_reuse_adopt(
	struct layout_tree *tree,
	struct layout_tree *previous)
{
	if (tree->reuse_boxes == 0)
		return 0;
	reuse_auto_take(tree, previous);
	reuse_mask_take(tree, previous);
	tree->reuse_base = previous->reuse_age == 0 ? wb_arena_bytes(&previous->arena) : previous->reuse_base;
	wb_arena_adopt(&tree->arena, &previous->arena);
	tree->adopted_serial = previous->serial;
	tree->reuse_age = previous->reuse_age + 1U;
	previous->root = NULL;
	return 1;
}

/*
 * Moves the listed boxes (of content-visibility auto, or with a remembered size) that came with the boxes taken from the
 * previous tree into the list of the new one, which has only those the build made: a box taken is not built, nor is any
 * below it.  A box is in the new tree when the parents above it lead to a box this tree made; the ones above a box left
 * behind are all of earlier trees.  The entries are in the memory the new tree takes with the boxes, and the previous tree
 * lists none afterwards.
 */
static void
reuse_auto_take(
	struct layout_tree *tree,
	struct layout_tree *previous)
{
	const struct layout_box *above;
	struct layout_auto *listed;
	struct layout_auto *next;

	/* Each box the previous tree listed. */
	for (listed = previous->auto_first; listed != NULL; listed = next) {
		next = listed->next;

		/* Looks for a box of this tree above it. */
		above = listed->box->parent;
		while (above != NULL && above->born != tree->serial)
			above = above->parent;
		if (above == NULL)
			continue;

		/* Lists it after the ones the tree has. */
		listed->next = NULL;
		if (tree->auto_last != NULL)
			tree->auto_last->next = listed;
		else
			tree->auto_first = listed;
		tree->auto_last = listed;
	}

	/* The entries of the previous tree are the new one's, or of boxes that are in no tree. */
	previous->auto_first = NULL;
	previous->auto_last = NULL;
}

/*
 * Moves the boxes listed for their masks that came with the boxes taken from the previous tree into the list of the new
 * one, as reuse_auto_take moves those of content-visibility auto.
 */
static void
reuse_mask_take(
	struct layout_tree *tree,
	struct layout_tree *previous)
{
	const struct layout_box *above;
	struct layout_mask_box *listed;
	struct layout_mask_box *next;

	/* Each box the previous tree listed. */
	for (listed = previous->mask_first; listed != NULL; listed = next) {
		next = listed->next;

		/* Looks for a box of this tree above it. */
		above = listed->box->parent;
		while (above != NULL && above->born != tree->serial)
			above = above->parent;
		if (above == NULL)
			continue;

		/* Lists it after the ones the tree has. */
		listed->next = NULL;
		if (tree->mask_last != NULL)
			tree->mask_last->next = listed;
		else
			tree->mask_first = listed;
		tree->mask_last = listed;
	}

	/* The entries of the previous tree are the new one's, or of boxes that are in no tree. */
	previous->mask_first = NULL;
	previous->mask_last = NULL;
}

/*
 * Tells whether the passes that follow the layout have nothing to do in a box's
 * subtree: it is a box of the previous tree whose content is plain flow all the
 * way down (nothing positioned, scrolled, stuck or scaled in it), laid out as it
 * was recorded.  Boxes out of the flow in it that a box above it contains
 * (reuse_escape) are the placing pass's to place again.
 */
int
layout_reuse_frozen(
	const struct layout_tree *tree,
	const struct layout_box *box)
{
	return tree->reuse_boxes != 0 && box->born != tree->serial && box->reuse_recorded && reuse_whole(box);
}

/* Tells whether a box of an earlier tree, not laid out in this one, may keep what its last layout made when it is given the same again: it lays out from what it is given alone. */
int
layout_reuse_replayable(
	const struct layout_tree *tree,
	const struct layout_box *box)
{
	if (tree->reuse == NULL || box->born == tree->serial)
		return 0;
	if (!box->reuse_recorded || box->fragmented || box->continuation || box->kind != LAYOUT_BLOCK || box->out_of_flow || box->replaced)
		return 0;
	if (css_style_animates(box->style))
		return 0;

	/* Nor one with an element under it painted differently: the earlier tree's boxes have the old values (the box is in this tree, so its element is alive). */
	if (box->node != NULL && (box->node->change & (DOM_CHANGED_PAINT | DOM_CHANGED_PAINT_BELOW)) != 0U)
		return 0;
	return box->reuse_plain || (reuse_whole(box) && tree->reuse_sealed_ok);
}

/*
 * Enters a box of the previous tree in the index (the box of an element; a second one of the same element makes it ambiguous).
 * The box's element is not read: not every previous tree has its nodes kept alive (see the head of this file).
 */
static int
reuse_note(
	struct layout_reuse *reuse,
	struct layout_box *box)
{
	struct reuse_entry *grown;
	struct reuse_entry *entry;
	size_t capacity;
	size_t index;
	size_t slot;

	if (!box->node_element)
		return 0;

	/* Grows the table when adding would fill more than half of it. */
	if ((reuse->used + 1U) * 2U > reuse->capacity) {
		capacity = reuse->capacity * 2U;
		grown = calloc(capacity, sizeof(*grown));
		if (grown == NULL)
			return ENOMEM;
		for (index = 0; index < reuse->capacity; index++) {
			if (reuse->table[index].node == NULL)
				continue;
			slot = reuse_slot(grown, capacity, reuse->table[index].node);
			grown[slot] = reuse->table[index];
		}
		free(reuse->table);
		reuse->table = grown;
		reuse->capacity = capacity;
	}

	/* Its entry. */
	slot = reuse_slot(reuse->table, reuse->capacity, box->node);
	entry = &reuse->table[slot];
	if (entry->node != NULL) {
		entry->ambiguous = 1;
		return 0;
	}
	entry->node = box->node;
	entry->box = box;
	reuse->used++;
	return 0;
}

/* Enters the boxes of the elements under a box (those held by anonymous boxes too) in the index. */
static void
reuse_note_children(
	struct layout_reuse *reuse,
	const struct layout_box *box,
	int depth)
{
	struct layout_box *child;

	if (depth > 8)
		return;
	for (child = box->first_child; child != NULL; child = child->next) {
		if (child->node == NULL)
			reuse_note_children(reuse, child, depth + 1);
		else if (reuse_note(reuse, child) != 0)
			return;
	}
}

/*
 * Tells the search that the new tree built a box for an element: the boxes of
 * the element's children in the previous tree become the ones that may be
 * taken.
 */
void
layout_reuse_expand(
	struct layout_tree *tree,
	const struct dom_node *node)
{
	struct reuse_entry *entry;

	if (tree->reuse == NULL)
		return;
	entry = reuse_find(tree->reuse, node);
	if (entry == NULL || entry->ambiguous)
		return;

	/* Its anonymous blocks, before any box under it is taken (a box taken leaves the list of its old siblings). */
	reuse_spares(entry);
	reuse_note_children(tree->reuse, entry->box, 0);
}

/* Lists the anonymous blocks with a line store that the box of an element built again held (none when memory runs out). */
static void
reuse_spares(
	struct reuse_entry *entry)
{
	struct layout_box *child;
	size_t count;

	if (entry->taken || entry->spares != NULL)
		return;
	count = 0;
	for (child = entry->box->first_child; child != NULL; child = child->next) {
		if (child->kind == LAYOUT_ANONYMOUS_BLOCK && child->line_store.base != NULL)
			count++;
	}
	if (count == 0)
		return;
	entry->spares = malloc(count * sizeof(*entry->spares));
	if (entry->spares == NULL)
		return;
	for (child = entry->box->first_child; child != NULL; child = child->next) {
		if (child->kind == LAYOUT_ANONYMOUS_BLOCK && child->line_store.base != NULL)
			entry->spares[entry->spare_count++] = child;
	}
}

/*
 * Gives a block this tree made, which has no line store yet, the store of a block of the previous tree it stands for: the box
 * of its element there, or for an anonymous block one its parent element's box held.  That box is in no tree any longer (its
 * element was built again), and its store is in the previous tree's arena, which this tree takes as it took boxes of it; a
 * tree that took none leaves the previous one whole.  The lines of a block made again then come out of the memory of the
 * ones it had, not out of new memory the previous tree's dead boxes would keep alongside them.
 */
void
layout_reuse_store(
	struct layout_tree *tree,
	struct layout_box *box)
{
	struct reuse_entry *entry;
	struct layout_box *donor;

	if (tree->reuse == NULL || tree->reuse_boxes == 0 || box->born != tree->serial || box->line_store.base != NULL)
		return;

	/* The box of the same element, or the next anonymous block of the parent's element. */
	if (box->node != NULL) {
		if (box->pseudo != 0)
			return;
		entry = reuse_find(tree->reuse, box->node);
		if (entry == NULL || entry->ambiguous || entry->taken)
			return;
		donor = entry->box;
	} else {
		if (box->kind != LAYOUT_ANONYMOUS_BLOCK || box->parent == NULL || box->parent->node == NULL || box->parent->born != tree->serial)
			return;
		entry = reuse_find(tree->reuse, box->parent->node);
		if (entry == NULL || entry->ambiguous || entry->taken || entry->spare_next >= entry->spare_count)
			return;
		donor = entry->spares[entry->spare_next++];
	}
	if (donor->pseudo != 0 || donor->line_store.base == NULL)
		return;

	/* The store moves: the old box has none afterwards. */
	box->line_store.base = donor->line_store.base;
	box->line_store.capacity = donor->line_store.capacity;
	box->line_store.used = 0;
	memset(&donor->line_store, 0, sizeof(donor->line_store));
}

/*
 * Tells how many line stores the previous tree's box of a box's element still has to give to anonymous blocks.
 */
size_t
layout_reuse_spares_left(
	const struct layout_tree *tree,
	const struct layout_box *box)
{
	const struct reuse_entry *entry;

	if (tree->reuse == NULL || box->node == NULL)
		return 0;
	entry = reuse_find(tree->reuse, box->node);
	if (entry == NULL)
		return 0;
	return entry->spare_count - entry->spare_next;
}

/*
 * Gives the rows of a list box that the box of the same select in the previous tree holds, when making them again would
 * give the same: nothing under the select changed since (an option or optgroup that came, went, or whose text, attributes,
 * state or style changed what is laid out marks the select), the engine holds the select's style as it computed it, the
 * values of it the rows read are the same, and the text system picks faces as it did.  NULL when they are to be made.
 * The rows are in the previous tree's memory; the caller keeps them only where the tree takes that memory.
 */
const struct layout_list_rows *
layout_reuse_list_rows(
	struct layout_tree *tree,
	struct css_engine *css,
	const struct dom_element *select,
	const struct css_style *style)
{
	const struct dom_document *document;
	const struct reuse_entry *entry;
	const struct layout_box *box;
	layout_unit old_letter;
	layout_unit new_letter;

	/* Nothing under the select changed, and nothing asks for everything; the marks in a shadow tree do not tell of what its slots show. */
	if (tree->reuse == NULL)
		return NULL;
	document = select->node.document;
	if (document->change_full_layout != 0U || (select->node.change & (DOM_CHANGED_LAYOUT | DOM_CHANGED_LAYOUT_BELOW)) != 0U)
		return NULL;
	if (dom_tree_root(&select->node) != &document->node || !css_engine_style_current(css, select))
		return NULL;

	/* The select's one box in the previous tree, a list box with rows made under the same faces and of the same values. */
	entry = reuse_find(tree->reuse, &select->node);
	if (entry == NULL || entry->ambiguous)
		return NULL;
	box = entry->box;
	if (box->control != DOM_CONTROL_SELECT || box->list_rows == NULL || box->list_rows->faces != text_select_serial(tree->text))
		return NULL;
	if (box->style->font_size != style->font_size || box->style->font_weight != style->font_weight ||
	    box->style->text_transform != style->text_transform || box->style->zoom_eff != style->zoom_eff)
		return NULL;
	if (box->style->font_stretch != style->font_stretch || box->style->font_variation_settings != style->font_variation_settings ||
	    box->style->font_non_shorthand != style->font_non_shorthand || box->style->font_variant_caps != style->font_variant_caps)
		return NULL;

	/* Rebuilds the rows when the select's letter-spacing changed. */
	old_letter = layout_letter_spacing(box->style);
	new_letter = layout_letter_spacing(style);
	if (old_letter != new_letter)
		return NULL;

	/* Reuses the unchanged list box rows. */
	return box->list_rows;
}

/*
 * Tells whether a box's place is made from an element elsewhere in the
 * tree (an offset-path url()), which a layout kept from before would not
 * follow.
 */
static int
reuse_refers_elsewhere(
	const struct css_style *style)
{
	return style->offset_path != NULL && style->offset_path->kind == CSS_OFFSET_URL;
}

/* Tells whether a box, on its own, is plain flow whose layout and final position need nothing from outside it. */
static int
reuse_local_ok(
	const struct layout_box *box)
{
	double x;
	double y;

	/* The kinds of box, in the flow, not positioned. */
	/* An svg with the boxes of its foreignObject elements has boxes out of the flow below it that this does not follow. */
	if (box->svg_foreign)
		return 0;

	switch (box->kind) {
	case LAYOUT_BLOCK:
	case LAYOUT_ANONYMOUS_BLOCK:
	case LAYOUT_INLINE:
	case LAYOUT_TEXT:
	case LAYOUT_LINE_BREAK:
	case LAYOUT_REPLACED:
		break;
	default:
		return 0;
	}
	if (box->out_of_flow || box->style->position != CSS_POSITION_STATIC)
		return 0;

	/* The displays whose layout is the block and inline one. */
	if (box->kind == LAYOUT_BLOCK || box->kind == LAYOUT_ANONYMOUS_BLOCK || box->kind == LAYOUT_INLINE) {
		if (box->style->display != CSS_DISPLAY_BLOCK && box->style->display != CSS_DISPLAY_INLINE &&
		    box->style->display != CSS_DISPLAY_INLINE_BLOCK && box->style->display != CSS_DISPLAY_LIST_ITEM)
			return 0;
	}

	/* No animated generated content, first line or letter of its own, columns, other writing mode, containment, shape, transform. */
	if ((box->pseudo != 0 && css_style_animates(box->style)) || box->continuation != 0 || box->fragmented != 0 || box->logical_root != 0)
		return 0;
	if (box->first_line_style != NULL || box->physical_style != NULL || box->try_base != NULL)
		return 0;
	if (box->vt_tree != 0 || box->vt_old != NULL || box->vt_new != NULL)
		return 0;
	if (box->anchored != 0 || box->anchor_box != NULL || box->grid_area_set != 0 || box->grid_used_valid != 0)
		return 0;
	if (box->subgrid_column_span != 0 || box->subgrid_row_span != 0 || box->grid_orthogonal != 0 || box->cb_set != 0)
		return 0;
	if (box->style->writing_mode != CSS_WRITING_HORIZONTAL_TB || box->style->transform_set != 0 || box->style->transform_own != 0 || box->style->shape_outside != NULL)
		return 0;
	if (box->style->content_visibility != 0 || box->style->container_type != 0 || box->style->contain != 0U || box->style->column_count != 0)
		return 0;
	if (reuse_refers_elsewhere(box->style))
		return 0;
	if (layout_multicol_wanted(box))
		return 0;

	/* A form control, or a box a scroll moves the content of. */
	if (box->control != 0)
		return 0;
	if (layout_scroll_offset(box, &x, &y))
		return 0;
	return 1;
}

/* Hashes a pointer. */
static size_t
reuse_hash(
	const void *pointer)
{
	return (size_t)((((uintptr_t)pointer >> 4) * 0x9e3779b97f4a7c15ULL) >> 20);
}

/* Finds the slot of the table an element's entry is in, or the empty one it goes in. */
static size_t
reuse_slot(
	const struct reuse_entry *table,
	size_t capacity,
	const struct dom_node *node)
{
	size_t slot;

	slot = reuse_hash(node) & (capacity - 1U);
	while (table[slot].node != NULL && table[slot].node != node)
		slot = (slot + 1U) & (capacity - 1U);
	return slot;
}

/* Finds an element's entry, NULL when no box of it was found in the previous tree. */
static struct reuse_entry *
reuse_find(
	const struct layout_reuse *reuse,
	const struct dom_node *node)
{
	size_t slot;

	slot = reuse_slot(reuse->table, reuse->capacity, node);
	if (reuse->table[slot].node == NULL)
		return NULL;
	return &reuse->table[slot];
}

/* The flags a box's layout depends on besides its containing block's size: what the tree and the box say about heights, measuring, the writing mode, whether it has a formatting context of its own and, when it has not, floats. */
static unsigned
reuse_inputs(
	const struct layout_tree *tree,
	const struct layout_box *box,
	int own_context,
	int recording)
{
	unsigned inputs;

	inputs = 0U;
	if (tree->containing_height_definite)
		inputs |= 1U;
	if (box->height_indefinite)
		inputs |= 2U;
	if (tree->measuring != 0)
		inputs |= 4U;
	if (box->max_width_hidden)
		inputs |= 8U;
	if (box->min_width_hidden)
		inputs |= 128U;
	inputs |= (unsigned)tree->logical_mode << 8;

	/* The sides of text-box-trim its ancestors hand it change the lines of the box and of its children at those ends. */
	inputs |= (unsigned)tree->trim_inherited << 16;

	/* A block whose lines a clamp around it counts is laid out for that count. */
	if (!own_context && tree->clamp != NULL)
		inputs |= 64U;

	/*
	 * A block in its parent's formatting context lays out around the floats before it that reach below the top of its
	 * content (its own are there too when its layout is recorded).
	 */
	if (own_context) {
		inputs |= 32U;
	} else if ((recording ? box->reuse_float_entry : layout_floats_reach(tree)) > -box->rise) {
		inputs |= 16U;
	}
	return inputs;
}

/*
 * Records what a block's layout was made with, for a later tree to compare:
 * the width of its containing block and the room in it, the height the tree held (and whether
 * it was definite) and the flags of reuse_inputs; and whether the box and all
 * below it is plain flow, which a later tree may then use as it is.  The
 * floats its content left in its parent's formatting context, those after the
 * first floats_before, are kept with it.
 */
void
layout_reuse_record(
	struct layout_tree *tree,
	struct layout_box *box,
	layout_unit containing_width,
	layout_unit room,
	int own_context,
	size_t floats_before)
{
	if (!tree->cached || tree->measuring != 0)
		return;
	box->reuse_width = containing_width;
	box->reuse_room = room;
	box->reuse_height = tree->containing_height;
	box->reuse_inputs = reuse_inputs(tree, box, own_context, 1);
	box->reuse_recorded = 1;
	box->reuse_plain = reuse_local_ok(box) && reuse_plain_below(box, 0);
	box->reuse_escape = 0;
	box->reuse_oof = 0;
	box->reuse_sealed = box->reuse_plain;
	if (!box->reuse_plain && reuse_sealed_local(box)) {
		int escape;
		int oof;

		escape = 0;
		oof = 0;
		box->reuse_sealed = reuse_sealed_below(box, 0, 0, &escape, &oof);
		box->reuse_oof = oof;
		box->reuse_escape = box->out_of_flow || (escape && !layout_contains_absolute(box));
	}

	/* Its floats, for a tree that keeps its layout; one whose floats are not kept is laid out again. */
	if (own_context || (box->reuse_inputs & 16U) != 0U || box->kind != LAYOUT_BLOCK || !reuse_whole(box))
		box->kept_floats = NULL;
	else if (!layout_floats_keep(tree, box, reuse_replaced(tree, box), floats_before))
		box->reuse_inputs |= 16U;
}

/* Finds the box of the previous tree a box built again stands for, when its memory stays with the tree (NULL: none). */
static const struct layout_box *
reuse_replaced(
	const struct layout_tree *tree,
	const struct layout_box *box)
{
	const struct reuse_entry *entry;

	/* The memory of a previous tree nothing was taken from goes with it. */
	if (tree->reuse == NULL || tree->reuse_boxes == 0U || box->node == NULL)
		return NULL;
	entry = reuse_find(tree->reuse, box->node);
	if (entry == NULL || entry->ambiguous || entry->box == box)
		return NULL;
	return entry->box;
}

/*
 * Tells whether a recorded box may be taken and kept whole: plain, or sealed.  Those out of the flow below it that a
 * box above it contains (reuse_escape) are placed again in every layout (layout_position), as what contains them may have changed.
 */
static int
reuse_whole(
	const struct layout_box *box)
{
	return box->reuse_plain || (box->reuse_sealed && !box->atomic);
}

/* Tells whether a box, on its own, lays out from its containing block alone when all around it is laid out again: plain flow, or a flex, grid or table box, or a relatively positioned one. */
static int
reuse_sealed_local(
	const struct layout_box *box)
{
	double x;
	double y;
	int display;
	int top;

	/* An svg with the boxes of its foreignObject elements has boxes out of the flow below it that this does not follow. */
	if (box->svg_foreign)
		return 0;

	/* One in the top layer is placed in the viewport, whatever box above it would contain it. */
	top = layout_in_top_layer(box);
	if (top)
		return 0;

	switch (box->kind) {
	case LAYOUT_BLOCK:
	case LAYOUT_ANONYMOUS_BLOCK:
	case LAYOUT_INLINE:
	case LAYOUT_TEXT:
	case LAYOUT_LINE_BREAK:
	case LAYOUT_REPLACED:
		break;
	default:
		return 0;
	}
	if (box->style->position != CSS_POSITION_STATIC && box->style->position != CSS_POSITION_RELATIVE && box->style->position != CSS_POSITION_ABSOLUTE)
		return 0;
	if (box->out_of_flow && box->style->position != CSS_POSITION_ABSOLUTE)
		return 0;
	if (box->kind == LAYOUT_BLOCK || box->kind == LAYOUT_ANONYMOUS_BLOCK || box->kind == LAYOUT_INLINE) {
		display = box->style->display;
		switch (display) {
		case CSS_DISPLAY_BLOCK:
		case CSS_DISPLAY_INLINE:
		case CSS_DISPLAY_INLINE_BLOCK:
		case CSS_DISPLAY_LIST_ITEM:
		case CSS_DISPLAY_FLEX:
		case CSS_DISPLAY_INLINE_FLEX:
		case CSS_DISPLAY_GRID:
		case CSS_DISPLAY_INLINE_GRID:
		case CSS_DISPLAY_TABLE:
		case CSS_DISPLAY_INLINE_TABLE:
		case CSS_DISPLAY_TABLE_ROW:
		case CSS_DISPLAY_TABLE_ROW_GROUP:
		case CSS_DISPLAY_TABLE_CELL:
		case CSS_DISPLAY_TABLE_CAPTION:
			break;
		default:
			return 0;
		}
	}
	if ((box->pseudo != 0 && css_style_animates(box->style)) || box->logical_root != 0)
		return 0;
	if (box->first_line_style != NULL || box->physical_style != NULL || box->try_base != NULL)
		return 0;
	if (box->vt_tree != 0 || box->vt_old != NULL || box->vt_new != NULL)
		return 0;
	if (box->anchored != 0 || box->anchor_box != NULL || box->cb_set != 0)
		return 0;

	/* One placed or sized by an anchor follows where the anchor is and how large it is, which its containing block does not tell. */
	if (layout_anchor_wanted(box) || box->style->position_anchor != NULL || box->style->position_area >= 0 || box->style->position_try != NULL)
		return 0;
	if (box->subgrid_column_span != 0 || box->subgrid_row_span != 0 || box->grid_orthogonal != 0)
		return 0;
	if (box->style->writing_mode != CSS_WRITING_HORIZONTAL_TB || box->style->shape_outside != NULL)
		return 0;
	if (reuse_refers_elsewhere(box->style))
		return 0;
	if (box->control != 0)
		return 0;
	if (layout_scroll_offset(box, &x, &y))
		return 0;
	return 1;
}

/* Tells whether everything below a box lays out from the box alone: the blocks by what they recorded (by looking when they recorded nothing), the others by looking. */
static int
reuse_sealed_below(
	const struct layout_box *box,
	int depth,
	int placed_later,
	int *escape,
	int *oof)
{
	const struct layout_box *child;
	int below;

	if (depth > LAYOUT_DEPTH_MAX)
		return 0;
	for (child = box->first_child; child != NULL; child = child->next) {
		if ((child->kind == LAYOUT_BLOCK || child->kind == LAYOUT_ANONYMOUS_BLOCK) && child->reuse_recorded && !child->out_of_flow && !placed_later) {
			if (!child->reuse_sealed)
				return 0;
			if (child->reuse_escape)
				*escape = 1;
			if (child->reuse_oof)
				*oof = 1;
			continue;
		}
		if (!reuse_sealed_local(child))
			return 0;
		below = 0;
		if (child->first_child != NULL && !reuse_sealed_below(child, depth + 1, placed_later || child->out_of_flow, &below, oof))
			return 0;
		if (child->out_of_flow)
			*oof = 1;
		if (child->out_of_flow || (below && !layout_contains_absolute(child)))
			*escape = 1;
	}
	return 1;
}

/* Tells whether everything below a box is plain flow: the blocks by what they recorded, the inline boxes by looking. */
static int
reuse_plain_below(
	const struct layout_box *box,
	int depth)
{
	const struct layout_box *child;

	if (depth > LAYOUT_DEPTH_MAX)
		return 0;
	for (child = box->first_child; child != NULL; child = child->next) {
		if (child->kind == LAYOUT_BLOCK || child->kind == LAYOUT_ANONYMOUS_BLOCK) {
			if (!child->reuse_recorded || !child->reuse_plain)
				return 0;
			continue;
		}
		if (!reuse_local_ok(child))
			return 0;
		if (child->kind == LAYOUT_INLINE && !reuse_plain_below(child, depth + 1))
			return 0;
	}
	return 1;
}

/* Tells whether a box that was built for the tree may be a block that keeps what it has: a block in the flow of a block, laid out for real. */
static int
reuse_allowed(
	const struct layout_tree *tree,
	const struct layout_box *box)
{
	const struct layout_box *parent;
	const struct dom_document *document;

	/* A block in the flow, not the root, laid out for real. */
	if (tree->measuring != 0 || tree->in_columns != 0 || box->kind != LAYOUT_BLOCK || box->parent == NULL || box->out_of_flow || box->replaced)
		return 0;
	if (box->node == NULL || box->node->type != DOM_ELEMENT)
		return 0;

	/* In the flow of a block (a flex or grid item, a table part, is laid out by its container). */
	parent = box->parent;
	if (parent->kind != LAYOUT_BLOCK && parent->kind != LAYOUT_ANONYMOUS_BLOCK)
		return 0;
	if (parent->style->display != CSS_DISPLAY_BLOCK && parent->style->display != CSS_DISPLAY_LIST_ITEM &&
	    parent->style->display != CSS_DISPLAY_INLINE_BLOCK)
		return 0;
	if (box->flex_hypothetical != 0 || box->item_row != 0 || box->item_column != 0 || box->grid_room != 0)
		return 0;

	/* A part of a formula is laid out by the parts beside it, which its width does not tell. */
	if (parent->style->math)
		return 0;

	/*
	 * Nothing changed under its element since the previous layout, and nothing asks for everything.  Nor is an element under
	 * it painted differently: its box in the previous tree has the old values.
	 */
	document = box->node->document;
	if (document->change_full_layout != 0U)
		return 0;
	if ((box->node->change & (DOM_CHANGED_LAYOUT | DOM_CHANGED_LAYOUT_BELOW | DOM_CHANGED_PAINT | DOM_CHANGED_PAINT_BELOW)) != 0U)
		return 0;
	return 1;
}

/* Tells whether a box makes items of its children: a flex container or a grid. */
static int
reuse_makes_items(
	const struct layout_box *parent)
{
	int display;

	/* By the display of its style. */
	display = parent->style->display;
	return display == CSS_DISPLAY_FLEX || display == CSS_DISPLAY_INLINE_FLEX || display == CSS_DISPLAY_GRID || display == CSS_DISPLAY_INLINE_GRID;
}

/*
 * Tells whether a box of the previous tree was made a block by the flex or grid container it was an item of (its
 * parent there), when it would be no block of the same kind under the parent it is to go under: an inline box, an
 * inline-level one (it was made no atomic inline) or a float (it was made to stop floating).  A flex container
 * makes the items it is given blocks again (box_flex_items); a block does not undo what one made.
 */
static int
reuse_item_blockified(
	const struct layout_box *box,
	const struct layout_box *parent)
{
	int was;
	int display;

	if (box->parent == NULL)
		return 0;
	was = box->parent->style->display;
	if (was != CSS_DISPLAY_FLEX && was != CSS_DISPLAY_INLINE_FLEX && was != CSS_DISPLAY_GRID && was != CSS_DISPLAY_INLINE_GRID)
		return 0;
	if (parent->style->display == CSS_DISPLAY_FLEX || parent->style->display == CSS_DISPLAY_INLINE_FLEX)
		return 0;
	display = box->style->display;
	return display == CSS_DISPLAY_INLINE || display == CSS_DISPLAY_INLINE_BLOCK || display == CSS_DISPLAY_INLINE_TABLE ||
	    display == CSS_DISPLAY_INLINE_FLEX || display == CSS_DISPLAY_INLINE_GRID || box->style->float_side != CSS_FLOAT_NONE;
}

/*
 * Takes the box of an element from the previous tree when it can: when the
 * box and all it holds is plain flow, nothing changed under the element, the
 * style engine still has the style of the element as it computed it, and the
 * box goes under a block or a flex container.  Returns the box (free of its old siblings; the
 * caller puts it under its parent), or NULL when the element is to be built.
 */
struct layout_box *
layout_reuse_take(
	struct layout_tree *tree,
	struct css_engine *css,
	struct dom_element *element,
	struct layout_box *parent,
	int depth)
{
	struct reuse_entry *entry;
	const struct dom_document *document;
	struct layout_box *box;
	int split;
	int holds;

	/* Only under a block, a flex container or a grid of the flow, outside any measuring. */
	if (tree->reuse == NULL || parent == NULL || tree->measuring != 0)
		return NULL;
	if (parent->kind != LAYOUT_BLOCK || parent->replaced)
		return NULL;

	/* A formula is taken whole or built again whole: its parts keep how the ones beside them stretched them. */
	if (parent->style->math)
		return NULL;
	if (parent->style->display != CSS_DISPLAY_BLOCK && parent->style->display != CSS_DISPLAY_LIST_ITEM &&
	    parent->style->display != CSS_DISPLAY_INLINE_BLOCK && !reuse_makes_items(parent))
		return NULL;

	/* Nothing changed under the element, and nothing asks for everything; nor is an element under it painted differently (its box in the previous tree has the old values). */
	document = element->node.document;
	if (document->change_full_layout != 0U || (element->node.change & (DOM_CHANGED_LAYOUT | DOM_CHANGED_LAYOUT_BELOW)) != 0U)
		return NULL;
	if ((element->node.change & (DOM_CHANGED_PAINT | DOM_CHANGED_PAINT_BELOW)) != 0U)
		return NULL;

	/* Nor a scrolled HTML body: the containment of its parent alone decides whether it scrolls itself. */
	if ((element->scroll_x != 0.0 || element->scroll_y != 0.0) && dom_element_is(&element->node, DOM_NS_HTML, DOM_TAG_BODY))
		return NULL;

	/*
	 * Nor a child of an SVG element: it has a box only when its svg could not be drawn, and what changes in an svg (its
	 * children and text too) marks the svg, whose picture draws it, not the element.
	 */
	if (element->node.parent != NULL && element->node.parent->type == DOM_ELEMENT &&
	    ((const struct dom_element *)element->node.parent)->ns == DOM_NS_SVG)
		return NULL;

	/*
	 * The element's one box in the previous tree, a block that was laid out and lays out again from what it is given alone (plain, or
	 * sealed in a viewport of the same size), without an animation.  A replaced block too (an image, an svg's picture): the picture
	 * stands while nothing marks its element, and the box is sized again (it keeps no layout of its own, as a block does).
	 */
	entry = reuse_find(tree->reuse, &element->node);
	if (entry == NULL || entry->ambiguous)
		return NULL;
	box = entry->box;
	if (box->fragmented || box->continuation)
		return NULL;

	/* A subtree taken does not pass through the counters and quotes of the walk, which would then number what follows wrongly. */
	if (box->ordered)
		return NULL;

	/* Nor one in a shadow tree with a slot under it: the marks there do not tell of what the slot shows, which changes on the host. */
	if (box->slotted && dom_tree_root(&element->node) != &document->node)
		return NULL;

	/* A ruby's annotation is one only in its ruby's lines, and no box is taken there. */
	if (box->ruby_text)
		return NULL;

	/*
	 * An inline box cut around blocks with parts before or after them: taken, its parts would not be made again.
	 * Nor is one that a flex container or a grid makes an item of: an item has a width and edges that such a box had not.
	 */
	split = layout_inline_split(box);
	if (split && (box->split_lead != NULL || box->split_tail != NULL))
		return NULL;
	if (split && reuse_makes_items(parent))
		return NULL;
	if (!box->reuse_recorded || !(box->reuse_plain || (reuse_whole(box) && tree->reuse_sealed_ok)) || box->kind != LAYOUT_BLOCK || box->out_of_flow)
		return NULL;
	if (css_style_animates(box->style))
		return NULL;

	/* An item its flex or grid container made a block of is not one under a parent that is no flex container. */
	if (reuse_item_blockified(box, parent))
		return NULL;

	/* A broken inline image cleared its dimensions in normal flow and must rebuild when placed in a flex container or a grid. */
	if (box->broken != 0 && box->atomic && reuse_makes_items(parent))
		return NULL;

	/* The style is as it was when the box was made. */
	tree->reuse_roots++;
	if (!css_engine_style_current(css, element))
		return NULL;

	/* The counters its content reads read as they did. */
	holds = layout_counter_reads_hold(tree, element, box, depth);
	if (!holds)
		return NULL;

	/* Free of the siblings it had. */
	box->next = NULL;
	tree->reuse_boxes++;
	entry->taken = 1;
	return box;
}

/*
 * Lets a block that was taken from the previous tree keep what it has when
 * its layout would be the same: when the same sizes are given as when it was
 * laid out, and, for one in its parent's formatting context, no float of that
 * context reached into it and none does; the floats its content left there are
 * put back.  *grafted tells whether it does (the final pass moves its content);
 * otherwise it is laid out again, in the place it is.
 */
int
layout_reuse_graft(
	struct layout_tree *tree,
	struct layout_box *box,
	layout_unit containing_width,
	layout_unit room,
	int own_context,
	int *grafted)
{
	unsigned inputs;
	int error;

	/* A box this tree made has nothing to keep; one taken is laid out again unless it comes out as it did. */
	*grafted = 0;
	if (tree->reuse == NULL || box->born == tree->serial)
		return 0;
	box->reuse_skipped = 0;
	if (!reuse_allowed(tree, box) || box->fragmented || box->continuation)
		return 0;
	if (!box->reuse_recorded || !reuse_whole(box))
		return 0;
	/*
	 * A block in its parent's context has its lines and clearance made by the floats there are: it keeps what it has
	 * only where no float of that context reached into it as it was laid out, and none reaches below the top of its
	 * content now.
	 */
	inputs = reuse_inputs(tree, box, own_context, 0);
	if (!own_context && ((box->reuse_inputs | inputs) & 16U) != 0U)
		return 0;

	/* Nor does one in a line clamp's count: it is laid out so its lines are counted, and at its full height when the clamp goes. */
	if (!own_context && ((box->reuse_inputs | inputs) & 64U) != 0U)
		return 0;

	/* The same box laid out with the same things given. */
	if (box->reuse_width != containing_width || box->reuse_room != room || box->reuse_height != tree->containing_height ||
	    box->reuse_inputs != inputs)
		return 0;

	/* What follows it meets the floats its content left in its parent's context, as after a layout. */
	if (!own_context) {
		error = layout_floats_return(tree, box);
		if (error != 0)
			return error;
	}

	/*
	 * A measurement since (or what the container made of the auto margins) may have left other margins and paddings: they are
	 * those of this containing block, as a layout would make them.
	 */
	layout_box_model(box, containing_width);
	layout_auto_margins(box, room);
	box->reuse_skipped = 1;
	tree->reuse_grafts++;
	*grafted = 1;
	return 0;
}

/*
 * Moves what is below a block that kept its layout to where the block is:
 * the block's border box is at x, y (what the final pass added to its position),
 * and its content, which is as the previous final pass left it, moves by what the
 * block's content box moved.
 */
void
layout_reuse_shift(
	struct layout_box *box,
	layout_unit x,
	layout_unit y)
{
	layout_unit content_x;
	layout_unit content_y;
	layout_unit dx;
	layout_unit dy;

	/* The block's position, as the final pass makes any. */
	box->reuse_skipped = 0;
	box->replayed = 0;
	box->x += x;
	box->y += y;
	content_x = box->x + box->border[CSS_LEFT] + box->padding[CSS_LEFT];
	content_y = box->y + box->border[CSS_TOP] + box->padding[CSS_TOP];

	/* Its content by what the content box moved. */
	dx = content_x - box->abs_x;
	dy = content_y - box->abs_y;
	box->abs_x = content_x;
	box->abs_y = content_y;
	if (dx == 0 && dy == 0)
		return;
	if (box->children_inline)
		reuse_shift_inlines(box->first_child, dx, dy, 0);
	else
		reuse_shift_blocks(box, dx, dy, 0);
}

/* Moves the children of a block that holds blocks (all of them in the flow). */
static void
reuse_shift_blocks(
	struct layout_box *box,
	layout_unit x,
	layout_unit y,
	int depth)
{
	struct layout_box *child;

	if (depth > LAYOUT_DEPTH_MAX)
		return;
	for (child = box->first_child; child != NULL; child = child->next) {
		child->x += x;
		child->y += y;
		child->abs_x += x;
		child->abs_y += y;
		if (child->out_of_flow) {
			child->static_x += x;
			child->static_y += y;
		}
		if (child->children_inline)
			reuse_shift_inlines(child->first_child, x, y, depth + 1);
		else
			reuse_shift_blocks(child, x, y, depth + 1);
	}
}

/* Moves the floats, the inline blocks and the replaced pieces among the inline content of a block (the inline boxes and the text stay where they are). */
static void
reuse_shift_inlines(
	struct layout_box *first,
	layout_unit x,
	layout_unit y,
	int depth)
{
	struct layout_box *child;

	if (depth > LAYOUT_DEPTH_MAX)
		return;
	for (child = first; child != NULL; child = child->next) {
		if (child->floating != CSS_FLOAT_NONE || child->atomic || child->kind == LAYOUT_REPLACED || child->out_of_flow) {
			child->x += x;
			child->y += y;
			child->abs_x += x;
			child->abs_y += y;
			if (child->out_of_flow) {
				child->static_x += x;
				child->static_y += y;
			}
			if (child->children_inline)
				reuse_shift_inlines(child->first_child, x, y, depth + 1);
			else
				reuse_shift_blocks(child, x, y, depth + 1);
			continue;
		}
		reuse_shift_inlines(child->first_child, x, y, depth + 1);
	}
}
