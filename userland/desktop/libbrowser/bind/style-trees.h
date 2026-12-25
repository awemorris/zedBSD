/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The shadow trees whose sheets a style engine has, and what tells whether
 * the engine can be brought up to a document by taking the sheets of the
 * changed trees out and putting them in anew, or must be made again.  The
 * frames' cascades (bind/style-context.c) and the page's own engine
 * (page/sheets.c) share it.
 */

#ifndef KEILAND_BROWSER_BIND_STYLE_TREES_H
#define KEILAND_BROWSER_BIND_STYLE_TREES_H

#include "base/base.h"
#include "dom/dom.h"

#include <stddef.h>
#include <stdint.h>

/*
 * One shadow tree whose sheets an engine holds: its root (compared only, never
 * read), the stamp of its set of sheets when they were collected, and what of
 * them reaches past the tree (CSS_SHEET_WIDE_*), which keeps them from being
 * taken in or out alone.
 */
struct bind_style_tree {
	const struct dom_node *root;
	uint64_t stamp;
	unsigned wide;
};

/*
 * A place in the order a walk adds sheets in: the style or link element and
 * the root of its tree (element NULL: the sheets the root adopted, at its
 * end).  Both are compared only, never read.
 */
struct bind_style_place {
	const struct dom_node *root;
	const struct dom_element *element;
};

/*
 * The shadow trees of an engine, a table of open addressing by their roots
 * (capacity places, a power of two; count taken), the value of the order of
 * the sheets that reach past their trees (bind_style_trees_note_order), and
 * whether the walk that made it did not meet every tree (it then says nothing,
 * and the engine is made again for any change).
 */
struct bind_style_trees {
	struct bind_style_tree *entries;
	size_t capacity;
	size_t count;
	uint64_t order;
	int lost;
};

struct bind_style_tree *bind_style_trees_find(const struct bind_style_trees *trees, const struct dom_node *root);
int bind_style_trees_put(struct bind_style_trees *trees, const struct dom_node *root, uint64_t stamp, unsigned wide);
void bind_style_trees_release(struct bind_style_trees *trees);
void bind_style_trees_note_order(struct bind_style_trees *trees, const struct wb_vector *places);
int bind_style_trees_compare(const struct bind_style_trees *before, const struct bind_style_trees *now, struct wb_vector *gone, const char **why);

#endif
