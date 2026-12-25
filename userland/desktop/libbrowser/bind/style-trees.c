/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The table of the shadow trees whose sheets a style engine has, and the
 * decision whether the engine is brought up by taking sheets out and putting
 * them in (the rules are docs/architecture/browser-style.md).
 */

#include "bind/style-trees.h"
#include "base/stats.h"
#include "css/css.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

static const char *style_trees_wide_why(unsigned wide, enum wb_stat *stat);
static size_t style_trees_place(const struct bind_style_trees *trees, const struct dom_node *root);

/*
 * Finds a shadow root's entry, or NULL.
 */
struct bind_style_tree *
bind_style_trees_find(
	const struct bind_style_trees *trees,
	const struct dom_node *root)
{
	size_t place;

	/* An empty table has no places. */
	if (trees->capacity == 0)
		return NULL;

	/* The root's place, or the free place where it would be. */
	place = style_trees_place(trees, root);
	if (trees->entries[place].root == NULL)
		return NULL;

	/* Succeeded: the root's entry. */
	return &trees->entries[place];
}

/*
 * Puts a root that is not in the table into it, keeping it at most half full.
 * Returns 0 or ENOMEM.
 */
int
bind_style_trees_put(
	struct bind_style_trees *trees,
	const struct dom_node *root,
	uint64_t stamp,
	unsigned wide)
{
	struct bind_style_trees grown;
	size_t index;
	size_t place;

	/* A table twice as large (a power of two) when this one is half full. */
	if ((trees->count + 1U) * 2U > trees->capacity) {
		grown = *trees;
		grown.capacity = trees->capacity == 0 ? 16U : trees->capacity * 2U;

		/* A size that does not fit in memory. */
		if (grown.capacity > SIZE_MAX / sizeof(*grown.entries))
			return ENOMEM;

		/* The new table, empty. */
		grown.entries = calloc(grown.capacity, sizeof(*grown.entries));
		if (grown.entries == NULL)
			return ENOMEM;

		/* Every entry goes to its place in the new one. */
		for (index = 0; index < trees->capacity; index++) {
			/* A place with no tree. */
			if (trees->entries[index].root == NULL)
				continue;

			/* The tree's entry moves. */
			place = style_trees_place(&grown, trees->entries[index].root);
			grown.entries[place] = trees->entries[index];
		}

		/* The new table takes the old one's place. */
		free(trees->entries);
		*trees = grown;
	}

	/* The new entry. */
	place = style_trees_place(trees, root);
	trees->entries[place].root = root;
	trees->entries[place].stamp = stamp;
	trees->entries[place].wide = wide;
	trees->count++;

	/* Succeeded: the root is in the table. */
	return 0;
}

/* Lets a table's memory go and leaves it empty. */
void
bind_style_trees_release(
	struct bind_style_trees *trees)
{
	/* The places, then every field. */
	free(trees->entries);
	memset(trees, 0, sizeof(*trees));
}

/*
 * Notes the order of the sheets that reach past their trees among themselves
 * and among the document's: a hash of the places of the document's tree and of
 * the shadow trees with a CSS_SHEET_WIDE_* bit, or 0 when no tree has one.
 */
void
bind_style_trees_note_order(
	struct bind_style_trees *trees,
	const struct wb_vector *places)
{
	const struct bind_style_place *items;
	const struct bind_style_tree *tree;
	uint64_t order;
	size_t index;
	int wide;

	/* With no such tree, the order of the sheets counts inside each tree alone. */
	wide = 0;
	for (index = 0; index < trees->capacity; index++) {
		/* A tree whose sheets reach past it. */
		if (trees->entries[index].root != NULL && trees->entries[index].wide != 0U)
			wide = 1;
	}

	/* None does. */
	trees->order = 0ULL;
	if (!wide)
		return;

	/* FNV-1a over the places that count, each tree's found once its sheets have been read. */
	order = 14695981039346656037ULL;
	items = places->items;
	for (index = 0; index < places->count; index++) {
		/* A shadow tree with nothing that reaches past it leaves the order alone. */
		tree = bind_style_trees_find(trees, items[index].root);
		if (tree != NULL && tree->wide == 0U)
			continue;

		/* The tree and the element of the place. */
		order = (order ^ (uint64_t)(uintptr_t)items[index].root) * 1099511628211ULL;
		order = (order ^ (uint64_t)(uintptr_t)items[index].element) * 1099511628211ULL;
	}

	/* A value never taken for no order. */
	trees->order = order | 1ULL;
}

/*
 * Tells how an engine with the trees of before is brought up to those of now:
 * the roots whose sheets leave it go into gone (const struct dom_node *),
 * those new or changed in now bring theirs; *why is NULL, or why it must be
 * made again (the reason is counted).  Returns 0 or ENOMEM.
 */
int
bind_style_trees_compare(
	const struct bind_style_trees *before,
	const struct bind_style_trees *now,
	struct wb_vector *gone,
	const char **why)
{
	const struct bind_style_tree *other;
	const struct dom_node *root;
	enum wb_stat stat;
	unsigned wide;
	size_t index;
	int error;

	/* A walk that was cut short says nothing of the trees past it. */
	*why = NULL;
	if (before->lost || now->lost) {
		wb_stats_add(WB_STAT_STYLE_SHADOW_DEPTH_COUNT, 1);
		*why = "shadow:depth";
		return 0;
	}

	/* The roots whose sheets leave the engine: the changed trees and the ones the walk did not meet. */
	wide = 0U;
	for (index = 0; index < before->capacity; index++) {
		/* A place of the table with no tree. */
		root = before->entries[index].root;
		if (root == NULL)
			continue;

		/* A tree met with the same stamp keeps its sheets. */
		other = bind_style_trees_find(now, root);
		if (other != NULL && other->stamp == before->entries[index].stamp)
			continue;

		/* The sheets it had go, with what they reached. */
		wide |= before->entries[index].wide;
		error = wb_vector_push(gone, &root);
		if (error != 0)
			return error;
	}

	/* What the changed trees bring. */
	for (index = 0; index < now->capacity; index++) {
		/* A place of the table with no tree. */
		if (now->entries[index].root == NULL)
			continue;

		/* A tree new or changed brings what its sheets reach. */
		other = bind_style_trees_find(before, now->entries[index].root);
		if (other == NULL || other->stamp != now->entries[index].stamp)
			wide |= now->entries[index].wide;
	}

	/* Sheets that reach past their tree are not taken in or out alone. */
	if (wide != 0U) {
		*why = style_trees_wide_why(wide, &stat);
		wb_stats_add(stat, 1);
		return 0;
	}

	/*
	 * The order of the sheets that reach past their trees counts across trees (the last registration or name wins): one that
	 * changed, by a tree moved, is not kept by taking sheets in and out.
	 */
	if (before->order != now->order) {
		wb_stats_add(WB_STAT_STYLE_SHADOW_ORDER_COUNT, 1);
		*why = "shadow:order";
	}

	/* Succeeded: whether it can be, and which trees' sheets go. */
	return 0;
}

/* Names the first of the things that reach past a shadow tree (CSS_SHEET_WIDE_*), and its counter. */
static const char *
style_trees_wide_why(
	unsigned wide,
	enum wb_stat *stat)
{
	/* The order of the bits. */
	if ((wide & CSS_SHEET_WIDE_KEYFRAMES) != 0U) {
		*stat = WB_STAT_STYLE_SHADOW_KEYFRAMES_COUNT;
		return "shadow:keyframes";
	}

	/* The next kind of thing. */
	if ((wide & CSS_SHEET_WIDE_FONT_FACE) != 0U) {
		*stat = WB_STAT_STYLE_SHADOW_FONT_FACE_COUNT;
		return "shadow:font-face";
	}

	/* The next kind of thing. */
	if ((wide & CSS_SHEET_WIDE_PROPERTY) != 0U) {
		*stat = WB_STAT_STYLE_SHADOW_PROPERTY_COUNT;
		return "shadow:property";
	}

	/* The next kind of thing. */
	if ((wide & CSS_SHEET_WIDE_LAYER) != 0U) {
		*stat = WB_STAT_STYLE_SHADOW_LAYER_COUNT;
		return "shadow:layer";
	}

	/* The next kind of thing. */
	if ((wide & CSS_SHEET_WIDE_POSITION_TRY) != 0U) {
		*stat = WB_STAT_STYLE_SHADOW_POSITION_TRY_COUNT;
		return "shadow:position-try";
	}

	/* The next kind of thing. */
	if ((wide & CSS_SHEET_WIDE_IMPORT) != 0U) {
		*stat = WB_STAT_STYLE_SHADOW_IMPORT_COUNT;
		return "shadow:import";
	}

	/* The next kind of thing. */
	if ((wide & CSS_SHEET_WIDE_COUNTERS) != 0U) {
		*stat = WB_STAT_STYLE_SHADOW_COUNTERS_COUNT;
		return "shadow:counters";
	}

	/* Succeeded: what is left is a link. */
	*stat = WB_STAT_STYLE_SHADOW_LINK_COUNT;
	return "shadow:link";
}

/* The place of a root in a table with room, or the free place to put it in. */
static size_t
style_trees_place(
	const struct bind_style_trees *trees,
	const struct dom_node *root)
{
	size_t place;

	/* Probes from the hash of the address (the high half of a product with the golden ratio spreads it). */
	place = (size_t)(((uint64_t)(uintptr_t)root * 11400714819323198485ULL) >> 32) & (trees->capacity - 1U);
	while (trees->entries[place].root != NULL && trees->entries[place].root != root)
		place = (place + 1U) & (trees->capacity - 1U);

	/* Succeeded: the root's place, or where it goes. */
	return place;
}
