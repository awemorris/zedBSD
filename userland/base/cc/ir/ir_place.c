/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Block placement: reorders the basic blocks of a function to turn branches
 * into fallthroughs, keeps loop blocks contiguous with cold exits moved after
 * the loop, and rotates a loop's entry test to the bottom of the loop so that
 * one iteration takes a single conditional branch.
 *
 * Procedure referenced: the natural-loop construction from back edges of a
 * depth-first traversal ([DRAGON] 10.4, reducible flow graphs and natural
 * loops), followed by a greedy linear-time trace layout.
 */

#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "lib/zc.h"
#include "ir/ir.h"

/* Functions larger than this limit are kept in front-end order. */
#define PLACE_MAX_BLOCKS 4096U

/*
 * State of a block during the depth-first walk from the entry.
 */
enum walk_color {
	WALK_UNSEEN = 0,
	WALK_ON_PATH,
	WALK_DONE
};

/*
 * A retreating edge found during the depth-first walk from the entry.
 */
struct back_edge {
	uint32_t tail;
	uint32_t header;
};

/*
 * Loop tree, predecessor graph, and placement cursors for one function.
 */
struct place_ctx {
	const struct ir_func *func;
	uint32_t block_count;
	uint32_t *pred_start;
	uint32_t *preds;
	unsigned char *reachable;
	struct back_edge *back_edges;
	uint32_t back_count;
	uint32_t *header_head;
	uint32_t *edge_next;
	unsigned char *is_header;
	uint32_t *loop_size;
	uint32_t *parent_header;
	uint32_t *innermost_header;
	uint32_t *depth;
	uint32_t *loop_tin;
	uint32_t *loop_tout;
	uint32_t *unplaced;
	uint32_t *direct_start;
	uint32_t *direct_end;
	uint32_t *direct_cursor;
	uint32_t *direct_blocks;
	uint32_t *child_start;
	uint32_t *child_end;
	uint32_t *child_cursor;
	uint32_t *child_loops;
	uint32_t *static_min;
	unsigned char *placed;
	unsigned char *deferred;
	uint32_t *order;
	uint32_t placed_count;
	uint32_t global_cursor;
};

static unsigned successor_count(const struct ir_inst *terminator);
static uint32_t successor_at(const struct ir_inst *terminator, unsigned index);
static void build_cfg_and_back_edges(struct place_ctx *ctx);
static void find_natural_loops(struct place_ctx *ctx);
static void build_loop_tree_times(struct place_ctx *ctx);
static void build_loop_cursors(struct place_ctx *ctx);
static int block_in_loop(const struct place_ctx *ctx, uint32_t block, uint32_t header);
static void place_block(struct place_ctx *ctx, uint32_t block);
static uint32_t find_active_loop(const struct place_ctx *ctx, uint32_t block);
static uint32_t pick_from_branch(struct place_ctx *ctx, uint32_t curr, uint32_t active_loop, const struct ir_inst *term);
static uint32_t pick_from_cond(const struct place_ctx *ctx, uint32_t curr, uint32_t active_loop, const struct ir_inst *term);
static uint32_t pick_fallback(struct place_ctx *ctx, uint32_t active_loop);
static void compute_placement(struct place_ctx *ctx);
static void init_ctx(struct place_ctx *ctx, const struct ir_func *func, uint32_t block_count);
static void free_ctx(struct place_ctx *ctx);

/*
 * Reorders the basic blocks of func to improve fallthrough and place loop
 * tests at the bottom of loops, returning how many blocks moved.
 *
 * Only runs when func->passes includes IR_PASS_PLACE_ORDER, and leaves
 * functions with fewer than 3 blocks, more than PLACE_MAX_BLOCKS blocks,
 * OpenMP regions, or calls to returns-twice functions unchanged.
 */
unsigned
ir_place_blocks(
	struct ir_func *func)
{
	struct place_ctx ctx;
	struct ir_block **reordered;
	uint32_t *new_index;
	uint32_t block_count;
	uint32_t index;
	unsigned changed;

	/* Skips functions that do not enable block placement. */
	if ((func->passes & IR_PASS_PLACE_ORDER) == 0)
		return 0;

	/* Functions calling returns-twice keep their front-end block layout. */
	if (func->calls_returns_twice != 0)
		return 0;

	/* Outlining runs before optimization; leave any un-outlined region intact. */
	if (func->omp_regions.count != 0)
		return 0;

	block_count = ir_block_count(func);

	/* Small functions and functions past the size cap are kept in order. */
	if (block_count < 3U || block_count > PLACE_MAX_BLOCKS)
		return 0;

	/* Builds loop structure and computes the greedy block order. */
	init_ctx(&ctx, func, block_count);
	build_cfg_and_back_edges(&ctx);
	find_natural_loops(&ctx);
	build_loop_tree_times(&ctx);
	build_loop_cursors(&ctx);
	compute_placement(&ctx);

	/* Counts how many blocks moved from their original index. */
	changed = 0;
	for (index = 0;
	     index < block_count;
	     index++) {
		if (ctx.order[index] != index)
			changed++;
	}

	/* Avoids touching the block vector when the original order already wins. */
	if (changed == 0) {
		free_ctx(&ctx);
		return 0;
	}

	/* Permutes the block pointer array and maps old indices to new ones. */
	reordered = zc_xmalloc((size_t)block_count * sizeof(*reordered));
	new_index = zc_xmalloc((size_t)block_count * sizeof(*new_index));
	for (index = 0;
	     index < block_count;
	     index++) {
		reordered[index] = ir_block_at(func, ctx.order[index]);
		new_index[ctx.order[index]] = index;
	}

	memcpy(func->blocks.items, reordered, (size_t)block_count * sizeof(*reordered));
	ir_renumber_blocks(func, new_index);

	free(new_index);
	free(reordered);
	free_ctx(&ctx);

	/* Reports how many blocks changed position. */
	return changed;
}

/* Returns how many target blocks a terminator can jump to. */
static unsigned
successor_count(
	const struct ir_inst *terminator)
{
	/* Returns zero for malformed or non-branching terminators. */
	if (terminator == NULL)
		return 0;

	/* Dispatches on the terminator kind. */
	switch (terminator->op) {
	case IR_BR:
		return 1;

	case IR_CBR:
		return 2;

	case IR_SWITCH:
		if (terminator->switch_table == NULL)
			return 0;

		return terminator->switch_table->case_count + 1;

	default:
		break;
	}

	/* Returns and unreachable markers have no successors. */
	return 0;
}

/* Returns the index-th target block of a terminator. */
static uint32_t
successor_at(
	const struct ir_inst *terminator,
	unsigned index)
{
	/* Unconditional branch stores its single target in a[0]. */
	if (terminator->op == IR_BR)
		return terminator->a[0].u.block;

	/* Conditional branch stores true and false targets in a[1] and a[2]. */
	if (terminator->op == IR_CBR)
		return terminator->a[1 + index].u.block;

	/* Switch lists cases before the default target. */
	if (index < terminator->switch_table->case_count)
		return terminator->switch_table->cases[index].block;

	return terminator->switch_table->default_block;
}

/* Allocates and zeroes the placement context tables for block_count blocks. */
static void
init_ctx(
	struct place_ctx *ctx,
	const struct ir_func *func,
	uint32_t block_count)
{
	size_t count;

	count = (size_t)block_count;
	memset(ctx, 0, sizeof(*ctx));
	ctx->func = func;
	ctx->block_count = block_count;
	ctx->pred_start = zc_xcalloc(count + 1, sizeof(*ctx->pred_start));
	ctx->reachable = zc_xcalloc(count, sizeof(*ctx->reachable));
	ctx->header_head = zc_xmalloc(count * sizeof(*ctx->header_head));
	ctx->is_header = zc_xcalloc(count, sizeof(*ctx->is_header));
	ctx->loop_size = zc_xcalloc(count, sizeof(*ctx->loop_size));
	ctx->parent_header = zc_xmalloc(count * sizeof(*ctx->parent_header));
	ctx->innermost_header = zc_xmalloc(count * sizeof(*ctx->innermost_header));
	ctx->depth = zc_xcalloc(count, sizeof(*ctx->depth));
	ctx->loop_tin = zc_xcalloc(count, sizeof(*ctx->loop_tin));
	ctx->loop_tout = zc_xcalloc(count, sizeof(*ctx->loop_tout));
	ctx->unplaced = zc_xcalloc(count, sizeof(*ctx->unplaced));
	ctx->direct_start = zc_xcalloc(count, sizeof(*ctx->direct_start));
	ctx->direct_end = zc_xcalloc(count, sizeof(*ctx->direct_end));
	ctx->direct_cursor = zc_xcalloc(count, sizeof(*ctx->direct_cursor));
	ctx->direct_blocks = zc_xmalloc(count * sizeof(*ctx->direct_blocks));
	ctx->child_start = zc_xcalloc(count, sizeof(*ctx->child_start));
	ctx->child_end = zc_xcalloc(count, sizeof(*ctx->child_end));
	ctx->child_cursor = zc_xcalloc(count, sizeof(*ctx->child_cursor));
	ctx->child_loops = zc_xmalloc(count * sizeof(*ctx->child_loops));
	ctx->static_min = zc_xmalloc(count * sizeof(*ctx->static_min));
	ctx->placed = zc_xcalloc(count, sizeof(*ctx->placed));
	ctx->deferred = zc_xcalloc(count, sizeof(*ctx->deferred));
	ctx->order = zc_xmalloc(count * sizeof(*ctx->order));
}

/* Releases every heap allocation owned by ctx. */
static void
free_ctx(
	struct place_ctx *ctx)
{
	free(ctx->pred_start);
	free(ctx->preds);
	free(ctx->reachable);
	free(ctx->back_edges);
	free(ctx->header_head);
	free(ctx->edge_next);
	free(ctx->is_header);
	free(ctx->loop_size);
	free(ctx->parent_header);
	free(ctx->innermost_header);
	free(ctx->depth);
	free(ctx->loop_tin);
	free(ctx->loop_tout);
	free(ctx->unplaced);
	free(ctx->direct_start);
	free(ctx->direct_end);
	free(ctx->direct_cursor);
	free(ctx->direct_blocks);
	free(ctx->child_start);
	free(ctx->child_end);
	free(ctx->child_cursor);
	free(ctx->child_loops);
	free(ctx->static_min);
	free(ctx->placed);
	free(ctx->deferred);
	free(ctx->order);
}

/* Builds CSR predecessor lists and collects depth-first back edges from block 0. */
static void
build_cfg_and_back_edges(
	struct place_ctx *ctx)
{
	const struct ir_inst *term;
	uint32_t *pred_count;
	uint32_t *pred_fill;
	uint32_t *stack;
	unsigned *next_succ;
	unsigned char *color;
	uint32_t block_count;
	uint32_t block_number;
	uint32_t target;
	uint32_t total_edges;
	uint32_t stack_top;
	unsigned succ_count;
	unsigned succ_index;

	block_count = ctx->block_count;
	pred_count = zc_xcalloc((size_t)block_count, sizeof(*pred_count));
	pred_fill = zc_xcalloc((size_t)block_count, sizeof(*pred_fill));

	/* Counts incoming edges per block to size the flat predecessor array. */
	total_edges = 0;
	for (block_number = 0;
	     block_number < block_count;
	     block_number++) {
		term = ir_block_terminator(ir_block_at(ctx->func, block_number));
		succ_count = successor_count(term);
		for (succ_index = 0;
		     succ_index < succ_count;
		     succ_index++) {
			target = successor_at(term, succ_index);
			pred_count[target]++;
			total_edges++;
		}
	}

	/* Computes prefix offsets for each block's predecessor slice. */
	ctx->pred_start[0] = 0;
	for (block_number = 0;
	     block_number < block_count;
	     block_number++)
		ctx->pred_start[block_number + 1] = ctx->pred_start[block_number] + pred_count[block_number];

	/* Populates the predecessor lists. */
	ctx->preds = zc_xmalloc((size_t)(total_edges + 1U) * sizeof(*ctx->preds));
	for (block_number = 0;
	     block_number < block_count;
	     block_number++) {
		term = ir_block_terminator(ir_block_at(ctx->func, block_number));
		succ_count = successor_count(term);
		for (succ_index = 0;
		     succ_index < succ_count;
		     succ_index++) {
			target = successor_at(term, succ_index);
			ctx->preds[ctx->pred_start[target] + pred_fill[target]] = block_number;
			pred_fill[target]++;
		}
	}

	/* Walks from entry block 0 depth-first to find all retreating edges. */
	ctx->back_edges = zc_xmalloc((size_t)(total_edges + 1U) * sizeof(*ctx->back_edges));
	ctx->back_count = 0;
	color = zc_xcalloc((size_t)block_count, sizeof(*color));
	next_succ = zc_xcalloc((size_t)block_count, sizeof(*next_succ));
	stack = zc_xmalloc((size_t)block_count * sizeof(*stack));
	stack[0] = 0;
	stack_top = 1;
	color[0] = WALK_ON_PATH;
	ctx->reachable[0] = 1;
	while (stack_top > 0) {
		block_number = stack[stack_top - 1];
		term = ir_block_terminator(ir_block_at(ctx->func, block_number));
		succ_count = successor_count(term);

		/* Finishes the block once every outgoing edge has been inspected. */
		if (next_succ[block_number] >= succ_count) {
			color[block_number] = WALK_DONE;
			stack_top--;
			continue;
		}

		target = successor_at(term, next_succ[block_number]);
		next_succ[block_number]++;

		/* Advances to an unvisited successor, or records a back edge. */
		if (color[target] == WALK_UNSEEN) {
			color[target] = WALK_ON_PATH;
			ctx->reachable[target] = 1;
			stack[stack_top] = target;
			stack_top++;
		} else if (color[target] == WALK_ON_PATH) {
			ctx->back_edges[ctx->back_count].tail = block_number;
			ctx->back_edges[ctx->back_count].header = target;
			ctx->back_count++;
		}
	}

	free(stack);
	free(next_succ);
	free(color);
	free(pred_fill);
	free(pred_count);
}

/* Computes natural loops, rejects irreducible loops, and fills depth and nesting. */
static void
find_natural_loops(
	struct place_ctx *ctx)
{
	uint32_t *mark;
	uint32_t *work;
	uint32_t *size_head;
	uint32_t *size_next;
	uint32_t block_count;
	uint32_t block_number;
	uint32_t header;
	uint32_t edge_index;
	uint32_t stamp;
	uint32_t work_top;
	uint32_t member;
	uint32_t pred_index;
	uint32_t pred;
	uint32_t loop_sz;
	int reaches_entry;

	block_count = ctx->block_count;
	for (block_number = 0;
	     block_number < block_count;
	     block_number++) {
		ctx->header_head[block_number] = IR_NONE;
		ctx->parent_header[block_number] = IR_NONE;
		ctx->innermost_header[block_number] = IR_NONE;
	}

	/* Links all back edges sharing the same header into per-header lists. */
	ctx->edge_next = zc_xmalloc((size_t)(ctx->back_count + 1U) * sizeof(*ctx->edge_next));
	for (edge_index = 0;
	     edge_index < ctx->back_count;
	     edge_index++) {
		header = ctx->back_edges[edge_index].header;
		ctx->edge_next[edge_index] = ctx->header_head[header];
		ctx->header_head[header] = edge_index;
	}

	mark = zc_xcalloc((size_t)block_count, sizeof(*mark));
	work = zc_xmalloc((size_t)block_count * sizeof(*work));
	size_head = zc_xmalloc((size_t)(block_count + 1U) * sizeof(*size_head));
	size_next = zc_xmalloc((size_t)block_count * sizeof(*size_next));
	for (block_number = 0;
	     block_number <= block_count;
	     block_number++)
		size_head[block_number] = IR_NONE;

	/*
	 * Pass 1: walks backwards from each header's back-edge tails.  If
	 * block 0 is reached for a non-entry header, that header does not
	 * dominate all its back-edge tails, so the loop has an entry that
	 * bypasses its header and is left unordered.
	 */
	stamp = 0;
	for (header = 0;
	     header < block_count;
	     header++) {
		if (ctx->header_head[header] == IR_NONE)
			continue;

		stamp++;
		mark[header] = stamp;
		loop_sz = 1;
		reaches_entry = 0;
		work_top = 0;
		for (edge_index = ctx->header_head[header];
		     edge_index != IR_NONE;
		     edge_index = ctx->edge_next[edge_index]) {
			member = ctx->back_edges[edge_index].tail;
			if (mark[member] == stamp)
				continue;

			mark[member] = stamp;
			loop_sz++;
			work[work_top] = member;
			work_top++;
			if (member == 0 && header != 0)
				reaches_entry = 1;
		}

		/* Expands backwards along reachable predecessors until hitting header. */
		while (work_top > 0) {
			work_top--;
			member = work[work_top];
			for (pred_index = ctx->pred_start[member];
			     pred_index < ctx->pred_start[member + 1];
			     pred_index++) {
				pred = ctx->preds[pred_index];
				if (ctx->reachable[pred] == 0)
					continue;

				if (mark[pred] == stamp)
					continue;

				mark[pred] = stamp;
				loop_sz++;
				work[work_top] = pred;
				work_top++;
				if (pred == 0 && header != 0)
					reaches_entry = 1;
			}
		}

		/* Records reducible loops by size for nesting order. */
		if (reaches_entry != 0)
			continue;

		ctx->is_header[header] = 1;
		ctx->loop_size[header] = loop_sz;
		size_next[header] = size_head[loop_sz];
		size_head[loop_sz] = header;
	}

	/*
	 * Pass 2: processes reducible loops from largest to smallest so that
	 * each inner loop sees its immediate enclosing loop as innermost_header.
	 */
	for (loop_sz = block_count;
	     loop_sz >= 1;
	     loop_sz--) {
		for (header = size_head[loop_sz];
		     header != IR_NONE;
		     header = size_next[header]) {
			ctx->parent_header[header] = ctx->innermost_header[header];
			stamp++;
			mark[header] = stamp;
			ctx->innermost_header[header] = header;
			ctx->depth[header]++;
			ctx->unplaced[header]++;
			work_top = 0;

			for (edge_index = ctx->header_head[header];
			     edge_index != IR_NONE;
			     edge_index = ctx->edge_next[edge_index]) {
				member = ctx->back_edges[edge_index].tail;
				if (mark[member] == stamp)
					continue;

				mark[member] = stamp;
				ctx->innermost_header[member] = header;
				ctx->depth[member]++;
				ctx->unplaced[header]++;
				work[work_top] = member;
				work_top++;
			}

			/* Propagates membership through all predecessors inside the loop. */
			while (work_top > 0) {
				work_top--;
				member = work[work_top];
				for (pred_index = ctx->pred_start[member];
				     pred_index < ctx->pred_start[member + 1];
				     pred_index++) {
					pred = ctx->preds[pred_index];
					if (ctx->reachable[pred] == 0)
						continue;

					if (mark[pred] == stamp)
						continue;

					mark[pred] = stamp;
					ctx->innermost_header[pred] = header;
					ctx->depth[pred]++;
					ctx->unplaced[header]++;
					work[work_top] = pred;
					work_top++;
				}
			}
		}
	}

	free(size_next);
	free(size_head);
	free(work);
	free(mark);
}

/* Assigns Euler tour timestamps on the loop nesting forest for O(1) containment checks. */
static void
build_loop_tree_times(
	struct place_ctx *ctx)
{
	uint32_t *first_child;
	uint32_t *next_sibling;
	uint32_t *stack;
	uint32_t *iter;
	uint32_t block_count;
	uint32_t header;
	uint32_t parent;
	uint32_t stack_top;
	uint32_t timer;
	uint32_t child;

	block_count = ctx->block_count;
	first_child = zc_xmalloc((size_t)block_count * sizeof(*first_child));
	next_sibling = zc_xmalloc((size_t)block_count * sizeof(*next_sibling));
	stack = zc_xmalloc((size_t)block_count * sizeof(*stack));
	iter = zc_xmalloc((size_t)block_count * sizeof(*iter));
	for (header = 0;
	     header < block_count;
	     header++) {
		first_child[header] = IR_NONE;
		next_sibling[header] = IR_NONE;
	}

	/* Links each nested loop header under its parent loop header. */
	for (header = 0;
	     header < block_count;
	     header++) {
		if (ctx->is_header[header] == 0)
			continue;

		parent = ctx->parent_header[header];
		if (parent == IR_NONE)
			continue;

		next_sibling[header] = first_child[parent];
		first_child[parent] = header;
	}

	/* Walks each outermost loop subtree iteratively to record entry/exit times. */
	timer = 0;
	for (header = 0;
	     header < block_count;
	     header++) {
		if (ctx->is_header[header] == 0 || ctx->parent_header[header] != IR_NONE)
			continue;

		stack[0] = header;
		iter[0] = first_child[header];
		stack_top = 1;
		timer++;
		ctx->loop_tin[header] = timer;
		while (stack_top > 0) {
			child = iter[stack_top - 1];
			if (child == IR_NONE) {
				timer++;
				ctx->loop_tout[stack[stack_top - 1]] = timer;
				stack_top--;
				continue;
			}

			iter[stack_top - 1] = next_sibling[child];
			stack[stack_top] = child;
			iter[stack_top] = first_child[child];
			stack_top++;
			timer++;
			ctx->loop_tin[child] = timer;
		}
	}

	free(iter);
	free(stack);
	free(next_sibling);
	free(first_child);
}

/* Builds sorted per-loop direct block slices and child-loop slices for linear fallback selection. */
static void
build_loop_cursors(
	struct place_ctx *ctx)
{
	uint32_t *direct_count;
	uint32_t *direct_fill;
	uint32_t *child_count;
	uint32_t *child_fill;
	uint32_t block_count;
	uint32_t block_number;
	uint32_t header;
	uint32_t parent;
	uint32_t direct_offset;
	uint32_t child_offset;

	block_count = ctx->block_count;
	direct_count = zc_xcalloc((size_t)block_count, sizeof(*direct_count));
	direct_fill = zc_xcalloc((size_t)block_count, sizeof(*direct_fill));
	child_count = zc_xcalloc((size_t)block_count, sizeof(*child_count));
	child_fill = zc_xcalloc((size_t)block_count, sizeof(*child_fill));

	/* Counts direct block members and immediate child loops per header. */
	for (block_number = 0;
	     block_number < block_count;
	     block_number++) {
		ctx->static_min[block_number] = IR_NONE;
		header = ctx->innermost_header[block_number];
		if (header != IR_NONE)
			direct_count[header]++;

		if (ctx->is_header[block_number] != 0 && ctx->parent_header[block_number] != IR_NONE)
			child_count[ctx->parent_header[block_number]]++;
	}

	/* Computes slice offsets inside the flat direct_blocks and child_loops arrays. */
	direct_offset = 0;
	child_offset = 0;
	for (header = 0;
	     header < block_count;
	     header++) {
		ctx->direct_start[header] = direct_offset;
		ctx->direct_cursor[header] = direct_offset;
		ctx->direct_end[header] = direct_offset + direct_count[header];
		direct_fill[header] = direct_offset;
		direct_offset += direct_count[header];

		ctx->child_start[header] = child_offset;
		ctx->child_cursor[header] = child_offset;
		ctx->child_end[header] = child_offset + child_count[header];
		child_fill[header] = child_offset;
		child_offset += child_count[header];
	}

	/*
	 * Scans blocks in increasing index order so that each loop's direct
	 * slice is sorted and each parent loop's child_loops slice is ordered
	 * by static_min.
	 */
	for (block_number = 0;
	     block_number < block_count;
	     block_number++) {
		header = ctx->innermost_header[block_number];
		if (header != IR_NONE) {
			ctx->direct_blocks[direct_fill[header]] = block_number;
			direct_fill[header]++;
		}

		while (header != IR_NONE && ctx->static_min[header] == IR_NONE) {
			ctx->static_min[header] = block_number;
			parent = ctx->parent_header[header];
			if (parent != IR_NONE) {
				ctx->child_loops[child_fill[parent]] = header;
				child_fill[parent]++;
			}

			header = parent;
		}
	}

	free(child_fill);
	free(child_count);
	free(direct_fill);
	free(direct_count);
}

/* Tells whether block belongs to the natural loop headed by header. */
static int
block_in_loop(
	const struct place_ctx *ctx,
	uint32_t block,
	uint32_t header)
{
	uint32_t inner;

	inner = ctx->innermost_header[block];
	if (inner == IR_NONE)
		return 0;

	/* Uses Euler tour intervals on the loop forest for O(1) containment. */
	if (ctx->loop_tin[header] <= ctx->loop_tin[inner] &&
	    ctx->loop_tout[inner] <= ctx->loop_tout[header])
		return 1;

	return 0;
}

/* Appends block to the output order and updates unplaced counts along its loop chain. */
static void
place_block(
	struct place_ctx *ctx,
	uint32_t block)
{
	uint32_t header;

	ctx->order[ctx->placed_count] = block;
	ctx->placed_count++;
	ctx->placed[block] = 1;

	/* Decrements the unplaced count of every enclosing loop. */
	header = ctx->innermost_header[block];
	while (header != IR_NONE) {
		ctx->unplaced[header]--;
		header = ctx->parent_header[header];
	}
}

/* Returns the innermost loop containing block that still has unplaced blocks, or IR_NONE. */
static uint32_t
find_active_loop(
	const struct place_ctx *ctx,
	uint32_t block)
{
	uint32_t header;

	header = ctx->innermost_header[block];
	while (header != IR_NONE && ctx->unplaced[header] == 0)
		header = ctx->parent_header[header];

	return header;
}

/* Selects the next block when curr ends with an unconditional branch, or IR_NONE. */
static uint32_t
pick_from_branch(
	struct place_ctx *ctx,
	uint32_t curr,
	uint32_t active_loop,
	const struct ir_inst *term)
{
	const struct ir_inst *target_term;
	uint32_t target;
	uint32_t succ0;
	uint32_t succ1;
	uint32_t body;
	int in0;
	int in1;
	int enters_loop;

	target = term->a[0].u.block;
	if (ctx->placed[target] != 0)
		return IR_NONE;

	/*
	 * When entering a loop header from outside its loop via an
	 * unconditional branch, and the header splits between the loop body
	 * and a single exit outside the loop, defer the header to the end of
	 * the loop and enter the body first.
	 */
	enters_loop = 0;
	if (ctx->is_header[target] != 0 && block_in_loop(ctx, curr, target) == 0)
		enters_loop = 1;

	if (enters_loop != 0) {
		target_term = ir_block_terminator(ir_block_at(ctx->func, target));
		if (target_term != NULL && target_term->op == IR_CBR) {
			succ0 = target_term->a[1].u.block;
			succ1 = target_term->a[2].u.block;
			in0 = block_in_loop(ctx, succ0, target);
			in1 = block_in_loop(ctx, succ1, target);
			if (in0 != in1) {
				body = succ1;
				if (in0 != 0)
					body = succ0;

				if (body != target &&
				    ctx->placed[body] == 0 &&
				    (active_loop == IR_NONE || block_in_loop(ctx, body, active_loop) != 0)) {
					ctx->deferred[target] = 1;
					return body;
				}
			}
		}
	}

	/* Holds a deferred header until every other block in its loop is placed. */
	if (ctx->deferred[target] != 0 && ctx->unplaced[target] > 1U)
		return IR_NONE;

	/* Never leaves an active loop while blocks inside it remain unplaced. */
	if (active_loop != IR_NONE && block_in_loop(ctx, target, active_loop) == 0)
		return IR_NONE;

	return target;
}

/* Selects the next block when curr ends with a conditional branch, or IR_NONE. */
static uint32_t
pick_from_cond(
	const struct place_ctx *ctx,
	uint32_t curr,
	uint32_t active_loop,
	const struct ir_inst *term)
{
	uint32_t succ0;
	uint32_t succ1;
	int ok0;
	int ok1;
	int deep0;
	int deep1;

	succ0 = term->a[1].u.block;
	succ1 = term->a[2].u.block;

	/* Filters successors by unplaced status, deferral, and active loop bounds. */
	ok0 = 1;
	if (ctx->placed[succ0] != 0 ||
	    (ctx->deferred[succ0] != 0 && ctx->unplaced[succ0] > 1U) ||
	    (active_loop != IR_NONE && block_in_loop(ctx, succ0, active_loop) == 0))
		ok0 = 0;

	ok1 = 1;
	if (ctx->placed[succ1] != 0 ||
	    (ctx->deferred[succ1] != 0 && ctx->unplaced[succ1] > 1U) ||
	    (active_loop != IR_NONE && block_in_loop(ctx, succ1, active_loop) == 0))
		ok1 = 0;

	if (ok0 == 0 && ok1 == 0)
		return IR_NONE;

	if (ok0 != 0 && ok1 == 0)
		return succ0;

	if (ok0 == 0 && ok1 != 0)
		return succ1;

	/* Prefers the target at the same or deeper loop depth, then smaller original index. */
	deep0 = ctx->depth[succ0] >= ctx->depth[curr];
	deep1 = ctx->depth[succ1] >= ctx->depth[curr];
	if (deep0 != deep1) {
		if (deep0 != 0)
			return succ0;

		return succ1;
	}

	if (succ0 <= succ1)
		return succ0;

	return succ1;
}

/* Picks the smallest unplaced block in active_loop, or across the whole function. */
static uint32_t
pick_fallback(
	struct place_ctx *ctx,
	uint32_t active_loop)
{
	uint32_t cand_direct;
	uint32_t cand_child;
	uint32_t block;
	uint32_t child;

	/* Searches inside the innermost active loop first. */
	if (active_loop != IR_NONE) {
		/* A deferred header becomes ready once it is the sole remaining block of its loop. */
		if (ctx->deferred[active_loop] != 0 && ctx->unplaced[active_loop] == 1U)
			return active_loop;

		/* Advances the direct-member cursor past placed or waiting blocks. */
		cand_direct = IR_NONE;
		while (ctx->direct_cursor[active_loop] < ctx->direct_end[active_loop]) {
			block = ctx->direct_blocks[ctx->direct_cursor[active_loop]];
			if (ctx->placed[block] != 0 ||
			    (block == active_loop && ctx->deferred[block] != 0 && ctx->unplaced[block] > 1U)) {
				ctx->direct_cursor[active_loop]++;
				continue;
			}

			cand_direct = block;
			break;
		}

		/* Advances the child-loop cursor past completely placed inner loops. */
		cand_child = IR_NONE;
		while (ctx->child_cursor[active_loop] < ctx->child_end[active_loop]) {
			child = ctx->child_loops[ctx->child_cursor[active_loop]];
			if (ctx->unplaced[child] == 0) {
				ctx->child_cursor[active_loop]++;
				continue;
			}

			cand_child = ctx->static_min[child];
			break;
		}

		if (cand_direct != IR_NONE && (cand_child == IR_NONE || cand_direct <= cand_child))
			return cand_direct;

		if (cand_child != IR_NONE)
			return cand_child;
	}

	/* Falls back to the lowest-numbered unplaced block in the function. */
	while (ctx->global_cursor < ctx->block_count && ctx->placed[ctx->global_cursor] != 0)
		ctx->global_cursor++;

	return ctx->global_cursor;
}

/* Computes the greedy linear block layout starting from entry block 0. */
static void
compute_placement(
	struct place_ctx *ctx)
{
	const struct ir_inst *term;
	uint32_t curr;
	uint32_t active_loop;
	uint32_t next;

	/* Entry block 0 always stays at index 0. */
	place_block(ctx, 0);
	curr = 0;

	/* Greedily appends one block at a time until all blocks are placed. */
	while (ctx->placed_count < ctx->block_count) {
		active_loop = find_active_loop(ctx, curr);
		term = ir_block_terminator(ir_block_at(ctx->func, curr));
		next = IR_NONE;

		if (term != NULL && term->op == IR_BR)
			next = pick_from_branch(ctx, curr, active_loop, term);
		else if (term != NULL && term->op == IR_CBR)
			next = pick_from_cond(ctx, curr, active_loop, term);

		if (next == IR_NONE)
			next = pick_fallback(ctx, active_loop);

		place_block(ctx, next);
		curr = next;
	}
}
