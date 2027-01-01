/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Which lines of a block hold the pieces of each box inside it, for a script
 * that measures many inline boxes of one long block: each is then looked for
 * on its own lines and not on all of them.
 *
 * The index is of one block at a time, and is made when a second box of the
 * block is asked for, so a block that is asked for once costs nothing more
 * than the walk over its lines.  It is of one build of the tree, after which
 * no line changes which pieces it holds, and is never read for another.
 */

#include "layout/layout.h"

#include <errno.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* The fewest lines of a block worth an index, and the fewest slots of one (a power of two). */
#define LINE_INDEX_LINES	4U
#define LINE_INDEX_MIN		64U

/*
 * One box and its lines [first, end) of the block (an empty slot has no box).
 * end is 0 for a box without a piece.
 */
struct layout_line_slot {
	const struct layout_box *box;
	uint32_t first;
	uint32_t end;
};

static const struct layout_box *line_index_block(const struct layout_box *box);
static int line_index_make(struct layout_line_index *index, const struct layout_box *block);
static size_t line_index_enter(struct layout_line_index *index, const struct layout_box *box, int depth);
static void line_index_widen(struct layout_line_index *index, const struct layout_box *piece, uint32_t line);
static struct layout_line_slot *line_index_slot(const struct layout_line_index *index, const struct layout_box *box);

/*
 * Finds the lines of its block that an inline box, or a replaced box among
 * inline content, is on.  Returns 0 when they are not known, and every line
 * is to be looked at: for a short block, for another box, for the first box
 * of a block that is asked for, for a box without a piece, whose place is by
 * the pieces around it, and without memory.
 */
int
layout_line_index_find(
	const struct layout_tree *tree,
	const struct layout_box *box,
	struct layout_line_range *range)
{
	struct layout_line_index *index;
	const struct layout_box *block;
	const struct layout_line_slot *slot;
	int error;

	/* A tree that keeps none. */
	index = tree->line_index;
	if (index == NULL)
		return 0;

	/* Only a box whose pieces are all on the lines of one block, which are many. */
	block = line_index_block(box);
	if (block == NULL || block->line_count < LINE_INDEX_LINES || block->line_count >= UINT32_MAX)
		return 0;

	/* The first box asked for of another block, or of another build's. */
	if (index->block != block || index->serial != tree->serial) {
		layout_line_index_release(index);
		index->block = block;
		index->serial = tree->serial;
		return 0;
	}

	/* The second one. */
	if (index->slots == NULL) {
		error = line_index_make(index, block);
		if (error != 0)
			return 0;
	}

	/* A box that is not among the block's inline content has no slot, and one without a piece no lines. */
	slot = line_index_slot(index, box);
	if (slot->box == NULL || slot->end == 0)
		return 0;

	/* Succeeded: the box's lines. */
	range->block = block;
	range->first = slot->first;
	range->end = slot->end;
	return 1;
}

/* Frees an index, which is then an empty one. */
void
layout_line_index_release(
	struct layout_line_index *index)
{
	free(index->slots);
	index->slots = NULL;
	index->capacity = 0;
	index->block = NULL;
	index->serial = 0;
}

/* Finds the block whose lines hold every piece of a box; NULL for a box that is no such one. */
static const struct layout_box *
line_index_block(
	const struct layout_box *box)
{
	const struct layout_box *up;

	/* An inline box that no block inside cuts into parts, or a replaced box. */
	if (box->kind != LAYOUT_INLINE && box->kind != LAYOUT_REPLACED)
		return NULL;
	if (box->split_of != NULL || box->floating || box->out_of_flow)
		return NULL;

	/* The nearest box above that is not inline. */
	for (up = box->parent; up != NULL && up->kind == LAYOUT_INLINE; up = up->parent) {
		if (up->split_of != NULL)
			return NULL;
	}

	/* One that has lines. */
	if (up == NULL || !up->children_inline)
		return NULL;

	/* Succeeded: the block. */
	return up;
}

/* Makes the index of a block: 0, or ENOMEM with nothing made. */
static int
line_index_make(
	struct layout_line_index *index,
	const struct layout_box *block)
{
	const struct layout_line *line;
	size_t capacity;
	size_t count;
	size_t number;
	size_t item;

	/* Twice as many slots as boxes, a power of two. */
	count = line_index_enter(index, block, 0);
	capacity = LINE_INDEX_MIN;
	while (capacity < count * 2U)
		capacity *= 2U;
	index->slots = calloc(capacity, sizeof(*index->slots));
	if (index->slots == NULL)
		return ENOMEM;
	index->capacity = capacity;

	/* The boxes, as yet on no line. */
	(void)line_index_enter(index, block, 0);

	/* The box of each piece of a line, and that of the forced break that ends it, with the inline boxes around them. */
	for (number = 0; number < block->line_count; number++) {
		line = &block->lines[number];
		for (item = 0; item < line->fragment_count; item++) {
			/* A word's box is mostly that of the word before it. */
			if (item == 0 || line->fragments[item].box != line->fragments[item - 1U].box)
				line_index_widen(index, line->fragments[item].box, (uint32_t)number);
		}
		line_index_widen(index, line->break_box, (uint32_t)number);
	}

	/* Succeeded: every box of the block's inline content has its lines. */
	return 0;
}

/* Counts the boxes of the inline content below a box, those inside its inline boxes included, and gives each its slot once there are slots. */
static size_t
line_index_enter(
	struct layout_line_index *index,
	const struct layout_box *box,
	int depth)
{
	const struct layout_box *child;
	struct layout_line_slot *slot;
	size_t count;

	/* Past the depth the layout stops at. */
	if (depth > LAYOUT_DEPTH_MAX)
		return 0;

	/* Each child, and what is in an inline one. */
	count = 0;
	for (child = box->first_child; child != NULL; child = child->next) {
		count++;
		if (index->slots != NULL) {
			slot = line_index_slot(index, child);
			slot->box = child;
		}
		if (child->kind == LAYOUT_INLINE)
			count += line_index_enter(index, child, depth + 1);
	}

	/* Succeeded: how many there are. */
	return count;
}

/* Widens the lines of a piece's box (NULL: none), and of the inline boxes around it, by the line the piece is on; the lines come in order. */
static void
line_index_widen(
	struct layout_line_index *index,
	const struct layout_box *piece,
	uint32_t line)
{
	const struct layout_box *up;
	struct layout_line_slot *slot;

	/* Up to the block, whose own pieces (a marker, an ellipsis) are of no box inside it. */
	for (up = piece; up != NULL && up != index->block; up = up->parent) {
		slot = line_index_slot(index, up);
		if (slot->box == NULL)
			continue;
		if (slot->end == 0)
			slot->first = line;
		slot->end = line + 1U;
	}
}

/* Finds a box's slot: its own, or the empty one it would take. */
static struct layout_line_slot *
line_index_slot(
	const struct layout_line_index *index,
	const struct layout_box *box)
{
	size_t mask;
	size_t at;

	/* From the hash of the box's address, on to the next slot while another box has it. */
	mask = index->capacity - 1U;
	at = (size_t)((((uintptr_t)box >> 4) * 2654435761U) & mask);
	while (index->slots[at].box != NULL && index->slots[at].box != box)
		at = (at + 1U) & mask;

	/* Succeeded: the slot is the box's or remains empty. */
	return &index->slots[at];
}
