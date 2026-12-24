/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The tables of a graph of the intermediate code (ir.h): blocks, the edges
 * into them, nodes, their arguments, states and the entries the states and
 * the blocks' exits are made of, and the tree of the blocks' dominators.
 *
 * Every table is one malloc'ed array that doubles when it is full, so an
 * addition may move it: a pointer taken before an addition is no good after
 * it.  A caller keeps ids and looks the block or node up again where it uses
 * it.  A list of a block's nodes is threaded through the nodes by their ids.
 */

#include "vm/jit/ir.h"
#include "vm/bytecode.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* The room a table first has. */
#define IR_TABLE_FIRST		16U

/* The most blocks and states: every one has at least a node, or comes from one; an edge into each of two. */
#define IR_BLOCKS_MAX		VM_JIT_IR_NODES_MAX
#define IR_STATES_MAX		VM_JIT_IR_NODES_MAX
#define IR_PREDS_MAX		(2U * VM_JIT_IR_NODES_MAX)

static int ir_grow(void **table, uint32_t *capacity, uint32_t count, uint32_t more, uint32_t most, size_t size);
static int ir_add_entries(struct vm_jit_ir *graph, uint32_t count, uint32_t *first);
static uint32_t ir_common_dominator(const struct vm_jit_ir *graph, uint32_t one, uint32_t other);

/* Makes a graph empty. */
void
vm_jit_ir_init(
	struct vm_jit_ir *graph)
{
	memset(graph, 0, sizeof(*graph));
}

/* Gives back a graph's tables and leaves it empty. */
void
vm_jit_ir_release(
	struct vm_jit_ir *graph)
{
	/* Each table is its own piece. */
	free(graph->blocks);
	free(graph->preds);
	free(graph->nodes);
	free(graph->args);
	free(graph->states);
	free(graph->entries);
	vm_jit_ir_init(graph);
}

/* Adds a block of a kind, with no node and no edge yet, and gives its id. */
int
vm_jit_ir_add_block(
	struct vm_jit_ir *graph,
	uint32_t kind,
	uint32_t *block)
{
	struct vm_jit_ir_block *added;
	void *table;
	int error;

	/* Room for one more. */
	table = graph->blocks;
	error = ir_grow(&table, &graph->block_capacity, graph->block_count, 1U, IR_BLOCKS_MAX, sizeof(*graph->blocks));
	graph->blocks = table;
	if (error != 0)
		return error;

	/* The new block. */
	added = &graph->blocks[graph->block_count];
	memset(added, 0, sizeof(*added));
	added->kind = kind;
	added->flow = VM_JIT_IR_NONE;
	added->pc = VM_JIT_IR_NONE;
	added->first = VM_JIT_IR_NONE;
	added->last = VM_JIT_IR_NONE;
	added->succ[0] = VM_JIT_IR_NONE;
	added->succ[1] = VM_JIT_IR_NONE;
	added->idom = VM_JIT_IR_NONE;
	*block = graph->block_count;
	graph->block_count++;

	/* Succeeded: the block is added. */
	return 0;
}

/*
 * Adds a node of an operation at the end of a block, with room for its
 * arguments, which are filled with NONE and written by the caller; gives its
 * id.
 */
int
vm_jit_ir_add_node(
	struct vm_jit_ir *graph,
	uint32_t block,
	uint32_t op,
	uint32_t arg_count,
	uint32_t *node)
{
	struct vm_jit_ir_node *added;
	struct vm_jit_ir_block *owner;
	void *table;
	uint32_t index;
	uint32_t id;
	int error;

	/* Room for the node and for its arguments. */
	table = graph->nodes;
	error = ir_grow(&table, &graph->node_capacity, graph->node_count, 1U, VM_JIT_IR_NODES_MAX, sizeof(*graph->nodes));
	graph->nodes = table;
	if (error != 0)
		return error;
	table = graph->args;
	error = ir_grow(&table, &graph->arg_capacity, graph->arg_count, arg_count, VM_JIT_IR_ARGS_MAX, sizeof(*graph->args));
	graph->args = table;
	if (error != 0)
		return error;

	/* The new node, which belongs to no instruction yet. */
	id = graph->node_count;
	added = &graph->nodes[id];
	memset(added, 0, sizeof(*added));
	added->op = (uint16_t)op;
	added->repr = VM_JIT_REPR_NONE;
	added->opcode = VM_OP_NOP;
	added->pc = VM_JIT_IR_NONE;
	added->block = block;
	added->args = graph->arg_count;
	added->arg_count = arg_count;
	added->state = VM_JIT_IR_NONE;

	/* Its arguments are for the caller to write. */
	for (index = 0; index < arg_count; index++)
		graph->args[graph->arg_count + index] = VM_JIT_IR_NONE;

	graph->arg_count += arg_count;
	graph->node_count++;

	/* At the end of the block's list. */
	owner = &graph->blocks[block];
	added->prev = owner->last;
	added->next = VM_JIT_IR_NONE;
	if (owner->last == VM_JIT_IR_NONE)
		owner->first = id;
	else
		graph->nodes[owner->last].next = id;
	owner->last = id;
	*node = id;

	/* Succeeded: the node is added. */
	return 0;
}

/*
 * Adds the state before the instruction at pc with room for count registers,
 * whose entries are filled with NONE and written by the caller; gives its id.
 */
int
vm_jit_ir_add_state(
	struct vm_jit_ir *graph,
	uint32_t pc,
	uint32_t count,
	uint32_t *state)
{
	struct vm_jit_ir_state *added;
	void *table;
	uint32_t first;
	int error;

	/* Room for the state and its entries. */
	table = graph->states;
	error = ir_grow(&table, &graph->state_capacity, graph->state_count, 1U, IR_STATES_MAX, sizeof(*graph->states));
	graph->states = table;
	if (error != 0)
		return error;
	error = ir_add_entries(graph, count, &first);
	if (error != 0)
		return error;

	/* The new state. */
	added = &graph->states[graph->state_count];
	added->pc = pc;
	added->first = first;
	added->count = count;
	*state = graph->state_count;
	graph->state_count++;

	/* Succeeded: the state is added. */
	return 0;
}

/*
 * Gives a block the list of the count registers alive at its end, whose
 * entries are filled with NONE and written by the caller, in rising order of
 * the registers.
 */
int
vm_jit_ir_add_outs(
	struct vm_jit_ir *graph,
	uint32_t block,
	uint32_t count)
{
	uint32_t first;
	int error;

	/* The entries of the list. */
	error = ir_add_entries(graph, count, &first);
	if (error != 0)
		return error;

	/* The block's list of them. */
	graph->blocks[block].outs = first;
	graph->blocks[block].out_count = count;

	/* Succeeded: the list is there. */
	return 0;
}

/*
 * Writes every block's edges in from the successors of all blocks, taken in
 * the order of the blocks' ids and of their successors, and marks the blocks
 * an edge comes into from the block itself or a later one.  On a failure the
 * blocks' edges in are not to be read: the graph is only to be released.
 */
int
vm_jit_ir_link_preds(
	struct vm_jit_ir *graph)
{
	struct vm_jit_ir_block *target;
	void *table;
	uint32_t block;
	uint32_t edge;
	uint32_t total;
	uint32_t next;
	int error;

	/* How many edges come into each block. */
	for (block = 0; block < graph->block_count; block++) {
		graph->blocks[block].pred_count = 0;
		graph->blocks[block].flags &= ~VM_JIT_IR_BLOCK_LOOP;
	}

	/* Counted from the successors. */
	total = 0;
	for (block = 0; block < graph->block_count; block++) {
		for (edge = 0; edge < graph->blocks[block].succ_count; edge++) {
			next = graph->blocks[block].succ[edge];
			graph->blocks[next].pred_count++;
			total++;
		}
	}

	/* Room for all of them, each block's together. */
	graph->pred_count = 0;
	table = graph->preds;
	error = ir_grow(&table, &graph->pred_capacity, 0, total, IR_PREDS_MAX, sizeof(*graph->preds));
	graph->preds = table;
	if (error != 0)
		return error;
	for (block = 0; block < graph->block_count; block++) {
		graph->blocks[block].preds = graph->pred_count;
		graph->pred_count += graph->blocks[block].pred_count;
		graph->blocks[block].pred_count = 0;
	}

	/* Each edge in its place. */
	for (block = 0; block < graph->block_count; block++) {
		for (edge = 0; edge < graph->blocks[block].succ_count; edge++) {
			next = graph->blocks[block].succ[edge];
			target = &graph->blocks[next];
			graph->preds[target->preds + target->pred_count] = block;
			target->pred_count++;
			if (block >= next)
				target->flags |= VM_JIT_IR_BLOCK_LOOP;
		}
	}

	/* Succeeded: the edges are linked. */
	return 0;
}

/* Takes a node out of its block; what uses it must no longer do so. */
void
vm_jit_ir_unlink(
	struct vm_jit_ir *graph,
	uint32_t node)
{
	struct vm_jit_ir_node *taken;
	struct vm_jit_ir_block *owner;

	/* A node already taken out stays out. */
	taken = &graph->nodes[node];
	if (taken->block == VM_JIT_IR_NONE)
		return;

	/* Its neighbours, or the block's ends, are joined. */
	owner = &graph->blocks[taken->block];
	if (taken->prev == VM_JIT_IR_NONE)
		owner->first = taken->next;
	else
		graph->nodes[taken->prev].next = taken->next;
	if (taken->next == VM_JIT_IR_NONE)
		owner->last = taken->prev;
	else
		graph->nodes[taken->next].prev = taken->prev;

	/* It is no node any more. */
	taken->op = VM_JIT_IR_NOTHING;
	taken->repr = VM_JIT_REPR_NONE;
	taken->block = VM_JIT_IR_NONE;
	taken->prev = VM_JIT_IR_NONE;
	taken->next = VM_JIT_IR_NONE;
}

/* Moves a node to just before another node of the same block. */
void
vm_jit_ir_move_before(
	struct vm_jit_ir *graph,
	uint32_t node,
	uint32_t before)
{
	struct vm_jit_ir_node *moved;
	struct vm_jit_ir_node *target;
	struct vm_jit_ir_block *owner;

	/* Out of its place: its neighbours, or the block's ends, are joined. */
	moved = &graph->nodes[node];
	owner = &graph->blocks[moved->block];
	if (moved->prev == VM_JIT_IR_NONE)
		owner->first = moved->next;
	else
		graph->nodes[moved->prev].next = moved->next;
	if (moved->next == VM_JIT_IR_NONE)
		owner->last = moved->prev;
	else
		graph->nodes[moved->next].prev = moved->prev;

	/* In again, before the target. */
	target = &graph->nodes[before];
	moved->prev = target->prev;
	moved->next = before;
	if (target->prev == VM_JIT_IR_NONE)
		owner->first = node;
	else
		graph->nodes[target->prev].next = node;
	target->prev = node;
}

/*
 * Fills every block's dominator and depth in the dominators' tree, by the
 * iteration of Cooper, Harvey and Kennedy.  The blocks' ids are an order in
 * which every edge but a loop's goes forward, and every block is reached
 * from block 0, so a dominator has a smaller id than the block it
 * dominates.
 */
void
vm_jit_ir_dominators(
	struct vm_jit_ir *graph)
{
	struct vm_jit_ir_block *block;
	uint32_t id;
	uint32_t edge;
	uint32_t pred;
	uint32_t found;
	int changed;

	/* Nothing known yet; block 0 is the root. */
	for (id = 0; id < graph->block_count; id++) {
		graph->blocks[id].idom = VM_JIT_IR_NONE;
		graph->blocks[id].depth = 0;
	}

	/* Passes until none moves a dominator. */
	changed = 1;
	while (changed != 0) {
		changed = 0;
		for (id = 1; id < graph->block_count; id++) {
			block = &graph->blocks[id];
			found = VM_JIT_IR_NONE;

			/* What all the predecessors whose dominator is known have in common. */
			for (edge = 0; edge < block->pred_count; edge++) {
				pred = graph->preds[block->preds + edge];
				if (pred != 0 && graph->blocks[pred].idom == VM_JIT_IR_NONE)
					continue;
				if (found == VM_JIT_IR_NONE)
					found = pred;
				else
					found = ir_common_dominator(graph, pred, found);
			}

			/* A dominator that moved asks for another pass. */
			if (found != block->idom) {
				block->idom = found;
				changed = 1;
			}
		}
	}

	/* A dominator comes before what it dominates, so one pass gives the depths. */
	for (id = 1; id < graph->block_count; id++) {
		block = &graph->blocks[id];
		if (block->idom != VM_JIT_IR_NONE)
			block->depth = graph->blocks[block->idom].depth + 1U;
	}
}

/*
 * Makes room for more items after count in a table, doubling it.  Returns 0,
 * E2BIG past the table's limit, or ENOMEM; on a failure the table stays as
 * it was.
 */
static int
ir_grow(
	void **table,
	uint32_t *capacity,
	uint32_t count,
	uint32_t more,
	uint32_t most,
	size_t size)
{
	uint64_t need;
	uint32_t wanted;
	void *grown;

	/* Within the limit, and the room that is there may do. */
	need = (uint64_t)count + more;
	if (need > most)
		return E2BIG;
	if (need <= *capacity)
		return 0;

	/* Doubled until it holds them; the limits are small enough not to overflow. */
	wanted = *capacity;
	if (wanted < IR_TABLE_FIRST)
		wanted = IR_TABLE_FIRST;
	while (wanted < need)
		wanted *= 2U;
	grown = realloc(*table, (size_t)wanted * size);
	if (grown == NULL)
		return ENOMEM;
	*table = grown;
	*capacity = wanted;

	/* Succeeded: the table has room. */
	return 0;
}

/* Adds count entries, filled with NONE, and gives the first one's place. */
static int
ir_add_entries(
	struct vm_jit_ir *graph,
	uint32_t count,
	uint32_t *first)
{
	void *table;
	uint32_t index;
	int error;

	/* Room for them. */
	table = graph->entries;
	error = ir_grow(&table, &graph->entry_capacity, graph->entry_count, count, VM_JIT_IR_ENTRIES_MAX,
			sizeof(*graph->entries));
	graph->entries = table;
	if (error != 0)
		return error;

	/* Nothing written yet. */
	*first = graph->entry_count;
	for (index = 0; index < count; index++) {
		graph->entries[graph->entry_count + index].reg = VM_JIT_IR_NONE;
		graph->entries[graph->entry_count + index].value = VM_JIT_IR_NONE;
	}
	graph->entry_count += count;

	/* Succeeded: the entries are added. */
	return 0;
}

/* Gives the nearest block that dominates both, walking up from the later of the two. */
static uint32_t
ir_common_dominator(
	const struct vm_jit_ir *graph,
	uint32_t one,
	uint32_t other)
{
	/* Up from the later block until the two meet. */
	while (one != other) {
		if (one > other)
			one = graph->blocks[one].idom;
		else
			other = graph->blocks[other].idom;
	}

	/* Succeeded: the block both come up to. */
	return one;
}
