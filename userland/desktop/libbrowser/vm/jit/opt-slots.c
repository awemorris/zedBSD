/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The plan of a specialized graph (opt.h).
 *
 * The typed values get slots first: the blocks and their nodes are numbered
 * one after the other, each typed value lives from its definition to the
 * last use of it (the arguments of a node, its state, a block's end, a phi's
 * argument at the end of the predecessor), and a value alive into a loop
 * lives to the loop's end.  A slot is given to the values whose lives do not
 * meet, as a linear scan with no machine register does.
 *
 * Then the blocks are walked, each with what the registers of the frame hold
 * at its start, and the writes, the operands and the exit records of each
 * node are made as the registers' contents change.  At last the copies into
 * the typed phis of each edge are put in order.
 */

#include "vm/jit/opt.h"
#include "vm/jit/typed.h"
#include "vm/bytecode.h"
#include "vm/vm.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* The block size of the arena of one plan's work tables. */
#define OPT_ARENA_BLOCK		((size_t)16U * 1024U)

/* What the making of one plan works with; its tables are in the arena. */
struct opt_making {
	const struct vm_jit_ir *graph;
	struct vm_jit_opt_plan *plan;
	struct wb_arena arena;
	uint32_t registers;			/* of the unit's frame */
	uint32_t *start;			/* by block: its first place in the numbering */
	uint32_t *end;				/* by block: the place after its nodes */
	uint32_t *position;			/* by node: where it is defined */
	uint32_t *last;				/* by node: the last place its value is used */
	uint32_t *holds;			/* by register: the value the frame has there, NONE when not known */
	uint32_t *wanted;			/* by register: the value the list being made wants there, NONE without */
	uint32_t *converted;			/* the values the list being made has converted, in their temporaries' order */
	uint32_t converted_count;
	struct vm_jit_opt_move *copies;		/* the list's copies, room for one by register */
	struct vm_jit_opt_move *ordered;	/* and in their order, room for two by register */
	uint32_t copy_count;
};

static int opt_prepare(struct opt_making *making);
static int opt_typed(const struct vm_jit_ir *graph, uint32_t node);
static int opt_constant(uint32_t op);
static void opt_number(struct opt_making *making);
static void opt_lives(struct opt_making *making);
static void opt_use(struct opt_making *making, uint32_t value, uint32_t at);
static void opt_loops(struct opt_making *making);
static int opt_assign(struct opt_making *making);
static int opt_walk(struct opt_making *making);
static void opt_head(struct opt_making *making, uint32_t block);
static uint32_t opt_out(const struct vm_jit_ir *graph, uint32_t block, uint32_t reg);
static int opt_node(struct opt_making *making, uint32_t block, uint32_t node);
static int opt_typed_node(struct opt_making *making, uint32_t node);
static int opt_done_generically(struct opt_making *making, uint32_t node);
static int opt_ending(struct opt_making *making, uint32_t block, uint32_t node);
static int opt_reads(struct opt_making *making, uint32_t node);
static int opt_state_wants(struct opt_making *making, uint32_t node);
static int opt_end_wants(struct opt_making *making, uint32_t block);
static int opt_boxed_phi(const struct vm_jit_ir *graph, uint32_t block, uint32_t reg);
static int opt_want(struct opt_making *making, uint32_t reg, uint32_t value);
static int opt_write(struct opt_making *making, struct vm_jit_opt_writes *writes);
static int opt_source(struct opt_making *making, uint32_t value, struct vm_jit_opt_place *place);
static uint32_t opt_holder(const struct opt_making *making, uint32_t value);
static void opt_immediate(const struct vm_jit_ir *graph, uint32_t value, struct vm_jit_opt_place *place);
static int opt_convert(struct opt_making *making, uint32_t value, uint32_t operation, uint32_t *temp);
static int opt_flush(struct opt_making *making, struct vm_jit_opt_writes *writes);
static int opt_operand(struct opt_making *making, uint32_t node, uint32_t value);
static int opt_exit(struct opt_making *making, uint32_t node, uint32_t why);
static int opt_restore(struct opt_making *making, uint32_t reg, uint32_t value);
static int opt_edges(struct opt_making *making, uint32_t block);
static int opt_edge(struct opt_making *making, uint32_t block, uint32_t edge);
static uint32_t opt_pred_index(const struct vm_jit_ir *graph, uint32_t block, uint32_t edge);
static int opt_phi_copy(struct opt_making *making, uint32_t phi, uint32_t value);
static int opt_same_place(const struct vm_jit_opt_place *one, const struct vm_jit_opt_place *other);

/*
 * Makes the plan of a specialized graph: the typed values' slots, and each
 * node's operands, writes and exit record and each edge's copies.  plan is
 * empty or not yet initialized.  Returns 0, ENOMEM, E2BIG past
 * VM_JIT_OPT_SLOTS_MAX slots, or EINVAL for a graph made without types or
 * one in which a boxed value has no home.  On a failure the plan is left
 * empty.
 */
int
vm_jit_opt_plan_make(
	struct vm_jit_opt_plan *plan,
	const struct vm_jit_ir *graph)
{
	struct opt_making making;
	int error;

	/* An empty plan. */
	memset(plan, 0, sizeof(*plan));

	/* Only a graph made with types keeps the states the writes need. */
	if (graph->specialized == 0U)
		return EINVAL;

	/* Made with tables of its own, which go when it is made. */
	memset(&making, 0, sizeof(making));
	making.graph = graph;
	making.plan = plan;
	making.registers = graph->flow->code->register_count;
	wb_arena_init(&making.arena, OPT_ARENA_BLOCK);
	error = opt_prepare(&making);

	/* The values' lives, and their slots. */
	if (error == 0) {
		opt_number(&making);
		opt_lives(&making);
		opt_loops(&making);
		error = opt_assign(&making);
	}

	/* The nodes and the edges. */
	if (error == 0)
		error = opt_walk(&making);

	/* The temporaries and the truth follow the values' slots, all within a load's reach. */
	if (error == 0) {
		plan->truth_slot = plan->value_slots + plan->temp_slots;
		plan->slot_count = plan->truth_slot + 1U;
		if (plan->slot_count > VM_JIT_OPT_SLOTS_MAX)
			error = E2BIG;
	}

	/* The work tables go; a plan that failed goes too. */
	wb_arena_release(&making.arena);
	if (error != 0) {
		vm_jit_opt_plan_release(plan);
		return error;
	}

	/* Succeeded: the plan is made. */
	return 0;
}

/* Gives back a plan's tables and leaves it empty. */
void
vm_jit_opt_plan_release(
	struct vm_jit_opt_plan *plan)
{
	/* The tables by id. */
	free(plan->slot);
	free(plan->nodes);
	free(plan->blocks);

	/* What they name. */
	wb_vector_release(&plan->converts);
	wb_vector_release(&plan->moves);
	wb_vector_release(&plan->operands);
	wb_vector_release(&plan->exits);
	wb_vector_release(&plan->values);
	memset(plan, 0, sizeof(*plan));
}

/*
 * Orders copies that are to happen at once.  A copy of a place onto itself is
 * dropped; a copy goes once nothing still to be done reads the place it
 * writes; what is left then is cycles, each broken by keeping one place's
 * value in the scratch register and reading it from there.  Returns 0,
 * ENOMEM, or EINVAL for a write of no register or slot or two of one place;
 * ordered has room for twice count.
 */
int
vm_jit_opt_copies(
	const struct vm_jit_opt_move *wanted,
	uint32_t count,
	struct vm_jit_opt_move *ordered,
	uint32_t *ordered_count)
{
	struct vm_jit_opt_move *pending;
	uint32_t *readers;
	uint32_t *ready;
	uint8_t *done;
	struct vm_jit_opt_move move;
	uint32_t kept;
	uint32_t left;
	uint32_t top;
	uint32_t index;
	uint32_t other;
	uint32_t made;
	int same;

	*ordered_count = 0;
	if (count == 0U)
		return 0;

	/* Each written place is a register or a slot, and written once. */
	for (index = 0; index < count; index++) {
		if (wanted[index].to.kind != VM_JIT_OPT_PLACE_REGISTER && wanted[index].to.kind != VM_JIT_OPT_PLACE_SLOT)
			return EINVAL;
		for (other = 0; other < index; other++) {
			same = opt_same_place(&wanted[other].to, &wanted[index].to);
			if (same)
				return EINVAL;
		}
	}

	/* The work tables, one piece each. */
	pending = malloc((size_t)count * sizeof(*pending));
	if (pending == NULL)
		return ENOMEM;
	readers = malloc((size_t)count * sizeof(*readers));
	if (readers == NULL) {
		free(pending);
		return ENOMEM;
	}
	ready = malloc((size_t)count * sizeof(*ready));
	if (ready == NULL) {
		free(readers);
		free(pending);
		return ENOMEM;
	}
	done = calloc(count, sizeof(*done));
	if (done == NULL) {
		free(ready);
		free(readers);
		free(pending);
		return ENOMEM;
	}

	/* The copies that change something. */
	kept = 0;
	for (index = 0; index < count; index++) {
		same = opt_same_place(&wanted[index].to, &wanted[index].from);
		if (same)
			continue;
		pending[kept] = wanted[index];
		kept++;
	}

	/* How many copies still read what each writes; those read by none may go. */
	top = 0;
	for (index = 0; index < kept; index++) {
		readers[index] = 0;
		for (other = 0; other < kept; other++) {
			same = opt_same_place(&pending[other].from, &pending[index].to);
			if (same && other != index)
				readers[index]++;
		}
		if (readers[index] == 0U) {
			ready[top] = index;
			top++;
		}
	}

	/* One copy after another. */
	made = 0;
	left = kept;
	while (left > 0U) {
		/* Only cycles are left: one of its places is kept aside, and what reads it reads the scratch. */
		if (top == 0U) {
			index = 0;
			while (done[index] != 0U)
				index++;
			memset(&move, 0, sizeof(move));
			move.to.kind = VM_JIT_OPT_PLACE_SCRATCH;
			move.from = pending[index].to;
			ordered[made] = move;
			made++;
			for (other = 0; other < kept; other++) {
				if (done[other] != 0U)
					continue;
				same = opt_same_place(&pending[other].from, &pending[index].to);
				if (same)
					pending[other].from = move.to;
			}
			readers[index] = 0;
			ready[top] = index;
			top++;
			continue;
		}

		/* A copy whose written place is read no more. */
		top--;
		index = ready[top];
		ordered[made] = pending[index];
		made++;
		done[index] = 1;
		left--;

		/* What it read is read once less. */
		for (other = 0; other < kept; other++) {
			if (done[other] != 0U)
				continue;
			same = opt_same_place(&pending[other].to, &pending[index].from);
			if (!same)
				continue;
			readers[other]--;
			if (readers[other] == 0U) {
				ready[top] = other;
				top++;
			}
		}
	}

	/* The work tables are done with. */
	free(done);
	free(ready);
	free(readers);
	free(pending);
	*ordered_count = made;

	/* Succeeded: the copies are in their order. */
	return 0;
}

/* Makes the plan's tables and the work tables. */
static int
opt_prepare(
	struct opt_making *making)
{
	const struct vm_jit_ir *graph;
	struct vm_jit_opt_plan *plan;
	size_t nodes;
	size_t blocks;
	size_t registers;
	uint32_t index;

	/* The plan's tables by id. */
	graph = making->graph;
	plan = making->plan;
	nodes = (size_t)graph->node_count + 1U;
	blocks = (size_t)graph->block_count + 1U;
	registers = (size_t)making->registers + 1U;
	plan->node_count = graph->node_count;
	plan->block_count = graph->block_count;
	plan->slot = malloc(nodes * sizeof(*plan->slot));
	if (plan->slot == NULL)
		return ENOMEM;
	plan->nodes = calloc(nodes, sizeof(*plan->nodes));
	if (plan->nodes == NULL)
		return ENOMEM;
	plan->blocks = calloc(blocks, sizeof(*plan->blocks));
	if (plan->blocks == NULL)
		return ENOMEM;
	for (index = 0; index < graph->node_count; index++) {
		plan->slot[index] = VM_JIT_OPT_NONE;
		plan->nodes[index].exit = VM_JIT_OPT_NONE;
	}

	/* What they name. */
	wb_vector_init(&plan->converts, sizeof(struct vm_jit_opt_convert));
	wb_vector_init(&plan->moves, sizeof(struct vm_jit_opt_move));
	wb_vector_init(&plan->operands, sizeof(struct vm_jit_opt_place));
	wb_vector_init(&plan->exits, sizeof(struct vm_jit_opt_exit));
	wb_vector_init(&plan->values, sizeof(struct vm_jit_opt_value));

	/* The numbering's and the lives' tables. */
	making->start = wb_arena_alloc(&making->arena, blocks * sizeof(*making->start));
	if (making->start == NULL)
		return ENOMEM;
	making->end = wb_arena_alloc(&making->arena, blocks * sizeof(*making->end));
	if (making->end == NULL)
		return ENOMEM;
	making->position = wb_arena_alloc(&making->arena, nodes * sizeof(*making->position));
	if (making->position == NULL)
		return ENOMEM;
	making->last = wb_arena_alloc(&making->arena, nodes * sizeof(*making->last));
	if (making->last == NULL)
		return ENOMEM;

	/* The walk's tables, by register and by node. */
	making->holds = wb_arena_alloc(&making->arena, registers * sizeof(*making->holds));
	if (making->holds == NULL)
		return ENOMEM;
	making->wanted = wb_arena_alloc(&making->arena, registers * sizeof(*making->wanted));
	if (making->wanted == NULL)
		return ENOMEM;
	for (index = 0; index < making->registers; index++)
		making->wanted[index] = VM_JIT_IR_NONE;
	making->converted = wb_arena_alloc(&making->arena, registers * sizeof(*making->converted));
	if (making->converted == NULL)
		return ENOMEM;
	making->copies = wb_arena_alloc(&making->arena, registers * sizeof(*making->copies));
	if (making->copies == NULL)
		return ENOMEM;
	making->ordered = wb_arena_alloc(&making->arena, 2U * registers * sizeof(*making->ordered));
	if (making->ordered == NULL)
		return ENOMEM;

	/* Succeeded: the tables are there. */
	return 0;
}

/* Tells whether a node's value is held typed in a slot: a typed node or phi, not a constant. */
static int
opt_typed(
	const struct vm_jit_ir *graph,
	uint32_t node)
{
	const struct vm_jit_ir_node *made;

	/* A constant held as an int32 has no home either. */
	made = &graph->nodes[node];
	if (made->op == VM_JIT_IR_INT)
		return 0;

	/* The kinds a slot holds. */
	if (made->repr == VM_JIT_REPR_INT32 || made->repr == VM_JIT_REPR_DOUBLE || made->repr == VM_JIT_REPR_BOOL)
		return 1;

	/* Boxed, or no value. */
	return 0;
}

/* Tells whether a node makes a constant. */
static int
opt_constant(
	uint32_t op)
{
	if (op == VM_JIT_IR_UNDEFINED || op == VM_JIT_IR_EMPTY || op == VM_JIT_IR_INT || op == VM_JIT_IR_POOL)
		return 1;

	/* A value made at run time. */
	return 0;
}

/* Numbers the blocks and their nodes in the order of the blocks' ids; a block's phis are defined at its start. */
static void
opt_number(
	struct opt_making *making)
{
	const struct vm_jit_ir *graph;
	uint32_t block;
	uint32_t node;
	uint32_t next;

	/* One place for each block's start, each node but a phi, and each block's end. */
	graph = making->graph;
	next = 0;
	for (block = 0; block < graph->block_count; block++) {
		making->start[block] = next;
		next++;
		for (node = graph->blocks[block].first; node != VM_JIT_IR_NONE; node = graph->nodes[node].next) {
			if (graph->nodes[node].op == VM_JIT_IR_PHI) {
				making->position[node] = making->start[block];
			} else {
				making->position[node] = next;
				next++;
			}
		}
		making->end[block] = next;
		next++;
	}
}

/* Finds the last use of every value: each node's arguments and state, each block's end, each phi's arguments. */
static void
opt_lives(
	struct opt_making *making)
{
	const struct vm_jit_ir *graph;
	const struct vm_jit_ir_node *made;
	const struct vm_jit_ir_state *state;
	const struct vm_jit_ir_block *owner;
	uint32_t block;
	uint32_t node;
	uint32_t index;
	uint32_t pred;
	uint32_t value;

	/* A value unused after its definition ends there. */
	graph = making->graph;
	for (node = 0; node < graph->node_count; node++) {
		if (graph->nodes[node].block != VM_JIT_IR_NONE)
			making->last[node] = making->position[node];
	}

	/* What each block and node uses. */
	for (block = 0; block < graph->block_count; block++) {
		owner = &graph->blocks[block];
		for (node = owner->first; node != VM_JIT_IR_NONE; node = graph->nodes[node].next) {
			made = &graph->nodes[node];

			/* A phi's argument is used at the end of the predecessor it comes from. */
			if (made->op == VM_JIT_IR_PHI) {
				for (index = 0; index < made->arg_count; index++) {
					pred = graph->preds[owner->preds + index];
					value = graph->args[made->args + index];
					opt_use(making, value, making->end[pred]);
				}
				continue;
			}

			/* A node's arguments, and the values its state keeps. */
			for (index = 0; index < made->arg_count; index++) {
				value = graph->args[made->args + index];
				opt_use(making, value, making->position[node]);
			}
			if (made->state == VM_JIT_IR_NONE)
				continue;
			state = &graph->states[made->state];
			for (index = 0; index < state->count; index++) {
				value = graph->entries[state->first + index].value;
				opt_use(making, value, making->position[node]);
			}
		}

		/* The values alive at the block's end. */
		for (index = 0; index < owner->out_count; index++) {
			value = graph->entries[owner->outs + index].value;
			opt_use(making, value, making->end[block]);
		}
	}
}

/* Keeps a value alive to the place it is used at. */
static void
opt_use(
	struct opt_making *making,
	uint32_t value,
	uint32_t at)
{
	if (making->last[value] < at)
		making->last[value] = at;
}

/*
 * Lets every value alive at a loop's head, defined before it, live to the
 * loop's end: the end of the block whose edge goes back to the head.  Passes
 * until nothing moves, for loops in loops.
 */
static void
opt_loops(
	struct opt_making *making)
{
	const struct vm_jit_ir *graph;
	uint32_t block;
	uint32_t head;
	uint32_t edge;
	uint32_t node;
	uint32_t start;
	uint32_t end;
	int typed;
	int changed;

	graph = making->graph;
	changed = 1;
	while (changed != 0) {
		changed = 0;
		for (block = 0; block < graph->block_count; block++) {
			for (edge = 0; edge < graph->blocks[block].succ_count; edge++) {
				/* Only an edge back. */
				head = graph->blocks[block].succ[edge];
				if (head > block)
					continue;

				/* Each value from before the head that is used at it or after. */
				start = making->start[head];
				end = making->end[block];
				for (node = 0; node < graph->node_count; node++) {
					if (graph->nodes[node].block == VM_JIT_IR_NONE)
						continue;
					typed = opt_typed(graph, node);
					if (!typed)
						continue;
					if (making->position[node] >= start ||
					    making->last[node] < start ||
					    making->last[node] >= end)
						continue;
					making->last[node] = end;
					changed = 1;
				}
			}
		}
	}
}

/*
 * Gives each typed value, in the order of the definitions, the lowest slot
 * whose value is not used at or after its definition.
 */
static int
opt_assign(
	struct opt_making *making)
{
	const struct vm_jit_ir *graph;
	struct vm_jit_opt_plan *plan;
	uint32_t busy[VM_JIT_OPT_SLOTS_MAX];
	uint32_t used;
	uint32_t block;
	uint32_t node;
	uint32_t slot;
	int typed;

	graph = making->graph;
	plan = making->plan;
	used = 0;
	for (block = 0; block < graph->block_count; block++) {
		for (node = graph->blocks[block].first; node != VM_JIT_IR_NONE; node = graph->nodes[node].next) {
			typed = opt_typed(graph, node);
			if (!typed)
				continue;

			/* The first slot free before the definition, else a new one. */
			for (slot = 0; slot < used; slot++) {
				if (busy[slot] < making->position[node])
					break;
			}
			if (slot == VM_JIT_OPT_SLOTS_MAX)
				return E2BIG;
			if (slot == used)
				used++;
			busy[slot] = making->last[node];
			plan->slot[node] = slot;
		}
	}
	plan->value_slots = used;

	/* Succeeded: each typed value has its slot. */
	return 0;
}

/* Walks every block: its head, its nodes, its edges. */
static int
opt_walk(
	struct opt_making *making)
{
	const struct vm_jit_ir *graph;
	uint32_t block;
	uint32_t node;
	int error;

	graph = making->graph;
	for (block = 0; block < graph->block_count; block++) {
		/* What the frame holds as the block starts, then what each node does with it. */
		opt_head(making, block);
		for (node = graph->blocks[block].first; node != VM_JIT_IR_NONE; node = graph->nodes[node].next) {
			error = opt_node(making, block, node);
			if (error != 0)
				return error;
		}

		/* The copies into the typed phis it goes on to. */
		error = opt_edges(making, block);
		if (error != 0)
			return error;
	}

	/* Succeeded: the walk is done. */
	return 0;
}

/*
 * Sets what each register holds at a block's start (opt.h's rules): the
 * values the predecessors agree on, a boxed phi, nothing known else.  The
 * entry block's registers come from its nodes.
 */
static void
opt_head(
	struct opt_making *making,
	uint32_t block)
{
	const struct vm_jit_ir *graph;
	const struct vm_jit_ir_block *owner;
	const struct vm_jit_ir_node *made;
	const struct vm_jit_ir_node *step;
	const uint32_t *live;
	const uint32_t *words;
	uint32_t flow;
	uint32_t reg;
	uint32_t pred;
	uint32_t index;
	uint32_t value;
	uint32_t other;
	uint32_t node;
	uint32_t last;
	int alive;

	/* Nothing known at first. */
	graph = making->graph;
	owner = &graph->blocks[block];
	for (reg = 0; reg < making->registers; reg++)
		making->holds[reg] = VM_JIT_IR_NONE;
	if (owner->kind == VM_JIT_IR_BLOCK_ENTRY)
		return;

	/* The registers alive here: the bytecode block's, or on an edge those of the block it goes on to. */
	flow = owner->flow;
	if (owner->kind == VM_JIT_IR_BLOCK_EDGE)
		flow = graph->blocks[owner->succ[0]].flow;
	live = &graph->flow->live_in[(size_t)flow * graph->flow->words];

	/* A value every predecessor ends with in the register, when it is boxed. */
	for (reg = 0; reg < making->registers; reg++) {
		alive = vm_jit_ir_set_has(live, reg);
		if (!alive)
			continue;
		value = VM_JIT_IR_NONE;
		for (index = 0; index < owner->pred_count; index++) {
			pred = graph->preds[owner->preds + index];
			other = opt_out(graph, pred, reg);
			if (index == 0U)
				value = other;
			if (other != value) {
				value = VM_JIT_IR_NONE;
				break;
			}
		}
		if (value != VM_JIT_IR_NONE && graph->nodes[value].repr == VM_JIT_REPR_BOXED)
			making->holds[reg] = value;
	}

	/* A phi speaks for its register. */
	for (node = owner->first; node != VM_JIT_IR_NONE; node = graph->nodes[node].next) {
		made = &graph->nodes[node];
		if (made->op != VM_JIT_IR_PHI)
			break;
		making->holds[made->aux] = VM_JIT_IR_NONE;
		if (made->repr == VM_JIT_REPR_BOXED)
			making->holds[made->aux] = node;
	}

	/* The loop's function wrote the register of its result on the way here. */
	if (owner->kind == VM_JIT_IR_BLOCK_EDGE) {
		last = graph->blocks[graph->preds[owner->preds]].last;
		step = &graph->nodes[last];
		words = graph->flow->code->words;
		reg = words[step->pc + vm_jit_ir_opcodes[step->opcode].result];
		making->holds[reg] = VM_JIT_IR_NONE;
	}
}

/* Gives the value a block ends with in a register, NONE when the register is not alive there. */
static uint32_t
opt_out(
	const struct vm_jit_ir *graph,
	uint32_t block,
	uint32_t reg)
{
	const struct vm_jit_ir_entry *entries;
	uint32_t low;
	uint32_t high;
	uint32_t middle;

	/* The list is in rising order of the registers. */
	entries = &graph->entries[graph->blocks[block].outs];
	low = 0;
	high = graph->blocks[block].out_count;
	while (low < high) {
		middle = low + (high - low) / 2U;
		if (entries[middle].reg == reg)
			return entries[middle].value;
		if (entries[middle].reg < reg)
			low = middle + 1U;
		else
			high = middle;
	}

	/* The register is not in it. */
	return VM_JIT_IR_NONE;
}

/* Plans one node and notes what it leaves in the registers. */
static int
opt_node(
	struct opt_making *making,
	uint32_t block,
	uint32_t node)
{
	const struct vm_jit_ir_node *made;
	const uint32_t *words;
	const struct vm_jit_typed *typed;
	uint32_t reg;
	int error;

	/* A typed operation reads its operands, may leave and writes its slot only. */
	made = &making->graph->nodes[node];
	typed = vm_jit_typed_op(made->op);
	if (typed != NULL) {
		error = opt_typed_node(making, node);
		return error;
	}

	/* The other nodes, by what they do. */
	error = 0;
	switch (made->op) {
	case VM_JIT_IR_PHI:
	case VM_JIT_IR_UNDEFINED:
	case VM_JIT_IR_EMPTY:
	case VM_JIT_IR_INT:
	case VM_JIT_IR_POOL:
		break;
	case VM_JIT_IR_ENTRY:
		making->holds[made->aux] = node;
		break;
	case VM_JIT_IR_PROJ:
		/* A for-in or for-of step's value, on the way on; a second result is its instruction's. */
		if (made->aux == 0U) {
			words = making->graph->flow->code->words;
			reg = words[made->pc + vm_jit_ir_opcodes[made->opcode].result];
			making->holds[reg] = node;
		}
		break;
	case VM_JIT_IR_LOOP:
		error = opt_exit(making, node, VM_JIT_OPT_WHY_LOOP);
		break;
	case VM_JIT_IR_GENERIC:
	case VM_JIT_IR_CALL:
	case VM_JIT_IR_CONSTRUCT:
		error = opt_done_generically(making, node);
		break;
	case VM_JIT_IR_JUMP:
	case VM_JIT_IR_BRANCH:
	case VM_JIT_IR_NEXT:
	case VM_JIT_IR_RETURN:
	case VM_JIT_IR_THROWS:
	case VM_JIT_IR_LEAVE:
		error = opt_ending(making, block, node);
		break;
	case VM_JIT_IR_EXITS:
		error = opt_exit(making, node, VM_JIT_OPT_WHY_OPERATION);
		break;
	default:
		error = EINVAL;
		break;
	}

	/* Reports why the node could not be planned. */
	if (error != 0)
		return error;

	/* Succeeded: the node is planned. */
	return 0;
}

/* Plans a typed operation: its operands, and its exit record when it may leave. */
static int
opt_typed_node(
	struct opt_making *making,
	uint32_t node)
{
	const struct vm_jit_ir_node *made;
	uint32_t index;
	uint32_t value;
	uint32_t marks;
	int error;

	/* Where each operand is read from. */
	made = &making->graph->nodes[node];
	for (index = 0; index < made->arg_count; index++) {
		value = making->graph->args[made->args + index];
		error = opt_operand(making, node, value);
		if (error != 0)
			return error;
	}

	/* One that may leave has its record, made as the frame is now. */
	marks = vm_jit_ir_marks(made);
	if ((marks & VM_JIT_IR_EXIT) != 0U) {
		error = opt_exit(making, node, VM_JIT_OPT_WHY_OPERATION);
		if (error != 0)
			return error;
	}

	/* Succeeded: the operation is planned. */
	return 0;
}

/*
 * Plans an instruction done generically, a call or a construction: the frame
 * made as its function and a collection need it, then its results in their
 * registers, the second first.
 */
static int
opt_done_generically(
	struct opt_making *making,
	uint32_t node)
{
	const struct vm_jit_ir_opcode *info;
	const struct vm_jit_ir_node *made;
	const uint32_t *words;
	uint32_t next;
	uint32_t reg;
	int error;

	/* What it reads and what its state keeps. */
	error = opt_reads(making, node);
	if (error != 0)
		return error;
	error = opt_state_wants(making, node);
	if (error != 0)
		return error;
	error = opt_write(making, &making->plan->nodes[node].writes);
	if (error != 0)
		return error;

	/* The second result, its own node right after. */
	made = &making->graph->nodes[node];
	info = &vm_jit_ir_opcodes[made->opcode];
	words = making->graph->flow->code->words;
	if (info->second != 0U) {
		next = made->next;
		if (next == VM_JIT_IR_NONE || making->graph->nodes[next].op != VM_JIT_IR_PROJ)
			return EINVAL;
		reg = words[made->pc + info->second];
		making->holds[reg] = next;
	}

	/* The result, which stands over a second in the same register. */
	if (info->result != 0U) {
		reg = words[made->pc + info->result];
		making->holds[reg] = node;
	}

	/* Succeeded: the instruction is planned. */
	return 0;
}

/*
 * Plans a block's last node: a jump's truth, read before the writes, then
 * the writes it and the block's end need.
 */
static int
opt_ending(
	struct opt_making *making,
	uint32_t block,
	uint32_t node)
{
	const struct vm_jit_ir_node *made;
	uint32_t value;
	int error;

	/* It must be the block's last node: the end's writes come before it. */
	made = &making->graph->nodes[node];
	if (making->graph->blocks[block].last != node)
		return EINVAL;

	/* A conditional jump's argument, from the frame as it is. */
	if (made->op == VM_JIT_IR_BRANCH) {
		value = making->graph->args[made->args];
		error = opt_operand(making, node, value);
		if (error != 0)
			return error;
	}

	/* What an instruction that calls its function reads and keeps. */
	if (made->op != VM_JIT_IR_JUMP && made->op != VM_JIT_IR_BRANCH) {
		error = opt_reads(making, node);
		if (error != 0)
			return error;
		error = opt_state_wants(making, node);
		if (error != 0)
			return error;
	}

	/* And what is alive at the end. */
	error = opt_end_wants(making, block);
	if (error != 0)
		return error;
	error = opt_write(making, &making->plan->nodes[node].writes);
	if (error != 0)
		return error;

	/* Succeeded: the last node is planned. */
	return 0;
}

/* Wants each register an instruction reads to hold the value it reads. */
static int
opt_reads(
	struct opt_making *making,
	uint32_t node)
{
	const struct vm_jit_ir_opcode *info;
	const struct vm_jit_ir_node *made;
	const uint32_t *words;
	uint32_t operand;
	uint32_t index;
	uint32_t first;
	uint32_t count;
	uint32_t place;
	uint32_t value;
	int error;

	/* The operands read, in their order, as the node's arguments are. */
	made = &making->graph->nodes[node];
	words = making->graph->flow->code->words;
	info = &vm_jit_ir_opcodes[made->opcode];
	place = 0;
	for (operand = 1; operand <= vm_opcodes[made->opcode].operand_count; operand++) {
		if ((info->reads & (1U << (operand - 1U))) == 0U)
			continue;
		if (place >= made->arg_count)
			return EINVAL;
		value = making->graph->args[made->args + place];
		error = opt_want(making, words[made->pc + operand], value);
		if (error != 0)
			return error;
		place++;
	}

	/* The range's registers. */
	if (info->range == 0U)
		return 0;
	first = words[made->pc + info->range];
	count = words[made->pc + info->range + 1U];
	for (index = 0; index < count; index++) {
		if (place >= made->arg_count)
			return EINVAL;
		value = making->graph->args[made->args + place];
		error = opt_want(making, first + index, value);
		if (error != 0)
			return error;
		place++;
	}

	/* Succeeded: what is read is wanted. */
	return 0;
}

/*
 * Wants each register of a node's state to hold its value when the value is
 * boxed or a constant, and when the instruction may go on in a new frame,
 * every one of them: the frame is all that is left of the run then.
 */
static int
opt_state_wants(
	struct opt_making *making,
	uint32_t node)
{
	const struct vm_jit_ir_node *made;
	const struct vm_jit_ir_state *state;
	const struct vm_jit_ir_entry *entry;
	uint32_t marks;
	uint32_t index;
	int typed;
	int error;

	/* A node without a state has nothing to keep. */
	made = &making->graph->nodes[node];
	if (made->state == VM_JIT_IR_NONE)
		return 0;
	marks = vm_jit_ir_marks(made);

	/* Each register of it. */
	state = &making->graph->states[made->state];
	for (index = 0; index < state->count; index++) {
		entry = &making->graph->entries[state->first + index];
		typed = opt_typed(making->graph, entry->value);
		if (typed && (marks & VM_JIT_IR_FRAME) == 0U)
			continue;
		error = opt_want(making, entry->reg, entry->value);
		if (error != 0)
			return error;
	}

	/* Succeeded: what is kept is wanted. */
	return 0;
}

/*
 * Wants each register alive at a block's end to hold its value, when it is
 * boxed or a constant, or typed and taken boxed by a successor's phi.
 */
static int
opt_end_wants(
	struct opt_making *making,
	uint32_t block)
{
	const struct vm_jit_ir_block *owner;
	const struct vm_jit_ir_entry *entry;
	uint32_t index;
	uint32_t edge;
	uint32_t next;
	int typed;
	int boxed;
	int error;

	owner = &making->graph->blocks[block];
	for (index = 0; index < owner->out_count; index++) {
		entry = &making->graph->entries[owner->outs + index];

		/* A typed value stays in its slot unless a successor wants it boxed in the frame. */
		typed = opt_typed(making->graph, entry->value);
		if (typed) {
			boxed = 0;
			for (edge = 0; edge < owner->succ_count; edge++) {
				next = owner->succ[edge];
				if (opt_boxed_phi(making->graph, next, entry->reg))
					boxed = 1;
			}
			if (!boxed)
				continue;
		}

		error = opt_want(making, entry->reg, entry->value);
		if (error != 0)
			return error;
	}

	/* Succeeded: what is alive is wanted. */
	return 0;
}

/* Tells whether a block has a boxed phi of a register. */
static int
opt_boxed_phi(
	const struct vm_jit_ir *graph,
	uint32_t block,
	uint32_t reg)
{
	const struct vm_jit_ir_node *made;
	uint32_t node;

	/* The phis stand at its head. */
	for (node = graph->blocks[block].first; node != VM_JIT_IR_NONE; node = graph->nodes[node].next) {
		made = &graph->nodes[node];
		if (made->op != VM_JIT_IR_PHI)
			break;
		if (made->aux == reg && made->repr == VM_JIT_REPR_BOXED)
			return 1;
	}

	/* No boxed phi of it. */
	return 0;
}

/* Wants a register to hold a value in the list being made; two values for one register are a fault. */
static int
opt_want(
	struct opt_making *making,
	uint32_t reg,
	uint32_t value)
{
	if (making->wanted[reg] != VM_JIT_IR_NONE && making->wanted[reg] != value)
		return EINVAL;
	making->wanted[reg] = value;

	/* Succeeded: the register is wanted. */
	return 0;
}

/*
 * Makes the writes that put every wanted value into its register that does
 * not already hold it: the boxes first, then the copies in an order that
 * reads each register before it is written.
 */
static int
opt_write(
	struct opt_making *making,
	struct vm_jit_opt_writes *writes)
{
	struct vm_jit_opt_move *copy;
	uint32_t reg;
	uint32_t value;
	int error;

	/* The registers to be written and where each value comes from, as the frame is now. */
	making->copy_count = 0;
	writes->first_convert = (uint32_t)making->plan->converts.count;
	for (reg = 0; reg < making->registers; reg++) {
		value = making->wanted[reg];
		if (value == VM_JIT_IR_NONE || making->holds[reg] == value)
			continue;
		copy = &making->copies[making->copy_count];
		memset(copy, 0, sizeof(*copy));
		copy->to.kind = VM_JIT_OPT_PLACE_REGISTER;
		copy->to.where = reg;
		error = opt_source(making, value, &copy->from);
		if (error != 0)
			return error;
		making->copy_count++;
	}

	/* The frame holds them from here on. */
	for (reg = 0; reg < making->registers; reg++) {
		value = making->wanted[reg];
		if (value != VM_JIT_IR_NONE)
			making->holds[reg] = value;
		making->wanted[reg] = VM_JIT_IR_NONE;
	}

	/* The copies in their order, after the boxes. */
	error = opt_flush(making, writes);
	if (error != 0)
		return error;

	/* Succeeded: the writes are planned. */
	return 0;
}

/*
 * Says where a value for the frame comes from: the constant itself, a
 * register that holds it, or the box of its slot in a temporary.  A boxed value
 * that is neither has no home, which is a fault.
 */
static int
opt_source(
	struct opt_making *making,
	uint32_t value,
	struct vm_jit_opt_place *place)
{
	const struct vm_jit_ir_node *made;
	uint32_t holder;
	uint32_t operation;
	uint32_t temp;
	int constant;
	int typed;
	int error;

	memset(place, 0, sizeof(*place));

	/* A constant is made where it goes. */
	made = &making->graph->nodes[value];
	constant = opt_constant(made->op);
	if (constant) {
		opt_immediate(making->graph, value, place);
		return 0;
	}

	/* A register already holds it. */
	holder = opt_holder(making, value);
	if (holder != VM_JIT_IR_NONE) {
		place->kind = VM_JIT_OPT_PLACE_REGISTER;
		place->where = holder;
		return 0;
	}

	/* A typed value is boxed from its slot. */
	typed = opt_typed(making->graph, value);
	if (!typed)
		return EINVAL;
	operation = VM_JIT_IR_BOX_INT32;
	if (made->repr == VM_JIT_REPR_DOUBLE)
		operation = VM_JIT_IR_BOX_DOUBLE;
	if (made->repr == VM_JIT_REPR_BOOL)
		operation = VM_JIT_IR_BOX_BOOL;
	error = opt_convert(making, value, operation, &temp);
	if (error != 0)
		return error;
	place->kind = VM_JIT_OPT_PLACE_SLOT;
	place->where = temp;

	/* Succeeded: the value comes from the temporary. */
	return 0;
}

/*
 * Gives a register that holds a value, one the list being made does not
 * write when there is one, NONE when no register holds it.
 */
static uint32_t
opt_holder(
	const struct opt_making *making,
	uint32_t value)
{
	uint32_t reg;
	uint32_t found;

	found = VM_JIT_IR_NONE;
	for (reg = 0; reg < making->registers; reg++) {
		if (making->holds[reg] != value)
			continue;
		if (making->wanted[reg] == VM_JIT_IR_NONE || making->wanted[reg] == value)
			return reg;
		if (found == VM_JIT_IR_NONE)
			found = reg;
	}

	/* One that is written, or none. */
	return found;
}

/* Gives a constant as the value the frame holds it as, or the unit's constant. */
static void
opt_immediate(
	const struct vm_jit_ir *graph,
	uint32_t value,
	struct vm_jit_opt_place *place)
{
	const struct vm_jit_ir_node *made;

	made = &graph->nodes[value];
	memset(place, 0, sizeof(*place));
	place->kind = VM_JIT_OPT_PLACE_BITS;
	if (made->op == VM_JIT_IR_UNDEFINED) {
		place->bits = VM_VALUE_UNDEFINED;
	} else if (made->op == VM_JIT_IR_EMPTY) {
		place->bits = VM_VALUE_EMPTY;
	} else if (made->op == VM_JIT_IR_INT) {
		place->bits = vm_value_int32((int32_t)made->aux);
	} else {
		/* A constant of the unit may be a cell, so it is read when the code runs. */
		place->kind = VM_JIT_OPT_PLACE_POOL;
		place->where = made->aux;
	}
}

/*
 * Gives the temporary a value is converted into in the list being made,
 * converting it once.  A list converts at most one value by register.
 */
static int
opt_convert(
	struct opt_making *making,
	uint32_t value,
	uint32_t operation,
	uint32_t *temp)
{
	struct vm_jit_opt_plan *plan;
	struct vm_jit_opt_convert convert;
	uint32_t index;
	int error;

	/* Converted already in this list. */
	plan = making->plan;
	for (index = 0; index < making->converted_count; index++) {
		if (making->converted[index] == value) {
			*temp = plan->value_slots + index;
			return 0;
		}
	}

	/* The next temporary of this list, past the values' slots. */
	convert.operation = operation;
	convert.from = plan->slot[value];
	convert.to = plan->value_slots + making->converted_count;
	error = wb_vector_push(&plan->converts, &convert);
	if (error != 0)
		return error;
	making->converted[making->converted_count] = value;
	making->converted_count++;
	*temp = convert.to;

	/* Succeeded: the value is converted. */
	return 0;
}

/* Ends the list being made: its copies put in order, its temporaries counted. */
static int
opt_flush(
	struct opt_making *making,
	struct vm_jit_opt_writes *writes)
{
	struct vm_jit_opt_plan *plan;
	uint32_t ordered;
	uint32_t index;
	int error;

	/* The conversions of this list, and the temporaries they need; the next list starts with none. */
	plan = making->plan;
	writes->convert_count = making->converted_count;
	if (making->converted_count > plan->temp_slots)
		plan->temp_slots = making->converted_count;
	making->converted_count = 0;

	/* The copies in their order. */
	error = vm_jit_opt_copies(making->copies, making->copy_count, making->ordered, &ordered);
	if (error != 0)
		return error;
	writes->first_move = (uint32_t)plan->moves.count;
	writes->move_count = ordered;
	for (index = 0; index < ordered; index++) {
		error = wb_vector_push(&plan->moves, &making->ordered[index]);
		if (error != 0)
			return error;
	}

	/* Succeeded: the list is in the plan. */
	return 0;
}

/* Says where a node reads an operand: a slot, a constant, or a register holding a boxed value. */
static int
opt_operand(
	struct opt_making *making,
	uint32_t node,
	uint32_t value)
{
	struct vm_jit_opt_node *planned;
	const struct vm_jit_ir_node *made;
	struct vm_jit_opt_place place;
	uint32_t holder;
	int constant;
	int typed;
	int error;

	memset(&place, 0, sizeof(place));
	made = &making->graph->nodes[value];
	constant = opt_constant(made->op);
	typed = opt_typed(making->graph, value);
	if (made->op == VM_JIT_IR_INT && made->repr == VM_JIT_REPR_INT32) {
		/* A constant held as an int32: its 32 bits. */
		place.kind = VM_JIT_OPT_PLACE_BITS;
		place.bits = made->aux;
	} else if (constant) {
		opt_immediate(making->graph, value, &place);
	} else if (typed) {
		place.kind = VM_JIT_OPT_PLACE_SLOT;
		place.where = making->plan->slot[value];
	} else {
		/* A boxed value made at run time is read from the frame. */
		holder = opt_holder(making, value);
		if (holder == VM_JIT_IR_NONE)
			return EINVAL;
		place.kind = VM_JIT_OPT_PLACE_REGISTER;
		place.where = holder;
	}

	/* The node's operands stand together. */
	planned = &making->plan->nodes[node];
	if (planned->operand_count == 0U)
		planned->first_operand = (uint32_t)making->plan->operands.count;
	error = wb_vector_push(&making->plan->operands, &place);
	if (error != 0)
		return error;
	planned->operand_count++;

	/* Succeeded: the operand is placed. */
	return 0;
}

/*
 * Makes a node's exit record: each register of its state whose value the
 * frame does not already hold, and where the value comes from.
 */
static int
opt_exit(
	struct opt_making *making,
	uint32_t node,
	uint32_t why)
{
	const struct vm_jit_ir_node *made;
	const struct vm_jit_ir_state *state;
	const struct vm_jit_ir_entry *entry;
	const struct vm_jit_typed *typed;
	struct vm_jit_opt_exit record;
	uint32_t index;
	int error;

	/* A node that leaves has the state of its instruction. */
	made = &making->graph->nodes[node];
	if (made->state == VM_JIT_IR_NONE)
		return EINVAL;
	state = &making->graph->states[made->state];
	memset(&record, 0, sizeof(record));
	record.pc = state->pc;
	record.first = (uint32_t)making->plan->values.count;
	record.why = (uint16_t)why;
	record.note = VM_JIT_TYPED_NOTE_NONE;
	typed = vm_jit_typed_op(made->op);
	if (typed != NULL)
		record.note = typed->note;

	/* The registers the frame is to be given. */
	for (index = 0; index < state->count; index++) {
		entry = &making->graph->entries[state->first + index];
		if (making->holds[entry->reg] == entry->value)
			continue;
		error = opt_restore(making, entry->reg, entry->value);
		if (error != 0)
			return error;
	}
	record.count = (uint32_t)making->plan->values.count - record.first;

	/* The record, under the node. */
	making->plan->nodes[node].exit = (uint32_t)making->plan->exits.count;
	error = wb_vector_push(&making->plan->exits, &record);
	if (error != 0)
		return error;

	/* Succeeded: the record is made. */
	return 0;
}

/* Adds to the values of an exit record how a register's value is made. */
static int
opt_restore(
	struct opt_making *making,
	uint32_t reg,
	uint32_t value)
{
	const struct vm_jit_ir_node *made;
	struct vm_jit_opt_value restored;
	uint32_t holder;
	int typed;
	int error;

	/* By what the value is: a constant, a typed slot, or a boxed value in another register. */
	memset(&restored, 0, sizeof(restored));
	restored.reg = reg;
	made = &making->graph->nodes[value];
	typed = opt_typed(making->graph, value);
	if (made->op == VM_JIT_IR_UNDEFINED) {
		restored.kind = VM_JIT_OPT_FROM_UNDEFINED;
	} else if (made->op == VM_JIT_IR_EMPTY) {
		restored.kind = VM_JIT_OPT_FROM_EMPTY;
	} else if (made->op == VM_JIT_IR_INT) {
		restored.kind = VM_JIT_OPT_FROM_CONSTANT_INT32;
		restored.where = made->aux;
	} else if (made->op == VM_JIT_IR_POOL) {
		restored.kind = VM_JIT_OPT_FROM_POOL;
		restored.where = made->aux;
	} else if (typed) {
		restored.kind = VM_JIT_OPT_FROM_INT32;
		if (made->repr == VM_JIT_REPR_DOUBLE)
			restored.kind = VM_JIT_OPT_FROM_DOUBLE;
		if (made->repr == VM_JIT_REPR_BOOL)
			restored.kind = VM_JIT_OPT_FROM_BOOL;
		restored.where = making->plan->slot[value];
	} else {
		holder = opt_holder(making, value);
		if (holder == VM_JIT_IR_NONE)
			return EINVAL;
		restored.kind = VM_JIT_OPT_FROM_REGISTER;
		restored.where = holder;
	}
	error = wb_vector_push(&making->plan->values, &restored);
	if (error != 0)
		return error;

	/* Succeeded: the value is in the record. */
	return 0;
}

/* Plans the copies of each of a block's edges. */
static int
opt_edges(
	struct opt_making *making,
	uint32_t block)
{
	uint32_t edge;
	int error;

	for (edge = 0; edge < making->graph->blocks[block].succ_count; edge++) {
		error = opt_edge(making, block, edge);
		if (error != 0)
			return error;
	}

	/* Succeeded: the edges are planned. */
	return 0;
}

/* Plans one edge: each typed phi it comes to gets the argument of this edge, all at once. */
static int
opt_edge(
	struct opt_making *making,
	uint32_t block,
	uint32_t edge)
{
	const struct vm_jit_ir *graph;
	const struct vm_jit_ir_node *made;
	struct vm_jit_opt_writes *writes;
	uint32_t next;
	uint32_t pred;
	uint32_t node;
	uint32_t value;
	int typed;
	int error;

	/* The edge's place among the successor's. */
	graph = making->graph;
	next = graph->blocks[block].succ[edge];
	pred = opt_pred_index(graph, block, edge);
	writes = &making->plan->blocks[block].edges[edge];
	writes->first_convert = (uint32_t)making->plan->converts.count;
	making->copy_count = 0;

	/* Each typed phi at its head. */
	for (node = graph->blocks[next].first; node != VM_JIT_IR_NONE; node = graph->nodes[node].next) {
		made = &graph->nodes[node];
		if (made->op != VM_JIT_IR_PHI)
			break;
		typed = opt_typed(graph, node);
		if (!typed)
			continue;
		value = graph->args[made->args + pred];
		error = opt_phi_copy(making, node, value);
		if (error != 0)
			return error;
	}

	/* The conversions first, then the copies in their order. */
	error = opt_flush(making, writes);
	if (error != 0)
		return error;

	/* Succeeded: the edge is planned. */
	return 0;
}

/* Gives which of its successor's predecessors a block's edge is: the edges from one block stand in their order. */
static uint32_t
opt_pred_index(
	const struct vm_jit_ir *graph,
	uint32_t block,
	uint32_t edge)
{
	const struct vm_jit_ir_block *target;
	uint32_t next;
	uint32_t before;
	uint32_t index;

	/* The edges of the block to the same successor before this one. */
	next = graph->blocks[block].succ[edge];
	before = 0;
	for (index = 0; index < edge; index++) {
		if (graph->blocks[block].succ[index] == next)
			before++;
	}

	/* The block's place in the successor's list, past those. */
	target = &graph->blocks[next];
	for (index = 0; index < target->pred_count; index++) {
		if (graph->preds[target->preds + index] != block)
			continue;
		if (before == 0U)
			break;
		before--;
	}

	return index;
}

/*
 * Adds to the list the copy of one typed phi's argument into the phi's slot:
 * a constant as the phi's kind holds it, a slot of the same kind, or an
 * int32 converted to the double the phi holds.
 */
static int
opt_phi_copy(
	struct opt_making *making,
	uint32_t phi,
	uint32_t value)
{
	const struct vm_jit_ir_node *target;
	const struct vm_jit_ir_node *made;
	struct vm_jit_opt_move *copy;
	double number;
	uint32_t temp;
	int typed;
	int error;

	/* The phi's slot is written. */
	target = &making->graph->nodes[phi];
	made = &making->graph->nodes[value];
	copy = &making->copies[making->copy_count];
	memset(copy, 0, sizeof(*copy));
	copy->to.kind = VM_JIT_OPT_PLACE_SLOT;
	copy->to.where = making->plan->slot[phi];

	/* From a constant, a slot or a conversion. */
	typed = opt_typed(making->graph, value);
	if (made->op == VM_JIT_IR_INT) {
		copy->from.kind = VM_JIT_OPT_PLACE_BITS;
		if (target->repr == VM_JIT_REPR_INT32) {
			copy->from.bits = made->aux;
		} else if (target->repr == VM_JIT_REPR_DOUBLE) {
			number = (double)(int32_t)made->aux;
			memcpy(&copy->from.bits, &number, sizeof(number));
		} else {
			return EINVAL;
		}
	} else if (typed && made->repr == target->repr) {
		copy->from.kind = VM_JIT_OPT_PLACE_SLOT;
		copy->from.where = making->plan->slot[value];
	} else if (typed && made->repr == VM_JIT_REPR_INT32 && target->repr == VM_JIT_REPR_DOUBLE) {
		error = opt_convert(making, value, VM_JIT_IR_INT32_TO_DOUBLE, &temp);
		if (error != 0)
			return error;
		copy->from.kind = VM_JIT_OPT_PLACE_SLOT;
		copy->from.where = temp;
	} else {
		return EINVAL;
	}
	making->copy_count++;

	/* Succeeded: the copy is wanted. */
	return 0;
}

/* Tells whether two places are the same register or slot (immediates and constants are no place). */
static int
opt_same_place(
	const struct vm_jit_opt_place *one,
	const struct vm_jit_opt_place *other)
{
	if (one->kind != other->kind)
		return 0;
	if (one->kind != VM_JIT_OPT_PLACE_REGISTER && one->kind != VM_JIT_OPT_PLACE_SLOT && one->kind != VM_JIT_OPT_PLACE_SCRATCH)
		return 0;
	if (one->kind != VM_JIT_OPT_PLACE_SCRATCH && one->where != other->where)
		return 0;

	/* The same place. */
	return 1;
}
