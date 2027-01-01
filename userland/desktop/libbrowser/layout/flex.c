/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Flexible box layout (ws074-p035), the common part of CSS Flexible Box
 * Layout 1: rows and columns (and their reverses), wrapping into lines,
 * the flex factors and basis, gaps, auto margins, justify-content,
 * align-items and align-self.  Each item is laid out as a block at the
 * main size the flexing gives it.  Not in this pass: align-content other
 * than start, wrap-reverse's order of lines, baselines (as start),
 * and percentages of an indefinite height.  An item whose main-axis
 * minimum is auto (the initial value) and whose content does not scroll
 * shrinks no smaller than its content (a row's min-content width, a
 * column's content height), or its main size when that is given in pixels
 * and smaller (the automatic minimum size). The content of an item whose
 * given size already caps that minimum at or below its size is measured
 * only when its line has to shrink. Non-replaced
 * preferred-ratio items instead establish their content-based minimum in
 * either axis before line collection, even with a zero flex basis.
 */

#include "layout/layout.h"
#include "layout/fork.h"
#include "layout/profile.h"

#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Which way a layout of an item was left out, as the item's trace folds it (LAYOUT_TRACE_KEPT). */
enum flex_kept_kind {
	FLEX_KEPT_REPLAY = 1,
	FLEX_KEPT_SAME,
	FLEX_KEPT_MEASURED,
	FLEX_KEPT_STRETCH,
	FLEX_KEPT_HEIGHT,
	FLEX_KEPT_SIZED
};

/*
 * One item on its way through the algorithm: its box, the frame (borders
 * and paddings) and margins along the main axis, which of those margins
 * are auto, its hypothetical and then its final content size along the
 * main axis, and the limits of that size.
 */
struct flex_item {
	struct layout_box *box;
	layout_unit frame;
	layout_unit margin_start;
	layout_unit margin_end;
	int auto_start;
	int auto_end;
	layout_unit base;
	layout_unit size;
	layout_unit minimum;
	layout_unit maximum;
	int auto_minimum;
	/* The automatic minimum was left unmeasured, as it matters only if the line shrinks. */
	int minimum_left;
	int frozen;
	int violation;
	/* A table item's height as its rows left it (a stretch does not shorten it). */
	layout_unit table_height;
};

/* What the measuring of the items' main sizes is given (flex_measure_item). */
struct flex_measure {
	struct layout_box *box;
	struct flex_item *items;
	struct layout_profile *profile;
	int row;
	layout_unit available;
};

/*
 * The part of an item's style that its layout at the flexed size
 * overrides, kept to be put back afterwards.
 */
struct flex_sizes {
	int box_sizing;
	struct css_length width;
	struct css_length min_width;
	struct css_length max_width;
	struct css_length height;
	struct css_length min_height;
	struct css_length max_height;
	struct css_length margin[4];
};

static int flex_layout(struct layout_tree *tree, struct layout_box *box, struct layout_profile *profile);
static int flex_collect(struct layout_box *box, struct flex_item **items, size_t *count);
static int flex_content_basis(struct layout_tree *tree, struct layout_box *container, struct layout_box *child, int row, layout_unit *basis);
static int flex_base_size(struct layout_tree *tree, struct layout_box *box, struct flex_item *item, int row, layout_unit available);
static struct layout_box *flex_measure_box(void *context, size_t index);
static int flex_measure_item(struct layout_tree *tree, void *context, size_t index);
static layout_unit flex_ratio_definite_length(const struct css_length *length, layout_unit basis);
static int flex_ratio_cross_size(struct layout_tree *tree, const struct layout_box *container, struct layout_box *child, int row, layout_unit *size);
static int flex_ratio_cross_length(struct layout_tree *tree, const struct layout_box *container, struct layout_box *child, const struct css_length *length, layout_unit basis, int row, layout_unit *size);
static layout_unit flex_ratio_apply(layout_unit cross, float ratio, int row);
static layout_unit flex_ratio_main_size(const struct layout_box *box, int row, layout_unit cross);
static int flex_ratio_minimum(struct layout_tree *tree, struct layout_box *container, struct flex_item *item, int row, layout_unit available);
static int flex_auto_minimums(struct layout_tree *tree, struct layout_box *box, int row, struct flex_item *items, size_t count, layout_unit available);
static int flex_line_minimums(struct layout_tree *tree, struct layout_box *box, int row, struct flex_item *items, size_t count, layout_unit available, layout_unit gap);
static layout_unit flex_line_used(const struct flex_item *items, size_t count, layout_unit gap);
static int flex_minimum_idle(const struct flex_item *item, int row, layout_unit available);
static int flex_given_size(const struct flex_item *item, int row, layout_unit available, layout_unit *given);
static int flex_across(const struct layout_box *box, const struct layout_box *child);
static int flex_across_height(struct layout_tree *tree, struct layout_box *box, struct layout_box *child, layout_unit room, layout_unit *height);
static int flex_auto_minimum(struct layout_tree *tree, struct layout_box *box, struct flex_item *item, int row, layout_unit available);
static int flex_content_height(struct layout_tree *tree, struct layout_box *box, struct layout_box *child, layout_unit *height);
static int flex_column_shrinks(const struct layout_box *box, const struct layout_box *child);
static int flex_min_content(struct layout_tree *tree, struct layout_box *container, struct layout_box *box, layout_unit *width);
static layout_unit flex_picture_keyword(struct layout_box *child, int row);
static int flex_picture_main(struct layout_tree *tree, const struct layout_box *container, struct layout_box *child, int row, layout_unit *size);
static int flex_keyword_widths(struct layout_tree *tree, struct layout_box *container, struct layout_box *child, layout_unit *most, layout_unit *least);
static layout_unit flex_fit_width(const struct flex_item *item, layout_unit available, layout_unit most, layout_unit least);
static int flex_keyword_contribution(struct layout_tree *tree, struct layout_box *container, struct layout_box *child, layout_unit *content);
static int flex_counts_keyword(const struct layout_tree *tree, const struct layout_box *child);
static int flex_own_height(const struct layout_tree *tree, const struct layout_box *child);
static void flex_grow(struct flex_item *items, size_t count, layout_unit available, layout_unit gap);
static void flex_shrink(struct flex_item *items, size_t count, layout_unit available, layout_unit gap);
static void flex_resolve(struct flex_item *items, size_t count, layout_unit available, layout_unit gap);
static int flex_lay_item(struct layout_tree *tree, struct layout_box *box, struct flex_item *item, int row);
static int flex_lays_for_sizes(const struct layout_tree *tree, const struct layout_box *box, const struct layout_box *child, int row);
static int flex_lay_sized(struct layout_tree *tree, struct layout_box *box, struct flex_item *item, int row);
static int flex_relay_cross(struct layout_tree *tree, struct layout_box *box, struct flex_item *items, size_t count, int row, layout_unit line_cross, layout_unit percentage_basis);
static int flex_relay_item(struct layout_tree *tree, struct layout_box *box, struct flex_item *item, int row, layout_unit line_cross, layout_unit percentage_basis);
static int flex_relay_cross_item(struct layout_tree *tree, struct layout_box *box, struct flex_item *item, int row, layout_unit line_cross, layout_unit percentage_basis);
static int flex_relay_stale_item(struct layout_tree *tree, struct layout_box *box, struct flex_item *item, int row);
static layout_unit flex_divide_nearest(layout_unit numerator, layout_unit denominator);
static int flex_relay_column(struct layout_tree *tree, struct layout_box *box, struct flex_item *items, size_t count, layout_unit line_cross);
static int flex_relay_column_item(struct layout_tree *tree, struct layout_box *box, struct flex_item *item, layout_unit line_cross);
static void flex_static_positions(struct layout_box *box, int row, layout_unit content_height);
static int flex_item_self_start(const struct layout_box *box, const struct layout_box *child, int row);
static void flex_place_line(struct layout_box *box, struct flex_item *items, size_t count, int row, int natural, layout_unit available, layout_unit gap, layout_unit cross_start, layout_unit line_cross);
static layout_unit flex_cross_outer(const struct layout_box *item, int row);
static int flex_align_of(const struct layout_box *box, const struct layout_box *item);
static int flex_mirrors(const struct layout_box *box, int row);
static int flex_item_baseline(const struct layout_box *box, const struct layout_box *item, int row, layout_unit *before);
static layout_unit flex_length(const struct css_length *length, layout_unit basis);
struct flex_final;
struct flex_pack;
static uint64_t flex_hash(uint64_t hash, const void *data, size_t size);
static void flex_memo_clean(struct css_length *length);
static uint64_t flex_memo_style(const struct css_style *style, int core);
static uint64_t flex_memo_state(const struct layout_box *box);
static uint64_t flex_memo_context(const struct layout_tree *tree, const struct layout_box *child, int shrink, layout_unit room, int heightless);
static void flex_memo_unrecord(struct layout_box *box);
static int flex_memo_usable(const struct layout_tree *tree, const struct layout_box *child);
static int flex_memo_length_free(const struct css_length *length);
static int flex_memo_height_free(const struct layout_box *box, int depth);
static int flex_definite_free(const struct layout_box *box, int depth, int forced);
static int flex_table_definite_free(const struct layout_box *box, int depth);
static int flex_memo_neutral(struct layout_memo_entry *entry, const struct layout_box *item);
static int flex_memo_row_neutral(const struct layout_box *item);
static int flex_main_definite(const struct layout_tree *tree, const struct layout_box *box);
static int flex_memo_measured(struct layout_memo_entry *entry, const struct layout_box *item, uint64_t context, const struct flex_final *final);
static struct layout_memo_entry *flex_memo_find(const struct layout_memo *record, uint64_t key);
static void flex_memo_use(struct layout_memo *record, struct layout_memo_entry *entry);
static struct layout_memo_entry *flex_memo_entry_for(struct layout_tree *tree, struct layout_memo *record, uint64_t key);
static struct layout_memo_entry *flex_memo_answer(const struct layout_tree *tree, const struct layout_box *child, const struct layout_memo *record, uint64_t key);
static void flex_memo_cross_read(void *argument);
static int flex_memo_cross_off(void);
static void flex_memo_answer_check(const struct layout_memo_entry *expected, const struct layout_memo_entry *made, int table);
static void flex_memo_keep_inner(const struct layout_tree *tree, struct layout_box *child);
static void flex_pack_unseen(struct flex_pack *before, struct flex_pack *after);
static void flex_pack_add(struct flex_pack *pack, const void *data, size_t size);
static void flex_pack_box(struct flex_pack *pack, const struct layout_box *box, const struct layout_box *top, int depth);
static void flex_pack_free(struct flex_pack *pack);
static void flex_memo_check_box(const struct layout_box *box, int depth);
static void flex_pack_differ(const struct flex_pack *before, const struct flex_pack *after, int kind);
static int flex_item_tidy(struct layout_box *child);
static int flex_item_layout(struct layout_tree *tree, struct layout_box *child, int shrink, layout_unit room, int tidy, const struct flex_final *final);

/*
 * What a flex container remembers of the layouts of its items.
 *
 * A flex container measures an item more than once (its base size, its
 * automatic minimum, its ratio minimum), then lays it out at the size the
 * flexing gave it, and a container inside a container does all of that for
 * each of the others' passes, so the work of laying out an item's content
 * grows with the depth of the nesting like a power of it.  Laying an item out
 * leaves it, and all below it, a function of what it was given: its width, its
 * style, the sizes the tree gives its content, and the flags of the box.  An
 * item that was laid out with the same things given, and that nothing has
 * touched since (no layout of it or of a box below it, and nothing of the box
 * but what the container itself writes), is as that layout would leave it.  So
 * is one laid out at the height the same layout measured it at, when that
 * height is all the layout was not given: the height of the content, the
 * minimum and the maximum left out, the margins what they came out as; and one
 * left at its own height with those margins is given all the measurement was.  The
 * record holds for the pass it was made in (the layout of the root, or the placing of the boxes out of the flow) and not beyond.
 * An item that a flex container stretches to the height it already has is left as it is as well, when nothing in it reads
 * the height it is given (flex_definite_free).
 *
 * A page with vertical writing keeps records too, but leaves out the shortcuts that take it that a layout reads no
 * height of its container (an earlier tree's record, the height a measure found): vertical lines are that long.
 */

/* The seed of the hashes of a record. */
#define FLEX_MEMO_SEED	0xcbf29ce484222325ULL

/* How deep a box of another writing mode lies in others of their own before its layouts are kept (layout_block_kept). */
#define FLEX_ACROSS_DEPTH	3

/* The largest size a ratio gives, in layout units: what a layout unit holds, less a room for the frame and the margins added to it. */
#define FLEX_RATIO_LIMIT	((layout_unit)(INT32_MAX - (1 << 24)))

/* What the layout of the item at its flexed height is given, besides the style a flex container changes (for flex_memo_measured). */
struct flex_final {
	layout_unit size;
	layout_unit margin_start;
	layout_unit margin_end;
};

/* Folds bytes into a hash, a word at a time. */
static uint64_t
flex_hash(
	uint64_t hash,
	const void *data,
	size_t size)
{
	const unsigned char *bytes;
	uint64_t word;

	bytes = data;
	while (size >= sizeof(word)) {
		memcpy(&word, bytes, sizeof(word));
		hash = (hash ^ word) * 0x100000001b3ULL;
		hash ^= hash >> 29;
		bytes += sizeof(word);
		size -= sizeof(word);
	}
	if (size != 0) {
		word = 0;
		memcpy(&word, bytes, size);
		hash = (hash ^ word) * 0x100000001b3ULL;
		hash ^= hash >> 29;
	}
	return hash;
}

/*
 * Folds a long run of bytes (a whole style or box) into a hash: eight words at
 * a time, each into a lane of its own so that no lane waits for another, then
 * the lanes and the bytes left over a word at a time.  A run that differs from
 * another in one word only always hashes differently, as with flex_hash.
 */
static uint64_t
flex_hash_wide(
	uint64_t hash,
	const void *data,
	size_t size)
{
	const unsigned char *bytes;
	uint64_t lanes[8];
	uint64_t words[8];
	size_t lane;

	bytes = data;
	for (lane = 0; lane < 8; lane++)
		lanes[lane] = hash ^ (0x9e3779b97f4a7c15ULL * (lane + 1U));
	while (size >= sizeof(words)) {
		memcpy(words, bytes, sizeof(words));
		for (lane = 0; lane < 8; lane++) {
			lanes[lane] = (lanes[lane] ^ words[lane]) * 0x100000001b3ULL;
			lanes[lane] ^= lanes[lane] >> 29;
		}
		bytes += sizeof(words);
		size -= sizeof(words);
	}
	hash = flex_hash(hash, lanes, sizeof(lanes));
	return flex_hash(hash, bytes, size);
}

/* Says nothing in the value of a length that is auto or none (the flex container sets such a size's unit and leaves the rest). */
static void
flex_memo_clean(
	struct css_length *length)
{
	if (length->unit != CSS_UNIT_AUTO && length->unit != CSS_UNIT_NONE)
		return;
	length->value = 0.0f;
	length->offset = 0.0f;
}

/* Hashes the style a layout is given; the core leaves out the sizes a flex container gives an item at its flexed height. */
static uint64_t
flex_memo_style(
	const struct css_style *style,
	int core)
{
	struct css_style copy;

	/* The sizes that are auto or none count by their unit. */
	memcpy(&copy, style, sizeof(copy));
	flex_memo_clean(&copy.height);
	flex_memo_clean(&copy.min_height);
	flex_memo_clean(&copy.max_height);

	/* The core. */
	if (core) {
		memset(&copy.height, 0, sizeof(copy.height));
		memset(&copy.min_height, 0, sizeof(copy.min_height));
		memset(&copy.max_height, 0, sizeof(copy.max_height));
		memset(&copy.margin[CSS_TOP], 0, sizeof(copy.margin[CSS_TOP]));
		memset(&copy.margin[CSS_BOTTOM], 0, sizeof(copy.margin[CSS_BOTTOM]));
	}
	return flex_hash_wide(FLEX_MEMO_SEED, &copy, sizeof(copy));
}

/* Hashes an item as the layout left it, without what its container writes: its place, its flexing and its record. */
static uint64_t
flex_memo_state(
	const struct layout_box *box)
{
	struct layout_box copy;

	memcpy(&copy, box, sizeof(copy));
	copy.x = 0;
	copy.y = 0;
	copy.flex_hypothetical = 0;
	copy.flex_contribution = 0;
	copy.item_row = 0;
	copy.item_column = 0;
	copy.height_indefinite = 0;
	copy.table_wrapper_height = 0;

	/* What a tree makes of the box's place in it, which a record of another tree compares. */
	copy.parent = NULL;
	copy.next = NULL;
	copy.abs_x = 0;
	copy.abs_y = 0;
	copy.transform_dx = 0;
	copy.transform_dy = 0;
	copy.reuse_skipped = 0;
	copy.replayed = 0;
	copy.sized = 0;
	copy.hollow = 0;
	memset(copy.cover, 0, sizeof(copy.cover));
	copy.cover_width = 0;
	copy.cover_height = 0;
	copy.cover_known = 0;
	copy.tall = NULL;
	copy.kept_floats = NULL;
	copy.reuse_float_entry = 0;
	copy.rise = 0;

	/* The widths kept of its content are a cache under their own keys, whose places change with their use. */
	memset(copy.max_content, 0, sizeof(copy.max_content));
	memset(copy.min_content, 0, sizeof(copy.min_content));
	copy.min_content_asked = 0;
	flex_memo_unrecord(&copy);
	copy.memo = NULL;
	copy.counter_reads = NULL;
	copy.cuts = NULL;
	copy.cut_serial = 0;
	copy.trace = 0;
	copy.task_weight = 0;
	copy.task_height = 0;
	return flex_hash_wide(FLEX_MEMO_SEED, &copy, sizeof(copy));
}

/* Clears what a container remembers of an item's content height, which is not of the layout. */
static void
flex_memo_unrecord(
	struct layout_box *box)
{
	box->content_serial = 0;
	box->content_epoch = 0;
	box->content_container = 0;
	box->content_height = 0;
	box->content_key = 0U;
	box->content_stretch = 0;
}

/*
 * Hashes what a layout of an item is given besides its style: the room, the measuring and the sizes the tree and the item carry.
 * heightless leaves out the containing height, for a measure that does not read it.
 */
static uint64_t
flex_memo_context(
	const struct layout_tree *tree,
	const struct layout_box *child,
	int shrink,
	layout_unit room,
	int heightless)
{
	uint64_t context;
	layout_unit height;
	int definite;
	int measuring;
	int narrow;
	int narrowest_width;
	int free_widths;
	layout_unit limit_basis;
	int limit_found;

	/* An indefinite containing height is never read, so its stale value must not split the records. */
	definite = heightless ? 0 : tree->containing_height_definite;
	height = definite ? tree->containing_height : 0;
	context = FLEX_MEMO_SEED;
	context = flex_hash(context, &shrink, sizeof(shrink));
	context = flex_hash(context, &room, sizeof(room));
	context = flex_hash(context, &tree->logical_mode, sizeof(tree->logical_mode));

	/* Of the depth of the measurements a layout reads only what these say, so the same layout at another depth keys alike. */
	measuring = tree->measuring != 0;
	narrow = tree->narrowest != 0;
	narrowest_width = tree->narrowest_level != 0 && tree->measuring == tree->narrowest_level;
	context = flex_hash(context, &measuring, sizeof(measuring));
	context = flex_hash(context, &narrow, sizeof(narrow));
	context = flex_hash(context, &narrowest_width, sizeof(narrowest_width));
	context = flex_hash(context, &height, sizeof(height));
	context = flex_hash(context, &definite, sizeof(definite));
	context = flex_hash(context, &child->table_wrapper_height, sizeof(child->table_wrapper_height));
	context = flex_hash(context, &child->grid_orthogonal, sizeof(child->grid_orthogonal));
	context = flex_hash(context, &child->grid_room, sizeof(child->grid_room));
	context = flex_hash(context, &child->max_width_hidden, sizeof(child->max_width_hidden));

	/*
	 * A grid's percentage limits of its height are of its parent's height as written, which a container may have
	 * overridden for this layout and which the containing height above does not say.
	 */
	if ((child->style->display == CSS_DISPLAY_GRID || child->style->display == CSS_DISPLAY_INLINE_GRID) &&
	    (css_length_relative(&child->style->min_height) || css_length_relative(&child->style->max_height) ||
	    css_length_relative(&child->style->min_width) || css_length_relative(&child->style->max_width))) {
		limit_basis = 0;
		limit_found = layout_grid_parent_height(tree, child, &limit_basis);
		context = flex_hash(context, &limit_found, sizeof(limit_found));
		context = flex_hash(context, &limit_basis, sizeof(limit_basis));
	}

	/*
	 * The repeated tracks of a grid read its percentage limits of the width of the box it is in, which may not be the
	 * room.  The limits of a vertical item's height are the ones of its width once it has its logical style.
	 */
	limit_found = css_length_relative(&child->style->min_width) || css_length_relative(&child->style->max_width);
	if (child->style->writing_mode != CSS_WRITING_HORIZONTAL_TB &&
	    (css_length_relative(&child->style->min_height) || css_length_relative(&child->style->max_height)))
		limit_found = 1;
	if (child->parent != NULL && limit_found)
		context = flex_hash(context, &child->parent->width, sizeof(child->parent->width));
	free_widths = tree->max_content_level != 0 && tree->measuring == tree->max_content_level;
	return flex_hash(context, &free_widths, sizeof(free_widths));
}

/*
 * Tells whether an item may be remembered: a block of any writing mode, in the flow of the pass or in the coordinates of
 * a vertical container.  What a layout is given says its coordinates (flex_memo_context), and an item whose container
 * was given logical styles again since is not as it was (flex_memo_state has the physical style's place).
 */
static int
flex_memo_usable(
	const struct layout_tree *tree,
	const struct layout_box *child)
{
	/* A block the pass may remember. */
	if (!tree->memo_on)
		return 0;
	if (child->kind != LAYOUT_BLOCK && child->kind != LAYOUT_ANONYMOUS_BLOCK)
		return 0;
	if (child->replaced || child->control != 0 || child->out_of_flow || child->logical_root)
		return 0;
	if (child->vt_tree != 0 || child->vt_old != NULL || child->vt_new != NULL)
		return 0;
	if (child->anchored != 0 || child->anchor_box != NULL || child->try_base != NULL)
		return 0;
	return 1;
}

/* Tells whether a size is one a layout at another height reads the same way: no percentage and nothing that needs a box to compare with. */
static int
flex_memo_length_free(
	const struct css_length *length)
{
	switch (length->unit) {
	case CSS_UNIT_PX:
	case CSS_UNIT_AUTO:
	case CSS_UNIT_NONE:
	case CSS_UNIT_NORMAL:
	case CSS_UNIT_NUMBER:
	case CSS_UNIT_MAX_CONTENT:
	case CSS_UNIT_MIN_CONTENT:
	case CSS_UNIT_FIT_CONTENT:
	case CSS_UNIT_CONTENT:
		return 1;
	default:
		return 0;
	}
}

/*
 * Tells whether a box below an item does not read whether the height it is in is definite, or what it is: it
 * has no size that is a percentage (of a height, or the flex basis of one container's item), and is laid out by
 * the block and flex layouts of the plain horizontal flow.
 */
static int
flex_memo_height_free(
	const struct layout_box *box,
	int depth)
{
	const struct layout_box *child;

	if (depth > LAYOUT_DEPTH_MAX)
		return 0;
	if (!flex_memo_length_free(&box->style->height) || !flex_memo_length_free(&box->style->min_height) ||
	    !flex_memo_length_free(&box->style->max_height) || !flex_memo_length_free(&box->style->flex_basis))
		return 0;
	switch (box->style->display) {
	case CSS_DISPLAY_INLINE:
	case CSS_DISPLAY_BLOCK:
	case CSS_DISPLAY_INLINE_BLOCK:
	case CSS_DISPLAY_LIST_ITEM:
	case CSS_DISPLAY_FLEX:
	case CSS_DISPLAY_INLINE_FLEX:
	case CSS_DISPLAY_NONE:
	case CSS_DISPLAY_CONTENTS:
		break;
	default:
		return 0;
	}
	if (box->style->writing_mode != CSS_WRITING_HORIZONTAL_TB || box->logical_root != 0 || box->physical_style != NULL ||
	    box->style->column_count != 0 || layout_multicol_wanted(box))
		return 0;
	for (child = box->first_child; child != NULL; child = child->next) {
		if (!flex_memo_height_free(child, depth + 1))
			return 0;
	}
	return 1;
}

/*
 * Tells whether a box below an item (or the item, at depth 0) does not read whether the height the flex
 * container gives the item is definite, or what it is.  Only the boxes that height reaches are looked at: the
 * item, the boxes with a percentage height (or minimum or maximum) below a box it reaches, and all the in-flow
 * items of a flex container or children of display: contents it reaches (the definite main and cross sizes pass
 * on to them; forced says the box is one of those).  Below a block of a height that is auto or a length it does
 * not reach, and a box out of the flow has its containing block the same at the same height.  A size that is a
 * percentage, a replaced box or one with a ratio that the height reaches (a block of a box that the height does
 * not pass on to all its children takes its ratio's height from its own width), or a layout that is not the
 * block and flex layout of the plain horizontal flow in what it reaches reads it.
 */
static int
flex_definite_free(
	const struct layout_box *box,
	int depth,
	int forced)
{
	const struct layout_box *child;
	int passes;
	int gap_free;

	if (depth > LAYOUT_DEPTH_MAX)
		return 0;
	switch (box->style->display) {
	case CSS_DISPLAY_INLINE:
	case CSS_DISPLAY_BLOCK:
	case CSS_DISPLAY_INLINE_BLOCK:
	case CSS_DISPLAY_LIST_ITEM:
	case CSS_DISPLAY_FLEX:
	case CSS_DISPLAY_INLINE_FLEX:
	case CSS_DISPLAY_NONE:
	case CSS_DISPLAY_CONTENTS:
		break;
	default:
		return 0;
	}
	if (box->style->writing_mode != CSS_WRITING_HORIZONTAL_TB || box->logical_root != 0 || box->physical_style != NULL ||
	    box->style->column_count != 0 || layout_multicol_wanted(box))
		return 0;
	if (depth > 0 && (box->replaced || box->style->aspect_ratio > 0.0f))
		return 0;

	/* Whether the height reaches the children: 0 no, 1 those with a size from it, 2 all of them. */
	passes = 0;
	if (depth == 0 || forced)
		passes = 1;
	else if (box->out_of_flow)
		passes = 0;
	else if (!flex_memo_length_free(&box->style->height) || !flex_memo_length_free(&box->style->min_height) ||
	    !flex_memo_length_free(&box->style->max_height))
		passes = 1;
	if (passes != 0 && (box->style->display == CSS_DISPLAY_FLEX || box->style->display == CSS_DISPLAY_INLINE_FLEX ||
	    box->style->display == CSS_DISPLAY_CONTENTS))
		passes = 2;
	if (passes == 0)
		return 1;

	/* A row gap in percentages is of the height the box is given, so a box that passes it to all its children reads it. */
	if (passes == 2 && box->style->display != CSS_DISPLAY_CONTENTS) {
		gap_free = flex_memo_length_free(&box->style->row_gap);
		if (!gap_free)
			return 0;
	}

	for (child = box->first_child; child != NULL; child = child->next) {
		if (child->out_of_flow)
			continue;
		if (child->replaced)
			return 0;

		/* A ratio reads the height where the box passes it to all its children; a block of another does not. */
		if (child->style->aspect_ratio > 0.0f) {
			if (passes == 2 || child->kind != LAYOUT_BLOCK)
				return 0;
		}

		if (!flex_memo_length_free(&child->style->height) || !flex_memo_length_free(&child->style->min_height) ||
		    !flex_memo_length_free(&child->style->max_height) || !flex_memo_length_free(&child->style->flex_basis))
			return 0;
		if (passes == 2 || child->style->display == CSS_DISPLAY_CONTENTS) {
			if (!flex_definite_free(child, depth + 1, 1))
				return 0;
			continue;
		}
		switch (child->style->display) {
		case CSS_DISPLAY_INLINE:
		case CSS_DISPLAY_BLOCK:
		case CSS_DISPLAY_INLINE_BLOCK:
		case CSS_DISPLAY_LIST_ITEM:
		case CSS_DISPLAY_FLEX:
		case CSS_DISPLAY_INLINE_FLEX:
		case CSS_DISPLAY_NONE:
			break;
		default:
			return 0;
		}
	}
	return 1;
}

/*
 * Tells whether a table item (depth 0), or a part of it below, does not read the height the flex container
 * gives the table when the table already has that height: no caption, row group, row or cell has a size that
 * is a percentage (a cell's content sees only the cell's own height, which the table's does not make).
 */
static int
flex_table_definite_free(
	const struct layout_box *box,
	int depth)
{
	const struct layout_box *child;

	if (depth > LAYOUT_DEPTH_MAX)
		return 0;
	if (box->style->writing_mode != CSS_WRITING_HORIZONTAL_TB || box->logical_root != 0 || box->physical_style != NULL ||
	    box->style->column_count != 0 || layout_multicol_wanted(box))
		return 0;
	for (child = box->first_child; child != NULL; child = child->next) {
		if (child->out_of_flow)
			continue;
		if (!flex_memo_length_free(&child->style->height) || !flex_memo_length_free(&child->style->min_height) ||
		    !flex_memo_length_free(&child->style->max_height))
			return 0;
		switch (child->style->display) {
		case CSS_DISPLAY_TABLE_ROW_GROUP:
		case CSS_DISPLAY_TABLE_ROW:
			if (!flex_table_definite_free(child, depth + 1))
				return 0;
			break;
		case CSS_DISPLAY_TABLE_CELL:
		case CSS_DISPLAY_TABLE_CAPTION:
		case CSS_DISPLAY_TABLE_COLUMN:
		case CSS_DISPLAY_NONE:
			break;
		default:
			return 0;
		}
	}
	return 1;
}

/*
 * Tells whether laying an item out at the height it was measured at (its container's main axis, the item's
 * height and minimum and maximum given as lengths and the container's main size not definite) comes out as the
 * measurement did.  That holds for an item that is a block, a row of one line, or a column of flex items that
 * already fill its height (no space to share), and has nothing below it that reads a height (a row further needs
 * its line to have been as thick as the item's height, flex_memo_row_neutral); it is found out once.
 */
static int
flex_memo_neutral(
	struct layout_memo_entry *entry,
	const struct layout_box *item)
{
	const struct layout_box *child;
	const struct layout_box *grand;
	layout_unit used;
	layout_unit gap;
	layout_unit count;

	if (entry->neutral != 0)
		return entry->neutral == 1;
	entry->neutral = 2;

	/* The item's own layout reads its height for what a ratio and columns make of it. */
	if (item->style->aspect_ratio > 0.0f || item->style->column_count != 0 || layout_multicol_wanted(item))
		return 0;
	for (child = item->first_child; child != NULL; child = child->next) {
		if (!flex_memo_height_free(child, 1))
			return 0;
	}
	if (item->style->display == CSS_DISPLAY_BLOCK || item->style->display == CSS_DISPLAY_LIST_ITEM) {
		entry->neutral = 1;
		return 1;
	}

	/* A column of items that fill it, none of them sized by a percentage of it, in one line. */
	if (item->style->display != CSS_DISPLAY_FLEX && item->style->display != CSS_DISPLAY_INLINE_FLEX)
		return 0;

	/* A row of one line is as thick as its items, which is the height it was measured at. */
	if (flex_memo_row_neutral(item)) {
		entry->neutral = 1;
		return 1;
	}
	if (item->style->flex_direction != CSS_FLEX_COLUMN || item->style->flex_wrap != CSS_FLEX_NOWRAP)
		return 0;
	if (!flex_memo_length_free(&item->style->row_gap) || !flex_memo_length_free(&item->style->column_gap))
		return 0;
	gap = item->style->row_gap.unit == CSS_UNIT_PX ? layout_from_px(item->style->row_gap.value) : 0;
	used = 0;
	count = 0;
	for (child = item->first_child; child != NULL; child = child->next) {
		if (child->out_of_flow)
			continue;
		used += child->border[CSS_TOP] + child->padding[CSS_TOP] + child->height + child->padding[CSS_BOTTOM] +
		    child->border[CSS_BOTTOM] + child->margin[CSS_TOP] + child->margin[CSS_BOTTOM];
		count++;

		/* The items of a row inside it read whether it is definite for the ratio of theirs. */
		if (child->style->display == CSS_DISPLAY_FLEX || child->style->display == CSS_DISPLAY_INLINE_FLEX) {
			for (grand = child->first_child; grand != NULL; grand = grand->next) {
				if (grand->replaced || grand->style->aspect_ratio > 0.0f)
					return 0;
			}
		}
	}
	if (count > 1)
		used += gap * (count - 1);
	if (used != entry->out.height)
		return 0;
	entry->neutral = 1;
	return 1;
}

/*
 * Tells whether a row item of one line comes out the same at the height it was measured at (see
 * flex_memo_neutral, which has found nothing below it reading a height): its line is as thick as that height
 * in both, so its items stretch alike.  A percentage limit of its own height, a percentage gap, a ratio of a
 * child, or a picture child not sized in pixels both ways (which the definite height would resize) refuses it,
 * and so do size containment, which gives the item its height after its content is laid out in a line of the
 * content's, and a fieldset's legend, which adds to it.
 */
static int
flex_memo_row_neutral(
	const struct layout_box *item)
{
	const struct layout_box *child;

	/* A row that does not wrap, its own limits and gaps none that read a height. */
	if (item->style->flex_direction != CSS_FLEX_ROW && item->style->flex_direction != CSS_FLEX_ROW_REVERSE)
		return 0;
	if (item->style->flex_wrap != CSS_FLEX_NOWRAP)
		return 0;
	if ((layout_containment(item) & 1U) != 0U || layout_rendered_legend(item) != NULL)
		return 0;
	if (!flex_memo_length_free(&item->style->min_height) || !flex_memo_length_free(&item->style->max_height))
		return 0;
	if (!flex_memo_length_free(&item->style->row_gap) || !flex_memo_length_free(&item->style->column_gap))
		return 0;

	/* No child whose width a stretched height would give it. */
	for (child = item->first_child; child != NULL; child = child->next) {
		if (child->style->aspect_ratio > 0.0f)
			return 0;
		if (child->replaced && (child->style->width.unit != CSS_UNIT_PX || child->style->height.unit != CSS_UNIT_PX))
			return 0;
	}
	return 1;
}

/*
 * Tells whether an item laid out now at its flexed height is as it was left by the record's layout: the same
 * layout as far as the item is given the same (the context the key hashes without the style or flag), its style
 * the same but for the heights and the vertical margins, and those the record's.  An item left at its own height
 * with no flag is given all that the measurement was; one given the flexed height comes out the same when that
 * height is the one the content had, the main size not definite for what is below it.
 */
static int
flex_memo_measured(
	struct layout_memo_entry *entry,
	const struct layout_box *item,
	uint64_t context,
	const struct flex_final *final)
{
	if (!entry->measured || entry->context != context)
		return 0;
	if (item->table_wrapper_height != 0)
		return 0;

	/* An item left at its own height and not made indefinite (while its column's width is measured) is given what the measurement was. */
	if (!item->height_indefinite) {
		if (item->style->height.unit != CSS_UNIT_AUTO || item->style->min_height.unit != CSS_UNIT_AUTO ||
		    item->style->max_height.unit != CSS_UNIT_NONE)
			return 0;
		if (final->margin_start != entry->out.margin[CSS_TOP] || final->margin_end != entry->out.margin[CSS_BOTTOM])
			return 0;
		return flex_memo_style(item->style, 1) == entry->core;
	}
	if (final->size != entry->out.height || final->margin_start != entry->out.margin[CSS_TOP] || final->margin_end != entry->out.margin[CSS_BOTTOM])
		return 0;
	if (flex_memo_style(item->style, 1) != entry->core)
		return 0;
	return flex_memo_neutral(entry, item);
}

/* A copy of an item and what is below it as the layout left it, to compare with what a layout it was left out for would make. */
struct flex_pack {
	unsigned char *data;
	size_t size;
	size_t capacity;
	int failed;
	/* Where each box's bytes start, with the box. */
	size_t *starts;
	const struct layout_box **boxes;
	size_t count;
	size_t room;
};

/* Appends bytes to a pack. */
static void
flex_pack_add(
	struct flex_pack *pack,
	const void *data,
	size_t size)
{
	unsigned char *grown;
	size_t capacity;

	if (pack->failed)
		return;
	if (pack->size + size > pack->capacity) {
		capacity = pack->capacity == 0 ? 65536 : pack->capacity * 2U;
		while (capacity < pack->size + size)
			capacity *= 2U;
		grown = realloc(pack->data, capacity);
		if (grown == NULL) {
			pack->failed = 1;
			return;
		}
		pack->data = grown;
		pack->capacity = capacity;
	}
	memcpy(pack->data + pack->size, data, size);
	pack->size += size;
}

/* Appends a box and its lines, then the boxes below it, without what a layout records of itself for a later one. */
static void
flex_pack_box(
	struct flex_pack *pack,
	const struct layout_box *box,
	const struct layout_box *top,
	int depth)
{
	struct layout_box copy;
	struct css_style style_copy;
	struct layout_line line;
	const struct layout_box *child;
	const struct layout_box *containing;
	size_t index;
	size_t *starts;
	const struct layout_box **boxes;

	if (depth > LAYOUT_DEPTH_MAX || pack->failed)
		return;
	if (pack->count == pack->room) {
		pack->room = pack->room == 0 ? 256 : pack->room * 2U;
		starts = realloc(pack->starts, pack->room * sizeof(*starts));
		if (starts == NULL) {
			pack->failed = 1;
			return;
		}
		pack->starts = starts;
		boxes = realloc(pack->boxes, pack->room * sizeof(*boxes));
		if (boxes == NULL) {
			pack->failed = 1;
			return;
		}
		pack->boxes = boxes;
	}
	pack->starts[pack->count] = pack->size;
	pack->boxes[pack->count] = box;
	pack->count++;
	memcpy(&copy, box, sizeof(copy));
	copy.memo = NULL;
	copy.counter_reads = NULL;
	copy.cuts = NULL;
	copy.cut_serial = 0;
	copy.sized = 0;
	copy.hollow = 0;
	copy.trace = 0;
	copy.task_weight = 0;
	copy.task_height = 0;

	/* Where the lines are kept is the box's own memory, which a layout may take again from elsewhere. */
	copy.lines = NULL;
	memset(&copy.line_store, 0, sizeof(copy.line_store));
	flex_memo_unrecord(&copy);
	if (box == top) {
		/* What the container writes of an item. */
		copy.x = 0;
		copy.y = 0;
		copy.flex_hypothetical = 0;
		copy.flex_contribution = 0;
		copy.item_row = 0;
		copy.item_column = 0;
		copy.height_indefinite = 0;
		copy.table_wrapper_height = 0;
	}

	/*
	 * What a layout records for another tree to compare (a tree takes the block as it is only when the same is given
	 * again, and lays it out as it would otherwise) is left out: a layout left out under other conditions need not have
	 * it, and one made for sizes over answers to size queries below records nothing.
	 */
	copy.reuse_width = 0;
	copy.reuse_room = 0;
	copy.reuse_height = 0;
	copy.reuse_inputs = 0U;
	copy.reuse_float_entry = 0;
	copy.reuse_recorded = 0;
	copy.reuse_plain = 0;
	copy.reuse_sealed = 0;
	copy.reuse_escape = 0;
	copy.reuse_oof = 0;

	/*
	 * Whether a box's content was kept from the previous tree, and the tree that laid it out last, are how the layout
	 * came by it, not what it made (the content itself is compared).
	 */
	copy.reuse_skipped = 0;
	copy.replayed = 0;
	copy.born = 0;
	copy.within = 0;

	/* What the box was measured to cover is no part of the layout. */
	memset(copy.cover, 0, sizeof(copy.cover));
	copy.cover_width = 0;
	copy.cover_height = 0;
	copy.cover_known = 0;

	/* The area a grid gives a box out of the flow is no part of this layout when the grid is not in the item: it is given after it. */
	if (box->out_of_flow) {
		containing = layout_containing_box(box);
		for (child = box->parent; child != NULL && child != containing && child != top; child = child->parent)
			;
		if (child == NULL || child != containing) {
			copy.cb_set = 0;
			copy.cb_left_auto = 0;
			copy.cb_right_auto = 0;
			copy.cb_top_auto = 0;
			copy.cb_bottom_auto = 0;
			copy.cb_left = 0;
			copy.cb_right = 0;
			copy.cb_top = 0;
			copy.cb_bottom = 0;
		}
	}

	/* What its tries beside floats found is not of the layout it ended with; and the floats kept for another tree are those of the boxes below. */
	copy.tall = NULL;
	copy.kept_floats = NULL;

	/*
	 * A run of text, an inline box and a forced break are placed by the fragments and the ends of the lines; the origin
	 * their own box keeps is moved along with what holds it (a button's centring adds to an inline box's and a break's
	 * at each layout) and is read by nothing.
	 */
	if (box->kind == LAYOUT_TEXT || box->kind == LAYOUT_INLINE || box->kind == LAYOUT_LINE_BREAK) {
		copy.x = 0;
		copy.y = 0;
	}

	/* What a box keeps of its intrinsic widths is a cache under its own keys, so it may differ without the layout differing. */
	memset(copy.max_content, 0, sizeof(copy.max_content));
	memset(copy.min_content, 0, sizeof(copy.min_content));
	copy.min_content_asked = 0;

	/*
	 * A grid's used tracks are kept in memory each final layout takes anew, so their values are compared, not where
	 * they are.  The tracks and baselines a parent gives a subgrid are taken anew too; what they make is compared below.
	 */
	copy.grid_used_columns = NULL;
	copy.grid_used_rows = NULL;
	copy.subgrid_columns = NULL;
	copy.subgrid_rows = NULL;
	copy.subgrid_sized = NULL;

	/*
	 * Multicolumn continuation boxes and their cloned styles are re-allocated from the arena on each layout:
	 * normalize links to continuation boxes to a sentinel while preserving null vs non-null, and compare the
	 * continuation's style struct and owned track arrays by value below.
	 */
	if (copy.first_child != NULL && copy.first_child->continuation)
		copy.first_child = (struct layout_box *)(uintptr_t)1;
	if (copy.last_child != NULL && copy.last_child->continuation)
		copy.last_child = (struct layout_box *)(uintptr_t)1;
	if (copy.next != NULL && copy.next->continuation)
		copy.next = (struct layout_box *)(uintptr_t)1;
	if (box->continuation) {
		copy.style = NULL;
		copy.own_style = NULL;
		copy.own_columns = NULL;
		copy.own_rows = NULL;
	}
	flex_pack_add(pack, &copy, sizeof(copy));
	if (box->continuation && box->style != NULL) {
		style_copy = *box->style;
		if (box->own_columns != NULL) {
			style_copy.columns = NULL;
			style_copy.rows = NULL;
		}
		flex_pack_add(pack, &style_copy, sizeof(style_copy));
		if (box->own_columns != NULL && box->style->column_count > 0)
			flex_pack_add(pack, box->own_columns, (size_t)box->style->column_count * sizeof(*box->own_columns));
		if (box->own_rows != NULL && box->style->row_count > 0)
			flex_pack_add(pack, box->own_rows, (size_t)box->style->row_count * sizeof(*box->own_rows));
	}
	if (box->grid_used_columns != NULL && box->grid_used_column_count > 0)
		flex_pack_add(pack, box->grid_used_columns, (size_t)box->grid_used_column_count * sizeof(*box->grid_used_columns));
	if (box->grid_used_rows != NULL && box->grid_used_row_count > 0)
		flex_pack_add(pack, box->grid_used_rows, (size_t)box->grid_used_row_count * sizeof(*box->grid_used_rows));
	if (box->lines != NULL) {
		for (index = 0; index < box->line_count; index++) {
			line = box->lines[index];
			line.fragments = NULL;
			line.decorations = NULL;
			flex_pack_add(pack, &line, sizeof(line));
			if (box->lines[index].fragment_count != 0)
				flex_pack_add(pack, box->lines[index].fragments, box->lines[index].fragment_count * sizeof(struct layout_fragment));
			if (box->lines[index].decoration_count != 0)
				flex_pack_add(pack, box->lines[index].decorations, box->lines[index].decoration_count * sizeof(struct layout_decoration));
		}
	}
	for (child = box->first_child; child != NULL; child = child->next)
		flex_pack_box(pack, child, top, depth + 1);
}

/* Frees a pack. */
static void
flex_pack_free(
	struct flex_pack *pack)
{
	free(pack->data);
	free(pack->starts);
	free(pack->boxes);
	memset(pack, 0, sizeof(*pack));
}

/* Whether the layouts of items are made all the same and compared with what they were left out for (BROWSER_LAYOUT_MEMO_VERIFY is 1), read once for the process. */
static struct wb_once flex_verifying_once = WB_ONCE_INIT;
static int flex_verifying;

/* Reads whether the environment asks for the comparison, once. */
static void
flex_memo_verifying_read(
	void *argument)
{
	const char *value;

	UNUSED_PARAMETER(argument);
	value = getenv("BROWSER_LAYOUT_MEMO_VERIFY");
	flex_verifying = value != NULL && strcmp(value, "1") == 0;
}

/* Whether answers to size queries from earlier trees are disabled (BROWSER_LAYOUT_MEMO_CROSS is 0), read once for the process. */
static struct wb_once flex_cross_once = WB_ONCE_INIT;
static int flex_cross_disabled;

/* Reads whether the environment disables cross-tree sizing answers, once. */
static void
flex_memo_cross_read(
	void *argument)
{
	const char *value;

	UNUSED_PARAMETER(argument);
	value = getenv("BROWSER_LAYOUT_MEMO_CROSS");
	flex_cross_disabled = value != NULL && strcmp(value, "0") == 0;
}

/* Tells whether answers to size queries from earlier trees are disabled. */
static int
flex_memo_cross_off(void)
{
	wb_once_run(&flex_cross_once, flex_memo_cross_read, NULL);
	return flex_cross_disabled;
}

/* Stops if a box at or below one of a finished layout answers size queries only (its content is not of the layout). */
static void
flex_memo_check_box(
	const struct layout_box *box,
	int depth)
{
	const struct layout_box *child;

	/* Stops at the depth the layout stops at. */
	if (depth > LAYOUT_DEPTH_MAX)
		return;
	if (box->sized || box->hollow) {
		fprintf(stderr, "layout memo: a box of a finished layout was left answering size queries only (sized %d, hollow %d, kind %d, %d by %d)\n",
		    box->sized, box->hollow, box->kind, box->width, box->height);
		abort();
	}
	for (child = box->first_child; child != NULL; child = child->next)
		flex_memo_check_box(child, depth + 1);
}

/*
 * Tells whether the layouts of items are made all the same and compared with
 * what they were left out for (BROWSER_LAYOUT_MEMO_VERIFY is 1).
 */
int
layout_memo_verifying(void)
{
	wb_once_run(&flex_verifying_once, flex_memo_verifying_read, NULL);
	return flex_verifying;
}

/*
 * When verifying (BROWSER_LAYOUT_MEMO_VERIFY is 1), stops if a box of a finished layout was left with what a
 * size query was answered with: what it shows would be another layout's.
 */
void
layout_flex_memo_check(
	const struct layout_box *box)
{
	int verifying;

	verifying = layout_memo_verifying();
	if (verifying && box != NULL)
		flex_memo_check_box(box, 0);
}

/* Reports where an item differs from the copy made when its layout was left out, and stops. */
static void
flex_pack_differ(
	const struct flex_pack *before,
	const struct flex_pack *after,
	int kind)
{
	static const char *const names[] = { "same call", "measured height", "stretch to the height it has" };
	size_t index;
	size_t at;
	size_t limit;

	limit = before->size < after->size ? before->size : after->size;
	for (at = 0; at < limit && before->data[at] == after->data[at]; at++)
		;
	for (index = before->count; index > 0; index--) {
		if (before->starts[index - 1] <= at)
			break;
	}
	fprintf(stderr, "layout memo: a layout left out (%s) differs at byte %zu of %zu (box %zu of %zu, kind %d, at %zu in it; sizes %zu and %zu)\n",
	    names[kind], at, limit, index == 0 ? (size_t)0 : index - 1U, before->count,
	    index == 0 ? -1 : before->boxes[index - 1]->kind, index == 0 ? (size_t)0 : at - before->starts[index - 1], before->size,
	    after->size);
	abort();
}

/*
 * Takes what a layout made of an item's own box, and its baselines (a walk of all in it, for its last one),
 * which an answer to a size query and a later tree putting the item back have instead of the content.
 */
static void
flex_memo_out_take(
	const struct layout_tree *tree,
	const struct layout_box *child,
	struct layout_memo_out *out)
{
	out->width = child->width;
	out->height = child->height;
	memcpy(out->margin, child->margin, sizeof(out->margin));
	memcpy(out->border, child->border, sizeof(out->border));
	memcpy(out->padding, child->padding, sizeof(out->padding));
	out->collapsed_top = child->collapsed_top;
	out->collapsed_bottom = child->collapsed_bottom;
	out->baselines = layout_inner_baselines(child, &out->first_baseline, &out->last_baseline);
	out->grid_content = child->grid_content;
	out->control_baseline = child->control_baseline;
	out->has_baseline = child->has_baseline;
	out->table_caption_top = child->table_caption_top;
	out->table_caption_bottom = child->table_caption_bottom;
	/* The narrowest width of the content only where this layout measured it: one that does not leaves the box's. */
	out->min_content = child->min_content[0];
	out->min_content.known = child->min_content_asked && child->min_content[0].known;
	out->recorded = tree->cached && child->reuse_recorded;
}

/* Puts back what a layout made of an item's own box. */
static void
flex_memo_out_apply(
	struct layout_box *child,
	const struct layout_memo_out *out)
{
	child->width = out->width;
	child->height = out->height;
	memcpy(child->margin, out->margin, sizeof(out->margin));
	memcpy(child->border, out->border, sizeof(out->border));
	memcpy(child->padding, out->padding, sizeof(out->padding));
	child->collapsed_top = out->collapsed_top;
	child->collapsed_bottom = out->collapsed_bottom;
	child->grid_content = out->grid_content;
	child->control_baseline = out->control_baseline;
	child->has_baseline = out->has_baseline;
	child->table_caption_top = out->table_caption_top;
	child->table_caption_bottom = out->table_caption_bottom;

	/* The narrowest width the entry's layout measured; an entry that has none leaves what the box keeps. */
	if (!out->min_content.known)
		return;
	child->min_content[0] = out->min_content;
}

/* Makes the margins across of an item that are auto come out as zero, and tells whether it changed one. */
static int
flex_item_tidy(
	struct layout_box *child)
{
	int changed;

	changed = 0;
	if (child->style->margin[CSS_LEFT].unit == CSS_UNIT_AUTO && child->margin[CSS_LEFT] != 0) {
		child->margin[CSS_LEFT] = 0;
		changed = 1;
	}
	if (child->style->margin[CSS_RIGHT].unit == CSS_UNIT_AUTO && child->margin[CSS_RIGHT] != 0) {
		child->margin[CSS_RIGHT] = 0;
		changed = 1;
	}
	return changed;
}

/*
 * Lays an item of a flex container out (as a block, or shrunk to fit its content) in a room, as the container
 * does at each of its measurements and its layout of the item, unless the item is as that layout leaves it.
 * tidy has the margins across that are auto come out as zero, as the layout at the flexed size has them;
 * final is set for the layout at the flexed height, which may stand in for the measurement of the same height.
 * With the item in the tree's record (flex_memo_usable) the layout is left out when the key of what it is given
 * is that of the last layout and the item is as it left it, or when it is the layout at the height of a
 * measurement the layout of which was the same.  While only the sizes are read (the tree measures, or a flex
 * container measures a content height), any layout kept under the same key answers with what it made of the
 * item's own box, leaving the content of another layout (box->sized).  When verifying
 * (BROWSER_LAYOUT_MEMO_VERIFY is 1) the layout is made all the same and compared.
 */
static int
flex_item_layout(
	struct layout_tree *tree,
	struct layout_box *child,
	int shrink,
	layout_unit room,
	int tidy,
	const struct flex_final *final)
{
	struct flex_pack before;
	struct flex_pack after;
	struct layout_memo *record;
	struct layout_memo_entry *entry;
	struct layout_memo_entry expected;
	uint64_t context;
	uint64_t key;
	uint64_t style;
	uint64_t hollows;
	int sizing;
	int hollow;
	int answered;
	int measured;
	int same;
	int was_current;
	int lead;
	int kept;
	int unseen;
	int error;

	/* The call is the lead one of a row item only for the item itself, not for the items below it. */
	lead = tree->replay_lead;
	tree->replay_lead = 0;

	/* Whether only the sizes of what is laid out are read, and the answers given so far (for what the layout below adds). */
	sizing = tree->sizing != 0 || tree->measuring != 0;
	hollows = tree->hollows;

	/* An item the record cannot hold is laid out as it is. */
	was_current = 0;
	same = 0;
	answered = 0;
	measured = 0;
	key = 0;
	context = 0;
	memset(&before, 0, sizeof(before));
	memset(&expected, 0, sizeof(expected));
	if (flex_memo_usable(tree, child)) {
		/* What the layout is given. */
		context = flex_memo_context(tree, child, shrink, room, 0);
		style = flex_memo_style(child->style, 0);
		key = flex_hash(context, &child->height_indefinite, sizeof(child->height_indefinite));
		key = flex_hash(key, &style, sizeof(style));
		key = flex_hash(key, &tidy, sizeof(tidy));

		/* The record holds while nothing has touched what it is of (the item is hashed only when the rest could hold). */
		record = child->memo;
		was_current = record != NULL && record->current;

		/*
		 * An item of an earlier tree that comes out of the same layout as its record has (in the layout it ended with,
		 * or in the lead one before it) is put back as that layout left it, when what it is given and the item are what
		 * they were.  What is below it is the earlier tree's, moved to where the item is by the final pass.
		 */
		if (!tree->vertical_seen && was_current && !tree->replay_off && !layout_memo_verifying() && layout_reuse_replayable(tree, child)) {
			entry = NULL;
			if (record->last != NULL && record->last->key == key)
				entry = record->last;
			else if (lead && record->lead != NULL && record->lead->key == key)
				entry = record->lead;
			if (entry != NULL && entry->out.recorded && entry->font_prepared != 0U && entry->font_prepared == tree->font_prepared) {
				flex_memo_out_apply(child, &entry->out);
				if (flex_memo_state(child) == entry->state && !(tidy && flex_item_tidy(child) != 0)) {
					record->applied = entry;
					record->stale = entry != record->last;
					child->reuse_skipped = 1;
					child->replayed = 1;
					child->sized = 0;
					child->hollow = 0;
					if (!record->stale) {
						record->epoch = tree->memo_epoch;
						entry->epoch = tree->memo_epoch;
					}
					tree->memo_live++;
					layout_trace_operation(tree, child, LAYOUT_TRACE_KEPT, room, FLEX_KEPT_REPLAY);
					return 0;
				}
			}
		}

		/*
		 * The layout the content is of: its box is put back as it left it (an answer to a size query may have
		 * changed it), and it stands when the box is then as it was.  A hollow one stands only for sizes, and
		 * not while the boxes are fragmented into columns, which reads where the content stands.
		 */
		if (was_current && record->epoch == tree->memo_epoch && (!record->last->hollow || (sizing && tree->in_columns == 0))) {
			entry = record->last;
			if (entry->key == key || (final != NULL && entry->measured && entry->context == context)) {
				flex_memo_out_apply(child, &entry->out);
				if (flex_memo_state(child) == entry->state) {
					if (entry->key == key) {
						same = 1;
					} else if (flex_memo_measured(entry, child, context, final)) {
						same = 1;
						measured = 1;
					}
				}
			}
		}
		if (same) {
			/* A layout left out leaves the margins across as the record had them, which the layout it stands in for makes zero when they are auto. */
			if (tidy && flex_item_tidy(child) != 0)
				record->current = 0;
			record->applied = entry;
			child->sized = 0;
			child->hollow = entry->hollow;
			if (entry->hollow)
				tree->hollows++;
			if (!layout_memo_verifying()) {
				if (measured) {
					tree->memo_measured++;
					kept = FLEX_KEPT_MEASURED;
				} else {
					tree->memo_same++;
					kept = FLEX_KEPT_SAME;
				}
				layout_trace_operation(tree, child, LAYOUT_TRACE_KEPT, room, kept);
				return 0;
			}
			flex_pack_box(&before, child, child, 0);
		}

		/* While only sizes are read, a layout kept under the same key answers for the box, whatever content it has now. */
		entry = !same && sizing ? flex_memo_answer(tree, child, record, key) : NULL;
		if (entry != NULL) {
			flex_memo_use(record, entry);
			if (!layout_memo_verifying()) {
				flex_memo_out_apply(child, &entry->out);
				record->applied = entry;
				child->sized = 1;
				tree->hollows++;
				tree->memo_same++;
				layout_trace_operation(tree, child, LAYOUT_TRACE_KEPT, room, FLEX_KEPT_SIZED);
				return 0;
			}
			expected = *entry;
			answered = 1;
		}
	}

	/* The layout (counted unless it is one made to check what would be left out). */
	child->min_content_asked = 0;
	if (!same && !answered)
		tree->memo_laid++;
	error = shrink ? layout_shrink_to_fit(tree, child, room) : layout_block(tree, child, room);
	if (error == 0 && tidy)
		flex_item_tidy(child);

	/*
	 * What was left out, laid out all the same, is what it was.  Not compared: the layout at the measured height of
	 * a column's item of padding in percentages while a width is measured, which counts that padding of the
	 * measurement's room into its height and reads it as nothing when laid out, so that the two differ in a height
	 * no picture shows (a measurement reads only widths of it).  Its widths, margins and baselines are compared.
	 */
	if (same) {
		memset(&after, 0, sizeof(after));
		flex_pack_box(&after, child, child, 0);
		unseen = measured && tree->measuring != 0 && child->style->box_sizing == CSS_BOX_SIZING_BORDER &&
		    (css_length_relative(&child->style->padding[CSS_TOP]) || css_length_relative(&child->style->padding[CSS_BOTTOM]));
		if (unseen)
			flex_pack_unseen(&before, &after);
		if (error == 0 && !before.failed && !after.failed &&
		    (before.size != after.size || memcmp(before.data, after.data, before.size) != 0))
			flex_pack_differ(&before, &after, measured);
		flex_pack_free(&before);
		flex_pack_free(&after);
		if (measured)
			tree->memo_measured++;
		else
			tree->memo_same++;
	}
	/*
	 * A layout for sizes that used answers below has the sizes right and the content not as a full layout places
	 * it: the box is not for a later tree to keep, and no later full layout may be left out for it.
	 */
	hollow = sizing && tree->hollows != hollows;
	child->hollow = hollow;
	if (hollow)
		child->reuse_recorded = 0;
	if (!flex_memo_usable(tree, child))
		return error;
	if (error != 0) {
		if (child->memo != NULL)
			child->memo->current = 0;
		return error;
	}

	/* What it was given, and what it came out as. */
	record = child->memo;
	if (record == NULL) {
		record = wb_arena_zalloc(&tree->arena, sizeof(*record));
		if (record == NULL)
			return 0;
		child->memo = record;
	}
	entry = flex_memo_entry_for(tree, record, key);
	if (entry == NULL) {
		record->current = 0;
		return 0;
	}

	/* A record of an earlier tree is this tree's from now on (its epochs are the tree's serial times 4 and more). */
	if (record->epoch / 4 != tree->serial)
		tree->memo_live++;
	record->epoch = tree->memo_epoch;
	entry->epoch = tree->memo_epoch;
	entry->font_prepared = tree->font_prepared;
	entry->context = context;
	entry->state = flex_memo_state(child);
	entry->neutral = 0;
	entry->hollow = hollow;
	flex_memo_out_take(tree, child, &entry->out);

	/*
	 * The width of its content is measured where this layout measures one, once the caller has given the item its
	 * own style back (flex_memo_keep_inner), as the walk of the container reads it: an answer from the entry
	 * cannot walk the content later.
	 */
	entry->inner_known = 0U;
	entry->inner_pending = layout_measures_widths(tree);

	/* Left to its content in height, the layout may stand in for the one at that height. */
	entry->measured = !tree->vertical_seen && child->style->height.unit == CSS_UNIT_AUTO && child->style->min_height.unit == CSS_UNIT_AUTO &&
	    child->style->max_height.unit == CSS_UNIT_NONE && child->style->margin[CSS_TOP].unit != CSS_UNIT_AUTO &&
	    child->style->margin[CSS_BOTTOM].unit != CSS_UNIT_AUTO && child->height_indefinite == 0;
	entry->core = entry->measured ? flex_memo_style(child->style, 1) : 0;

	/* The content is this layout's, and the lead one of a row is kept as the one before the last. */
	record->last = entry;
	record->applied = entry;
	record->stale = 0;
	if (!was_current)
		record->lead = NULL;
	if (lead)
		record->lead = entry;
	record->current = 1;

	/*
	 * An answer checked is as the layout just made; the box is left as the answer would leave it, with the widths the
	 * answer's entry had, which the walk of the box compares with its content.
	 */
	if (answered) {
		flex_memo_answer_check(&expected, entry,
		    child->style->display == CSS_DISPLAY_TABLE || child->style->display == CSS_DISPLAY_INLINE_TABLE);
		memcpy(entry->inner_width, expected.inner_width, sizeof(entry->inner_width));
		entry->inner_known = expected.inner_known;
		entry->inner_pending = 0;
		child->sized = 1;
		tree->hollows++;
		tree->memo_same++;
	}
	return 0;
}

/* Lays an item of a grid out as a block in the width of its area, through the record of its layouts. */
int
layout_grid_item(
	struct layout_tree *tree,
	struct layout_box *child,
	layout_unit width)
{
	int error;

	/* A subgrid is laid out by the tracks it is given, which the record does not say. */
	if (child->subgrid_column_span > 0 || child->subgrid_row_span > 0)
		return layout_block(tree, child, width);

	error = flex_item_layout(tree, child, 0, width, 0, NULL);

	/* The width is kept while the item still has the sizes the grid wrote in its style, which no grid reads it for. */
	if (error == 0)
		flex_memo_keep_inner(tree, child);
	return error;
}

/*
 * Lays out a block, a table cell, a float or an inline block in a containing
 * block of a width as layout_block does, through a record of its layouts when
 * it has coordinates of its own and lies deep in boxes that have theirs.  Such a
 * box is measured without a limit and in no room before it is laid out, each
 * time it is laid out, so a nest of them would otherwise lay its innermost one
 * out a number of times that is a power of its depth.  An item of a flex
 * container or a grid has its container's record already, and is laid out
 * without this one.
 */
int
layout_block_kept(
	struct layout_tree *tree,
	struct layout_box *box,
	layout_unit containing_width)
{
	int display;
	int wanted;
	int vertical;
	int outer;
	int error;

	/* Only a box whose lines run across the system it is laid out in, deep among such boxes. */
	wanted = layout_logical_wanted(tree, box);
	vertical = box->style->writing_mode != CSS_WRITING_HORIZONTAL_TB;
	outer = tree->logical_mode != CSS_WRITING_HORIZONTAL_TB;
	if (!wanted || vertical == outer || tree->across_depth < FLEX_ACROSS_DEPTH || box->parent == NULL) {
		error = layout_block(tree, box, containing_width);
		return error;
	}

	/* An item is recorded by its container. */
	display = box->parent->style->display;
	if (display == CSS_DISPLAY_FLEX || display == CSS_DISPLAY_INLINE_FLEX ||
	    display == CSS_DISPLAY_GRID || display == CSS_DISPLAY_INLINE_GRID) {
		error = layout_block(tree, box, containing_width);
		return error;
	}

	/* The baseline an inline block stood on its line with is the line's, written after its layout: it is no part of what the layout makes. */
	if (box->atomic) {
		box->has_baseline = 0;
		box->control_baseline = 0;
	}

	/* The layout, or what a layout given the same made. */
	error = layout_grid_item(tree, box, containing_width);
	return error;
}

/*
 * Finds the layout kept in an item's record that answers a size query under a key: one of this pass, or of an
 * earlier tree when the box is replayable and was prepared under the same fonts, with the width of its content
 * when the tree measures that.  Not while the boxes are fragmented into columns, which reads where the content
 * stands.  NULL for none.
 */
static struct layout_memo_entry *
flex_memo_answer(
	const struct layout_tree *tree,
	const struct layout_box *child,
	const struct layout_memo *record,
	uint64_t key)
{
	struct layout_memo_entry *entry;
	int narrow;
	int cross;

	/* A layout of this pass, or of an earlier tree, under the key. */
	if (record == NULL || tree->in_columns != 0)
		return NULL;
	entry = flex_memo_find(record, key);
	if (entry == NULL)
		return NULL;
	if (entry->epoch != tree->memo_epoch) {
		/*
		 * A sizing answer depends only on the inputs hashed in key, the item's unchanged subtree, and the font
		 * selection serial, so an entry from either pass of an earlier tree answers either pass of this tree.
		 */
		cross = !tree->vertical_seen && entry->epoch != 0U && entry->epoch / 4U != tree->serial && !tree->replay_off &&
		    !flex_memo_cross_off() && entry->font_prepared != 0U && entry->font_prepared == tree->font_prepared &&
		    layout_reuse_replayable(tree, child);
		if (!cross)
			return NULL;
	}

	/* The content's width cannot be walked later, so a measurement of it needs it kept. */
	if (layout_measures_widths(tree)) {
		narrow = tree->narrowest_level != 0 && tree->measuring == tree->narrowest_level;
		if ((entry->inner_known & (1U << narrow)) == 0U)
			return NULL;
	}
	return entry;
}

/* Stops if the layout made to check an answer to a size query made another box than the answer gives. */
static void
flex_memo_answer_check(
	const struct layout_memo_entry *expected,
	const struct layout_memo_entry *made,
	int table)
{
	const struct layout_memo_out *a;
	const struct layout_memo_out *b;

	/*
	 * What a caller reads of the box (whether it was recorded for a later tree is not).  The narrowest width of the
	 * content, where the answer has one, would be put over the box's; an answer without one leaves the box's.  The
	 * width the box had in that measurement is read of a table alone.
	 */
	a = &expected->out;
	b = &made->out;
	if (a->width == b->width && a->height == b->height && memcmp(a->margin, b->margin, sizeof(a->margin)) == 0 &&
	    memcmp(a->border, b->border, sizeof(a->border)) == 0 && memcmp(a->padding, b->padding, sizeof(a->padding)) == 0 &&
	    a->collapsed_top.pos == b->collapsed_top.pos && a->collapsed_top.neg == b->collapsed_top.neg &&
	    a->collapsed_bottom.pos == b->collapsed_bottom.pos && a->collapsed_bottom.neg == b->collapsed_bottom.neg && a->baselines == b->baselines &&
	    a->first_baseline == b->first_baseline && a->last_baseline == b->last_baseline && a->grid_content == b->grid_content &&
	    a->control_baseline == b->control_baseline && a->has_baseline == b->has_baseline &&
	    a->table_caption_top == b->table_caption_top && a->table_caption_bottom == b->table_caption_bottom &&
	    (!a->min_content.known || (b->min_content.known && a->min_content.width == b->min_content.width &&
	    (!table || a->min_content.box == b->min_content.box))))
		return;
	fprintf(stderr, "layout memo: an answer to a size query differs (%d by %d, base %d %d %u, narrowest %d %d %d; made %d by %d, base %d %d %u, narrowest %d %d %d)\n",
	    a->width, a->height, a->first_baseline, a->last_baseline, a->baselines, a->min_content.known, a->min_content.width, a->min_content.box,
	    b->width, b->height, b->first_baseline, b->last_baseline, b->baselines, b->min_content.known, b->min_content.width, b->min_content.box);
	abort();
}

/*
 * Measures the width of an item's content that the layout just made of it
 * holds, where that layout was the one that measures it (inner_pending).  A
 * container calls this once it has given the item its own style back: the
 * widths of what an aspect-ratio or a percentage takes from the item's height
 * are read as the walk of the container reads them.
 */
static void
flex_memo_keep_inner(
	const struct layout_tree *tree,
	struct layout_box *child)
{
	struct layout_memo_entry *entry;
	int narrow;

	/* The entry of the layout just made, if it waits for its width. */
	if (child->memo == NULL || !child->memo->current || child->memo->last == NULL)
		return;
	entry = child->memo->last;
	if (!entry->inner_pending)
		return;

	/* The width as narrow as the content goes, or without a limit, whichever this measurement reads. */
	narrow = tree->narrowest_level != 0 && tree->measuring == tree->narrowest_level;
	entry->inner_width[narrow] = layout_measured_width(child, narrow);
	entry->inner_known = 1U << narrow;
	entry->inner_pending = 0;
}

/*
 * Masks in two packs the height of the top box and how far down each box
 * below it stands: the layout at a measured height may differ in these where
 * no picture shows it (the height, and the places a column shares out in it).
 */
static void
flex_pack_unseen(
	struct flex_pack *before,
	struct flex_pack *after)
{
	struct flex_pack *packs[2];
	size_t index;
	size_t at;
	int side;

	/* The same boxes in both, or the comparison fails as it is. */
	if (before->failed || after->failed || before->count != after->count)
		return;
	packs[0] = before;
	packs[1] = after;
	for (side = 0; side < 2; side++) {
		for (index = 0; index < packs[side]->count; index++) {
			/* The top box's height (it is the first one packed), and the y of the others. */
			at = index == 0 ? offsetof(struct layout_box, height) : offsetof(struct layout_box, y);
			memset(packs[side]->data + packs[side]->starts[index] + at, 0, sizeof(layout_unit));
		}
	}
}

/* Finds the entry of a key in an item's record (NULL for none). */
static struct layout_memo_entry *
flex_memo_find(
	const struct layout_memo *record,
	uint64_t key)
{
	int index;

	for (index = 0; index < record->count; index++) {
		if (record->entries[index]->key == key)
			return record->entries[index];
	}
	return NULL;
}

/* Moves an entry of a record to the front of its entries, as the one used last. */
static void
flex_memo_use(
	struct layout_memo *record,
	struct layout_memo_entry *entry)
{
	int index;

	for (index = 0; index < record->count && record->entries[index] != entry; index++)
		;
	for (; index > 0; index--)
		record->entries[index] = record->entries[index - 1];
	record->entries[0] = entry;
}

/*
 * Gives the entry a layout under a key is kept in, and moves it to the front: the one of that key, a new one,
 * or the one used longest ago of a full record.  NULL without memory and with none to take.
 */
static struct layout_memo_entry *
flex_memo_entry_for(
	struct layout_tree *tree,
	struct layout_memo *record,
	uint64_t key)
{
	struct layout_memo_entry *entry;

	entry = flex_memo_find(record, key);
	if (entry == NULL && record->count < LAYOUT_MEMO_ENTRIES) {
		entry = wb_arena_zalloc(&tree->arena, sizeof(*entry));
		if (entry != NULL) {
			record->entries[record->count] = entry;
			record->count++;
		}
	}
	if (entry == NULL) {
		if (record->count == 0)
			return NULL;

		/* The one used longest ago is taken over; a lead layout it was is forgotten. */
		entry = record->entries[record->count - 1];
		if (record->lead == entry)
			record->lead = NULL;
	}
	entry->key = key;
	flex_memo_use(record, entry);
	return entry;
}

/* One flex line while the container's lines are being sized. */
struct flex_line {
	size_t start;
	size_t end;
	layout_unit cross;
};

/*
 * Lays out the content of a flex container: its in-flow children as flex
 * items, in lines along its main axis; sets their positions (their border
 * boxes relative to the container's content box) and the container's
 * content height.
 */
int
layout_flex(
	struct layout_tree *tree,
	struct layout_box *box)
{
	struct layout_profile *profile;
	int error;

	/* The layout, measured when the profile is on. */
	profile = layout_profile_begin(tree, box, LAYOUT_PROFILE_FLEX);
	error = flex_layout(tree, box, profile);
	layout_profile_end(profile, error);
	return error;
}

/* Lays out the content of a flex container (layout_flex), adding the time of its phases to the profile's record. */
static int
flex_layout(
	struct layout_tree *tree,
	struct layout_box *box,
	struct layout_profile *profile)
{
	struct flex_item *items;
	struct flex_measure measure;
	struct layout_loop loop;
	struct layout_box *child;
	layout_unit available;
	layout_unit gap_main;
	layout_unit gap_cross;
	layout_unit used;
	layout_unit outer;
	layout_unit cross;
	layout_unit line_cross;
	layout_unit stretch_cross;
	layout_unit max_before[2];
	layout_unit max_after[2];
	layout_unit before;
	int group;
	int room;
	layout_unit cross_cursor;
	layout_unit sizing;
	layout_unit percentage_basis;
	size_t count;
	size_t start;
	size_t end;
	size_t index;
	size_t place;
	int64_t began;
	struct flex_line *lines;
	size_t line_count;
	layout_unit cross_size;
	layout_unit row_basis;
	layout_unit free_space;
	layout_unit line_gap_extra;
	layout_unit content_cross;
	int first_line;
	int mirror;
	int value;
	int flex;
	int row;
	int wrap;
	int idle;
	int sized;
	int error;

	/* The children out of the flow have their static place at the content box's corner. */
	for (child = box->first_child; child != NULL; child = child->next) {
		if (!child->out_of_flow)
			continue;
		child->static_x = 0;
		child->static_y = 0;
	}

	/* The items, in their order. */
	error = flex_collect(box, &items, &count);
	if (error != 0)
		return error;
	for (index = 0; profile != NULL && index < count; index++)
		layout_profile_item(profile, items[index].box);

	/* The axes: the main size available (a column's only with a height of its own), and the gaps. */
	row = 0;
	if (box->style->flex_direction == CSS_FLEX_ROW || box->style->flex_direction == CSS_FLEX_ROW_REVERSE)
		row = 1;
	if (box->style->writing_mode == CSS_WRITING_VERTICAL_LR)
		row = !row;
	wrap = 0;
	if (box->style->flex_wrap != CSS_FLEX_NOWRAP)
		wrap = 1;
	available = box->width;
	/* A percentage row gap is of the definite height; an indefinite one counts as zero. */
	row_basis = 0;
	if (box->style->height.unit == CSS_UNIT_PX) {
		row_basis = layout_from_px(box->style->height.value);
		if (box->style->box_sizing == CSS_BOX_SIZING_BORDER)
			row_basis -= box->border[CSS_TOP] + box->padding[CSS_TOP] + box->padding[CSS_BOTTOM] + box->border[CSS_BOTTOM];

		/* The height held within its minimum and maximum, which the containing height of the box's own content already is. */
		if (tree->containing_height_definite)
			row_basis = tree->containing_height;
		if (row_basis < 0)
			row_basis = 0;
	}
	gap_main = flex_length(&box->style->column_gap, box->width);
	gap_cross = flex_length(&box->style->row_gap, row_basis);
	if (!row) {
		available = -1;
		if (box->style->height.unit == CSS_UNIT_PX) {
			available = row_basis;
		} else if (wrap && box->style->max_height.unit == CSS_UNIT_PX) {
			/* A wrapping column breaks its lines at its maximum height. */
			sizing = 0;
			if (box->style->box_sizing == CSS_BOX_SIZING_BORDER)
				sizing = box->border[CSS_TOP] + box->padding[CSS_TOP] + box->padding[CSS_BOTTOM] + box->border[CSS_BOTTOM];
			available = layout_from_px(box->style->max_height.value) - sizing;
			if (available < 0)
				available = 0;
		}

		/* A column's main axis is vertical: the gaps swap. */
		gap_main = flex_length(&box->style->row_gap, row_basis);
		gap_cross = flex_length(&box->style->column_gap, box->width);
	}

	/*
	 * Each item's hypothetical main size, on the pool's threads when the items are worth it: the container's first
	 * loop over its items, which hands the anonymous items their line stores (layout_fork).
	 */
	measure.box = box;
	measure.items = items;
	measure.profile = profile;
	measure.row = row;
	measure.available = available;
	loop.container = box;
	loop.count = count;
	loop.box_of = flex_measure_box;
	loop.run = flex_measure_item;
	loop.context = &measure;
	error = layout_fork(tree, &loop);
	if (error != 0) {
		free(items);
		return error;
	}
	/*
	 * An auto-height, unwrapped column held by a minimum or maximum height measures its content by the items'
	 * hypothetical sizes, which hold their automatic minimums (an item of basis zero still counts its content).
	 */
	if (!row && !wrap && count != 0 && box->style->height.unit == CSS_UNIT_AUTO &&
	    (box->style->min_height.unit == CSS_UNIT_PX || box->style->max_height.unit == CSS_UNIT_PX)) {
		error = flex_auto_minimums(tree, box, row, items, count, -1);
		if (error != 0) {
			free(items);
			return error;
		}
	}

	/* An auto-height, unwrapped column uses its minimum height for free-space placement. */
	if (!row && !wrap && box->style->height.unit == CSS_UNIT_AUTO && box->style->min_height.unit == CSS_UNIT_PX) {
		sizing = 0;
		if (box->style->box_sizing == CSS_BOX_SIZING_BORDER)
			sizing = box->border[CSS_TOP] + box->padding[CSS_TOP] + box->padding[CSS_BOTTOM] + box->border[CSS_BOTTOM];
		available = layout_from_px(box->style->min_height.value) - sizing;
		if (available < 0)
			available = 0;
		used = 0;
		for (index = 0; index < count; index++)
			used += items[index].size + items[index].frame + items[index].margin_start + items[index].margin_end;
		if (count > 1)
			used += gap_main * (layout_unit)(count - 1U);
		if (available < used)
			available = used;
	}

	/* An auto-height, unwrapped column taller than its maximum height is flexed in the maximum. */
	if (!row && !wrap && box->style->height.unit == CSS_UNIT_AUTO && box->style->max_height.unit == CSS_UNIT_PX) {
		sizing = 0;
		if (box->style->box_sizing == CSS_BOX_SIZING_BORDER)
			sizing = box->border[CSS_TOP] + box->padding[CSS_TOP] + box->padding[CSS_BOTTOM] + box->border[CSS_BOTTOM];
		used = 0;
		for (index = 0; index < count; index++)
			used += items[index].size + items[index].frame + items[index].margin_start + items[index].margin_end;
		if (count > 1)
			used += gap_main * (layout_unit)(count - 1U);
		if (used > layout_from_px(box->style->max_height.value) - sizing) {
			available = layout_from_px(box->style->max_height.value) - sizing;

			/* The minimum wins over a smaller maximum. */
			if (box->style->min_height.unit == CSS_UNIT_PX && available < layout_from_px(box->style->min_height.value) - sizing)
				available = layout_from_px(box->style->min_height.value) - sizing;
			if (available < 0)
				available = 0;
		}
	}

	/* Line by line: the items that fit, flexed and laid out; their cross sizes decide the lines'. */
	lines = NULL;
	line_count = 0;
	if (count != 0) {
		lines = calloc(count, sizeof(*lines));
		if (lines == NULL) {
			free(items);
			return ENOMEM;
		}
	}
	/* A wrapping column breaks lines by the items' hypothetical sizes, which hold their automatic minimums. */
	if (wrap && !row && available >= 0 && count != 0) {
		error = flex_auto_minimums(tree, box, row, items, count, available);
		if (error != 0) {
			free(lines);
			free(items);
			return error;
		}
	}

	/* So does a wrapping row, by the minimums that can raise an item above its base; the line's flexing does not find them again. */
	for (index = 0; wrap && row && available >= 0 && index < count; index++) {
		idle = flex_minimum_idle(&items[index], row, available);
		if (idle)
			continue;
		error = flex_auto_minimum(tree, box, &items[index], row, available);
		if (error != 0) {
			free(lines);
			free(items);
			return error;
		}
		items[index].auto_minimum = 0;
	}

	start = 0;
	while (start < count) {
		/* The items of the line: all of them without wrapping or a size to wrap in. */
		end = start;
		used = 0;
		while (end < count) {
			outer = items[end].size + items[end].frame + items[end].margin_start + items[end].margin_end;
			if (end > start)
				outer += gap_main;
			if (wrap && available >= 0 && end > start && used + outer > available)
				break;
			used += outer;
			end++;
		}

		/* The automatic minimums that can change the sizes of the line. */
		error = flex_line_minimums(tree, box, row, items + start, end - start, available, gap_main);
		if (error != 0) {
			free(lines);
			free(items);
			return error;
		}

		/* The free space shared, then each item laid out at its size. */
		flex_resolve(items + start, end - start, available, gap_main);
		line_cross = 0;
		max_before[0] = max_before[1] = 0;
		max_after[0] = max_after[1] = 0;
		for (index = start; index < end; index++) {
			began = layout_profile_start(profile);

			/*
			 * As in a grid (grid_relays), an item sure to be laid out again at
			 * its line's height is asked only for its sizes, so that a nest is
			 * not laid out twice at each level.
			 */
			sized = flex_lays_for_sizes(tree, box, items[index].box, row);
			tree->sizing += sized;
			error = flex_lay_item(tree, box, &items[index], row);
			tree->sizing -= sized;
			layout_profile_add(profile, LAYOUT_PROFILE_L, began);
			if (error != 0) {
				free(lines);
				free(items);
				return error;
			}
		}

		/* What the line takes of its items, each as laid out. */
		for (index = start; index < end; index++) {
			/* The line is as thick as its thickest item. */
			cross = flex_cross_outer(items[index].box, row);
			if (cross > line_cross)
				line_cross = cross;

			/* Baseline-aligned items need room either side of their shared baseline (each group its own). */
			group = flex_item_baseline(box, items[index].box, row, &before);
			if (group != 0) {
				if (before > max_before[group - 1])
					max_before[group - 1] = before;
				if (cross - before > max_after[group - 1])
					max_after[group - 1] = cross - before;
			}
		}
		for (group = 0; group < 2; group++) {
			if (max_before[group] + max_after[group] > line_cross)
				line_cross = max_before[group] + max_after[group];
		}

		/* A single line of a row fills a container of a height of its own; a column's line fills its width. */
		if (!wrap && row && box->style->height.unit == CSS_UNIT_PX)
			line_cross = row_basis;

		/* A single line of a row in a container with a minimum or maximum height is held within it. */
		if (!wrap && row && box->style->height.unit != CSS_UNIT_PX) {
			sizing = 0;
			if (box->style->box_sizing == CSS_BOX_SIZING_BORDER)
				sizing = box->border[CSS_TOP] + box->padding[CSS_TOP] + box->padding[CSS_BOTTOM] + box->border[CSS_BOTTOM];
			if (box->style->max_height.unit == CSS_UNIT_PX && line_cross > layout_from_px(box->style->max_height.value) - sizing)
				line_cross = layout_from_px(box->style->max_height.value) - sizing;
			if (box->style->min_height.unit == CSS_UNIT_PX && line_cross < layout_from_px(box->style->min_height.value) - sizing)
				line_cross = layout_from_px(box->style->min_height.value) - sizing;
			if (line_cross < 0)
				line_cross = 0;
		}

		/* A column's single line is as wide as the container. */
		if (!wrap && !row)
			line_cross = box->width;

		lines[line_count].start = start;
		lines[line_count].end = end;
		lines[line_count].cross = line_cross;
		line_count++;
		start = end;
	}

	/* A wrapping container with a definite cross size shares its free space among the lines (align-content). */
	layout_profile_shape(profile, line_count, 0);
	cross_size = -1;
	if (row && box->style->height.unit == CSS_UNIT_PX)
		cross_size = row_basis;
	if (!row)
		cross_size = box->width;

	/* A wrapping row of an auto height shares what its minimum adds to its lines, or its maximum takes from them. */
	if (wrap && row && box->style->height.unit != CSS_UNIT_PX &&
	    (box->style->min_height.unit == CSS_UNIT_PX || box->style->max_height.unit == CSS_UNIT_PX)) {
		sizing = 0;
		if (box->style->box_sizing == CSS_BOX_SIZING_BORDER)
			sizing = box->border[CSS_TOP] + box->padding[CSS_TOP] + box->padding[CSS_BOTTOM] + box->border[CSS_BOTTOM];
		used = 0;
		for (index = 0; index < line_count; index++)
			used += lines[index].cross + (index != 0 ? gap_cross : 0);
		cross_size = used;
		if (box->style->max_height.unit == CSS_UNIT_PX && cross_size > layout_from_px(box->style->max_height.value) - sizing)
			cross_size = layout_from_px(box->style->max_height.value) - sizing;
		if (box->style->min_height.unit == CSS_UNIT_PX && cross_size < layout_from_px(box->style->min_height.value) - sizing)
			cross_size = layout_from_px(box->style->min_height.value) - sizing;
		if (cross_size < 0)
			cross_size = 0;
	}
	cross_cursor = 0;
	line_gap_extra = 0;
	if (wrap && cross_size >= 0 && line_count != 0) {
		used = gap_cross * (layout_unit)(line_count - 1U);
		for (index = 0; index < line_count; index++)
			used += lines[index].cross;
		free_space = cross_size - used;
		value = box->style->align_content;
		flex = (box->style->flex_keywords & 2u) != 0;
		if (box->style->flex_wrap == CSS_FLEX_WRAP_REVERSE && !flex) {
			/* start and end follow the writing mode, which wrap-reverse turns around. */
			if (value == CSS_ALIGN_START)
				value = CSS_ALIGN_END;
			else if (value == CSS_ALIGN_END)
				value = CSS_ALIGN_START;
		}
		if (free_space < 0 && (value == CSS_ALIGN_SPACE_BETWEEN || value == CSS_ALIGN_STRETCH ||
		    value == CSS_ALIGN_NORMAL))
			value = CSS_ALIGN_START;
		if (free_space < 0 && (value == CSS_ALIGN_SPACE_AROUND || value == CSS_ALIGN_SPACE_EVENLY))
			value = box->style->flex_wrap == CSS_FLEX_WRAP_REVERSE ? CSS_ALIGN_END : CSS_ALIGN_START;

		/* A safe align-content that would overflow falls back to the start. */
		if (free_space < 0 && (box->style->flex_keywords & 32u) != 0 && (value == CSS_ALIGN_END || value == CSS_ALIGN_CENTER))
			value = CSS_ALIGN_START;
		switch (value) {
		case CSS_ALIGN_STRETCH:
		case CSS_ALIGN_NORMAL:
			for (index = 0; index < line_count; index++)
				lines[index].cross += flex_divide_nearest(free_space, (layout_unit)line_count);
			break;
		case CSS_ALIGN_END:
			cross_cursor = free_space;
			break;
		case CSS_ALIGN_CENTER:
			cross_cursor = free_space / 2;
			break;
		case CSS_ALIGN_SPACE_BETWEEN:
			if (line_count > 1)
				line_gap_extra = flex_divide_nearest(free_space, (layout_unit)(line_count - 1U));
			break;
		case CSS_ALIGN_SPACE_AROUND:
			cross_cursor = flex_divide_nearest(free_space, (layout_unit)(line_count * 2U));
			line_gap_extra = flex_divide_nearest(free_space, (layout_unit)line_count);
			break;
		case CSS_ALIGN_SPACE_EVENLY:
			cross_cursor = flex_divide_nearest(free_space, (layout_unit)(line_count + 1U));
			line_gap_extra = cross_cursor;
			break;
		default:
			break;
		}
	}

	/* A share of the room a column's width is measured in is no width: its items are laid out in the whole of it. */
	room = !row && tree->measuring != 0 && box->width >= LAYOUT_MEASURE_ROOM;

	/* Each line: its items stretched across and placed. */
	first_line = 1;
	content_cross = 0;
	for (index = 0; index < line_count; index++) {
		line_cross = lines[index].cross;
		percentage_basis = -1;
		if (!wrap && row && box->style->height.unit == CSS_UNIT_PX)
			percentage_basis = line_cross;

		/* The width the line's items are laid out in. */
		stretch_cross = room ? box->width : line_cross;
		began = layout_profile_start(profile);
		error = flex_relay_cross(tree, box, items + lines[index].start, lines[index].end - lines[index].start,
		    row, stretch_cross, percentage_basis);
		layout_profile_add(profile, LAYOUT_PROFILE_S, began);
		if (error != 0) {
			free(lines);
			free(items);
			return error;
		}

		/* The items' places along both axes. */
		if (!first_line) {
			cross_cursor += gap_cross + line_gap_extra;
			content_cross += gap_cross;
		}
		first_line = 0;
		for (place = lines[index].start; place < lines[index].end; place++) {
			items[place].box->item_row = (int)index + 1;
			items[place].box->item_column = (int)(place - lines[index].start) + 1;
		}
		flex_place_line(box, items + lines[index].start, lines[index].end - lines[index].start, row,
		    room || (tree->measuring != 0 && box->style->width.unit != CSS_UNIT_PX),
		    available, gap_main, cross_cursor, line_cross);
		cross_cursor += line_cross;
		content_cross += line_cross;
	}

	/* wrap-reverse stacks the lines from the far cross edge: mirrors every item across the container's cross extent. */
	mirror = flex_mirrors(box, row);
	if (mirror && line_count != 0) {
		layout_unit extent;

		extent = cross_size >= 0 ? cross_size : cross_cursor;
		for (index = 0; index < count; index++) {
			child = items[index].box;
			cross = flex_cross_outer(child, row);
			if (row)
				child->y = extent - (child->y - child->margin[CSS_TOP] + cross) + child->margin[CSS_TOP];
			else
				child->x = extent - (child->x - child->margin[CSS_LEFT] + cross) + child->margin[CSS_LEFT];
		}
	}
	free(lines);

	/* The container's content height: its lines' (a row's), or its items' (a column's). */
	box->height = content_cross;
	if (!row) {
		box->height = 0;
		for (index = 0; index < count; index++) {
			child = items[index].box;
			outer = child->y + child->border[CSS_TOP] + child->padding[CSS_TOP] + child->height +
			    child->padding[CSS_BOTTOM] + child->border[CSS_BOTTOM] + child->margin[CSS_BOTTOM];
			if (outer > box->height)
				box->height = outer;
		}
	}

	/* The items are placed; the absolute children take the place a sole item would. */
	sizing = box->height;
	if (box->style->height.unit == CSS_UNIT_PX) {
		sizing = layout_from_px(box->style->height.value);
		if (box->style->box_sizing == CSS_BOX_SIZING_BORDER)
			sizing -= box->border[CSS_TOP] + box->padding[CSS_TOP] + box->padding[CSS_BOTTOM] + box->border[CSS_BOTTOM];
	}
	flex_static_positions(box, row, sizing);
	free(items);

	/* Succeeded: the container's content is laid out. */
	return 0;
}

/* The sides a static position can take along one physical axis. */
enum flex_side {
	FLEX_SIDE_START,
	FLEX_SIDE_CENTER,
	FLEX_SIDE_END
};

/* Flips a side. */
static int
flex_side_flip(
	int side)
{
	if (side == FLEX_SIDE_START)
		return FLEX_SIDE_END;
	if (side == FLEX_SIDE_END)
		return FLEX_SIDE_START;
	return side;
}

/*
 * Gives the absolute and fixed children of a flex container the static position of
 * a sole flex item: justify-content along the main axis and align-self
 * across it.  Sides are physical (start is left or top).
 */
static void
flex_static_positions(
	struct layout_box *box,
	int row,
	layout_unit content_height)
{
	struct layout_box *child;
	int rtl;
	int reverse;
	int wrap_reverse;
	int inline_horizontal;
	int inline_start;
	int block_start;
	int main_start;
	int cross_start;
	int main_axis_start;
	int cross_axis_start;
	int main_horizontal;
	int main_side;
	int cross_side;
	int horizontal;
	int vertical;
	int value;
	int flex;
	int safe_main;
	int safe_cross;
	int child_cross_start;
	int physical;
	int physical_vertical;
	int physical_rl;

	if ((box->style->direction != CSS_DIRECTION_LTR && box->style->direction != CSS_DIRECTION_RTL))
		return;
	rtl = box->style->direction == CSS_DIRECTION_RTL;
	reverse = box->style->flex_direction == CSS_FLEX_ROW_REVERSE ||
	    box->style->flex_direction == CSS_FLEX_COLUMN_REVERSE;
	wrap_reverse = box->style->flex_wrap == CSS_FLEX_WRAP_REVERSE;

	/* The physical sides where the inline axis and the block axis start. */
	inline_horizontal = box->style->writing_mode == CSS_WRITING_HORIZONTAL_TB;
	inline_start = rtl ? FLEX_SIDE_END : FLEX_SIDE_START;
	block_start = box->style->writing_mode == CSS_WRITING_VERTICAL_RL ? FLEX_SIDE_END : FLEX_SIDE_START;

	/* A row's main axis is the inline axis. */
	main_axis_start = row ? inline_start : block_start;
	cross_axis_start = row ? block_start : inline_start;
	main_horizontal = row ? inline_horizontal : !inline_horizontal;
	main_start = reverse ? flex_side_flip(main_axis_start) : main_axis_start;

	/*
	 * A vertical container laid out in its logical coordinates: left and
	 * right still name the physical sides, which its block axis (vertical
	 * here) runs between, from the right in vertical-rl.
	 */
	physical = layout_physical_mode(box);
	physical_vertical = physical != box->style->writing_mode;
	physical_rl = physical == CSS_WRITING_VERTICAL_RL;
	cross_start = wrap_reverse ? flex_side_flip(cross_axis_start) : cross_axis_start;
	for (child = box->first_child; child != NULL; child = child->next) {
		if (!child->out_of_flow)
			continue;

		/* justify-content decides the side along the main axis. */
		value = box->style->justify_content;
		flex = (box->style->flex_keywords & 1u) != 0;
		main_side = main_start;
		switch (value) {
		case CSS_ALIGN_CENTER:
		case CSS_ALIGN_SPACE_AROUND:
		case CSS_ALIGN_SPACE_EVENLY:
			main_side = FLEX_SIDE_CENTER;
			break;
		case CSS_ALIGN_START:
			main_side = flex ? main_start : main_axis_start;
			break;
		case CSS_ALIGN_END:
			main_side = flex ? flex_side_flip(main_start) : flex_side_flip(main_axis_start);
			break;
		case CSS_ALIGN_LEFT:
			main_side = (main_horizontal || !inline_horizontal) ? FLEX_SIDE_START : main_axis_start;
			if (physical_vertical && !main_horizontal)
				main_side = physical_rl ? FLEX_SIDE_END : FLEX_SIDE_START;
			break;
		case CSS_ALIGN_RIGHT:
			main_side = (main_horizontal || !inline_horizontal) ? FLEX_SIDE_END : main_axis_start;
			if (physical_vertical && !main_horizontal)
				main_side = physical_rl ? FLEX_SIDE_START : FLEX_SIDE_END;
			break;
		default:
			main_side = main_start;
			break;
		}

		/* align-self decides the side across it. */
		value = child->style->align_self;
		flex = (child->style->flex_keywords & 8u) != 0;
		if (value == CSS_ALIGN_AUTO) {
			value = box->style->align_items;
			flex = (box->style->flex_keywords & 4u) != 0;
		}
		child_cross_start = flex_item_self_start(box, child, row);
		switch (value) {
		case CSS_ALIGN_CENTER:
			cross_side = FLEX_SIDE_CENTER;
			break;
		case CSS_ALIGN_BASELINE:
			cross_side = cross_axis_start;
			break;
		case CSS_ALIGN_START:
			cross_side = flex ? cross_start : cross_axis_start;
			break;
		case CSS_ALIGN_END:
			cross_side = flex ? flex_side_flip(cross_start) : flex_side_flip(cross_axis_start);
			break;
		case CSS_ALIGN_SELF_START:
			cross_side = child_cross_start;
			break;
		case CSS_ALIGN_SELF_END:
			cross_side = flex_side_flip(child_cross_start);
			break;
		default:
			cross_side = cross_start;
			break;
		}

		/* The horizontal and vertical sides. */
		horizontal = main_horizontal ? main_side : cross_side;
		vertical = main_horizontal ? cross_side : main_side;
		child->static_x = 0;
		child->static_y = 0;
		child->static_x_from_right = 0;
		child->static_x_align = CSS_ALIGN_AUTO;
		child->static_x_align_from_right = 0;
		child->static_y_align = CSS_ALIGN_AUTO;
		child->static_x_area_width = box->width;
		child->static_y_area_height = content_height;
		child->static_fills_parent = 1;
		child->static_unsafe = 1;
		child->static_x_safe = 0;
		child->static_y_safe = 0;
		safe_main = (box->style->flex_keywords & 16u) != 0;
		safe_cross = (child->style->align_self != CSS_ALIGN_AUTO) ? (child->style->flex_keywords & 128u) != 0 : (box->style->flex_keywords & 64u) != 0;
		child->static_x_safe = main_horizontal ? safe_main : safe_cross;
		child->static_y_safe = main_horizontal ? safe_cross : safe_main;
		/* A safe overflow falls back to the start edge of the axis: 2 when that is the right or bottom one. */
		if (child->static_x_safe && (main_horizontal ? main_axis_start : cross_axis_start) == FLEX_SIDE_END)
			child->static_x_safe = 2;
		if (child->static_y_safe && (main_horizontal ? cross_axis_start : main_axis_start) == FLEX_SIDE_END)
			child->static_y_safe = 2;
		if (horizontal == FLEX_SIDE_CENTER) {
			child->static_x_align = CSS_ALIGN_CENTER;
		} else if (horizontal == FLEX_SIDE_END) {
			child->static_x_align = CSS_ALIGN_RIGHT;
			child->static_x_align_from_right = 1;
		}
		if (vertical == FLEX_SIDE_CENTER)
			child->static_y_align = CSS_ALIGN_CENTER;
		else if (vertical == FLEX_SIDE_END)
			child->static_y_align = CSS_ALIGN_END;
	}
}

/*
 * Reports the side of the cross axis where a child's own start is (its self-start): its block start across a row
 * container, its inline start across a column one, or the matching side when the child's lines run across the
 * container's.
 */
static int
flex_item_self_start(
	const struct layout_box *box,
	const struct layout_box *child,
	int row)
{
	int inline_start;
	int block_start;
	int child_mode;
	int child_horizontal;
	int container_mode;
	int container_horizontal;
	int sideways_lr;
	int rtl;

	/* The child's own sides, and whether its lines run as the container's do. */
	inline_start = child->style->direction == CSS_DIRECTION_RTL ? FLEX_SIDE_END : FLEX_SIDE_START;
	block_start = child->style->writing_mode == CSS_WRITING_VERTICAL_RL ? FLEX_SIDE_END : FLEX_SIDE_START;
	child_mode = layout_physical_mode(child);
	child_horizontal = child_mode == CSS_WRITING_HORIZONTAL_TB;
	container_mode = layout_physical_mode(box);
	container_horizontal = container_mode == CSS_WRITING_HORIZONTAL_TB;
	if (child_horizontal == container_horizontal) {
		if (row)
			return block_start;
		return inline_start;
	}

	/* A vertical child in a horizontal container: its inline axis is down, its block axis across. */
	if (container_horizontal) {
		if (!row)
			return block_start;
		sideways_lr = child->style->writing_mode == CSS_WRITING_VERTICAL_LR && child->style->writing_sideways == 1;
		if (sideways_lr)
			return flex_side_flip(inline_start);
		return inline_start;
	}

	/* A vertical container that is not laid out in its logical coordinates keeps the child's own sides. */
	if (box->physical_style == NULL) {
		if (row)
			return block_start;
		return inline_start;
	}

	/* A horizontal child across a row in the logical coordinates: its left (right in rtl) is at the frame's top or bottom. */
	if (row) {
		rtl = child->style->direction == CSS_DIRECTION_RTL;
		if ((container_mode == CSS_WRITING_VERTICAL_RL) != rtl)
			return FLEX_SIDE_END;
		return FLEX_SIDE_START;
	}

	/* Across a column, its top is at the frame's left, but sideways-lr's left is the bottom. */
	sideways_lr = box->physical_style->writing_mode == CSS_WRITING_VERTICAL_LR && box->physical_style->writing_sideways == 1;
	if (sideways_lr)
		return FLEX_SIDE_END;
	return FLEX_SIDE_START;
}

/*
 * Tells whether an item of a flex or grid container is a scroll container in an axis (its width's when horizontal is
 * set), where it has no automatic minimum.
 *
 * A control whose content is one line and an embedded document are none, whatever overflow says; a <textarea> is one
 * unless it clips, a picture one where it does not show its overflow, and a table one only when it hides both ways.
 */
int
layout_item_scrolls(
	const struct layout_box *child,
	int horizontal)
{
	int overflow;
	const struct dom_element *element;
	const struct css_style *style;

	/* The controls and the embedded documents, whose overflow is not the author's to set. */
	style = child->style;
	overflow = horizontal ? style->overflow_x : style->overflow_y;
	switch (child->replaced ? child->control : DOM_CONTROL_NONE) {
	case DOM_CONTROL_TEXTAREA:
		return overflow != CSS_OVERFLOW_CLIP;
	case DOM_CONTROL_TEXT:
	case DOM_CONTROL_PASSWORD:
	case DOM_CONTROL_BUTTON:
	case DOM_CONTROL_SUBMIT:
	case DOM_CONTROL_RESET:
		return 0;
	case DOM_CONTROL_SELECT:
		if (child->list_rows == NULL)
			return 0;
		break;
	default:
		break;
	}
	if (child->replaced && child->node != NULL && child->node->type == DOM_ELEMENT) {
		element = (const struct dom_element *)child->node;
		if (element->ns == DOM_NS_HTML &&
		    (element->tag == DOM_TAG_IFRAME || element->tag == DOM_TAG_OBJECT || element->tag == DOM_TAG_EMBED))
			return 0;
	}

	/* A picture's own axis, and both of a table's. */
	if (child->replaced && child->control == DOM_CONTROL_NONE)
		return overflow != CSS_OVERFLOW_VISIBLE && overflow != CSS_OVERFLOW_CLIP;
	if (style->display == CSS_DISPLAY_TABLE)
		return style->overflow_x == CSS_OVERFLOW_HIDDEN && style->overflow_y == CSS_OVERFLOW_HIDDEN;

	/* An axis that is visible computes to auto when the other one scrolls, so either axis that scrolls makes one. */
	if (style->overflow_x != CSS_OVERFLOW_VISIBLE && style->overflow_x != CSS_OVERFLOW_CLIP)
		return 1;
	if (style->overflow_y != CSS_OVERFLOW_VISIBLE && style->overflow_y != CSS_OVERFLOW_CLIP)
		return 1;
	return 0;
}

/*
 * Tells whether a limit of an item's height is the height of the item's content, which it was laid out with before a
 * stretch.  A container that shares the height it is given among what is inside it has content of that very height, as in
 * Chromium: a grid, and a single line whose items stretch.  A picture's limits are its own layout's.
 */
int
layout_item_holds(
	const struct layout_box *item,
	const struct css_length *limit)
{
	const struct css_style *style;
	int keyword;

	/* Only a limit of the content's height, along the lines' stacking. */
	style = item->style;
	keyword = layout_length_keyword(limit);
	if (!keyword || style->writing_mode != CSS_WRITING_HORIZONTAL_TB)
		return 0;

	/* A picture's is the height its ratio gave it from its width. */
	if (item->replaced)
		return 1;

	/* A grid. */
	if (style->display == CSS_DISPLAY_GRID || style->display == CSS_DISPLAY_INLINE_GRID)
		return 0;

	/* A single line of items that stretch. */
	if ((style->display == CSS_DISPLAY_FLEX || style->display == CSS_DISPLAY_INLINE_FLEX) && style->flex_wrap == CSS_FLEX_NOWRAP &&
	    (style->flex_direction == CSS_FLEX_ROW || style->flex_direction == CSS_FLEX_ROW_REVERSE) &&
	    (style->align_items == CSS_ALIGN_NORMAL || style->align_items == CSS_ALIGN_STRETCH))
		return 0;

	/* Succeeded: the content's height holds the item. */
	return 1;
}

/*
 * Measures the width a laid out row flex container's content needs: its
 * items' max-content contributions side by side, with the gaps between.
 */
layout_unit
layout_flex_content_width(
	const struct layout_box *box)
{
	const struct layout_box *child;
	layout_unit width;
	layout_unit gap;
	int items;

	/* Each item's margin box contribution before it flexed. */
	width = 0;
	items = 0;
	for (child = box->first_child; child != NULL; child = child->next) {
		if (child->out_of_flow)
			continue;
		width += child->flex_contribution;
		items++;
	}

	/* The gaps between them. */
	gap = flex_length(&box->style->column_gap, 0);
	if (items > 1)
		width += gap * (items - 1);

	/* A wrapping container laid out narrower than its items side by side has a line at every opportunity: its widest item. */
	if (box->style->flex_wrap != CSS_FLEX_NOWRAP && box->width < width) {
		width = 0;
		for (child = box->first_child; child != NULL; child = child->next) {
			if (!child->out_of_flow && child->flex_contribution > width)
				width = child->flex_contribution;
		}
	}

	/* Reports the width. */
	return width;
}

/*
 * Finds the content width that a picture's ratio gives in a flex row from a
 * definite height, its own or the one it is stretched to in the row; -1 for
 * any other item.  The caller made the row's content height the tree's
 * containing height, which holds in a measurement too: the row was laid out
 * at that height.
 */
int
layout_flex_picture_width(
	struct layout_tree *tree,
	const struct layout_box *container,
	struct layout_box *child,
	layout_unit *width)
{
	int measuring;
	int error;

	/* The row's height is known, as it is not in a measurement that has yet to lay the row out. */
	measuring = tree->measuring;
	tree->measuring = 0;
	error = flex_picture_main(tree, container, child, 1, width);
	tree->measuring = measuring;
	if (error != 0)
		return error;

	/* Succeeded: the width, or -1. */
	return 0;
}

/* Gathers a container's in-flow children, stably sorted by order, into a new array. */
static int
flex_collect(
	struct layout_box *box,
	struct flex_item **items,
	size_t *count)
{
	struct flex_item *list;
	struct flex_item moving;
	struct layout_box *child;
	size_t made;
	size_t index;
	size_t place;

	/* Counts the in-flow children. */
	made = 0;
	for (child = box->first_child; child != NULL; child = child->next) {
		if (!child->out_of_flow)
			made++;
	}

	/* The array (one place at least, so that none is not NULL). */
	list = calloc(made + 1U, sizeof(*list));
	if (list == NULL)
		return ENOMEM;

	/* Each child, inserted after the ones of the same or a smaller order. */
	made = 0;
	for (child = box->first_child; child != NULL; child = child->next) {
		if (child->out_of_flow)
			continue;
		list[made].box = child;
		place = made;
		while (place > 0 && list[place - 1U].box->style->order > child->style->order) {
			moving = list[place - 1U];
			list[place] = moving;
			place--;
		}

		/* The child takes the place made for it. */
		list[place].box = child;
		made++;
	}

	/* The other fields start empty. */
	for (index = 0; index < made; index++) {
		child = list[index].box;
		memset(&list[index], 0, sizeof(list[index]));
		list[index].box = child;
	}

	/* Succeeded: the items are gathered. */
	*items = list;
	*count = made;
	return 0;
}

/* Measures a content basis without borrowing or caching the preferred main size. */
static int
flex_content_basis(
	struct layout_tree *tree,
	struct layout_box *container,
	struct layout_box *child,
	int row,
	layout_unit *basis)
{
	struct css_style *own;
	struct css_length preferred;
	struct css_length minimum;
	struct css_length maximum;
	struct layout_context context;
	struct wb_vector floats;
	struct layout_kept_width cached[LAYOUT_KEPT_WIDTHS];
	int error;

	/* A column item's content height is the one its automatic minimum measures. */
	if (!row && !child->replaced && child->style->writing_mode == container->style->writing_mode)
		return flex_content_height(tree, container, child, basis);

	own = layout_style_w(tree, child);
	if (own == NULL)
		return ENOMEM;

	/* Saves the preferred size, main limits, and cache owned by ordinary layout. */
	memcpy(cached, child->max_content, sizeof(cached));
	preferred = own->width;
	minimum = own->min_width;
	maximum = own->max_width;
	if (!row) {
		preferred = own->height;
		minimum = own->min_height;
		maximum = own->max_height;
	}

	/* Content is measured before main-axis limits or preferred sizes apply. */
	memset(child->max_content, 0, sizeof(child->max_content));
	if (row) {
		own->width.unit = CSS_UNIT_AUTO;
		own->min_width.unit = CSS_UNIT_AUTO;
		own->max_width.unit = CSS_UNIT_NONE;
	} else {
		own->height.unit = CSS_UNIT_AUTO;
		own->min_height.unit = CSS_UNIT_AUTO;
		own->max_height.unit = CSS_UNIT_NONE;
	}

	/* Isolates intrinsic width or natural height from the surrounding float context. */
	if (row) {
		error = layout_max_content(tree, child, basis);
	} else {
		tree->measuring++;
		layout_context_begin(tree, &context, &floats);

		/* An item that does not stretch across is as wide as its content (its height depends on that width). */
		if (!child->replaced && flex_column_shrinks(container, child))
			error = layout_shrink_to_fit(tree, child, container->width);
		else
			error = layout_block(tree, child, container->width);
		layout_context_end(tree, &context);
		tree->measuring--;

		/* Reads the measured height only after the complete layout succeeded. */
		if (error == 0)
			*basis = child->height;
	}

	/* Restores ordinary layout state even when the measurement failed. */
	memcpy(child->max_content, cached, sizeof(cached));
	if (row) {
		own->width = preferred;
		own->min_width = minimum;
		own->max_width = maximum;
	} else {
		own->height = preferred;
		own->min_height = minimum;
		own->max_height = maximum;
	}

	/* Propagates a failed intrinsic measurement after restoring borrowed state. */
	if (error != 0)
		return error;

	/* Succeeded: the base contains only the unconstrained content measurement. */
	return 0;
}

/* The box of one of the items measured (layout_loop). */
static struct layout_box *
flex_measure_box(
	void *context,
	size_t index)
{
	const struct flex_measure *measure;

	measure = context;
	return measure->items[index].box;
}

/*
 * Measures one item's hypothetical main size (layout_loop).  It writes the item, its box and what is below it; of
 * the container only what layout_fork takes care of: that the records of the boxes above the item no longer hold
 * (layout_memo_touch), and the line store an anonymous item takes from the container's element (layout_reuse_store).
 */
static int
flex_measure_item(
	struct layout_tree *tree,
	void *context,
	size_t index)
{
	const struct flex_measure *measure;
	int64_t began;
	int error;

	/* A profile keeps its records on one thread: its builds are not forked. */
	measure = context;
	began = layout_profile_start(measure->profile);
	error = flex_base_size(tree, measure->box, &measure->items[index], measure->row, measure->available);
	layout_profile_add(measure->profile, LAYOUT_PROFILE_M1, began);
	return error;
}

/*
 * Measures a row item's content width, without a limit or as narrow as it
 * goes (measure is the function that does), under the height a
 * stretch gives the item where the container's height is a length, and with
 * an item of another writing mode laid out in its own coordinates.  The base
 * size and the max-content contribution are both this width.
 */
int
layout_flex_item_width(
	struct layout_tree *tree,
	const struct layout_box *box,
	struct layout_box *child,
	int (*measure)(struct layout_tree *, struct layout_box *, layout_unit *),
	layout_unit *width)
{
	struct css_style *own;
	struct css_length saved_height;
	int carried;
	int orthogonal;
	int error;

	own = layout_style_w(tree, child);
	if (own == NULL)
		return ENOMEM;

	/* A stretched item of a container with a height of its own has that height, for the percentages inside it. */
	saved_height = own->height;
	if (tree->containing_height_definite && box->style->flex_wrap == CSS_FLEX_NOWRAP &&
	    box->style->writing_mode == CSS_WRITING_HORIZONTAL_TB && own->writing_mode == CSS_WRITING_HORIZONTAL_TB &&
	    own->height.unit == CSS_UNIT_AUTO && flex_align_of(box, child) == CSS_ALIGN_STRETCH &&
	    own->margin[CSS_TOP].unit != CSS_UNIT_AUTO && own->margin[CSS_BOTTOM].unit != CSS_UNIT_AUTO) {
		layout_unit inner;

		inner = tree->containing_height - child->margin[CSS_TOP] - child->margin[CSS_BOTTOM];
		if (own->box_sizing != CSS_BOX_SIZING_BORDER)
			inner -= child->border[CSS_TOP] + child->padding[CSS_TOP] + child->padding[CSS_BOTTOM] + child->border[CSS_BOTTOM];
		if (inner < 0)
			inner = 0;
		own->height.unit = CSS_UNIT_PX;
		own->height.value = layout_to_px(inner);
		own->height.offset = 0;
		child->table_wrapper_height = own->display == CSS_DISPLAY_TABLE ||
		    own->display == CSS_DISPLAY_INLINE_TABLE;
	}

	/*
	 * An item of another writing mode is as wide as its block size: it is laid out in its own coordinates, along the
	 * height it is given.
	 */
	orthogonal = measure != layout_narrowest && box->style->writing_mode == CSS_WRITING_HORIZONTAL_TB && own->writing_mode != CSS_WRITING_HORIZONTAL_TB &&
	    !child->atomic && !child->out_of_flow && own->display != CSS_DISPLAY_TABLE &&
	    own->display != CSS_DISPLAY_INLINE_TABLE;
	if (orthogonal) {
		child->grid_orthogonal = 1;
		child->grid_room = own->height.unit == CSS_UNIT_PX ? layout_from_px(own->height.value) :
		    tree->containing_height_definite && !css_length_relative(&own->height) ? tree->containing_height : -1;
	}

	/* The width the item's ratio gives from its height, or the content's (its percentages indefinite). */
	carried = !orthogonal && measure != layout_narrowest && layout_carried_width(tree, child, width);
	if (carried)
		error = layout_ratio_floor(tree, child, width);
	else
		error = measure(tree, child, width);
	if (orthogonal) {
		child->grid_orthogonal = 0;
		child->grid_room = -1;
	}
	child->table_wrapper_height = 0;
	own->height = saved_height;
	if (error != 0)
		return error;

	/* Succeeded: the content's width is measured. */
	return 0;
}

/*
 * Finds an item's frame and margins along the main axis and its
 * hypothetical main size: its flex basis (or its width or height), or its
 * content's size, held between its minimum and maximum.
 */
static int
flex_base_size(
	struct layout_tree *tree,
	struct layout_box *box,
	struct flex_item *item,
	int row,
	layout_unit available)
{
	struct css_style *own;
	struct layout_box *child;
	const struct css_length *basis;
	layout_unit sizing;
	layout_unit cross;
	layout_unit resolved;
	layout_unit picture;
	int start_side;
	int end_side;
	int cyclic;
	int scrolls;
	int given;
	int sideways;
	int across;
	int sized;
	int error;
	const struct img_bitmap *shown;

	/* The item's box model against the container's width. */
	child = item->box;

	own = layout_style_w(tree, child);
	if (own == NULL)
		return ENOMEM;

	/* Percentages of the container's width are cyclic while its width is being measured: they count as none. */
	cyclic = tree->measuring != 0 && box->style->width.unit != CSS_UNIT_PX;
	layout_box_model(child, cyclic ? 0 : box->width);

	/* The sides the main axis starts and ends at: left and right for a row, top and bottom for a column. */
	start_side = CSS_TOP;
	end_side = CSS_BOTTOM;
	if (row) {
		start_side = CSS_LEFT;
		end_side = CSS_RIGHT;
	}

	/* Its frame and margins along the main axis (an auto margin counts as none until the free space is shared). */
	item->frame = child->border[start_side] + child->padding[start_side] + child->padding[end_side] + child->border[end_side];
	item->margin_start = child->margin[start_side];
	item->margin_end = child->margin[end_side];

	/* An auto margin at the start takes a share of the free space later. */
	item->auto_start = 0;
	if (own->margin[start_side].unit == CSS_UNIT_AUTO)
		item->auto_start = 1;

	/* So does one at the end. */
	item->auto_end = 0;
	if (own->margin[end_side].unit == CSS_UNIT_AUTO)
		item->auto_end = 1;

	/* Under border-box sizing the given sizes include the frame. */
	sizing = 0;
	if (own->box_sizing == CSS_BOX_SIZING_BORDER)
		sizing = item->frame;

	/* The basis: flex-basis, or the width or height when it is auto. */
	basis = &own->flex_basis;
	if (basis->unit == CSS_UNIT_AUTO) {
		basis = &own->width;

		/* A column borrows its preferred height instead of its width. */
		if (!row)
			basis = &own->height;
	}

	/*
	 * A definite basis: pixels, or a percentage of a definite main size (a
	 * container being measured has none: its width is only the measuring
	 * width; but a column's height in pixels stays one).
	 */
	item->base = -1;
	if (basis->unit == CSS_UNIT_PX) {
		item->base = layout_from_px(basis->value) - sizing;
		if (item->base < 0)
			item->base = 0;
	}

	/* A percentage math result is clamped only after its basis becomes definite. */
	if (css_length_relative(basis) &&
	    available >= 0 &&
	    !(box->height_indefinite && !row) &&
	    (tree->measuring == 0 || (!row && box->style->height.unit == CSS_UNIT_PX))) {
		resolved = flex_length(basis, available);

		/* A negative used length is zero before the box frame is removed. */
		if (resolved < 0)
			resolved = 0;

		/* The base is measured inside the frame for border-box sizing. */
		item->base = resolved - sizing;
		if (item->base < 0)
			item->base = 0;
	}

	/* A stretch basis fills the definite main size less margins and frame. */
	if (item->base < 0 &&
	    basis->unit == CSS_UNIT_STRETCH &&
	    available >= 0 &&
	    !(box->height_indefinite && !row) &&
	    (tree->measuring == 0 || (!row && box->style->height.unit == CSS_UNIT_PX))) {
		resolved = available - item->margin_start - item->margin_end - item->frame;
		if (resolved < 0)
			resolved = 0;
		item->base = resolved;
	}

	/* A height given to a table leaves its captions out: they are added once they are measured. */
	given = item->base >= 0;

	/* A definite cross size supplies the content basis through the ratio. */
	if (item->base < 0) {
		/* Replaced content keeps its separate intrinsic sizing path. */
		if (!child->replaced) {
			/* A preferred ratio can transfer a definite cross size. */
			if (own->aspect_ratio > 0.0f) {
				/* Include single-line stretch before any flexing takes place. */
				error = flex_ratio_cross_size(tree, box, child, row, &cross);
				if (error != 0)
					return error;
				if (cross >= 0)
					item->base = flex_ratio_main_size(child, row, cross);
			}
		}
	}

	/* A picture's ratio transfers a stretched cross size too (a size of its own goes through its layout). */
	picture = -1;
	if ((row ? own->height.unit : own->width.unit) == CSS_UNIT_AUTO) {
		error = flex_picture_main(tree, box, child, row, &picture);
		if (error != 0)
			return error;
	}
	if (item->base < 0 && !(cyclic && row && css_length_relative(&own->width)))
		item->base = picture;

	/*
	 * The lines of an item across a column run down it: its content's height is theirs without a break, broken at every
	 * opportunity for min-content, and in the room of the column for fit-content.
	 */
	across = flex_across(box, child);
	if (item->base < 0 && across && !row && (basis != &own->height || !css_length_relative(basis))) {
		resolved = LAYOUT_ROOM_UNBOUNDED;
		if (basis->unit == CSS_UNIT_MIN_CONTENT)
			resolved = 0;
		else if (basis->unit == CSS_UNIT_FIT_CONTENT && available >= 0)
			resolved = available;
		error = flex_across_height(tree, box, child, resolved, &item->base);
		if (error != 0)
			return error;
	}

	/* An intrinsic keyword basis of a row: the narrowest, the widest or the fit-content width of the item's content. */
	if (item->base < 0 && row && !child->replaced &&
	    (basis->unit == CSS_UNIT_MIN_CONTENT || basis->unit == CSS_UNIT_MAX_CONTENT || basis->unit == CSS_UNIT_FIT_CONTENT) &&
	    own->writing_mode == box->style->writing_mode) {
		layout_unit least;
		layout_unit most;

		error = flex_min_content(tree, box, child, &least);
		if (error != 0)
			return error;
		most = least;
		if (basis->unit != CSS_UNIT_MIN_CONTENT) {
			error = flex_content_basis(tree, box, child, row, &most);
			if (error != 0)
				return error;
		}
		item->base = basis->unit == CSS_UNIT_MIN_CONTENT ? least : most;
		if (basis->unit == CSS_UNIT_FIT_CONTENT) {
			resolved = box->width - item->frame - item->margin_start - item->margin_end;
			if (resolved < least)
				resolved = least;
			if (item->base > resolved)
				item->base = resolved;
		}
	}

	/* An explicit content basis ignores the non-replaced preferred main size. */
	if (item->base < 0 &&
	    (basis->unit == CSS_UNIT_CONTENT ||
	     (basis == &own->flex_basis && (css_length_relative(basis) || basis->unit == CSS_UNIT_STRETCH))) &&
	    (!child->replaced || layout_replaced_is_canvas(child))) {
		error = flex_content_basis(tree, box, child, row, &item->base);
		if (error != 0)
			return error;
	}

	/* Otherwise the content's size: its widest line, or its height at the container's width. */
	if (item->base < 0 && row) {
		/* Replaced items obtain their width from ordinary replaced layout. */
		if (child->replaced) {
			struct css_length given;

			/*
			 * A percentage of a container being measured counts as auto when it
			 * is measured without a limit, and as zero in no room (as the layout
			 * of the item takes it), but a button is no narrower than its text.
			 */
			given = own->width;
			if (cyclic && (css_length_relative(&given) || given.unit == CSS_UNIT_STRETCH) && !layout_replaced_compressible(child))
				own->width.unit = CSS_UNIT_AUTO;
			error = layout_block(tree, child, box->width);
			own->width = given;
			if (error != 0)
				return error;

			/* Uses the replaced content width as its initial base. */
			item->base = child->width;
		} else {
			/* The content's width without a limit (its percentages indefinite). */
			error = layout_flex_item_width(tree, box, child, layout_max_content_unlimited, &item->base);
			if (error != 0)
				return error;
		}
	} else if (item->base < 0 && !child->replaced && own->writing_mode == box->style->writing_mode &&
	    own->height.unit == CSS_UNIT_AUTO && (own->min_height.unit == CSS_UNIT_AUTO || own->min_height.unit == CSS_UNIT_PX) &&
	    (own->max_height.unit == CSS_UNIT_NONE || own->max_height.unit == CSS_UNIT_PX)) {
		/* The content's height without the limits, the measurement the automatic minimum takes too; a pixel maximum holds it as the item's layout would. */
		error = flex_content_height(tree, box, child, &item->base);
		if (error != 0)
			return error;
		if (own->max_height.unit == CSS_UNIT_PX) {
			resolved = flex_length(&own->max_height, available) - sizing;
			if (resolved < 0)
				resolved = 0;
			if (item->base > resolved)
				item->base = resolved;
		}
	} else if (item->base < 0) {
		struct css_length saved_min_height;

		/* The content's height is measured without the item's own minimum height, which only clamps the result (a table's rows would share it). */
		saved_min_height = own->min_height;
		if (!child->replaced && (own->min_height.unit == CSS_UNIT_PX ||
		    own->display == CSS_DISPLAY_TABLE || own->display == CSS_DISPLAY_INLINE_TABLE)) {
			own->min_height.unit = CSS_UNIT_AUTO;
			own->min_height.value = 0.0f;
		}

		/* Only its height is read: it is laid out in full at its final size, and a nest must not be laid out in full twice at each level. */
		sized = !child->replaced;
		tree->sizing += sized;
		error = flex_item_layout(tree, child,
		    !child->replaced && own->writing_mode == box->style->writing_mode && flex_column_shrinks(box, child),
		    box->width, 0, NULL);
		tree->sizing -= sized;
		own->min_height = saved_min_height;
		if (error != 0)
			return error;
		flex_memo_keep_inner(tree, child);

		/* Uses the natural block height as the column content size. */
		item->base = child->height;
	}

	/* A size is never negative. */
	if (item->base < 0)
		item->base = 0;

	/* The limits: min-width and max-width (min-height and max-height for a column). */
	item->minimum = 0;
	item->maximum = -1;
	item->auto_minimum = 0;

	/* An item that is no scroll container has the automatic minimum of its main axis. */
	scrolls = layout_item_scrolls(child, row);
	if (row && own->min_width.unit == CSS_UNIT_AUTO && !scrolls)
		item->auto_minimum = 1;
	if (!row && own->aspect_ratio <= 0.0f && (own->writing_mode == box->style->writing_mode || child->turned || across) &&
	    own->min_height.unit == CSS_UNIT_AUTO && !scrolls)
		item->auto_minimum = 1;

	/* Resolves the main-axis limits after the unconstrained base is measured. */
	if (row) {
		/* An explicit width minimum limits the eventual hypothetical size. */
		if (own->min_width.unit == CSS_UNIT_PX || (css_length_relative(&own->min_width) && !cyclic)) {
			item->minimum = flex_length(&own->min_width, box->width) - sizing;
		} else if (own->min_width.unit == CSS_UNIT_STRETCH && available >= 0 && !cyclic) {
			item->minimum = available - item->margin_start - item->margin_end - item->frame;
			if (item->minimum < 0)
				item->minimum = 0;
		}

		/* A keyword minimum is the width it stands for (fit-content: the room, within the two; as narrow as the content goes without one). */
		if (own->min_width.unit == CSS_UNIT_MAX_CONTENT) {
			error = flex_keyword_widths(tree, box, child, &item->minimum, NULL);
			if (error != 0)
				return error;
		} else if (own->min_width.unit == CSS_UNIT_MIN_CONTENT || own->min_width.unit == CSS_UNIT_FIT_CONTENT) {
			layout_unit most;
			layout_unit least;

			error = flex_keyword_widths(tree, box, child, &most, &least);
			if (error != 0)
				return error;
			item->minimum = least;
			if (own->min_width.unit == CSS_UNIT_FIT_CONTENT && available >= 0)
				item->minimum = flex_fit_width(item, available, most, least);
		}

		/* A finite width maximum limits the eventual hypothetical size (one the frame exceeds leaves no content, not no limit). */
		if (own->max_width.unit == CSS_UNIT_PX ||
		    (css_length_relative(&own->max_width) && (!cyclic || (box->width == 0 && layout_replaced_compressible(child))))) {
			item->maximum = flex_length(&own->max_width, box->width) - sizing;
			if (item->maximum < 0)
				item->maximum = 0;
		} else if (own->max_width.unit == CSS_UNIT_STRETCH && available >= 0 && !cyclic) {
			item->maximum = available - item->margin_start - item->margin_end - item->frame;
			if (item->maximum < 0)
				item->maximum = 0;
		}

		/* A keyword maximum is the width it stands for (fit-content: the room, within the two; as wide as the content without one). */
		if (own->max_width.unit == CSS_UNIT_MAX_CONTENT) {
			error = flex_keyword_widths(tree, box, child, &item->maximum, NULL);
			if (error != 0)
				return error;
		} else if (own->max_width.unit == CSS_UNIT_MIN_CONTENT || own->max_width.unit == CSS_UNIT_FIT_CONTENT) {
			layout_unit most;
			layout_unit least;

			error = flex_keyword_widths(tree, box, child, &most, &least);
			if (error != 0)
				return error;
			item->maximum = most;
			if (own->max_width.unit == CSS_UNIT_FIT_CONTENT && available >= 0)
				item->maximum = flex_fit_width(item, available, most, least);
			if (own->max_width.unit == CSS_UNIT_MIN_CONTENT)
				item->maximum = least;
		}
	} else {
		/* Explicit height limits apply on a column main axis (percentages of a definite height). */
		if (own->min_height.unit == CSS_UNIT_PX ||
		    (css_length_relative(&own->min_height) && available >= 0)) {
			item->minimum = flex_length(&own->min_height, available) - sizing;
		} else if (own->min_height.unit == CSS_UNIT_STRETCH && available >= 0 && !box->height_indefinite) {
			item->minimum = available - item->margin_start - item->margin_end - item->frame;
			if (item->minimum < 0)
				item->minimum = 0;
		}

		/* A finite height maximum is independent of the measured base (one the frame exceeds leaves no content, not no limit). */
		if (own->max_height.unit == CSS_UNIT_PX ||
		    (css_length_relative(&own->max_height) && available >= 0)) {
			item->maximum = flex_length(&own->max_height, available) - sizing;
			if (item->maximum < 0)
				item->maximum = 0;
		} else if (own->max_height.unit == CSS_UNIT_STRETCH && available >= 0 && !box->height_indefinite) {
			item->maximum = available - item->margin_start - item->margin_end - item->frame;
			if (item->maximum < 0)
				item->maximum = 0;
		}
	}

	/* Ratio items need their content floor before line breaking or flex growth. */
	error = flex_ratio_minimum(tree, box, item, row, available);
	if (error != 0)
		return error;

	/* Neither is the minimum. */
	if (item->minimum < 0)
		item->minimum = 0;

	/* A table in a row is never narrower than its columns' least width, whatever minimum it is given. */
	if (row && (own->display == CSS_DISPLAY_TABLE || own->display == CSS_DISPLAY_INLINE_TABLE) &&
	    own->writing_mode == CSS_WRITING_HORIZONTAL_TB && box->style->writing_mode == CSS_WRITING_HORIZONTAL_TB &&
	    !child->replaced && !layout_table_fixed(child)) {
		layout_unit least;

		/* Laid out in no room, its width is the least (kept with the box's narrowest measurement). */
		error = layout_narrowest(tree, child, &least);
		if (error != 0)
			return error;
		least = child->min_content[0].box;
		if (own->box_sizing == CSS_BOX_SIZING_BORDER)
			least += item->frame;
		if (item->minimum < least - (own->box_sizing == CSS_BOX_SIZING_BORDER ? item->frame : 0))
			item->minimum = least - (own->box_sizing == CSS_BOX_SIZING_BORDER ? item->frame : 0);
	}

	/* A table never gets narrower than its content: an orthogonal one's width is its block size, which its rows give. */
	if (row && (own->display == CSS_DISPLAY_TABLE || own->display == CSS_DISPLAY_INLINE_TABLE) &&
	    own->writing_mode != CSS_WRITING_HORIZONTAL_TB && box->style->writing_mode == CSS_WRITING_HORIZONTAL_TB &&
	    item->minimum < item->base)
		item->minimum = item->base;

	/* An intrinsic keyword maximum height is the height of the content, for an item that is no picture. */
	if (!row && !child->replaced && own->writing_mode == box->style->writing_mode && layout_length_keyword(&own->max_height)) {
		error = flex_content_height(tree, box, child, &item->maximum);
		if (error != 0)
			return error;
	}

	/* An intrinsic keyword minimum height is the content's height: in the block axis it is the automatic size. */
	if (!row && own->writing_mode == box->style->writing_mode &&
	    (own->min_height.unit == CSS_UNIT_MIN_CONTENT || own->min_height.unit == CSS_UNIT_MAX_CONTENT ||
	    own->min_height.unit == CSS_UNIT_FIT_CONTENT)) {
		layout_unit content_height;
		layout_unit cross;

		content_height = 0;
		if (child->replaced) {
			/* A picture's height through its ratio from the stretched width. */
			error = flex_ratio_cross_size(tree, box, child, row, &cross);
			if (error != 0)
				return error;
			shown = layout_replaced_picture(child);
			sideways = layout_replaced_sideways(child);
			if (shown != NULL && shown->width > 0 && shown->height > 0 && cross >= 0) {
				if (own->box_sizing == CSS_BOX_SIZING_BORDER)
					cross -= child->border[CSS_LEFT] + child->padding[CSS_LEFT] + child->padding[CSS_RIGHT] + child->border[CSS_RIGHT];
				if (sideways)
					content_height = (layout_unit)((double)(cross < 0 ? 0 : cross) * shown->width / shown->height);
				else
					content_height = (layout_unit)((double)(cross < 0 ? 0 : cross) * shown->height / shown->width);
			}
		} else {
			error = flex_content_height(tree, box, child, &content_height);
			if (error != 0)
				return error;
		}
		if (item->minimum < content_height)
			item->minimum = content_height;
	}

	/* A table of a column is no shorter than its rows, whatever minimum it is given. */
	if (!row && (own->display == CSS_DISPLAY_TABLE || own->display == CSS_DISPLAY_INLINE_TABLE) &&
	    own->writing_mode == CSS_WRITING_HORIZONTAL_TB && box->style->writing_mode == CSS_WRITING_HORIZONTAL_TB &&
	    !child->replaced) {
		struct layout_context table_context;
		struct wb_vector table_floats;
		struct css_length table_height;
		struct css_length table_minimum;

		/* Laid out with its height and its minimum auto, its height is what its rows and captions need. */
		table_height = own->height;
		table_minimum = own->min_height;
		own->height.unit = CSS_UNIT_AUTO;
		own->min_height.unit = CSS_UNIT_AUTO;
		tree->measuring++;
		layout_context_begin(tree, &table_context, &table_floats);
		error = layout_block(tree, child, box->width);
		layout_context_end(tree, &table_context);
		tree->measuring--;
		own->height = table_height;
		own->min_height = table_minimum;
		if (error != 0)
			return error;

		/* The item is the table with its captions: the height given to it leaves them out, its minimum and maximum hold them. */
		if (given && item->base < INT32_MAX - child->height)
			item->base += child->table_caption_top + child->table_caption_bottom;
		if (item->minimum < child->height)
			item->minimum = child->height;
	}

	/* The minimum wins over a smaller maximum, which the sharing of the room applies last. */
	if (item->maximum >= 0 && item->maximum < item->minimum)
		item->maximum = item->minimum;

	/* The base stays unconstrained; the hypothetical size is limited for line breaking. */
	item->size = item->base;
	if (item->maximum >= 0 && item->size > item->maximum)
		item->size = item->maximum;

	/* The minimum overrides a conflicting maximum in the hypothetical size. */
	if (item->size < item->minimum)
		item->size = item->minimum;

	/* The container's measure of its content counts the item's margin box at that size. */
	child->flex_hypothetical = item->size + item->frame + item->margin_start + item->margin_end;
	child->flex_contribution = child->flex_hypothetical;

	/*
	 * A row container being measured counts the item's max-content contribution: its width when it is given, else its content's
	 * width, kept to its base when it does not grow (or not above it when it does not shrink), then within its minimum and maximum.
	 * In a min-content measurement it counts the item's min-content contribution instead: its content's narrowest width.
	 */
	if (tree->measuring != 0 && row) {
		layout_unit content;
		layout_unit part;
		int keyword;
		int narrow;

		keyword = flex_counts_keyword(tree, child);
		narrow = tree->narrowest_level != 0 && tree->narrowest_level == tree->measuring;
		if (own->width.unit == CSS_UNIT_PX) {
			content = layout_from_px(own->width.value) - sizing;
		} else if (picture >= 0) {
			content = picture;
		} else if (keyword) {
			error = flex_keyword_contribution(tree, box, child, &content);
			if (error != 0)
				return error;
		} else if (narrow && css_length_relative(&own->width) && layout_replaced_compressible(child)) {
			content = flex_length(&own->width, 0) - sizing;
			if (content < 0)
				content = 0;
		} else if (narrow) {
			/* What the ratio gives from the height, or the content as narrow as it goes. */
			if (!child->replaced && own->aspect_ratio > 0.0f)
				error = layout_flex_item_width(tree, box, child, layout_min_content, &content);
			else
				error = flex_min_content(tree, box, child, &content);
			if (error != 0)
				return error;
		} else if (child->replaced && layout_replaced_picture(child) != NULL && css_length_relative(&own->width) &&
		    own->height.unit != CSS_UNIT_AUTO) {
			struct css_length saved_width;

			/* A picture's width that is a percentage of the row counts as auto: its ratio gives the width from its height. */
			saved_width = own->width;
			own->width.unit = CSS_UNIT_AUTO;
			error = layout_block(tree, child, box->width);
			own->width = saved_width;
			if (error != 0)
				return error;
			content = child->width;
		} else {
			error = layout_flex_item_width(tree, box, child, layout_max_content_unlimited, &content);
			if (error != 0)
				return error;
		}

		/*
		 * The base holds it, but not in the narrowest width of a row that wraps, and there a base that is the content's
		 * own does not: that content breaks its lines even in an item that does not shrink.
		 */
		part = content;
		if (!narrow || box->style->flex_wrap == CSS_FLEX_NOWRAP) {
			if (child->style->flex_grow <= 0 && part > item->base)
				part = item->base;
			if (child->style->flex_shrink <= 0 && part < item->base && (!narrow || given))
				part = item->base;
		}

		/* The limits hold it whatever the base is. */
		if (item->maximum >= 0 && part > item->maximum)
			part = item->maximum;
		if (part < item->minimum)
			part = item->minimum;
		child->flex_contribution = part + item->frame + item->margin_start + item->margin_end;
	}

	/* Succeeded: the item has its hypothetical size. */
	return 0;
}

/*
 * Grows unfrozen items from their bases, freezing a max-size violation and
 * redistributing the resulting leftover space until no item crosses a limit.
 */
static void
flex_grow(
	struct flex_item *items,
	size_t count,
	layout_unit available,
	layout_unit gap)
{
	layout_unit used;
	layout_unit remaining;
	layout_unit initial;
	layout_unit share;
	layout_unit target;
	int64_t total_violation;
	float total;
	float weight;
	size_t index;
	size_t round;
	int sign;

	/* Inflexible items and bases already above a maximum keep their hypothetical size. */
	for (index = 0; index < count; index++) {
		items[index].frozen = items[index].box->style->flex_grow <= 0 ||
		    items[index].base > items[index].size;
	}

	/* Each violation freezes at least one item, so the bounded loop terminates. */
	initial = 0;
	for (round = 0; round <= count; round++) {
		used = 0;
		total = 0;
		for (index = 0; index < count; index++) {
			used += items[index].frame + items[index].margin_start + items[index].margin_end;
			if (items[index].frozen) {
				used += items[index].size;
			} else {
				used += items[index].base;
				total += items[index].box->style->flex_grow;
			}
		}
		if (count > 1)
			used += gap * (layout_unit)(count - 1U);
		remaining = available - used;
		if (remaining <= 0 || total <= 0) {
			for (index = 0; index < count; index++) {
				if (!items[index].frozen) {
					items[index].size = items[index].base;
				if (items[index].size < items[index].minimum)
						items[index].size = items[index].minimum;
				if (items[index].maximum >= 0 && items[index].size > items[index].maximum)
						items[index].size = items[index].maximum;
				}
			}
			return;
		}

		/* Factors below one leave a proportional part of the first round's free space unused. */
		if (round == 0)
			initial = remaining;
		weight = total > 0 ? total : 1;
		if (total < 1 && (layout_unit)((float)initial * total) < remaining)
			remaining = (layout_unit)((float)initial * total);
		total_violation = 0;
		for (index = 0; index < count; index++) {
			if (items[index].frozen)
				continue;
			share = (layout_unit)((float)remaining * items[index].box->style->flex_grow / weight);
			target = items[index].base + share;
			items[index].size = target;
			items[index].violation = 0;
			if (items[index].size < items[index].minimum) {
				items[index].size = items[index].minimum;
				items[index].violation = 1;
			}
			if (items[index].maximum >= 0 && items[index].size > items[index].maximum) {
				items[index].size = items[index].maximum;
				items[index].violation = -1;
			}
			total_violation += (int64_t)items[index].size - target;
		}

		/* Freeze only the min or max violations that dominate this round. */
		if (total_violation == 0)
			return;
		sign = total_violation > 0 ? 1 : -1;
		for (index = 0; index < count; index++) {
			if (items[index].violation == sign)
				items[index].frozen = 1;
		}
	}
}

/*
 * Shrinks the items of a line that do not fit (CSS Flexbox 9.7): the
 * space missing is taken from the items that are not frozen, in
 * proportion to their flex-shrink times their base; an item that would go
 * below its minimum is held there and frozen, and the rest share what is
 * still missing, until no item goes below its minimum.
 */
static void
flex_shrink(
	struct flex_item *items,
	size_t count,
	layout_unit available,
	layout_unit gap)
{
	layout_unit used;
	layout_unit missing;
	layout_unit initial;
	layout_unit share;
	float factor;
	float total;
	float weight;
	size_t index;
	size_t round;
	int violated;

	/* Inflexible items and bases below a minimum keep their hypothetical size. */
	initial = 0;
	for (index = 0; index < count; index++) {
		items[index].frozen = items[index].box->style->flex_shrink <= 0 ||
		    items[index].base < items[index].size;
	}

	/* At most one round per item, as each round freezes one at least. */
	for (round = 0; round <= count; round++) {
		/* The space the frozen items take at their sizes and the others at their bases. */
		used = 0;
		total = 0;
		for (index = 0; index < count; index++) {
			used += items[index].frame + items[index].margin_start + items[index].margin_end;
			if (items[index].frozen) {
				used += items[index].size;
			} else {
				used += items[index].base;
				total += items[index].box->style->flex_shrink * (float)items[index].base;
			}
		}

		/* The gaps take room too, and the rest is what is missing. */
		if (count > 1)
			used += gap * (layout_unit)(count - 1U);
		missing = used - available;

		/* Enough room now, or nothing left that shrinks: the others keep their bases. */
		if (missing <= 0 || total <= 0) {
			for (index = 0; index < count; index++) {
				if (!items[index].frozen) {
					items[index].size = items[index].base;
				if (items[index].size < items[index].minimum)
						items[index].size = items[index].minimum;
				if (items[index].maximum >= 0 && items[index].size > items[index].maximum)
						items[index].size = items[index].maximum;
				}
			}

			/* The sizes stand. */
			return;
		}

		/* Factors that add up to less than one take only that part of the first round's missing space. */
		if (round == 0)
			initial = missing;
		factor = 0;
		for (index = 0; index < count; index++) {
			if (!items[index].frozen)
				factor += items[index].box->style->flex_shrink;
		}
		if (factor < 1.0f && (layout_unit)((float)initial * factor) < missing)
			missing = (layout_unit)((float)initial * factor);

		/* Each other item's part of the missing space; the ones below their minimums are held and frozen. */
		violated = 0;
		for (index = 0; index < count; index++) {
			if (items[index].frozen)
				continue;
			weight = items[index].box->style->flex_shrink * (float)items[index].base;
			share = (layout_unit)((float)missing * weight / total);
			items[index].size = items[index].base - share;
			if (items[index].size < items[index].minimum) {
				items[index].size = items[index].minimum;
				items[index].frozen = 1;
				violated = 1;
			}
			if (items[index].maximum >= 0 && items[index].size > items[index].maximum) {
				items[index].size = items[index].maximum;
				items[index].frozen = 1;
				violated = 1;
			}
		}

		/* No item held: the sizes stand. */
		if (!violated)
			return;
	}
}

/*
 * Finds the content widths that the keywords of a row item stand for: what
 * the item's ratio gives from its definite cross size (its own or the row's
 * stretch), or those of its content.  least may be NULL when it is not
 * wanted, as it costs a measurement.
 */
static int
flex_keyword_widths(
	struct layout_tree *tree,
	struct layout_box *container,
	struct layout_box *child,
	layout_unit *most,
	layout_unit *least)
{
	layout_unit cross;
	int error;

	/* A picture's are the width its ratio gives from the height it stretches to, or its natural width. */
	if (child->replaced) {
		error = flex_picture_main(tree, container, child, 1, most);
		if (error == 0 && *most >= 0) {
			if (least != NULL)
				*least = *most;
			return 0;
		}
		if (error != 0)
			return error;
		error = layout_max_content_unlimited(tree, child, most);
		if (error == 0 && least != NULL)
			error = flex_min_content(tree, container, child, least);
		return error;
	}

	/* Both are the width the ratio gives. */
	if (child->style->aspect_ratio > 0.0f) {
		error = flex_ratio_cross_size(tree, container, child, 1, &cross);
		if (error != 0)
			return error;
		if (cross >= 0) {
			*most = flex_ratio_main_size(child, 1, cross);
			if (least != NULL)
				*least = *most;
			return 0;
		}
	}

	/* The content's. */
	error = layout_content_widths(tree, child, most, least);
	return error;
}

/* Finds a row item's fit-content width: the room the item has in the row, but no more than its content takes without a limit and no less than its narrowest. */
static layout_unit
flex_fit_width(
	const struct flex_item *item,
	layout_unit available,
	layout_unit most,
	layout_unit least)
{
	layout_unit width;

	/* The room, held between the two. */
	width = available - item->frame - item->margin_start - item->margin_end;
	if (width > most)
		width = most;
	if (width < least)
		width = least;
	return width;
}

/*
 * Finds the content width that an item whose width is a keyword counts for
 * in a row whose own width is being measured, whatever its basis is: the
 * specification counts the basis, Chromium the keyword's width even when the
 * basis is zero or a percentage.
 */
static int
flex_keyword_contribution(
	struct layout_tree *tree,
	struct layout_box *container,
	struct layout_box *child,
	layout_unit *content)
{
	layout_unit least;
	int unit;
	int narrow;
	int error;

	/* fit-content is as narrow as the content in the row's narrowest width, and as wide in its widest. */
	unit = child->style->width.unit;
	narrow = 0;
	if (unit == CSS_UNIT_MIN_CONTENT)
		narrow = 1;
	if (unit == CSS_UNIT_FIT_CONTENT && tree->narrowest_level != 0 && tree->narrowest_level == tree->measuring)
		narrow = 1;

	/* The keyword's width. */
	if (narrow) {
		error = flex_keyword_widths(tree, container, child, content, &least);
		if (error == 0)
			*content = least;
	} else {
		error = flex_keyword_widths(tree, container, child, content, NULL);
	}
	if (error != 0)
		return error;

	/* A width the ratio gives is no narrower than the content of a box that shows its overflow. */
	if (child->style->aspect_ratio > 0.0f) {
		error = layout_ratio_floor(tree, child, content);
		if (error != 0)
			return error;
	}

	/* Succeeded: the item's contribution. */
	return 0;
}

/* Tells whether a row being measured counts an item by the keyword of its width. */
static int
flex_counts_keyword(
	const struct layout_tree *tree,
	const struct layout_box *child)
{
	int keyword;

	/* Only a box with content of its own and a keyword for its width. */
	keyword = layout_length_keyword(&child->style->width);
	if (child->replaced || !keyword)
		return 0;

	/* With a ratio, any keyword; without one, the widest width where the row's narrowest is measured (the rest is measured as the content is). */
	if (child->style->aspect_ratio > 0.0f)
		return 1;
	if (child->style->width.unit != CSS_UNIT_MAX_CONTENT)
		return 0;
	return tree->narrowest_level != 0 && tree->narrowest_level == tree->measuring;
}

/*
 * Tells whether a column's item counts at its own height, not the flexed
 * one: while a width is what is measured, when the item's width comes from
 * its content (or from its picture), which the flexed height must not reach
 * through the percentages and the ratios.  An item whose own ratio has a
 * height or a limit to work from keeps the flexed height.
 */
static int
flex_own_height(
	const struct layout_tree *tree,
	const struct layout_box *child)
{
	const struct css_style *style;
	int measures;

	/* Only in a measurement of the column's width. */
	measures = layout_measures_widths(tree);
	if (!measures)
		return 0;

	/* A picture's width comes from its height. */
	style = child->style;
	if (child->replaced)
		return style->width.unit == CSS_UNIT_AUTO;

	/* A width that is neither its content's nor the column's. */
	if (style->width.unit != CSS_UNIT_AUTO &&
	    style->width.unit != CSS_UNIT_MAX_CONTENT &&
	    style->width.unit != CSS_UNIT_FIT_CONTENT &&
	    style->width.unit != CSS_UNIT_STRETCH)
		return 0;

	/* A ratio with a height to work from. */
	if (style->aspect_ratio <= 0.0f)
		return 1;
	return style->height.unit == CSS_UNIT_AUTO && style->min_height.unit == CSS_UNIT_AUTO && style->max_height.unit == CSS_UNIT_NONE;
}

/*
 * Resolves a cross length of an item, in the box that box-sizing names, or
 * gives -1 when it is not definite.  Across a column a keyword is definite
 * too: it is the width of the content, whose height is what the ratio is to
 * give.
 */
static int
flex_ratio_cross_length(
	struct layout_tree *tree,
	const struct layout_box *container,
	struct layout_box *child,
	const struct css_length *length,
	layout_unit basis,
	int row,
	layout_unit *size)
{
	struct css_style *own;
	struct css_length height;
	layout_unit containing;
	layout_unit most;
	layout_unit least;
	layout_unit room;
	layout_unit frame;
	int keyword;
	int unit;
	int error;

	/* A stretch cross size resolves against a definite cross basis. */
	unit = length->unit;
	if (unit == CSS_UNIT_STRETCH) {
		if (basis < 0 || (!row && tree->measuring != 0 && container->style->width.unit != CSS_UNIT_PX)) {
			*size = -1;
			return 0;
		}
		if (row) {
			frame = child->border[CSS_TOP] + child->padding[CSS_TOP] + child->padding[CSS_BOTTOM] + child->border[CSS_BOTTOM];
			most = basis - child->margin[CSS_TOP] - child->margin[CSS_BOTTOM] - frame;
		} else {
			frame = child->border[CSS_LEFT] + child->padding[CSS_LEFT] + child->padding[CSS_RIGHT] + child->border[CSS_RIGHT];
			most = basis - child->margin[CSS_LEFT] - child->margin[CSS_RIGHT] - frame;
		}
		if (most < 0)
			most = 0;
		if (child->style->box_sizing == CSS_BOX_SIZING_BORDER)
			most += frame;
		*size = most;
		return 0;
	}

	/* A picture's content is as large as its own size makes it. */
	keyword = layout_length_keyword(length);
	if (child->replaced && keyword) {
		*size = flex_picture_keyword(child, row);
		return 0;
	}

	/* Any other length, and any of an item of another writing mode, whose width is not its content's inline size. */
	if (row || child->replaced || child->style->writing_mode != CSS_WRITING_HORIZONTAL_TB || !keyword) {
		*size = flex_ratio_definite_length(length, basis);
		return 0;
	}

	/* The frame, of the column's width (which is only the measuring one while that is measured, unless it is given). */
	containing = container->width;
	if (tree->measuring != 0 && container->style->width.unit != CSS_UNIT_PX)
		containing = 0;
	layout_box_model(child, containing);
	frame = child->border[CSS_LEFT] + child->padding[CSS_LEFT] + child->padding[CSS_RIGHT] + child->border[CSS_RIGHT];

	/* The widths of the content, measured with an automatic height. */
	own = layout_style_w(tree, child);
	if (own == NULL)
		return ENOMEM;
	height = own->height;
	own->height.unit = CSS_UNIT_AUTO;
	if (unit == CSS_UNIT_MAX_CONTENT)
		error = layout_content_widths(tree, child, &most, NULL);
	else
		error = layout_content_widths(tree, child, &most, &least);
	own->height = height;
	if (error != 0)
		return error;

	/* The measurement left the frame and the margins of its own room. */
	layout_box_model(child, containing);

	/* The one the keyword names: fit-content is the room of the column (while its width is measured, that is the measurement's, and leaves one of the two). */
	if (unit == CSS_UNIT_MIN_CONTENT)
		most = least;
	if (unit == CSS_UNIT_FIT_CONTENT) {
		room = container->width - frame - child->margin[CSS_LEFT] - child->margin[CSS_RIGHT];
		if (most > room)
			most = room;
		if (most < least)
			most = least;
	}

	/* The border box has the frame in it. */
	if (child->style->box_sizing == CSS_BOX_SIZING_BORDER)
		most += frame;
	*size = most;

	/* Succeeded: the length is definite. */
	return 0;
}

/*
 * Finds the size across that holds a picture with a limit (or a length) of its content there, in the box that box-sizing
 * names: the one it has by itself.  -1 for a picture without a size of its own, which takes the room it is given.
 */
static layout_unit
flex_picture_keyword(
	struct layout_box *child,
	int row)
{
	layout_unit width;
	layout_unit height;
	layout_unit size;

	/* A picture with only a ratio. */
	if (layout_replaced_fills(child))
		return -1;

	/* The size it has where no percentage is of anything; the box is left as it was. */
	width = child->width;
	height = child->height;
	layout_replaced_size(child, LAYOUT_MEASURE_ROOM, LAYOUT_MEASURE_ROOM, 0, 0);
	size = row ? child->height : child->width;
	child->width = width;
	child->height = height;

	/* The border box has the frame in it. */
	if (child->style->box_sizing == CSS_BOX_SIZING_BORDER && row)
		size += child->border[CSS_TOP] + child->padding[CSS_TOP] + child->padding[CSS_BOTTOM] + child->border[CSS_BOTTOM];
	else if (child->style->box_sizing == CSS_BOX_SIZING_BORDER)
		size += child->border[CSS_LEFT] + child->padding[CSS_LEFT] + child->padding[CSS_RIGHT] + child->border[CSS_RIGHT];
	return size;
}

/* Resolves only lengths whose percentage basis is definite. */
static layout_unit
flex_ratio_definite_length(
	const struct css_length *length,
	layout_unit basis)
{
	layout_unit resolved;

	/* Pixel lengths do not depend on a containing size. */
	if (length->unit == CSS_UNIT_PX) {
		resolved = layout_from_px(length->value);
		return resolved;
	}

	/* Percentages need a definite basis, including when that basis is zero. */
	if (!css_length_relative(length))
		return -1;

	/* An indefinite containing dimension cannot resolve this percentage. */
	if (basis < 0)
		return -1;

	/* Succeeded: includes the absolute term of a calculated percentage, which leaves no size below zero. */
	resolved = flex_length(length, basis);
	if (resolved < 0)
		resolved = 0;
	return resolved;
}

/* Finds the definite cross size, including an eligible single-line stretch, in the box that box-sizing names; -1 when there is none. */
static int
flex_ratio_cross_size(
	struct layout_tree *tree,
	const struct layout_box *container,
	struct layout_box *child,
	int row,
	layout_unit *size)
{
	const struct css_length *length;
	const struct css_length *minimum;
	const struct css_length *maximum;
	layout_unit basis;
	layout_unit cross;
	layout_unit frame;
	layout_unit limit;
	int first;
	int last;
	int align;
	int error;

	/* No size until one is found. */
	*size = -1;

	/* A row's cross percentages need the container's definite height. */
	length = &child->style->height;
	minimum = &child->style->min_height;
	maximum = &child->style->max_height;
	first = CSS_TOP;
	last = CSS_BOTTOM;
	basis = -1;
	if (row) {
		if (tree->containing_height_definite)
			basis = tree->containing_height;
	} else {
		/* A column's cross size uses the container's content width. */
		length = &child->style->width;
		minimum = &child->style->min_width;
		maximum = &child->style->max_width;
		first = CSS_LEFT;
		last = CSS_RIGHT;
		basis = container->width;
	}

	/* Intrinsic measurement does not establish a percentage or stretch basis, but a row's own definite height is one. */
	if (tree->measuring != 0) {
		basis = -1;
		if (row && container->style->height.unit == CSS_UNIT_PX && !container->height_indefinite) {
			basis = layout_from_px(container->style->height.value);
			if (container->style->box_sizing == CSS_BOX_SIZING_BORDER)
				basis -= container->border[CSS_TOP] + container->padding[CSS_TOP] + container->padding[CSS_BOTTOM] +
				    container->border[CSS_BOTTOM];
			if (basis < 0)
				basis = 0;
		}
	}

	/* A definite author-specified cross size needs no stretch inference. */
	error = flex_ratio_cross_length(tree, container, child, length, basis, row, &cross);
	if (error != 0)
		return error;
	frame = child->border[first] + child->padding[first] + child->padding[last] + child->border[last];
	if (cross < 0) {
		/* Only an automatic cross size can stretch. */
		if (length->unit != CSS_UNIT_AUTO)
			return 0;

		/* Multiple lines determine their cross sizes after main sizing. */
		if (container->style->flex_wrap != CSS_FLEX_NOWRAP)
			return 0;

		/* An indefinite container does not determine the item's cross size. */
		if (basis < 0)
			return 0;

		/* Non-stretch alignment uses a content-based cross size. */
		align = flex_align_of(container, child);
		if (align != CSS_ALIGN_STRETCH)
			return 0;

		/* Auto cross margins consume the line's space instead of stretching. */
		if (child->style->margin[first].unit == CSS_UNIT_AUTO)
			return 0;

		/* Either cross margin can prevent stretch. */
		if (child->style->margin[last].unit == CSS_UNIT_AUTO)
			return 0;

		/* Fit the margin box to the container, then express the sizing box. */
		cross = basis - child->margin[first] - child->margin[last];
		if (child->style->box_sizing == CSS_BOX_SIZING_CONTENT)
			cross -= frame;
	}

	/* The used cross size obeys a definite maximum. */
	error = flex_ratio_cross_length(tree, container, child, maximum, basis, row, &limit);
	if (error != 0)
		return error;
	if (limit >= 0) {
		if (cross > limit)
			cross = limit;
	}

	/* Its definite minimum wins over that maximum. */
	error = flex_ratio_cross_length(tree, container, child, minimum, basis, row, &limit);
	if (error != 0)
		return error;
	if (limit >= 0) {
		if (cross < limit)
			cross = limit;
	}

	/* Border-box sizing cannot make the content inside the frame negative. */
	if (child->style->box_sizing == CSS_BOX_SIZING_BORDER) {
		if (cross < frame)
			cross = frame;
	}

	/* Content-box sizes likewise stop at zero. */
	if (cross < 0)
		cross = 0;

	/* Succeeded: the definite cross size in the ratio's sizing box. */
	*size = cross;
	return 0;
}

/* Finds the content size on the main axis that a picture's ratio (its own, or its style's) gives from a definite cross size, or -1. */
static int
flex_picture_main(
	struct layout_tree *tree,
	const struct layout_box *container,
	struct layout_box *child,
	int row,
	layout_unit *size)
{
	layout_unit cross;
	float ratio;
	int error;
	int sideways;
	const struct img_bitmap *picture;

	/* The picture's own ratio, or none. */
	*size = -1;
	if (!child->replaced)
		return 0;
	ratio = 0.0f;
	picture = layout_replaced_picture(child);
	if (picture != NULL && picture->view_ratio > 0.0f)
		ratio = picture->view_ratio;
	else if (picture != NULL && picture->width > 0 && picture->height > 0 && (row || !picture->no_ratio))
		ratio = (float)picture->width / (float)picture->height;
	else if (picture == NULL && !layout_replaced_ratio(child, &ratio))
		ratio = 0.0f;

	/* The picture's own ratio is physical (layout_replaced_ratio's is turned already). */
	sideways = layout_replaced_sideways(child);
	if (sideways && picture != NULL && ratio > 0.0f)
		ratio = 1.0f / ratio;
	if (ratio <= 0.0f && child->style->aspect_ratio <= 0.0f)
		return 0;

	/* The cross size, in the box that box-sizing names. */
	error = flex_ratio_cross_size(tree, container, child, row, &cross);
	if (error != 0)
		return error;
	if (cross < 0)
		return 0;
	if (child->style->aspect_ratio > 0.0f && (!child->style->aspect_auto || ratio <= 0.0f)) {
		*size = flex_ratio_main_size(child, row, cross);
		return 0;
	}

	/* The picture's own ratio relates its content's sides. */
	if (child->style->box_sizing == CSS_BOX_SIZING_BORDER && row)
		cross -= child->border[CSS_TOP] + child->padding[CSS_TOP] + child->padding[CSS_BOTTOM] + child->border[CSS_BOTTOM];
	else if (child->style->box_sizing == CSS_BOX_SIZING_BORDER)
		cross -= child->border[CSS_LEFT] + child->padding[CSS_LEFT] + child->padding[CSS_RIGHT] + child->border[CSS_RIGHT];
	if (cross < 0)
		cross = 0;

	/* Succeeded: the other side of the content box. */
	*size = flex_ratio_apply(cross, ratio, row);
	return 0;
}

/* Converts a cross size to the main size a ratio of width to height gives, held within what a layout unit takes. */
static layout_unit
flex_ratio_apply(
	layout_unit cross,
	float ratio,
	int row)
{
	float units;

	/* The width from a height, or the height from a width. */
	if (row) {
		units = (float)cross * ratio;
	} else {
		units = (float)cross / ratio;
	}

	/* An extreme ratio gives more than an integer holds. */
	if (units >= (float)FLEX_RATIO_LIMIT)
		return FLEX_RATIO_LIMIT;

	/* Succeeded: returns the size in layout units. */
	return (layout_unit)units;
}

/* Converts the ratio box's cross size to its content size on the main axis. */
static layout_unit
flex_ratio_main_size(
	const struct layout_box *box,
	int row,
	layout_unit cross)
{
	layout_unit frame;
	layout_unit main;
	layout_unit back;
	int keyword;

	/* A ratio after auto applies to the content box whatever box-sizing says. */
	if (box->style->box_sizing == CSS_BOX_SIZING_BORDER && box->style->aspect_auto) {
		if (row) {
			frame = box->border[CSS_TOP] + box->padding[CSS_TOP] + box->padding[CSS_BOTTOM] + box->border[CSS_BOTTOM];
		} else {
			frame = box->border[CSS_LEFT] + box->padding[CSS_LEFT] + box->padding[CSS_RIGHT] + box->border[CSS_RIGHT];
		}
		cross -= frame;
		if (cross < 0)
			cross = 0;
	}

	/* Apply the preferred width-to-height ratio in the main-axis direction. */
	main = flex_ratio_apply(cross, box->style->aspect_ratio, row);

	/* A width that is a keyword is found again from the height, and must not come out less by the rounding: its content would break. */
	keyword = layout_length_keyword(&box->style->width);
	if (!row && !box->replaced && keyword) {
		back = flex_ratio_apply(main, box->style->aspect_ratio, 1);
		if (back < cross)
			main++;
	}

	/* Border-box ratios without auto include the main-axis frame in the converted size. */
	if (box->style->box_sizing == CSS_BOX_SIZING_BORDER && !box->style->aspect_auto) {
		if (row) {
			frame = box->border[CSS_LEFT] + box->padding[CSS_LEFT] + box->padding[CSS_RIGHT] + box->border[CSS_RIGHT];
		} else {
			frame = box->border[CSS_TOP] + box->padding[CSS_TOP] + box->padding[CSS_BOTTOM] + box->border[CSS_BOTTOM];
		}

		/* Leave only the content inside the main-axis frame. */
		main -= frame;
	}

	/* A frame larger than its ratio box leaves no content size. */
	if (main < 0)
		main = 0;

	/* Succeeded: returns the main-axis content size. */
	return main;
}

/* Computes a non-replaced ratio item's automatic main-axis minimum. */
static int
flex_ratio_minimum(
	struct layout_tree *tree,
	struct layout_box *container,
	struct flex_item *item,
	int row,
	layout_unit available)
{
	struct css_style *own;
	struct layout_box *child;
	const struct css_length *main_size;
	const struct css_length *cross_minimum;
	const struct css_length *cross_maximum;
	struct css_length saved_height;
	struct css_length saved_minimum;
	struct css_length saved_maximum;
	layout_unit least;
	layout_unit cross_basis;
	layout_unit cross_limit_min;
	layout_unit cross_limit_max;
	layout_unit preferred_cross;
	layout_unit preferred_main;
	layout_unit main_basis;
	layout_unit cross;
	layout_unit converted;
	layout_unit given;
	float saved_ratio;
	int overflow;
	int keyword;
	int measures;
	int error;

	/* Other items retain the existing intrinsic-size algorithm. */
	child = item->box;
	if (child->replaced)
		return 0;

	/* A box without a preferred ratio has no transferred size suggestion. */
	if (child->style->aspect_ratio <= 0.0f)
		return 0;

	/* Select the physical dimensions used by this flex axis. */
	main_size = &child->style->width;
	cross_minimum = &child->style->min_height;
	cross_maximum = &child->style->max_height;
	overflow = child->style->overflow_x;
	if (row) {
		/* An explicit main-axis minimum replaces the automatic minimum. */
		if (child->style->min_width.unit != CSS_UNIT_AUTO)
			return 0;
	} else {
		/* A column uses height as its main dimension. */
		if (child->style->min_height.unit != CSS_UNIT_AUTO)
			return 0;

		/* Read the column's width constraints as cross-axis constraints. */
		main_size = &child->style->height;
		cross_minimum = &child->style->min_width;
		cross_maximum = &child->style->max_width;
		overflow = child->style->overflow_y;
	}

	/* Scrollable overflow keeps the automatic minimum at zero. */
	if (overflow != CSS_OVERFLOW_VISIBLE) {
		if (overflow != CSS_OVERFLOW_CLIP)
			return 0;
	}

	/* Cross percentages resolve only against an established container size. */
	cross_basis = -1;
	if (tree->measuring == 0) {
		if (row) {
			/* A row needs the container's definite content height. */
			if (tree->containing_height_definite)
				cross_basis = tree->containing_height;
		} else {
			cross_basis = container->width;
		}
	}

	/* Intrinsic measurement does not make a percentage main size definite, but a column's height in pixels stays one. */
	main_basis = available;
	if (tree->measuring != 0 && (row || container->style->height.unit != CSS_UNIT_PX))
		main_basis = -1;

	/* Resolve author constraints before measurement temporarily changes style. */
	error = flex_ratio_cross_length(tree, container, child, cross_minimum, cross_basis, row, &cross_limit_min);
	if (error != 0)
		return error;
	error = flex_ratio_cross_length(tree, container, child, cross_maximum, cross_basis, row, &cross_limit_max);
	if (error != 0)
		return error;
	error = flex_ratio_cross_size(tree, container, child, row, &preferred_cross);
	if (error != 0)
		return error;
	preferred_main = flex_ratio_definite_length(main_size, main_basis);

	/* A keyword of a row's item with a definite cross size is the width the ratio gives (a row whose width is measured counts the content's instead). */
	keyword = layout_length_keyword(main_size);
	measures = layout_measures_widths(tree);
	if (row && keyword && !measures && preferred_cross >= 0) {
		preferred_main = flex_ratio_main_size(child, row, preferred_cross);
		if (child->style->box_sizing == CSS_BOX_SIZING_BORDER)
			preferred_main += item->frame;
	}

	own = layout_style_w(tree, child);
	if (own == NULL)
		return ENOMEM;

	/* Measure actual content without letting the ratio manufacture content. */
	saved_ratio = own->aspect_ratio;
	own->aspect_ratio = 0.0f;
	if (row) {
		/* Find the narrowest line the contents can occupy. */
		error = flex_min_content(tree, container, child, &least);
	} else {
		/* Keep the cross width while measuring the contents' natural height. */
		saved_height = own->height;
		saved_minimum = own->min_height;
		saved_maximum = own->max_height;
		own->height.unit = CSS_UNIT_AUTO;
		own->min_height.unit = CSS_UNIT_AUTO;
		own->max_height.unit = CSS_UNIT_NONE;

		/*
		 * Lay out the content with no preferred or constrained main size.
		 * Only the height is read, so the layout is asked for sizes and
		 * kept in the item's record.  A width being measured walks the
		 * content the box holds, which an answer from the record does not
		 * leave as a layout does, so the box is laid out then.
		 */
		if (tree->measuring == 0) {
			tree->sizing++;
			error = flex_item_layout(tree, child, 0, container->width, 0, NULL);
			tree->sizing--;
		} else {
			error = layout_block(tree, child, container->width);
		}
		least = child->height;
		own->height = saved_height;
		own->min_height = saved_minimum;
		own->max_height = saved_maximum;
	}

	/* Restore author style even when the measurement failed. */
	own->aspect_ratio = saved_ratio;
	if (error != 0)
		return error;

	/* The width of the content, read once the item has its own style back. */
	if (!row)
		flex_memo_keep_inner(tree, child);

	/*
	 * A column item's height that is a keyword is the one the ratio gives,
	 * whatever the content: so Chromium has it, where the specification's
	 * automatic minimum would be the content's height (a keyword is not a
	 * definite size).
	 */
	if (!row && keyword && preferred_cross >= 0)
		least = 0;

	/* A definite cross maximum caps the content suggestion through the ratio. */
	if (cross_limit_max >= 0) {
		cross = cross_limit_max;
		converted = flex_ratio_main_size(child, row, cross);
		if (least > converted)
			least = converted;
	}

	/* A definite cross minimum wins over the cross maximum. */
	if (cross_limit_min >= 0) {
		cross = cross_limit_min;
		converted = flex_ratio_main_size(child, row, cross);
		if (least < converted)
			least = converted;
	}

	/* Non-replaced content cannot shrink below a definite cross size's ratio. */
	if (preferred_cross >= 0) {
		cross = preferred_cross;

		/* Respect a definite maximum before applying the stronger minimum. */
		if (cross_limit_max >= 0) {
			given = cross_limit_max;
			if (cross > given)
				cross = given;
		}

		/* An author-specified minimum can exceed the specified cross size. */
		if (cross_limit_min >= 0) {
			given = cross_limit_min;
			if (cross < given)
				cross = given;
		}

		/* Choose the larger content or transferred suggestion. */
		converted = flex_ratio_main_size(child, row, cross);
		if (least < converted)
			least = converted;
	}

	/* A definite preferred main size caps both suggestions. */
	if (preferred_main >= 0) {
		given = preferred_main;

		/* Preferred main sizes include the frame under border-box sizing. */
		if (own->box_sizing == CSS_BOX_SIZING_BORDER)
			given -= item->frame;

		/* Honor the author's smaller preferred size. */
		if (least > given)
			least = given;
	}

	/* A definite main maximum also caps the automatic minimum. */
	if (item->maximum >= 0) {
		if (least > item->maximum)
			least = item->maximum;
	}

	/* Publish the floor before hypothetical sizing; basis zero is not a cap. */
	if (least > item->minimum)
		item->minimum = least;

	/* The legacy shrink-only pass must not replace the ratio-aware minimum. */
	item->auto_minimum = 0;

	/* Succeeded: the item has its content-based automatic minimum. */
	return 0;
}

/*
 * Finds the automatic minimum size of every item given: the content's
 * min-content width (a column's content height), or the size given when
 * that is smaller, within the maximum.
 */
static int
flex_auto_minimums(
	struct layout_tree *tree,
	struct layout_box *box,
	int row,
	struct flex_item *items,
	size_t count,
	layout_unit available)
{
	size_t index;
	int error;

	/* Each item on its own, in the order of the line. */
	for (index = 0; index < count; index++) {
		error = flex_auto_minimum(tree, box, &items[index], row, available);
		if (error != 0)
			return error;
	}

	/* Succeeded: the minimums are known. */
	return 0;
}

/*
 * Finds the automatic minimum sizes of the items of a line about to be
 * flexed.  An item whose minimum cannot matter unless the line shrinks
 * (flex_minimum_idle()) is left unmeasured, as measuring lays its content
 * out once more, and is measured after all when the line does shrink.
 *
 * In the arithmetic of the line, a minimum left out changes neither a size
 * nor the growing.  It would be the given size at most, and the item is
 * that large already, so it is not raised.  Growing starts at the base: a
 * base no smaller than the given size stays above the minimum, and a
 * smaller one was raised to the item's size by another minimum, which is
 * then no smaller than the given size and holds the item instead.
 *
 * Measuring also leaves its narrow layout in the boxes below the item, so
 * leaving it out needs that no later layout reads what it has not laid out
 * or measured itself: a kept content width counts only under the sizes it
 * was measured under (layout_max_content()), and a picture's narrowest
 * width comes from its natural size, not from its last layout
 * (flex_min_content()).
 */
static int
flex_line_minimums(
	struct layout_tree *tree,
	struct layout_box *box,
	int row,
	struct flex_item *items,
	size_t count,
	layout_unit available,
	layout_unit gap)
{
	layout_unit used;
	size_t index;
	size_t left;
	int error;

	/* Without a definite main size the line does not flex, and every minimum is found as it is. */
	if (available < 0)
		return flex_auto_minimums(tree, box, row, items, count, available);

	/* The items whose minimum can raise their size, in the order of the line. */
	left = 0;
	for (index = 0; index < count; index++) {
		items[index].minimum_left = flex_minimum_idle(&items[index], row, available);
		if (items[index].minimum_left) {
			left++;
			continue;
		}

		/* This one is measured now. */
		error = flex_auto_minimum(tree, box, &items[index], row, available);
		if (error != 0)
			return error;
	}

	/* No item was left out. */
	if (left == 0)
		return 0;

	/* The space the items take, their sizes now what they are flexed from (as the flexing counts it). */
	used = flex_line_used(items, count, gap);

	/* A line that fits does not shrink, and nothing reads the minimums left out. */
	if (used <= available)
		return 0;

	/* A line that shrinks is held at the minimums of all of its items. */
	for (index = 0; index < count; index++) {
		if (!items[index].minimum_left)
			continue;

		/* The minimum left out above. */
		error = flex_auto_minimum(tree, box, &items[index], row, available);
		if (error != 0)
			return error;
	}

	/* Succeeded: the minimums that the flexing reads are known. */
	return 0;
}

/* Adds up the room a line's items take at their sizes, with their frames, their margins and the gaps between them. */
static layout_unit
flex_line_used(
	const struct flex_item *items,
	size_t count,
	layout_unit gap)
{
	layout_unit used;
	size_t index;

	/* The items' margin boxes. */
	used = 0;
	for (index = 0; index < count; index++)
		used += items[index].size + items[index].frame + items[index].margin_start + items[index].margin_end;

	/* The gaps between them. */
	if (count > 1)
		used += gap * (layout_unit)(count - 1U);

	/* The room the line takes. */
	return used;
}

/*
 * Tells whether an item's automatic minimum matters only to a line that
 * shrinks: its main size is given, which caps the minimum, and the item is
 * at least that large already.
 *
 * A flex-basis or a maximum that makes the item smaller than its given
 * size fails the comparison, as does a percentage or a calculation without
 * a size to resolve against.  An explicit minimum, content that scrolls and
 * a preferred ratio have no automatic minimum left to find here.
 */
static int
flex_minimum_idle(
	const struct flex_item *item,
	int row,
	layout_unit available)
{
	layout_unit given;

	/* Only an automatic minimum is measured at all. */
	if (!item->auto_minimum)
		return 0;

	/* A replaced item's minimum comes from its picture without a layout: nothing is saved. */
	if (item->box->replaced)
		return 0;

	/* Without a given size the content decides the minimum. */
	if (!flex_given_size(item, row, available, &given))
		return 0;

	/* An item smaller than its given size can still be raised to its content. */
	if (item->size < given)
		return 0;

	/* The minimum can only hold the item when it shrinks. */
	return 1;
}

/*
 * Resolves the main size an item's style gives it, as a content size, which
 * caps its automatic minimum.  Returns 0 when it gives none that is
 * definite.
 */
static int
flex_given_size(
	const struct flex_item *item,
	int row,
	layout_unit available,
	layout_unit *given)
{
	const struct layout_box *child;
	const struct css_length *size;
	layout_unit resolved;

	/* The size along the main axis. */
	child = item->box;
	size = &child->style->height;
	if (row)
		size = &child->style->width;

	/* A length in pixels stands by itself; a relative one needs the container's size. */
	if (size->unit == CSS_UNIT_PX) {
		resolved = layout_from_px(size->value);
	} else if (css_length_relative(size) && available >= 0) {
		resolved = layout_length_percent(available, size);

		/* A compressible control counts the percentage of its width as zero. */
		if (row && child->control != DOM_CONTROL_NONE && layout_replaced_compressible(child))
			resolved = layout_from_px(size->offset);
	} else {
		return 0;
	}

	/* A border-box size holds the frame too. */
	if (child->style->box_sizing == CSS_BOX_SIZING_BORDER)
		resolved -= item->frame;

	/* Succeeded: the size is definite. */
	*given = resolved;
	return 1;
}

/*
 * Finds the automatic minimum of one item and raises its size to it.
 *
 * It writes the item, its box and what is below it, and nothing of the
 * other items.  Of the container it writes only what laying an item out
 * does: that its record and those above it no longer hold
 * (layout_memo_touch()), and, when an anonymous item gets its first line
 * store, the next spare store of the container's element
 * (layout_reuse_store()).
 */
static int
flex_auto_minimum(
	struct layout_tree *tree,
	struct layout_box *box,
	struct flex_item *item,
	int row,
	layout_unit available)
{
	struct layout_profile *profile;
	struct layout_box *child;
	int64_t began;
	layout_unit least;
	layout_unit given;
	layout_unit picture;
	int measuring_only;
	int error;

	/* Only an automatic minimum is found. */
	if (!item->auto_minimum)
		return 0;
	child = item->box;

	/* Size containment gives a zero content-based minimum size, ignoring contain-intrinsic-size. */
	if ((!child->replaced || child->control == DOM_CONTROL_NONE) && (layout_containment(child) & 1U) != 0)
		return 0;

	/* A row line without a definite size does not flex (a column's minimums always hold). */
	measuring_only = row && available < 0;

	/* With no room to flex in, only an item whose basis is its own gets its size raised to its content's narrowest. */
	if (measuring_only && (child->style->flex_basis.unit == CSS_UNIT_AUTO || child->style->flex_basis.unit == CSS_UNIT_CONTENT))
		return 0;

	/*
	 * A picture's content size suggestion is its ratio applied to a definite cross size.  It is found before the
	 * content is measured, which leaves the item with the paddings and the margins of the measuring room, where a
	 * percentage is nothing.
	 */
	error = flex_picture_main(tree, box, child, row, &picture);
	if (error != 0)
		return error;

	/* The content's narrowest width, or a column item's content height at the container's width. */
	profile = layout_profile_current();
	began = layout_profile_start(profile);
	if (row)
		error = flex_min_content(tree, box, child, &least);
	else if (flex_across(box, child))
		error = flex_across_height(tree, box, child, 0, &least);
	else
		error = flex_content_height(tree, box, child, &least);
	layout_profile_add(profile, LAYOUT_PROFILE_M2, began);
	if (error != 0)
		return error;

	/* The picture's suggestion takes the place of the measured size. */
	if (picture >= 0)
		least = picture;

	/* A given size that is smaller is the minimum instead. */
	if (flex_given_size(item, row, available, &given)) {
		if (given < least)
			least = given;
	}

	/* Within the maximum, and in a row never above the base the item would shrink from. */
	if (item->maximum >= 0 && least > item->maximum)
		least = item->maximum;
	if (least > item->minimum)
		item->minimum = least;

	/* The hypothetical size holds the minimum. */
	if (item->size < item->minimum) {
		item->size = item->minimum;
		child->flex_hypothetical = item->size + item->frame + item->margin_start + item->margin_end;
		if (child->flex_contribution < child->flex_hypothetical)
			child->flex_contribution = child->flex_hypothetical;
	}

	/* Succeeded: the item's minimum is known. */
	return 0;
}

/* Tells whether an item's lines run across the ones of its container (one turned with a vertical container is in its coordinates already). */
static int
flex_across(
	const struct layout_box *box,
	const struct layout_box *child)
{
	/* A vertical item of a horizontal container; a picture has its own size. */
	return !child->replaced && !child->turned && box->style->writing_mode == CSS_WRITING_HORIZONTAL_TB &&
	    child->style->writing_mode != CSS_WRITING_HORIZONTAL_TB;
}

/* Measures the content height of a column's item whose lines run down the column, with some room for them. */
static int
flex_across_height(
	struct layout_tree *tree,
	struct layout_box *box,
	struct layout_box *child,
	layout_unit room,
	layout_unit *height)
{
	layout_unit saved_height;
	int saved_definite;
	int error;

	/* The room takes the place of the column's height. */
	saved_height = tree->containing_height;
	saved_definite = tree->containing_height_definite;
	tree->containing_height = room;
	tree->containing_height_definite = 1;
	error = flex_content_height(tree, box, child, height);
	tree->containing_height = saved_height;
	tree->containing_height_definite = saved_definite;

	/* Succeeded or failed: the column's height is its own again. */
	return error;
}

/* Tells whether a column's item is as wide as its content where its height is measured, rather than as the container. */
static int
flex_column_shrinks(
	const struct layout_box *box,
	const struct layout_box *child)
{
	const struct css_style *style;

	/* A width of its own is the width it has. */
	style = child->style;
	if (style->width.unit != CSS_UNIT_AUTO)
		return 0;

	/* The lines of a wrapping container get their widths only after the items' heights have broken them. */
	if (box->style->flex_wrap != CSS_FLEX_NOWRAP)
		return 1;

	/* An item that does not stretch across, or whose margin takes the free room instead. */
	if (flex_align_of(box, child) != CSS_ALIGN_STRETCH)
		return 1;
	return style->margin[CSS_LEFT].unit == CSS_UNIT_AUTO || style->margin[CSS_RIGHT].unit == CSS_UNIT_AUTO;
}

/*
 * Measures a column item's content height: the item laid out at the
 * container's width with its height, minimum and maximum auto (its
 * content-based minimum height), and its style put back.
 */
static int
flex_content_height(
	struct layout_tree *tree,
	struct layout_box *box,
	struct layout_box *child,
	layout_unit *height)
{
	struct css_style *own;
	struct css_length saved_height;
	struct css_length saved_minimum;
	struct css_length saved_maximum;
	const struct css_style *style;
	uint64_t hash;
	uint32_t key;
	layout_unit measured;
	int heightless;
	int stretch;
	int usable;
	int error;

	/* What the measure reads of the item's style besides the height it leaves out: the width, the sides across, and the box. */
	style = child->style;
	stretch = !child->replaced && style->writing_mode == box->style->writing_mode && flex_column_shrinks(box, child);
	/*
	 * With its own heights left out, a block or flex item that is not replaced and has no columns reads no height
	 * of its container: what is inside it sees its own height.  A vertical item, or one turned for a vertical
	 * container, reads its container's height as the length of its lines.
	 */
	heightless = tree->logical_mode == CSS_WRITING_HORIZONTAL_TB && style->writing_mode == CSS_WRITING_HORIZONTAL_TB &&
	    !child->replaced && style->column_count == 0 && !layout_multicol_wanted(child) &&
	    (style->display == CSS_DISPLAY_BLOCK || style->display == CSS_DISPLAY_FLEX || style->display == CSS_DISPLAY_LIST_ITEM);
	hash = flex_memo_context(tree, child, stretch, box->width, heightless);
	hash = flex_hash(hash, &child->height_indefinite, sizeof(child->height_indefinite));
	hash = flex_hash(hash, &style->width, sizeof(style->width));
	hash = flex_hash(hash, &style->min_width, sizeof(style->min_width));
	hash = flex_hash(hash, &style->max_width, sizeof(style->max_width));
	hash = flex_hash(hash, &style->margin[CSS_LEFT], sizeof(style->margin[CSS_LEFT]));
	hash = flex_hash(hash, &style->margin[CSS_RIGHT], sizeof(style->margin[CSS_RIGHT]));
	hash = flex_hash(hash, &style->padding[CSS_LEFT], sizeof(style->padding[CSS_LEFT]));
	hash = flex_hash(hash, &style->padding[CSS_RIGHT], sizeof(style->padding[CSS_RIGHT]));
	hash = flex_hash(hash, &style->border_width[CSS_LEFT], sizeof(style->border_width[CSS_LEFT]));
	hash = flex_hash(hash, &style->border_width[CSS_RIGHT], sizeof(style->border_width[CSS_RIGHT]));
	hash = flex_hash(hash, &style->border_style[CSS_LEFT], sizeof(style->border_style[CSS_LEFT]));
	hash = flex_hash(hash, &style->border_style[CSS_RIGHT], sizeof(style->border_style[CSS_RIGHT]));
	hash = flex_hash(hash, &style->box_sizing, sizeof(style->box_sizing));
	key = (uint32_t)hash;

	/* The same item measured again in this layout at the same width, with the same things given. */
	usable = flex_memo_usable(tree, child);
	if (usable && child->content_serial == tree->serial && child->content_epoch == tree->memo_epoch && child->content_container == box->width &&
	    child->content_stretch == (unsigned char)stretch && child->content_key == key && !layout_memo_verifying()) {
		*height = child->content_height;
		layout_trace_operation(tree, child, LAYOUT_TRACE_KEPT, box->width, FLEX_KEPT_HEIGHT);
		return 0;
	}

	own = layout_style_w(tree, child);
	if (own == NULL)
		return ENOMEM;

	/* The height left to the content. */
	saved_height = own->height;
	saved_minimum = own->min_height;
	saved_maximum = own->max_height;
	own->height.unit = CSS_UNIT_AUTO;
	own->min_height.unit = CSS_UNIT_AUTO;
	own->max_height.unit = CSS_UNIT_NONE;
	tree->sizing++;
	error = flex_item_layout(tree, child, stretch, box->width, 0, NULL);
	tree->sizing--;
	measured = child->height;
	own->height = saved_height;
	own->min_height = saved_minimum;
	own->max_height = saved_maximum;
	if (error == 0)
		flex_memo_keep_inner(tree, child);
	if (error == 0 && usable) {
		if (child->content_serial == tree->serial && child->content_epoch == tree->memo_epoch && child->content_container == box->width &&
		    child->content_stretch == (unsigned char)stretch && child->content_key == key &&
		    child->content_height != measured)
			fprintf(stderr, "layout memo: a content height left out differs (%d, measured %d)\n",
			    (int)child->content_height, (int)measured);
		child->content_serial = tree->serial;
		child->content_epoch = tree->memo_epoch;
		child->content_container = box->width;
		child->content_height = measured;
		child->content_key = key;
		child->content_stretch = (unsigned char)stretch;
	}
	*height = measured;
	return error;
}

/*
 * Measures a box's min-content width: its content laid out with a line at
 * every opportunity (as the intrinsic min-content width is measured).
 */
static int
flex_min_content(
	struct layout_tree *tree,
	struct layout_box *container,
	struct layout_box *box,
	layout_unit *width)
{
	struct css_style *own;
	struct css_length given;
	int (*measure)(struct layout_tree *, struct layout_box *, layout_unit *);
	int error;

	/* A replaced box's content is as wide as its natural size and its height make it, whatever width it was last laid out at. */
	*width = 0;
	if (box->replaced) {
		error = flex_content_basis(tree, container, box, 1, width);

		/* A picture with only a ratio is as wide as the container, once that has a width. */
		if (error == 0 && tree->measuring == 0 && layout_replaced_fills(box)) {
			own = layout_style_w(tree, box);
			if (own == NULL)
				return ENOMEM;
			given = own->width;
			own->width.unit = CSS_UNIT_AUTO;
			layout_box_model(box, container->width);
			layout_replaced_size(box, container->width, container->width, tree->containing_height, tree->containing_height_definite);
			own->width = given;
			*width = box->width;
		}
		return error;
	}

	/*
	 * The content at no width, with an auto width, while the tree measures (kept in the box once measured).  A turned
	 * item's lines run across this axis: its narrowest width here is the block size its orthogonal measurement gives.
	 */
	measure = layout_narrowest;
	if (box->turned)
		measure = layout_min_content;
	if (container->style->flex_direction == CSS_FLEX_ROW || container->style->flex_direction == CSS_FLEX_ROW_REVERSE)
		error = layout_flex_item_width(tree, container, box, measure, width);
	else
		error = layout_narrowest(tree, box, width);
	if (error != 0)
		return error;

	/* Succeeded: the widest thing that could not be broken. */
	return 0;
}

/*
 * Shares a line's free space among its items: growing by flex-grow when
 * there is room, shrinking by flex-shrink weighted by the basis when there
 * is too little (redistributing after an item reaches its limit), then giving what is left
 * to auto margins.  Without a definite main size nothing flexes.
 */
static void
flex_resolve(
	struct flex_item *items,
	size_t count,
	layout_unit available,
	layout_unit gap)
{
	layout_unit used;
	layout_unit free_space;
	layout_unit share;
	size_t index;
	int autos;

	/* The space the items take as they are. */
	used = flex_line_used(items, count, gap);
	if (available < 0)
		return;
	free_space = available - used;

	/* A clamped item freezes and the rest share its leftover space. */
	if (free_space > 0)
		flex_grow(items, count, available, gap);

	/* Too little room: the items shrink in proportion to their factors times their bases, those held at their minimums frozen. */
	if (free_space < 0)
		flex_shrink(items, count, available, gap);

	/* What is still free goes to the auto margins. */
	used = 0;
	autos = 0;
	for (index = 0; index < count; index++) {
		used += items[index].size + items[index].frame + items[index].margin_start + items[index].margin_end;
		autos += items[index].auto_start + items[index].auto_end;
	}

	/* The gaps between the items take room too. */
	if (count > 1)
		used += gap * (layout_unit)(count - 1U);
	free_space = available - used;
	if (free_space <= 0 || autos == 0)
		return;

	/* Each auto margin takes an equal part. */
	share = free_space / autos;
	for (index = 0; index < count; index++) {
		if (items[index].auto_start)
			items[index].margin_start += share;
		if (items[index].auto_end)
			items[index].margin_end += share;
	}
}

/*
 * Lays an item out as a block at its final main size, with its style's
 * sizes and margins as they were afterwards: the next layout of the item
 * (the real one after a measurement, or the next line's) starts from its
 * own style again, not from the size this one gave it.
 */
static int
flex_lay_item(
	struct layout_tree *tree,
	struct layout_box *box,
	struct flex_item *item,
	int row)
{
	struct css_style *own;
	struct flex_sizes saved;
	struct layout_box *child;
	float ratio;
	int error;

	/* Keeps the style's sizes and margins, which the layout at the flexed size overrides. */
	child = item->box;
	own = layout_style_w(tree, child);
	if (own == NULL)
		return ENOMEM;
	saved.box_sizing = own->box_sizing;
	saved.width = own->width;
	saved.min_width = own->min_width;
	saved.max_width = own->max_width;
	saved.height = own->height;
	saved.min_height = own->min_height;
	saved.max_height = own->max_height;
	ratio = own->aspect_ratio;
	memcpy(saved.margin, own->margin, sizeof(saved.margin));

	/* The layout at the flexed size (a column gives a table its height with the captions, unless the table counts at its own height). */
	child->table_wrapper_height = !row && !flex_own_height(tree, child) &&
	    (own->display == CSS_DISPLAY_TABLE || own->display == CSS_DISPLAY_INLINE_TABLE);
	error = flex_lay_sized(tree, box, item, row);
	child->table_wrapper_height = 0;
	child->height_indefinite = 0;

	/* The style is the item's own again, whatever the layout reported. */
	own->box_sizing = saved.box_sizing;
	own->width = saved.width;
	own->min_width = saved.min_width;
	own->max_width = saved.max_width;
	own->height = saved.height;
	own->min_height = saved.min_height;
	own->max_height = saved.max_height;
	own->aspect_ratio = ratio;
	memcpy(own->margin, saved.margin, sizeof(saved.margin));

	/* Reports an item that could not be laid out. */
	if (error != 0)
		return error;
	flex_memo_keep_inner(tree, child);

	/* Succeeded: the item is laid out at its size. */
	return 0;
}

/*
 * Tells whether an item's first layout is asked only for its sizes: the item
 * is sure to be laid out again at its line's cross size (flex_relay_cross).  A
 * row's item is, as it is stretched to the line's height or has a percentage of
 * the height of a container of one line; so is an item of a wrapping column
 * that is stretched to the line's width.  The stretch of a row then leaves its
 * layout out only of a box that is neither sized nor hollow
 * (flex_relay_cross_item), and the other two leave none out, so an item asked
 * for its sizes is laid out in full there.  Any other item is laid out in full
 * at once.
 */
static int
flex_lays_for_sizes(
	const struct layout_tree *tree,
	const struct layout_box *box,
	const struct layout_box *child,
	int row)
{
	const struct css_style *style;
	int relative;
	int usable;
	int align;

	/* A column of one line lays its items out once; the others only when laid out for their content: nothing asking only for sizes or a width, no columns, no replay off. */
	if (!row && box->style->flex_wrap == CSS_FLEX_NOWRAP)
		return 0;
	if (tree->sizing != 0 || tree->measuring != 0 || tree->in_columns != 0 || tree->replay_off != 0)
		return 0;

	/* Only an item the record holds, which is not a picture. */
	if (child->replaced)
		return 0;
	usable = flex_memo_usable(tree, child);
	if (!usable)
		return 0;

	/* A percentage of the height of a container of one line is laid out at that height, whatever its alignment (flex_relay_cross_item). */
	style = child->style;
	relative = css_length_relative(&style->height);
	if (row && relative && box->style->flex_wrap == CSS_FLEX_NOWRAP && box->style->height.unit == CSS_UNIT_PX)
		return 1;

	/* Only an item stretched across is laid out again. */
	align = flex_align_of(box, child);
	if (align != CSS_ALIGN_STRETCH)
		return 0;

	/* Stretched to the width of a column's line: an auto width, and no auto margin that takes the room instead. */
	if (!row) {
		if (style->width.unit != CSS_UNIT_AUTO)
			return 0;
		if (style->margin[CSS_LEFT].unit == CSS_UNIT_AUTO || style->margin[CSS_RIGHT].unit == CSS_UNIT_AUTO)
			return 0;
		return 1;
	}

	/* Stretched to the height of a row's line: an auto height, and no auto margin that takes the room instead. */
	if (style->height.unit != CSS_UNIT_AUTO)
		return 0;
	if (style->margin[CSS_TOP].unit == CSS_UNIT_AUTO || style->margin[CSS_BOTTOM].unit == CSS_UNIT_AUTO)
		return 0;

	/* Succeeded: it is laid out again at the line's height. */
	return 1;
}

/*
 * Tells whether the main size of a column is definite for its items: a height
 * in pixels is, unless the column is itself an item that its container gave
 * that height by the content; and so is the height of a column with a ratio,
 * but not while a width is measured, which goes by the content.
 */
static int
flex_main_definite(
	const struct layout_tree *tree,
	const struct layout_box *box)
{
	int measures;

	/* A ratio makes the height. */
	measures = layout_measures_widths(tree);
	if (box->style->aspect_ratio > 0.0f && !measures)
		return 1;

	/* Any other height but one in pixels goes by the content. */
	if (box->style->height.unit != CSS_UNIT_PX)
		return 0;

	/* So does one the column was given as an item, unless it is of a ratio. */
	if (box->height_indefinite && box->style->aspect_ratio <= 0.0f)
		return 0;

	/* Succeeded: the height stands whatever the items are. */
	return 1;
}

/*
 * Lays an item out as a block at its final main size: its width (a row's
 * item) or height (a column's) set to that size, its main-axis margins to
 * the shared ones; a column's item that does not stretch shrinks to fit.
 */
static int
flex_lay_sized(
	struct layout_tree *tree,
	struct layout_box *box,
	struct flex_item *item,
	int row)
{
	struct css_style *own;
	struct layout_box *child;
	struct flex_final final;
	layout_unit size;
	int measured;
	int align;
	int measures;
	int definite;
	int error;

	/*
	 * The flexed size is the content box's and its limits are applied
	 * already.  Keep the item's box sizing so that its untouched cross
	 * size retains the author's meaning; express the main size as a border
	 * box when that is what layout_block will consume.
	 */
	child = item->box;
	own = layout_style_w(tree, child);
	if (own == NULL)
		return ENOMEM;
	size = item->size;
	if (own->box_sizing == CSS_BOX_SIZING_BORDER && row)
		size += item->frame;

	/*
	 * A column's item is laid out in the container's width, which resolves its percentages of padding
	 * even where a measurement counted them as none: the frame added is the one its layout takes off.
	 */
	if (own->box_sizing == CSS_BOX_SIZING_BORDER && !row)
		size += child->border[CSS_TOP] + flex_length(&own->padding[CSS_TOP], box->width) +
		    flex_length(&own->padding[CSS_BOTTOM], box->width) + child->border[CSS_BOTTOM];
	final.size = item->size;
	final.margin_start = item->margin_start;
	final.margin_end = item->margin_end;

	/* A row's item: its width and its horizontal margins. */
	if (row) {
		own->width.unit = CSS_UNIT_PX;
		own->width.value = layout_to_px(size);
		own->width.offset = 0;
		own->min_width.unit = CSS_UNIT_PX;
		own->min_width.value = 0;
		own->max_width.unit = CSS_UNIT_NONE;
		own->margin[CSS_LEFT].unit = CSS_UNIT_PX;
		own->margin[CSS_LEFT].value = layout_to_px(item->margin_start);
		own->margin[CSS_LEFT].offset = 0;
		own->margin[CSS_RIGHT].unit = CSS_UNIT_PX;
		own->margin[CSS_RIGHT].value = layout_to_px(item->margin_end);
		own->margin[CSS_RIGHT].offset = 0;
		tree->replay_lead = 1;
		error = flex_item_layout(tree, child, 0, box->width, 0, NULL);
		tree->replay_lead = 0;
		return error;
	}

	/* A column's item: its height, its vertical margins, and its width by its alignment. */
	/* The item's main size is definite in a container without a definite one only when its basis is a length (its height when the basis is auto). */
	definite = flex_main_definite(tree, box);
	child->height_indefinite = !definite &&
	    !(own->flex_basis.unit == CSS_UNIT_PX ||
	    (own->flex_basis.unit == CSS_UNIT_AUTO && own->height.unit == CSS_UNIT_PX));

	/* While a width is what is measured the item may count at its own height; its ratio then has nothing to carry over (a picture's still relates its sides). */
	measured = flex_own_height(tree, child);
	if (measured) {
		child->height_indefinite = 0;
		if (!child->replaced)
			own->aspect_ratio = 0.0f;
	} else {
		own->height.unit = CSS_UNIT_PX;
		own->height.value = layout_to_px(size);
		own->min_height.unit = CSS_UNIT_PX;
		own->min_height.value = 0;
		own->max_height.unit = CSS_UNIT_NONE;
	}
	own->margin[CSS_TOP].unit = CSS_UNIT_PX;
	own->margin[CSS_TOP].value = layout_to_px(item->margin_start);
	own->margin[CSS_TOP].offset = 0;
	own->margin[CSS_BOTTOM].unit = CSS_UNIT_PX;
	own->margin[CSS_BOTTOM].value = layout_to_px(item->margin_end);
	own->margin[CSS_BOTTOM].offset = 0;
	align = flex_align_of(box, child);

	/*
	 * An orthogonal item's physical width is its block size: a stretch makes it as wide as the container (not while the
	 * container's own width is measured, which is no width to fill).
	 */
	measures = layout_measures_widths(tree);
	if (!measures && box->width < LAYOUT_MEASURE_ROOM && align == CSS_ALIGN_STRETCH && box->style->flex_wrap == CSS_FLEX_NOWRAP && own->width.unit == CSS_UNIT_AUTO &&
	    !child->replaced && (own->writing_mode == CSS_WRITING_HORIZONTAL_TB) !=
	    (box->style->writing_mode == CSS_WRITING_HORIZONTAL_TB) &&
	    own->margin[CSS_LEFT].unit != CSS_UNIT_AUTO && own->margin[CSS_RIGHT].unit != CSS_UNIT_AUTO) {
		layout_unit room;

		room = box->width - flex_length(&own->margin[CSS_LEFT], box->width) -
		    flex_length(&own->margin[CSS_RIGHT], box->width);
		if (own->box_sizing != CSS_BOX_SIZING_BORDER)
			room -= child->border[CSS_LEFT] + child->padding[CSS_LEFT] + child->padding[CSS_RIGHT] + child->border[CSS_RIGHT];
		if (room < 0)
			room = 0;
		own->width.unit = CSS_UNIT_PX;
		own->width.value = layout_to_px(room);
		own->width.offset = 0;
	}
	/* An auto margin across takes the free room instead of a stretch: the item is as wide as its content (and placed by its margins). */
	if ((align == CSS_ALIGN_STRETCH && box->style->flex_wrap == CSS_FLEX_NOWRAP &&
	    own->margin[CSS_LEFT].unit != CSS_UNIT_AUTO && own->margin[CSS_RIGHT].unit != CSS_UNIT_AUTO) ||
	    own->width.unit != CSS_UNIT_AUTO) {
		/* A table stretched across is as wide as the room (an auto-width table would be as wide as its content). */
		if (align == CSS_ALIGN_STRETCH && own->width.unit == CSS_UNIT_AUTO &&
		    (own->display == CSS_DISPLAY_TABLE || own->display == CSS_DISPLAY_INLINE_TABLE) &&
		    own->margin[CSS_LEFT].unit != CSS_UNIT_AUTO && own->margin[CSS_RIGHT].unit != CSS_UNIT_AUTO) {
			layout_unit room;

			room = box->width - flex_length(&own->margin[CSS_LEFT], box->width) -
			    flex_length(&own->margin[CSS_RIGHT], box->width);
			if (own->box_sizing != CSS_BOX_SIZING_BORDER)
				room -= child->border[CSS_LEFT] + child->padding[CSS_LEFT] + child->padding[CSS_RIGHT] + child->border[CSS_RIGHT];
			if (room < 0)
				room = 0;
			own->width.unit = CSS_UNIT_PX;
			own->width.value = layout_to_px(room);
			own->width.offset = 0;
		}

		/*
		 * An item stretched across takes its width from the container and not from its height through a ratio.
		 * A width being measured counts the ratio's.  The height of an item with a ratio stays definite for what is
		 * inside it.
		 */
		if (align == CSS_ALIGN_STRETCH && own->width.unit == CSS_UNIT_AUTO && !child->replaced && own->aspect_ratio > 0.0f && !measures) {
			child->height_indefinite = 0;
			own->aspect_ratio = 0.0f;
		}

		/* Its auto margins across are shared out when the line places it, not by the width it was laid out in. */
		child->own_limits = measured && child->replaced;
		error = flex_item_layout(tree, child, 0, box->width, 1, &final);
		child->own_limits = 0;
		return error;
	}

	/* An item that does not stretch is as wide as its content (its auto margins across are shared out when the line places it). */
	child->own_limits = measured && child->replaced;
	error = flex_item_layout(tree, child, 1, box->width, 1, &final);
	child->own_limits = 0;
	return error;
}

/* Stretches a wrapping column's auto-width items to their line's width. */
static int
flex_relay_column(
	struct layout_tree *tree,
	struct layout_box *box,
	struct flex_item *items,
	size_t count,
	layout_unit line_cross)
{
	size_t index;
	int error;

	/* Each item on its own, in the order of the line. */
	for (index = 0; index < count; index++) {
		error = flex_relay_column_item(tree, box, &items[index], line_cross);
		if (error != 0)
			return error;
	}

	/* Succeeded: every item that stretches is as wide as its line. */
	return 0;
}

/*
 * Stretches one auto-width item of a wrapping column to its line's width.
 * It writes the item's box and what is below it, and of the container only
 * what flex_auto_minimum() names.
 */
static int
flex_relay_column_item(
	struct layout_tree *tree,
	struct layout_box *box,
	struct flex_item *item,
	layout_unit line_cross)
{
	struct css_style *own;
	struct flex_sizes saved;
	struct layout_box *child;
	layout_unit frame;
	layout_unit width;
	layout_unit sizing;
	layout_unit bound;
	float ratio;
	int measured;
	int error;

	/* Only an item that stretches and has no width of its own. */
	child = item->box;
	if (flex_align_of(box, child) != CSS_ALIGN_STRETCH || child->style->width.unit != CSS_UNIT_AUTO)
		return 0;

	/* A picture stays as wide as it naturally is while the container's width is being measured, also where a line around the container passed the room of the measurement on as a width. */
	if (child->replaced && tree->measuring != 0 && (box->style->width.unit != CSS_UNIT_PX || line_cross >= LAYOUT_MEASURE_ROOM))
		return 0;

	/* An auto margin across takes the free room: the item is not stretched. */
	if (child->style->margin[CSS_LEFT].unit == CSS_UNIT_AUTO || child->style->margin[CSS_RIGHT].unit == CSS_UNIT_AUTO)
		return 0;
	frame = child->border[CSS_LEFT] + child->padding[CSS_LEFT] + child->padding[CSS_RIGHT] + child->border[CSS_RIGHT];
	width = line_cross - child->margin[CSS_LEFT] - child->margin[CSS_RIGHT] - frame;
	sizing = child->style->box_sizing == CSS_BOX_SIZING_BORDER ? frame : 0;
	if (child->style->max_width.unit == CSS_UNIT_PX ||
	    (css_length_relative(&child->style->max_width) && box->width < LAYOUT_MEASURE_ROOM)) {
		bound = flex_length(&child->style->max_width, box->width) - sizing;
		if (width > bound)
			width = bound;
	}
	if (child->style->min_width.unit == CSS_UNIT_PX ||
	    (css_length_relative(&child->style->min_width) && box->width < LAYOUT_MEASURE_ROOM)) {
		bound = flex_length(&child->style->min_width, box->width) - sizing;
		if (width < bound)
			width = bound;
	}
	if (width < 0)
		width = 0;

	own = layout_style_w(tree, child);
	if (own == NULL)
		return ENOMEM;

	/* The width is the line's; the flexed height stays, or the item's own when that is what it counts at. */
	measured = flex_own_height(tree, child);
	ratio = own->aspect_ratio;
	saved.box_sizing = own->box_sizing;
	saved.width = own->width;
	saved.min_width = own->min_width;
	saved.max_width = own->max_width;
	saved.height = own->height;
	saved.min_height = own->min_height;
	saved.max_height = own->max_height;
	memcpy(saved.margin, own->margin, sizeof(saved.margin));
	own->box_sizing = CSS_BOX_SIZING_CONTENT;
	own->width.unit = CSS_UNIT_PX;
	own->width.value = layout_to_px(width);
	own->width.offset = 0;
	own->min_width.unit = CSS_UNIT_PX;
	own->min_width.value = 0;
	own->max_width.unit = CSS_UNIT_NONE;
	if (measured) {
		own->box_sizing = saved.box_sizing;
		if (own->box_sizing == CSS_BOX_SIZING_BORDER)
			own->width.value = layout_to_px(width + frame);
		if (!child->replaced)
			own->aspect_ratio = 0.0f;
	} else {
		own->height.unit = CSS_UNIT_PX;
		own->height.value = layout_to_px(child->height);
		own->height.offset = 0;
		own->min_height.unit = CSS_UNIT_PX;
		own->min_height.value = 0;
		own->max_height.unit = CSS_UNIT_NONE;
	}
	own->margin[CSS_TOP].unit = CSS_UNIT_PX;
	own->margin[CSS_TOP].value = layout_to_px(item->margin_start);
	own->margin[CSS_TOP].offset = 0;
	own->margin[CSS_BOTTOM].unit = CSS_UNIT_PX;
	own->margin[CSS_BOTTOM].value = layout_to_px(item->margin_end);
	own->margin[CSS_BOTTOM].offset = 0;
	child->own_limits = measured && child->replaced;
	child->table_wrapper_height = !measured &&
	    (own->display == CSS_DISPLAY_TABLE || own->display == CSS_DISPLAY_INLINE_TABLE);
	error = flex_item_layout(tree, child, 0, box->width, 0, NULL);
	child->table_wrapper_height = 0;
	child->own_limits = 0;
	own->aspect_ratio = ratio;
	own->box_sizing = saved.box_sizing;
	own->width = saved.width;
	own->min_width = saved.min_width;
	own->max_width = saved.max_width;
	own->height = saved.height;
	own->min_height = saved.min_height;
	own->max_height = saved.max_height;
	memcpy(own->margin, saved.margin, sizeof(saved.margin));
	if (error != 0)
		return error;
	flex_memo_keep_inner(tree, child);

	/* Succeeded: the item is as wide as its line. */
	return 0;
}

/*
 * Lays row items out again after the line's used cross size is known.  A
 * stretched auto-height item used to have only its box height changed at
 * placement time, after its descendants had been laid out.  Giving the
 * item a temporary definite height here lets percentage-height descendants
 * use the stretched size.  A percentage item gets the same treatment when
 * the flex container has a definite height.
 */
static int
flex_relay_cross(
	struct layout_tree *tree,
	struct layout_box *box,
	struct flex_item *items,
	size_t count,
	int row,
	layout_unit line_cross,
	layout_unit percentage_basis)
{
	size_t index;
	int error;

	/* A single-line column's cross axis is width, which the normal width layout already resolves. */
	if (!row && box->style->flex_wrap == CSS_FLEX_NOWRAP)
		return 0;
	if (!row)
		return flex_relay_column(tree, box, items, count, line_cross);

	/* Each item on its own, in the order of the line. */
	for (index = 0; index < count; index++) {
		error = flex_relay_item(tree, box, &items[index], row, line_cross, percentage_basis);
		if (error != 0)
			return error;
	}

	/* Succeeded: every applicable item and its descendants use the cross size. */
	return 0;
}

/*
 * Lays one row item out again for the line's cross size, and then the item
 * a layout before the stretch put back.  It writes the item's box, what is
 * below it, the tree's count of stretches left out and its replay depth
 * (left as it was), and of the container only what flex_auto_minimum()
 * names.
 */
static int
flex_relay_item(
	struct layout_tree *tree,
	struct layout_box *box,
	struct flex_item *item,
	int row,
	layout_unit line_cross,
	layout_unit percentage_basis)
{
	int error;

	/* The layout at the cross size, where the item needs one. */
	error = flex_relay_cross_item(tree, box, item, row, line_cross, percentage_basis);
	if (error != 0)
		return error;

	/* The check of the item put back comes after, whether or not the first did anything. */
	error = flex_relay_stale_item(tree, box, item, row);
	if (error != 0)
		return error;

	/* Succeeded: the item and its descendants use the cross size. */
	return 0;
}

/*
 * Lays one row item out again if it needs the definite cross size.  It
 * writes the item's box, what is below it and the tree's count of stretches
 * left out, and of the container only what flex_auto_minimum() names.
 */
static int
flex_relay_cross_item(
	struct layout_tree *tree,
	struct layout_box *box,
	struct flex_item *item,
	int row,
	layout_unit line_cross,
	layout_unit percentage_basis)
{
	struct css_style *own;
	struct flex_sizes saved;
	struct layout_box *child;
	layout_unit frame;
	layout_unit height;
	layout_unit limit;
	layout_unit captions;
	layout_unit ratio_cross;
	struct flex_pack before;
	struct flex_pack after;
	int align;
	int stretched;
	int limit_only;
	int same;
	int error;

	/* The item's box and its frame across. */
	child = item->box;
	align = flex_align_of(box, child);
	frame = child->border[CSS_TOP] + child->padding[CSS_TOP] +
	    child->padding[CSS_BOTTOM] + child->border[CSS_BOTTOM];

	/* A definite percentage, a stretch cross size, an automatic cross size stretched to the line, or a stretch cross limit. */
	stretched = 0;
	limit_only = 0;
	if (css_length_relative(&child->style->height) && percentage_basis >= 0) {
		height = flex_length(&child->style->height, percentage_basis);
		if (child->style->box_sizing == CSS_BOX_SIZING_BORDER)
			height -= frame;
	} else if (child->style->height.unit == CSS_UNIT_STRETCH) {
		height = line_cross - child->margin[CSS_TOP] - child->margin[CSS_BOTTOM] - frame;
	} else if (child->style->height.unit == CSS_UNIT_AUTO && align == CSS_ALIGN_STRETCH) {
		/* An auto margin across takes the free space instead: the item is not stretched. */
		if (child->style->margin[CSS_TOP].unit == CSS_UNIT_AUTO || child->style->margin[CSS_BOTTOM].unit == CSS_UNIT_AUTO)
			return 0;

		/* Ratio items with auto cross margins keep their intrinsic height. */
		if (!child->replaced) {
			if (child->style->aspect_ratio > 0.0f) {
				/* An auto margin on either side prevents stretch. */
				if (child->style->margin[CSS_TOP].unit == CSS_UNIT_AUTO)
					return 0;

				/* The bottom margin has the same ownership of free space. */
				if (child->style->margin[CSS_BOTTOM].unit == CSS_UNIT_AUTO)
					return 0;
			}
		}

		/* Ordinary line stretch remains available when cross sizing is indefinite. */
		stretched = 1;
		height = line_cross - child->margin[CSS_TOP] - child->margin[CSS_BOTTOM] - frame;

		/* Preserve the ratio calculation's constrained definite cross size. */
		if (!child->replaced) {
			if (child->style->aspect_ratio > 0.0f) {
				/* The shared helper applies cross min/max and box sizing. */
				error = flex_ratio_cross_size(tree, box, child, row, &ratio_cross);
				if (error != 0)
					return error;
				if (ratio_cross >= 0) {
					height = ratio_cross;

					/* layout_block receives a content-box height below. */
					if (child->style->box_sizing == CSS_BOX_SIZING_BORDER)
						height -= frame;
				}
			}
		}
	} else if (child->style->min_height.unit == CSS_UNIT_STRETCH ||
	    child->style->max_height.unit == CSS_UNIT_STRETCH) {
		limit_only = 1;
		height = child->height;
	} else {
		return 0;
	}

	/* A height the line gives a table holds its captions, which the lengths of its limits leave out. */
	captions = 0;
	if (!css_length_relative(&child->style->height))
		captions = child->table_caption_top + child->table_caption_bottom;

	/* Its maximum and then its minimum hold it (percentages only of a definite container height; stretch against the line). */
	if (child->style->max_height.unit == CSS_UNIT_PX || (percentage_basis >= 0 && css_length_relative(&child->style->max_height))) {
		limit = flex_length(&child->style->max_height, percentage_basis);
		if (limit < INT32_MAX - captions)
			limit += captions;
		if (child->style->box_sizing == CSS_BOX_SIZING_BORDER)
			limit -= frame;
		if (height > limit)
			height = limit;
	} else if (child->style->max_height.unit == CSS_UNIT_STRETCH) {
		limit = line_cross - child->margin[CSS_TOP] - child->margin[CSS_BOTTOM] - frame;
		if (limit < 0)
			limit = 0;
		if (height > limit)
			height = limit;
	} else if (height > child->height && layout_item_holds(child, &child->style->max_height)) {
		height = child->height;
	}
	if (child->style->min_height.unit == CSS_UNIT_PX || (percentage_basis >= 0 && css_length_relative(&child->style->min_height))) {
		limit = flex_length(&child->style->min_height, percentage_basis);
		if (limit < INT32_MAX - captions)
			limit += captions;
		if (child->style->box_sizing == CSS_BOX_SIZING_BORDER)
			limit -= frame;
		if (height < limit)
			height = limit;
	} else if (child->style->min_height.unit == CSS_UNIT_STRETCH) {
		limit = line_cross - child->margin[CSS_TOP] - child->margin[CSS_BOTTOM] - frame;
		if (limit < 0)
			limit = 0;
		if (height < limit)
			height = limit;
	} else if (height < child->height && layout_item_holds(child, &child->style->min_height)) {
		height = child->height;
	}

	/* No cross size is negative. */
	if (height < 0)
		height = 0;

	/* A stretch cross limit that leaves the first-pass height unchanged needs no second layout. */
	if (limit_only && height == child->height)
		return 0;

	/*
	 * An item stretched to the height it already has, that was last laid out as it is now (its record holds)
	 * and has nothing that reads the height it is given, is as the layout at that height leaves it.  A table
	 * is too when it kept the width it was flexed to (what is inside resolves its percentages against the
	 * width it is given, which is otherwise not the width it came out as).  When verifying it is laid out all
	 * the same and compared.
	 */
	same = stretched && !tree->vertical_seen && (tree->document == NULL || tree->document->quirks != DOM_QUIRKS) && (layout_containment(child) & 1U) == 0U && child->style->aspect_ratio <= 0.0f &&
	    (child->style->min_height.unit == CSS_UNIT_AUTO || child->style->min_height.unit == CSS_UNIT_PX) &&
	    (child->style->max_height.unit == CSS_UNIT_NONE || child->style->max_height.unit == CSS_UNIT_PX) &&
	    height == child->height && flex_memo_usable(tree, child) && child->memo != NULL && child->memo->current &&
	    child->memo->epoch == tree->memo_epoch && child->memo->last->state == flex_memo_state(child) &&
	    (((tree->sizing != 0 || tree->measuring != 0) && tree->in_columns == 0) || (!child->sized && !child->hollow)) &&
	    (child->style->display == CSS_DISPLAY_TABLE || child->style->display == CSS_DISPLAY_INLINE_TABLE ?
	    child->width == item->size && child->style->max_height.unit == CSS_UNIT_NONE && flex_table_definite_free(child, 0) :
	    flex_definite_free(child, 0, 0));
	memset(&before, 0, sizeof(before));
	if (same) {
		if (!layout_memo_verifying()) {
			tree->memo_stretch++;
			layout_trace_operation(tree, child, LAYOUT_TRACE_KEPT, item->size, FLEX_KEPT_STRETCH);
			return 0;
		}
		flex_pack_box(&before, child, child, 0);
	}

	own = layout_style_w(tree, child);
	if (own == NULL) {
		flex_pack_free(&before);
		return ENOMEM;
	}

	/* Keep the flexed content width while giving layout_block a definite content height. */
	saved.box_sizing = own->box_sizing;
	saved.width = own->width;
	saved.min_width = own->min_width;
	saved.max_width = own->max_width;
	saved.height = own->height;
	saved.min_height = own->min_height;
	saved.max_height = own->max_height;
	memcpy(saved.margin, own->margin, sizeof(saved.margin));
	own->box_sizing = CSS_BOX_SIZING_CONTENT;
	own->width.unit = CSS_UNIT_PX;
	own->width.value = layout_to_px(child->width);
	own->width.offset = 0;
	own->min_width.unit = CSS_UNIT_PX;
	own->min_width.value = 0;
	own->max_width.unit = CSS_UNIT_NONE;
	own->margin[CSS_LEFT].unit = CSS_UNIT_PX;
	own->margin[CSS_LEFT].value = layout_to_px(item->margin_start);
	own->margin[CSS_LEFT].offset = 0;
	own->margin[CSS_RIGHT].unit = CSS_UNIT_PX;
	own->margin[CSS_RIGHT].value = layout_to_px(item->margin_end);
	own->margin[CSS_RIGHT].offset = 0;
	own->height.unit = CSS_UNIT_PX;
	own->height.value = layout_to_px(height);
	own->height.offset = 0;
	own->min_height.unit = CSS_UNIT_PX;
	own->min_height.value = 0;
	own->max_height.unit = CSS_UNIT_NONE;
	child->table_wrapper_height = !css_length_relative(&saved.height) &&
	    (own->display == CSS_DISPLAY_TABLE || own->display == CSS_DISPLAY_INLINE_TABLE);
	error = flex_item_layout(tree, child, 0, box->width, 0, NULL);
	child->table_wrapper_height = 0;
	own->box_sizing = saved.box_sizing;
	own->width = saved.width;
	own->min_width = saved.min_width;
	own->max_width = saved.max_width;
	own->height = saved.height;
	own->min_height = saved.min_height;
	own->max_height = saved.max_height;
	memcpy(own->margin, saved.margin, sizeof(saved.margin));

	/* What was left out, laid out all the same, is what it was. */
	if (same) {
		memset(&after, 0, sizeof(after));
		flex_pack_box(&after, child, child, 0);
		if (error == 0 && !before.failed && !after.failed &&
		    (before.size != after.size || memcmp(before.data, after.data, before.size) != 0))
			flex_pack_differ(&before, &after, 2);
		flex_pack_free(&before);
		flex_pack_free(&after);
		tree->memo_stretch++;
	}
	if (error != 0)
		return error;
	flex_memo_keep_inner(tree, child);

	/* Succeeded: the item uses the cross size, or needs none. */
	return 0;
}

/*
 * Lays out an item that was put back as the layout before the stretch made
 * it, and was not stretched now (what is below it is the stretched one's).
 * It writes the item's box, what is below it and the tree's replay depth,
 * which it leaves as it was, and of the container only what
 * flex_auto_minimum() names.
 */
static int
flex_relay_stale_item(
	struct layout_tree *tree,
	struct layout_box *box,
	struct flex_item *item,
	int row)
{
	struct layout_box *child;
	int error;

	/* Only a stale record that this layout replayed, on a box it did not make. */
	child = item->box;
	if (child->memo == NULL || !child->memo->stale || !child->replayed || child->born == tree->serial)
		return 0;

	/* The layout, with the replay off under it. */
	tree->replay_off++;
	error = flex_lay_item(tree, box, item, row);
	tree->replay_off--;
	if (error != 0)
		return error;

	/* Succeeded: what is below the item is laid out for it. */
	return 0;
}

/* A positive distributed gap uses the same nearest layout unit as a CSS calc() length. */
static layout_unit
flex_divide_nearest(
	layout_unit numerator,
	layout_unit denominator)
{
	return numerator / denominator +
	    (numerator % denominator >= denominator / 2 + denominator % 2);
}

/*
 * Places a line's laid out items: along the main axis by justify-content
 * (and reversed for a reverse direction), across the line by their
 * alignment, a stretching item made as thick as the line.  natural is set
 * while the container's width is being measured: a column's picture then
 * stays as wide as it naturally is.
 */
static void
flex_place_line(
	struct layout_box *box,
	struct flex_item *items,
	size_t count,
	int row,
	int natural,
	layout_unit available,
	layout_unit gap,
	layout_unit cross_start,
	layout_unit line_cross)
{
	struct layout_box *child;
	layout_unit used;
	layout_unit free_space;
	layout_unit cursor;
	layout_unit between;
	layout_unit main_outer;
	layout_unit cross_outer;
	layout_unit offset;
	layout_unit frame;
	layout_unit own_width;
	layout_unit sizing;
	layout_unit limit;
	layout_unit reverse_extent;
	size_t index;
	int reverse;
	layout_unit before;
	layout_unit max_before[2];
	layout_unit max_after[2];
	int mirrors;
	int group;
	int align;
	int auto_first;
	int auto_last;
	int justify;
	int physical_edge;
	int start_edge;

	/*
	 * The line's shared baselines across it: the group at the start as far
	 * from the line's start as any member's lies from its margin box's, the
	 * group at the end as far from the line's end as any member's lies from
	 * its margin box's.
	 */
	max_before[0] = max_before[1] = 0;
	max_after[0] = max_after[1] = 0;
	for (index = 0; index < count; index++) {
		group = flex_item_baseline(box, items[index].box, row, &before);
		if (group == 0)
			continue;
		cross_outer = flex_cross_outer(items[index].box, row);
		if (before > max_before[group - 1])
			max_before[group - 1] = before;
		if (cross_outer - before > max_after[group - 1])
			max_after[group - 1] = cross_outer - before;
	}
	mirrors = flex_mirrors(box, row);

	/* Keep overflow signed for end and center; only an indefinite size has no remaining space. */
	used = flex_line_used(items, count, gap);
	free_space = 0;
	if (available >= 0)
		free_space = available - used;
	reverse_extent = available;
	if (reverse_extent < 0)
		reverse_extent = used;

	/*
	 * start and end (not flex-start and flex-end) are the container's writing
	 * mode's, whichever way the main axis runs: left and right for a row of a
	 * horizontal container (reversed when it is right-to-left), top and bottom
	 * for a column.
	 */
	justify = box->style->justify_content;
	physical_edge = 0;
	if ((justify == CSS_ALIGN_START || justify == CSS_ALIGN_END) && (box->style->flex_keywords & 1u) == 0 &&
	    box->style->writing_mode == CSS_WRITING_HORIZONTAL_TB) {
		physical_edge = 1;
		start_edge = justify == CSS_ALIGN_START;
		if (row && box->style->direction == CSS_DIRECTION_RTL)
			start_edge = !start_edge;
		justify = start_edge ? CSS_ALIGN_LEFT : CSS_ALIGN_RIGHT;
	}

	/*
	 * A column of a vertical container runs its main axis across the page: left and right are physical sides there, the block start
	 * (vertical-lr's left, vertical-rl's right) and the block end.
	 */
	if (!row && box->physical_style != NULL && layout_physical_mode(box) != CSS_WRITING_HORIZONTAL_TB &&
	    (justify == CSS_ALIGN_LEFT || justify == CSS_ALIGN_RIGHT)) {
		if (layout_physical_mode(box) == CSS_WRITING_VERTICAL_RL)
			justify = justify == CSS_ALIGN_LEFT ? CSS_ALIGN_RIGHT : CSS_ALIGN_LEFT;
		physical_edge = 1;
	}

	/* A safe justify-content that would overflow falls back to the start. */
	if ((box->style->flex_keywords & 16u) != 0 && free_space < 0 &&
	    (justify == CSS_ALIGN_END || justify == CSS_ALIGN_CENTER || justify == CSS_ALIGN_LEFT || justify == CSS_ALIGN_RIGHT)) {
		justify = CSS_ALIGN_NORMAL;
		physical_edge = 0;
	}

	/* justify-content: where the first item starts and what goes between them. */
	cursor = 0;
	between = gap;
	switch (justify) {
	case CSS_ALIGN_END:
		cursor = free_space;
		break;
	case CSS_ALIGN_CENTER:
		cursor = free_space / 2;
		break;
	case CSS_ALIGN_SPACE_BETWEEN:
		if (free_space > 0 && count > 1)
			between = gap + flex_divide_nearest(free_space, (layout_unit)(count - 1U));
		break;
	case CSS_ALIGN_SPACE_AROUND:
		if (free_space > 0) {
			cursor = flex_divide_nearest(free_space, (layout_unit)(count * 2U));
			between = gap + flex_divide_nearest(free_space, (layout_unit)count);
		}
		break;
	case CSS_ALIGN_SPACE_EVENLY:
		if (free_space > 0) {
			cursor = flex_divide_nearest(free_space, (layout_unit)(count + 1U));
			between = gap + flex_divide_nearest(free_space, (layout_unit)(count + 1U));
		}
		break;
	default:
		break;
	}

	/* A reverse direction runs from the far end; so does a row of a right-to-left container (ws074-p073), the other way. */
	reverse = 0;
	if (box->style->flex_direction == CSS_FLEX_ROW_REVERSE || box->style->flex_direction == CSS_FLEX_COLUMN_REVERSE)
		reverse = 1;
	if ((box->style->flex_direction == CSS_FLEX_ROW ||
	    box->style->flex_direction == CSS_FLEX_ROW_REVERSE) &&
	    box->style->direction == CSS_DIRECTION_RTL)
		reverse = !reverse;
	/* Give reverse lines the residual end gap after rounded distributed gaps. */
	if (reverse && free_space > 0 && count > 1 &&
	    (box->style->justify_content == CSS_ALIGN_SPACE_BETWEEN ||
	    box->style->justify_content == CSS_ALIGN_SPACE_AROUND ||
	    box->style->justify_content == CSS_ALIGN_SPACE_EVENLY))
		cursor = free_space - cursor - (layout_unit)(count - 1U) * (between - gap);

	/* Column axes fall back to start; row axes use physical or line left/right. */
	if (!physical_edge && (box->style->flex_direction == CSS_FLEX_COLUMN ||
	    box->style->flex_direction == CSS_FLEX_COLUMN_REVERSE) &&
	    (box->style->justify_content == CSS_ALIGN_LEFT ||
	    box->style->justify_content == CSS_ALIGN_RIGHT)) {
		cursor = 0;
		if (reverse)
			cursor = free_space;
	} else if (justify == CSS_ALIGN_LEFT) {
		cursor = 0;
		if (reverse)
			cursor = free_space;
	} else if (justify == CSS_ALIGN_RIGHT) {
		cursor = free_space;
		if (reverse)
			cursor = 0;
	}

	/* Each item along the main axis, then across the line. */
	for (index = 0; index < count; index++) {
		child = items[index].box;
		main_outer = items[index].size + items[index].frame + items[index].margin_start + items[index].margin_end;
		offset = cursor + items[index].margin_start;
		if (reverse)
			offset = reverse_extent - cursor - main_outer + items[index].margin_start;

		/* Across: stretched, at the start, the end or the center of the line. */
		items[index].table_height = child->height;
		align = flex_align_of(box, child);
		cross_outer = flex_cross_outer(child, row);
		if (row && align == CSS_ALIGN_STRETCH && child->style->height.unit == CSS_UNIT_AUTO) {
			/* Ratio items already have their constrained size from cross relayout. */
			if (child->style->aspect_ratio <= 0.0f || child->replaced) {
				frame = child->border[CSS_TOP] + child->padding[CSS_TOP] + child->padding[CSS_BOTTOM] + child->border[CSS_BOTTOM];
				child->height = line_cross - child->margin[CSS_TOP] - child->margin[CSS_BOTTOM] - frame;

				/* The stretched height stays within the item's pixel maximum and minimum. */
				sizing = child->style->box_sizing == CSS_BOX_SIZING_BORDER ? frame : 0;
				if (child->style->max_height.unit == CSS_UNIT_PX &&
				    child->height > layout_from_px(child->style->max_height.value) - sizing)
					child->height = layout_from_px(child->style->max_height.value) - sizing;
				if (child->style->min_height.unit == CSS_UNIT_PX &&
				    child->height < layout_from_px(child->style->min_height.value) - sizing)
					child->height = layout_from_px(child->style->min_height.value) - sizing;

				/* A percentage limit is of the container's height when that is a length of its own. */
				if (box->style->height.unit == CSS_UNIT_PX && box->style->box_sizing != CSS_BOX_SIZING_BORDER) {
					if (css_length_relative(&child->style->max_height)) {
						limit = layout_length_percent(layout_from_px(box->style->height.value), &child->style->max_height) - sizing;
						if (child->height > limit)
							child->height = limit;
					}
					if (css_length_relative(&child->style->min_height)) {
						limit = layout_length_percent(layout_from_px(box->style->height.value), &child->style->min_height) - sizing;
						if (child->height < limit)
							child->height = limit;
					}
				}

				/* A limit that is the height of its content was held by its layout at the line's height. */
				if ((child->height > items[index].table_height && layout_item_holds(child, &child->style->max_height)) ||
				    (child->height < items[index].table_height && layout_item_holds(child, &child->style->min_height)))
					child->height = items[index].table_height;

				/* Content inside a larger frame cannot have a negative height. */
				if (child->height < 0)
					child->height = 0;

				/* A table stretched is no shorter than its rows and captions. */
				if ((child->style->display == CSS_DISPLAY_TABLE || child->style->display == CSS_DISPLAY_INLINE_TABLE) &&
				    items[index].table_height > child->height)
					child->height = items[index].table_height;
			}

			/* Placement sees the actual cross size, including any cross constraints. */
			cross_outer = flex_cross_outer(child, row);
		} else if (!row && !natural && align == CSS_ALIGN_STRETCH && child->replaced && child->style->width.unit == CSS_UNIT_AUTO &&
		    child->style->margin[CSS_LEFT].unit != CSS_UNIT_AUTO && child->style->margin[CSS_RIGHT].unit != CSS_UNIT_AUTO) {
			/* A replaced item of a column stretches across too, whatever its ratio, within its pixel limits. */
			frame = child->border[CSS_LEFT] + child->padding[CSS_LEFT] + child->padding[CSS_RIGHT] + child->border[CSS_RIGHT];
			own_width = child->width;
			child->width = line_cross - child->margin[CSS_LEFT] - child->margin[CSS_RIGHT] - frame;
			sizing = child->style->box_sizing == CSS_BOX_SIZING_BORDER ? frame : 0;
			if (child->style->max_width.unit == CSS_UNIT_PX ||
			    (css_length_relative(&child->style->max_width) && box->width < LAYOUT_MEASURE_ROOM)) {
				limit = flex_length(&child->style->max_width, box->width) - sizing;
				if (child->width > limit)
					child->width = limit;
			}
			if (child->style->min_width.unit == CSS_UNIT_PX ||
			    (css_length_relative(&child->style->min_width) && box->width < LAYOUT_MEASURE_ROOM)) {
				limit = flex_length(&child->style->min_width, box->width) - sizing;
				if (child->width < limit)
					child->width = limit;
			}
			if (child->width < 0)
				child->width = 0;

			/* A limit that is the width of its content leaves it the one it was laid out with. */
			if ((child->width > own_width && layout_length_keyword(&child->style->max_width)) ||
			    (child->width < own_width && layout_length_keyword(&child->style->min_width)))
				child->width = own_width;
			cross_outer = flex_cross_outer(child, row);
		}

		/* The item's place along the cross axis within the line. */
		if (row) {
			child->x = offset;
			child->y = cross_start + child->margin[CSS_TOP];
		} else {
			child->y = offset;
			child->x = cross_start + child->margin[CSS_LEFT];
		}

		/* The baseline group the item is in, read before auto margins take any room (an item with one is in none). */
		group = flex_item_baseline(box, child, row, &before);

		/* Auto margins across take the room the line leaves (shared when both are auto), before any alignment. */
		auto_first = child->style->margin[row ? CSS_TOP : CSS_LEFT].unit == CSS_UNIT_AUTO;
		auto_last = child->style->margin[row ? CSS_BOTTOM : CSS_RIGHT].unit == CSS_UNIT_AUTO;
		if (auto_first || auto_last) {
			frame = line_cross - cross_outer;
			if (frame < 0)
				frame = 0;
			/* The margins take the room: the used values (what getComputedStyle reports), the first side's share moving the item. */
			if (auto_first && auto_last) {
				if (row) {
					child->margin[CSS_TOP] += frame / 2;
					child->margin[CSS_BOTTOM] += frame - frame / 2;
				} else {
					child->margin[CSS_LEFT] += frame / 2;
					child->margin[CSS_RIGHT] += frame - frame / 2;
				}
				frame = frame / 2;
			} else if (auto_first) {
				if (row)
					child->margin[CSS_TOP] += frame;
				else
					child->margin[CSS_LEFT] += frame;
			} else {
				if (row)
					child->margin[CSS_BOTTOM] += frame;
				else
					child->margin[CSS_RIGHT] += frame;
				frame = 0;
			}
			if (row)
				child->y += frame;
			else
				child->x += frame;
		} else if (group != 0) {
			/* A baseline-aligned item moves until its baseline is its group's (before the line is mirrored). */
			frame = max_before[0] - before;
			if (group == 2)
				frame = line_cross - max_after[1] - before;
			if (mirrors)
				frame = line_cross - frame - cross_outer;
			if (row)
				child->y += frame;
			else
				child->x += frame;
		} else if ((align == CSS_ALIGN_END || align == CSS_ALIGN_CENTER) &&
		    !(line_cross < cross_outer &&
		    ((child->style->align_self != CSS_ALIGN_AUTO ? child->style->flex_keywords & 128u : box->style->flex_keywords & 64u) != 0))) {
			/* At the end or the center, the item moves by the room the line leaves (half of it); a safe alignment that would overflow stays at the start. */
			frame = line_cross - cross_outer;
			if (align == CSS_ALIGN_CENTER)
				frame = frame / 2;
			if (row)
				child->y += frame;
			else
				child->x += frame;
		}

		/* The next item starts past this one and what goes between. */
		cursor += main_outer + between;
	}
}

/* Measures an item's margin box across the main axis (its height in a row, its width in a column). */
static layout_unit
flex_cross_outer(
	const struct layout_box *item,
	int row)
{
	/* A row's items are measured down, a column's across. */
	if (row) {
		return item->margin[CSS_TOP] + item->border[CSS_TOP] + item->padding[CSS_TOP] + item->height +
		    item->padding[CSS_BOTTOM] + item->border[CSS_BOTTOM] + item->margin[CSS_BOTTOM];
	}

	/* A column's item across. */
	return item->margin[CSS_LEFT] + item->border[CSS_LEFT] + item->padding[CSS_LEFT] + item->width +
	    item->padding[CSS_RIGHT] + item->border[CSS_RIGHT] + item->margin[CSS_RIGHT];
}

/* Picks an item's alignment across the line: its align-self, or the container's align-items (baseline as start). */
static int
flex_align_of(
	const struct layout_box *box,
	const struct layout_box *item)
{
	int align;
	int flex;
	int last;

	/* auto defers to the container. */
	align = item->style->align_self;
	flex = (item->style->flex_keywords & 8u) != 0;
	last = (item->style->last_baselines & 8u) != 0;
	if (align == CSS_ALIGN_AUTO) {
		align = box->style->align_items;
		flex = (box->style->flex_keywords & 4u) != 0;
		last = (box->style->last_baselines & 4u) != 0;
	}
	if (align == CSS_ALIGN_SELF_START || align == CSS_ALIGN_SELF_END) {
		int reverse;

		/*
		 * The item's own start: an orthogonal item of a horizontal row has its
		 * inline axis across the line (from the bottom in rtl); one of a
		 * column has its block axis across it (from the right in vertical-rl).
		 */
		reverse = 0;
		if (box->style->writing_mode == CSS_WRITING_HORIZONTAL_TB &&
		    item->style->writing_mode != CSS_WRITING_HORIZONTAL_TB) {
			if (box->style->flex_direction == CSS_FLEX_ROW || box->style->flex_direction == CSS_FLEX_ROW_REVERSE)
				reverse = item->style->direction == CSS_DIRECTION_RTL;
			else
				reverse = item->style->writing_mode == CSS_WRITING_VERTICAL_RL;
		} else if (box->style->writing_mode == CSS_WRITING_HORIZONTAL_TB && item->style->writing_mode == CSS_WRITING_HORIZONTAL_TB &&
		    box->style->flex_direction != CSS_FLEX_ROW && box->style->flex_direction != CSS_FLEX_ROW_REVERSE) {
			/* A column's cross axis is the inline one: it starts where the item's direction does. */
			reverse = (item->style->direction == CSS_DIRECTION_RTL) != (box->style->direction == CSS_DIRECTION_RTL);
		}
		if ((align == CSS_ALIGN_SELF_START) != (reverse != 0))
			align = CSS_ALIGN_START;
		else
			align = CSS_ALIGN_END;
	}

	/* start and end (not flex-start, flex-end, nor the end a last baseline is kept as) follow the writing mode, which wrap-reverse turns around. */
	if (box->style->flex_wrap == CSS_FLEX_WRAP_REVERSE && !flex && !last) {
		if (align == CSS_ALIGN_START)
			align = CSS_ALIGN_END;
		else if (align == CSS_ALIGN_END)
			align = CSS_ALIGN_START;
	}
	if (align == CSS_ALIGN_NORMAL)
		align = CSS_ALIGN_STRETCH;

	/* anchor-center is center for a box that is not out of the flow. */
	if (align == CSS_ALIGN_ANCHOR_CENTER)
		align = CSS_ALIGN_CENTER;

	/* An item with an auto margin across is not stretched: the margin takes the room (css-flexbox-1 8.1). */
	if (align == CSS_ALIGN_STRETCH && item->style->writing_mode == box->style->writing_mode) {
		if (box->style->flex_direction == CSS_FLEX_ROW || box->style->flex_direction == CSS_FLEX_ROW_REVERSE) {
			if (item->style->margin[CSS_TOP].unit == CSS_UNIT_AUTO || item->style->margin[CSS_BOTTOM].unit == CSS_UNIT_AUTO)
				align = CSS_ALIGN_START;
		} else if (item->style->margin[CSS_LEFT].unit == CSS_UNIT_AUTO || item->style->margin[CSS_RIGHT].unit == CSS_UNIT_AUTO) {
			align = CSS_ALIGN_START;
		}
	}

	/* Baselines are not measured in this pass. */
	if (align == CSS_ALIGN_BASELINE)
		align = CSS_ALIGN_START;

	/* Reports the alignment. */
	return align;
}

/* Tells whether a container's lines are mirrored across it once placed: wrap-reverse, or a right to left column, but not both. */
static int
flex_mirrors(
	const struct layout_box *box,
	int row)
{
	int reversed;
	int rtl;

	reversed = box->style->flex_wrap == CSS_FLEX_WRAP_REVERSE;
	rtl = !row && box->style->direction == CSS_DIRECTION_RTL && box->style->writing_mode == CSS_WRITING_HORIZONTAL_TB;
	return reversed != rtl;
}

/*
 * Tells whether an item takes part in its line's baseline alignment
 * (align-self baseline or last baseline, without an auto margin across), in
 * the group flush to the line's start (1) or end (2), and how far from its
 * margin box's start its baseline is; 0 when it takes no part.
 */
static int
flex_item_baseline(
	const struct layout_box *box,
	const struct layout_box *item,
	int row,
	layout_unit *before)
{
	layout_unit offset;
	int align;
	int last;
	int side;
	int other;
	int at_end;

	/* A baseline preference (asked first: most items have none). */
	align = item->style->align_self;
	last = (item->style->last_baselines & 8u) != 0;
	if (align == CSS_ALIGN_AUTO) {
		align = box->style->align_items;
		last = (box->style->last_baselines & 4u) != 0;
	}
	if (align != CSS_ALIGN_BASELINE && !last)
		return 0;

	/* In a horizontal frame only, for an item in the flow with no auto margin across. */
	if (box->style->writing_mode != CSS_WRITING_HORIZONTAL_TB || item->out_of_flow)
		return 0;
	side = CSS_LEFT;
	other = CSS_RIGHT;
	if (row) {
		side = CSS_TOP;
		other = CSS_BOTTOM;
	}
	if (item->style->margin[side].unit == CSS_UNIT_AUTO || item->style->margin[other].unit == CSS_UNIT_AUTO)
		return 0;

	/* Where its baseline is; wrap-reverse runs the cross axis the other way, which turns every group round. */
	layout_item_baseline(box, item, !row, last, &offset, &at_end);
	if (box->style->flex_wrap == CSS_FLEX_WRAP_REVERSE)
		at_end = !at_end;
	*before = item->margin[side] + offset;
	if (at_end)
		return 2;
	return 1;
}

/* Resolves a length (pixels, or a percentage with its added pixels) against a basis; anything else is zero. */
static layout_unit
flex_length(
	const struct css_length *length,
	layout_unit basis)
{
	layout_unit value;

	/* Pixels, or a percentage of the basis. */
	value = 0;
	if (length->unit == CSS_UNIT_PX)
		value = layout_from_px(length->value);
	if (css_length_relative(length))
		value = layout_length_percent(basis, length);

	/* Reports the length. */
	return value;
}
