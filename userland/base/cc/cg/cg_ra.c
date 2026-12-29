/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Linear scan register allocation with lifetime holes and spilling.
 *
 * Instructions are numbered, and every virtual register gets one live
 * interval over those positions: a list of the ranges where it is live, so
 * that the stretches where its value is not needed (the other arm of a
 * branch, an error path) are holes another register may use.  The intervals
 * are scanned in order of their start; at each start the scanned intervals
 * are told apart into the active ones (live at that position) and the
 * inactive ones (in a hole).  Physical registers a calling convention fixes
 * are fixed ranges that intervals must avoid.  When no register is free, the
 * intervals that hold the cheapest register to take are spilled to slots
 * unless the current one is cheaper, where the cost of an interval is its
 * uses and definitions, each weighted by ten to the depth of its loop, per
 * position it covers.  The uses of a spilled interval are rewritten to
 * reload through the class's two scratch registers.  Copies between
 * registers that end up equal are removed only for instructions the target
 * marks as copies.
 *
 * Procedure referenced: [LSRA] 1999, "The Linear Scan Algorithm".
 */

#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#include "lib/zc.h"
#include "lib/zc_target.h"
#include "ir/ir.h"
#include "cg/cg.h"

/*
 * The most register classes of one target the allocator handles; spill code
 * tracks its scratch registers per class in tables of this size.
 */
#define RA_MAX_CLASSES		8

/*
 * The position value that means a position was never seen.
 */
#define RA_NO_POSITION		0xffffffffU

/*
 * The deepest loop nesting that raises the weight of a reference; deeper
 * loops weigh the same as this one.
 */
#define RA_MAX_LOOP_WEIGHT_DEPTH	5

/*
 * The scale of the spill weight, which is kept in integers: the weighted
 * references times this, divided by the positions covered.  It is large
 * enough that a value read twice over a million positions still weighs more
 * than nothing, and small enough that the deepest loop weight (ten to the
 * fifth) times a hundred million references still fits in 64 bits.
 */
#define RA_WEIGHT_SCALE		(1U << 20)

/*
 * The most virtual registers one instruction can name that need a scratch
 * register: two per operand (a base and an index).
 */
#define RA_MAX_REFS		(CG_MAX_OPERANDS * 2)

/*
 * One range of positions where a register is live: start and end.
 *
 * Positions number the instructions of the function in block order: the
 * read point of instruction n is 2n and its write point 2n + 1.
 */
struct ra_range {
	uint32_t start;
	uint32_t end;
};

/*
 * The live interval of one virtual register: the register and its class,
 * the ranges where it is live (in order, apart from each other), start and
 * end (those of the first and the last range), the assigned physical
 * register or spill slot, the hint, and whether it was spilled.
 *
 * It also keeps the cost of spilling it (the references weighted by loop
 * depth, the positions its ranges cover, and the weight made of the two),
 * the range the scan looks at next, and the head of the list of the
 * registers it is copied to or from.
 */
struct ra_interval {
	cg_reg vreg;
	unsigned reg_class;
	uint32_t start;
	uint32_t end;
	cg_reg preg;
	int32_t slot;
	cg_reg hint;
	int spilled;
	int present;
	struct zc_vec ranges;
	size_t cursor;
	uint64_t reference_weight;
	uint64_t covered;
	uint64_t weight;
	uint32_t copy_head;
};

/*
 * One copy between two virtual registers, kept in a list per register so
 * that the second can take the register the first was given.
 */
struct ra_copy {
	cg_reg other;
	uint32_t next;
};

/*
 * The fixed ranges of one physical register (sorted ranges), where no
 * interval may take it.
 */
struct ra_fixed {
	struct zc_vec ranges;
};

/*
 * The state of one allocation: the function, the target, the liveness, the
 * instruction positions, the loop depth of each block, the intervals, the
 * fixed ranges, the active and inactive lists and the diagnostics.  It lives
 * for one cg_allocate call.
 */
struct ra_state {
	struct cg_func *func;
	const struct cg_target_ops *ops;
	struct zc_diag *diag;
	int optimize;
	struct cg_liveness liveness;
	uint32_t *block_first;
	uint32_t *block_last;
	uint32_t position_count;
	uint32_t *block_depth;
	struct ra_interval *intervals;
	struct ra_interval **order;
	size_t order_count;
	struct ra_fixed fixed[CG_VREG_BASE];
	struct zc_vec active;
	struct zc_vec inactive;
	struct zc_vec copies;
};

/*
 * One virtual register of one instruction that lives in a spill slot, with
 * the scratch register that stands for it while the instruction runs.
 */
struct ra_ref {
	cg_reg vreg;
	cg_reg scratch;
	unsigned reg_class;
	int32_t slot;
	unsigned scratch_index;
	int is_use;
	int is_def;
	int is_early;
	int has_scratch;
};

static void number_positions(struct ra_state *state);
static void compute_loop_depths(struct ra_state *state);
static void build_intervals(struct ra_state *state);
static void build_block_ranges(struct ra_state *state, uint32_t block_number, uint32_t *open_end, struct zc_vec *touched);
static void note_definition(struct ra_state *state, cg_reg reg, uint32_t position, uint32_t block_number, uint32_t *open_end);
static void note_use(struct ra_state *state, cg_reg reg, uint32_t position, uint32_t block_number, uint32_t *open_end, struct zc_vec *touched);
static uint64_t loop_weight(const struct ra_state *state, uint32_t block_number);
static void add_range(struct ra_state *state, uint32_t vreg_number, uint32_t start, uint32_t end);
static void finish_interval(struct ra_interval *interval);
static void order_ranges(struct ra_interval *interval);
static void build_fixed_ranges(struct ra_state *state);
static void collect_hints(struct ra_state *state);
static void sort_intervals(struct ra_interval **items, size_t count);
static void linear_scan(struct ra_state *state, unsigned reg_class);
static void update_sets(struct ra_state *state, struct ra_interval *current);
static int interval_covers(struct ra_interval *interval, uint32_t position);
static int intervals_intersect(const struct ra_interval *inactive, const struct ra_interval *current);
static void remove_spilled(struct zc_vec *list);
static int preg_free_for(struct ra_state *state, cg_reg preg, const struct ra_interval *interval);
static cg_reg choose_preg(struct ra_state *state, const struct ra_interval *interval);
static void spill_at(struct ra_state *state, struct ra_interval *current);
static int fixed_overlaps(const struct ra_fixed *fixed, uint32_t start, uint32_t end);
static int fixed_overlaps_interval(const struct ra_fixed *fixed, const struct ra_interval *interval);
static void rewrite(struct ra_state *state);
static int rewrite_inst(struct ra_state *state, struct cg_block *block, uint32_t *position);
static void record_callee_saved(struct ra_state *state);
static void remove_identity_copies(struct ra_state *state);
static void inst_info(const struct cg_target_ops *ops, const struct cg_inst *inst, struct cg_operand_info *info);
static void add_fixed_range(struct ra_state *state, cg_reg preg, uint32_t start, uint32_t end);
static void normalize_fixed_ranges(struct ra_state *state);
static void add_copy_link(struct ra_state *state, cg_reg reg, cg_reg other);
static int class_allows(const struct cg_reg_class *reg_class, cg_reg preg);
static int try_candidate(struct ra_state *state, cg_reg preg, const struct ra_interval *interval);
static int assign_spill_slots(struct ra_state *state);
static int interval_before(const struct ra_interval *left, const struct ra_interval *right);
static void add_ref(struct ra_state *state, struct ra_ref *refs, unsigned *ref_count, cg_reg reg, int is_use, int is_def, int is_early);
static cg_reg replacement_register(struct ra_state *state, const struct ra_ref *refs, unsigned ref_count, cg_reg reg);
static void assign_scratch_registers(struct ra_state *state, struct ra_ref *refs, unsigned ref_count, unsigned *use_mask, unsigned *def_mask);
static struct ra_ref *find_ref(struct ra_ref *refs, unsigned ref_count, cg_reg reg);
static void fold_three_use_addresses(struct ra_state *state, struct cg_inst *inst, struct ra_ref *refs, unsigned ref_count, struct zc_vec *before, struct zc_vec *after, unsigned *use_mask, unsigned *def_mask, unsigned char *emitted);
static void insert_generated(struct cg_block *block, uint32_t position, const struct zc_vec *generated, const struct zc_loc *loc);
static void free_state(struct ra_state *state);

/*
 * 0, or -1.
 *
 * Gives every virtual register of the function a physical register or a
 * spill slot and rewrites the instructions.  The function's control-flow
 * graph must have been computed first.  Spill code goes through the
 * target's spill_code and the class's two scratch registers.
 */
int
cg_allocate(
	struct cg_func *func,
	const struct cg_target_ops *ops,
	int optimize,
	struct zc_diag *diag)
{
	struct ra_state state;
	struct ra_interval *interval;
	uint32_t vreg_number;
	unsigned reg_class;
	int status;

	/* Starts from an empty state that holds the function, the target and the diagnostic sink. */
	memset(&state, 0, sizeof(state));
	state.func = func;
	state.ops = ops;
	state.diag = diag;
	state.optimize = optimize;
	zc_vec_init(&state.active, sizeof(struct ra_interval *));
	zc_vec_init(&state.inactive, sizeof(struct ra_interval *));
	zc_vec_init(&state.copies, sizeof(struct ra_copy));
	for (reg_class = 0;
	     reg_class < CG_VREG_BASE;
	     reg_class++)
		zc_vec_init(&state.fixed[reg_class].ranges, sizeof(struct ra_range));

	/* The tables of the allocator hold a fixed number of classes. */
	if (ops->class_count > RA_MAX_CLASSES) {
		zc_error(diag, NULL, "%s: the target has more register classes than the allocator handles", func->name);
		free_state(&state);
		return -1;
	}

	/* Finds which registers are live where, and numbers the instructions. */
	cg_liveness_compute(func, ops, &state.liveness);
	number_positions(&state);
	compute_loop_depths(&state);

	/* Builds the interval of every virtual register and the ranges that physical registers are busy. */
	build_intervals(&state);
	build_fixed_ranges(&state);

	/* A virtual register of a class the target does not have cannot be placed. */
	for (vreg_number = 0;
	     vreg_number < func->vreg_count;
	     vreg_number++) {
		interval = &state.intervals[vreg_number];
		if (!interval->present)
			continue;

		if (interval->reg_class >= ops->class_count) {
			zc_error(diag, NULL, "%s: a virtual register has a class that the target does not have", func->name);
			free_state(&state);
			return -1;
		}
	}

	/* Collects the copies that a good choice of register can make free. */
	if (optimize)
		collect_hints(&state);

	/* Puts the intervals in order of their start and scans each class. */
	state.order = zc_xcalloc((size_t)func->vreg_count + 1, sizeof(struct ra_interval *));
	for (vreg_number = 0;
	     vreg_number < func->vreg_count;
	     vreg_number++) {
		interval = &state.intervals[vreg_number];
		if (!interval->present)
			continue;

		state.order[state.order_count] = interval;
		state.order_count++;
	}

	sort_intervals(state.order, state.order_count);
	for (reg_class = 0;
	     reg_class < ops->class_count;
	     reg_class++)
		linear_scan(&state, reg_class);

	/* Makes a frame slot for every register that was spilled. */
	status = assign_spill_slots(&state);
	if (status != 0) {
		free_state(&state);
		return -1;
	}

	/* Replaces the virtual registers, adds the spill code, drops the copies that became no-ops and records what the frame has to save. */
	rewrite(&state);
	remove_identity_copies(&state);
	record_callee_saved(&state);

	/* Releases the state. */
	free_state(&state);

	/* Succeeded: no virtual register is left in the function. */
	return 0;
}

/* Numbers every instruction position in block order. */
static void
number_positions(
	struct ra_state *state)
{
	const struct cg_block *block;
	uint32_t block_count;
	uint32_t block_number;
	uint32_t inst_count;
	uint32_t instruction_number;

	/* Keeps, for each block, the position of its first read and of its last write. */
	block_count = cg_block_count(state->func);
	state->block_first = zc_xcalloc((size_t)block_count + 1, sizeof(uint32_t));
	state->block_last = zc_xcalloc((size_t)block_count + 1, sizeof(uint32_t));

	/* Gives each instruction two positions in order of the blocks. */
	instruction_number = 0;
	for (block_number = 0;
	     block_number < block_count;
	     block_number++) {
		block = cg_block_at(state->func, block_number);
		inst_count = cg_inst_count(block);

		/* An empty block has no position of its own and cannot be allocated. */
		if (inst_count == 0)
			zc_internal_error(__FILE__, __LINE__, "block without an instruction");

		state->block_first[block_number] = 2 * instruction_number;
		instruction_number += inst_count;
		state->block_last[block_number] = 2 * instruction_number - 1;
	}

	state->position_count = 2 * instruction_number;
}

/*
 * Finds the loop depth of every block: the number of natural loops it is in.
 * A loop is found from a back edge (an edge to a block still on the path of
 * the depth-first walk), and holds its header and every block that reaches
 * the edge's source without passing the header.  Loops of one header count
 * once.  The depth only weighs the cost of spilling, so a graph that is not
 * reducible only gets a rougher weight.
 */
static void
compute_loop_depths(
	struct ra_state *state)
{
	const struct cg_block *block;
	const uint32_t *successors;
	uint32_t block_count;
	uint32_t block_number;
	uint32_t next_block;
	uint32_t *edge_count;
	uint32_t *edge_start;
	uint32_t *edge_fill;
	uint32_t *edges;
	uint32_t *stack;
	uint32_t *next_succ;
	uint32_t *marks;
	unsigned char *color;
	unsigned char *done;
	uint32_t *back_header;
	uint32_t *back_tail;
	size_t back_count;
	size_t succ_number;
	size_t back_number;
	size_t other_number;
	size_t total_edges;
	size_t stack_top;
	size_t list_top;
	uint32_t header;
	uint32_t member;
	uint32_t pred_index;

	/* A block has depth 0 until a loop holds it. */
	block_count = cg_block_count(state->func);
	state->block_depth = zc_xcalloc((size_t)block_count + 1, sizeof(uint32_t));
	if (block_count == 0)
		return;

	/* Counts the edges into each block, to make the predecessor lists. */
	edge_count = zc_xcalloc((size_t)block_count + 1, sizeof(uint32_t));
	edge_start = zc_xcalloc((size_t)block_count + 2, sizeof(uint32_t));
	edge_fill = zc_xcalloc((size_t)block_count + 1, sizeof(uint32_t));
	total_edges = 0;
	for (block_number = 0;
	     block_number < block_count;
	     block_number++) {
		block = cg_block_at(state->func, block_number);
		successors = block->succs.items;
		for (succ_number = 0;
		     succ_number < block->succs.count;
		     succ_number++) {
			edge_count[successors[succ_number]]++;
			total_edges++;
		}
	}

	/* Lays the lists out one after another. */
	edge_start[0] = 0;
	for (block_number = 0;
	     block_number < block_count;
	     block_number++)
		edge_start[block_number + 1] = edge_start[block_number] + edge_count[block_number];

	edges = zc_xcalloc(total_edges + 1, sizeof(uint32_t));
	for (block_number = 0;
	     block_number < block_count;
	     block_number++) {
		block = cg_block_at(state->func, block_number);
		successors = block->succs.items;
		for (succ_number = 0;
		     succ_number < block->succs.count;
		     succ_number++) {
			pred_index = successors[succ_number];
			edges[edge_start[pred_index] + edge_fill[pred_index]] = block_number;
			edge_fill[pred_index]++;
		}
	}

	/* Walks the graph from the entry, depth first, and keeps the back edges. */
	color = zc_xcalloc((size_t)block_count + 1, sizeof(unsigned char));
	stack = zc_xcalloc((size_t)block_count + 1, sizeof(uint32_t));
	next_succ = zc_xcalloc((size_t)block_count + 1, sizeof(uint32_t));
	back_header = zc_xcalloc(total_edges + 1, sizeof(uint32_t));
	back_tail = zc_xcalloc(total_edges + 1, sizeof(uint32_t));
	back_count = 0;
	stack_top = 0;
	stack[0] = 0;
	stack_top = 1;
	color[0] = 1;
	while (stack_top > 0) {
		block_number = stack[stack_top - 1];
		block = cg_block_at(state->func, block_number);
		successors = block->succs.items;

		/* Every successor was looked at: the block is finished. */
		if (next_succ[block_number] >= block->succs.count) {
			color[block_number] = 2;
			stack_top--;
			continue;
		}

		next_block = successors[next_succ[block_number]];
		next_succ[block_number]++;

		/* An edge to a block on the path closes a loop. */
		if (color[next_block] == 1) {
			back_header[back_count] = next_block;
			back_tail[back_count] = block_number;
			back_count++;
		} else if (color[next_block] == 0) {
			color[next_block] = 1;
			stack[stack_top] = next_block;
			stack_top++;
		}
	}

	/* Adds one to every block of the loop of each header, once per header. */
	marks = zc_xcalloc((size_t)block_count + 1, sizeof(uint32_t));
	done = zc_xcalloc((size_t)block_count + 1, sizeof(unsigned char));
	for (back_number = 0;
	     back_number < back_count;
	     back_number++) {
		header = back_header[back_number];
		if (done[header])
			continue;

		done[header] = 1;

		/* The marks of this loop are the number of the header plus one. */
		marks[header] = header + 1;
		list_top = 0;
		for (other_number = back_number;
		     other_number < back_count;
		     other_number++) {
			if (back_header[other_number] != header)
				continue;

			member = back_tail[other_number];
			if (marks[member] == header + 1)
				continue;

			marks[member] = header + 1;
			stack[list_top] = member;
			list_top++;
		}

		/* The blocks that reach a source of the loop are in the loop. */
		while (list_top > 0) {
			list_top--;
			member = stack[list_top];
			for (pred_index = edge_start[member];
			     pred_index < edge_start[member + 1];
			     pred_index++) {
				if (marks[edges[pred_index]] == header + 1)
					continue;

				marks[edges[pred_index]] = header + 1;
				stack[list_top] = edges[pred_index];
				list_top++;
			}
		}

		for (block_number = 0;
		     block_number < block_count;
		     block_number++) {
			if (marks[block_number] == header + 1)
				state->block_depth[block_number]++;
		}
	}

	/* Releases the tables of the walk. */
	free(edge_count);
	free(edge_start);
	free(edge_fill);
	free(edges);
	free(stack);
	free(next_succ);
	free(marks);
	free(color);
	free(done);
	free(back_header);
	free(back_tail);
}

/*
 * Builds the live interval of every virtual register: the ranges of
 * positions where its value is live, found block by block from the end of
 * each block backward, and what it costs to spill it.
 */
static void
build_intervals(
	struct ra_state *state)
{
	const struct cg_func *func;
	struct ra_interval *interval;
	struct zc_vec touched;
	uint32_t *open_end;
	uint32_t vreg_count;
	uint32_t vreg_number;
	uint32_t next_number;
	uint32_t block_number;

	/* Starts every interval empty. */
	func = state->func;
	vreg_count = func->vreg_count;
	state->intervals = zc_xcalloc((size_t)vreg_count + 1, sizeof(struct ra_interval));
	for (vreg_number = 0;
	     vreg_number < vreg_count;
	     vreg_number++) {
		interval = &state->intervals[vreg_number];
		interval->vreg = CG_VREG_BASE + vreg_number;
		interval->reg_class = cg_vreg_class(func, interval->vreg);
		interval->preg = CG_REG_NONE;
		interval->slot = -1;
		interval->hint = CG_REG_NONE;
		zc_vec_init(&interval->ranges, sizeof(struct ra_range));
	}

	/* The end of the range a register has open in the block being walked, or none. */
	open_end = zc_xcalloc((size_t)vreg_count + 1, sizeof(uint32_t));
	for (vreg_number = 0;
	     vreg_number < vreg_count;
	     vreg_number++)
		open_end[vreg_number] = RA_NO_POSITION;

	/* Walks the blocks from the last to the first, so the ranges of a register are found from the highest position down. */
	zc_vec_init(&touched, sizeof(uint32_t));
	for (next_number = cg_block_count(func);
	     next_number > 0;
	     next_number--) {
		block_number = next_number - 1;
		build_block_ranges(state, block_number, open_end, &touched);
	}

	zc_vec_free(&touched);
	free(open_end);

	/* Puts the ranges of every register in order and fixes its start, its end and its spill weight. */
	for (vreg_number = 0;
	     vreg_number < vreg_count;
	     vreg_number++) {
		interval = &state->intervals[vreg_number];
		order_ranges(interval);
		finish_interval(interval);
	}
}

/*
 * Finds the ranges of every register inside one block.
 *
 * A register live out of the block is live to its end.  Walking the
 * instructions backward, a read opens a range at the read point unless one
 * is open, and a write closes the open range at the write point (a write
 * that nothing reads is a range of that point alone).  The ranges still
 * open at the top of the block reach back to its first position.
 *
 * Procedure referenced: [LIFETIME] 2005, "Optimized Interval Splitting in a
 * Linear Scan Register Allocator" (the live ranges with holes, built block
 * by block in reverse order).
 */
static void
build_block_ranges(
	struct ra_state *state,
	uint32_t block_number,
	uint32_t *open_end,
	struct zc_vec *touched)
{
	const struct cg_block *block;
	const struct cg_inst *inst;
	const struct cg_operand *operand;
	struct cg_operand_info info;
	const uint32_t *words;
	uint32_t *touched_items;
	uint32_t word_number;
	uint32_t word_count;
	uint32_t bit_number;
	uint32_t vreg_number;
	uint32_t *entry;
	uint32_t inst_number;
	unsigned position;
	uint32_t read_point;
	uint32_t write_point;
	size_t touched_number;

	/* A register live out of the block has its range open from the last position. */
	block = cg_block_at(state->func, block_number);
	words = state->liveness.live_out[block_number].words;
	word_count = (uint32_t)((state->liveness.live_out[block_number].bit_count + 31) / 32);
	zc_vec_truncate(touched, 0);
	for (word_number = CG_VREG_BASE / 32;
	     word_number < word_count;
	     word_number++) {
		if (words[word_number] == 0)
			continue;

		for (bit_number = 0;
		     bit_number < 32;
		     bit_number++) {
			if (((words[word_number] >> bit_number) & 1U) == 0)
				continue;

			vreg_number = word_number * 32 + bit_number - CG_VREG_BASE;
			if (vreg_number >= state->func->vreg_count)
				continue;

			open_end[vreg_number] = state->block_last[block_number];
			entry = zc_vec_push(touched);
			*entry = vreg_number;
		}
	}

	/* Walks the instructions from the last to the first. */
	for (inst_number = cg_inst_count(block);
	     inst_number > 0;
	     inst_number--) {
		inst = cg_inst_at(block, inst_number - 1);
		inst_info(state->ops, inst, &info);
		read_point = state->block_first[block_number] + 2 * (inst_number - 1);
		write_point = read_point + 1;

		/* What the instruction writes ends the ranges that are open; an early definition is written at the read point. */
		for (position = 0;
		     position < inst->operand_count;
		     position++) {
			operand = &inst->op[position];
			if (operand->kind != CG_OPD_REG)
				continue;

			if ((info.flags[position] & CG_EARLY_DEF) != 0)
				note_definition(state, operand->u.reg, read_point, block_number, open_end);
			else if ((info.flags[position] & CG_DEF) != 0)
				note_definition(state, operand->u.reg, write_point, block_number, open_end);
		}

		/* What it reads opens the ranges that are not open: the registers it names and the base and index of its memory operands. */
		for (position = 0;
		     position < inst->operand_count;
		     position++) {
			operand = &inst->op[position];

			if (operand->kind == CG_OPD_REG && (info.flags[position] & CG_USE) != 0)
				note_use(state, operand->u.reg, read_point, block_number, open_end, touched);

			if (operand->kind == CG_OPD_MEM) {
				note_use(state, operand->u.mem.base, read_point, block_number, open_end, touched);
				note_use(state, operand->u.mem.index, read_point, block_number, open_end, touched);
			}
		}
	}

	/* A range still open at the top of the block begins with the block. */
	touched_items = touched->items;
	for (touched_number = 0;
	     touched_number < touched->count;
	     touched_number++) {
		vreg_number = touched_items[touched_number];
		if (open_end[vreg_number] == RA_NO_POSITION)
			continue;

		add_range(state, vreg_number, state->block_first[block_number], open_end[vreg_number]);
		open_end[vreg_number] = RA_NO_POSITION;
	}
}

/* The weight one reference in a block adds to the cost of spilling: ten to the power of the block's loop depth. */
static uint64_t
loop_weight(
	const struct ra_state *state,
	uint32_t block_number)
{
	uint32_t depth;
	uint64_t factor;

	/* A deeper loop than the limit weighs as much as the limit. */
	depth = state->block_depth[block_number];
	if (depth > RA_MAX_LOOP_WEIGHT_DEPTH)
		depth = RA_MAX_LOOP_WEIGHT_DEPTH;

	/* Ten times more for each level. */
	factor = 1;
	while (depth > 0) {
		factor *= 10;
		depth--;
	}

	return factor;
}

/* Notes that a virtual register is written at a position: its open range, if any, begins here. */
static void
note_definition(
	struct ra_state *state,
	cg_reg reg,
	uint32_t position,
	uint32_t block_number,
	uint32_t *open_end)
{
	struct ra_interval *interval;
	uint32_t vreg_number;

	/* Only a virtual register has an interval. */
	if (!cg_reg_is_virtual(reg))
		return;

	vreg_number = reg - CG_VREG_BASE;
	interval = &state->intervals[vreg_number];
	interval->reference_weight += loop_weight(state, block_number);

	/* The register is live from here to the end of the open range; a write nothing reads is live at the write only. */
	if (open_end[vreg_number] != RA_NO_POSITION) {
		add_range(state, vreg_number, position, open_end[vreg_number]);
		open_end[vreg_number] = RA_NO_POSITION;
	} else {
		add_range(state, vreg_number, position, position);
	}
}

/* Notes that a virtual register is read at a position: opens a range ending here unless one is open. */
static void
note_use(
	struct ra_state *state,
	cg_reg reg,
	uint32_t position,
	uint32_t block_number,
	uint32_t *open_end,
	struct zc_vec *touched)
{
	struct ra_interval *interval;
	uint32_t vreg_number;
	uint32_t *entry;

	/* Only a virtual register has an interval. */
	if (!cg_reg_is_virtual(reg))
		return;

	/* A reference in a loop costs ten times more for each level of the loop. */
	vreg_number = reg - CG_VREG_BASE;
	interval = &state->intervals[vreg_number];
	interval->reference_weight += loop_weight(state, block_number);

	/* The register is live from some earlier position up to this read. */
	if (open_end[vreg_number] == RA_NO_POSITION) {
		open_end[vreg_number] = position;
		entry = zc_vec_push(touched);
		*entry = vreg_number;
	}
}

/* Adds a range to a register's list; the ranges arrive from the highest position down, and one that touches the last added is merged into it. */
static void
add_range(
	struct ra_state *state,
	uint32_t vreg_number,
	uint32_t start,
	uint32_t end)
{
	struct ra_interval *interval;
	struct ra_range *last;
	struct ra_range *range;

	/* A range that overlaps or adjoins the lowest one so far makes it longer. */
	interval = &state->intervals[vreg_number];
	if (interval->ranges.count > 0) {
		last = zc_vec_at(&interval->ranges, interval->ranges.count - 1);
		if ((uint64_t)end + 1 >= last->start) {
			if (start < last->start)
				last->start = start;

			if (end > last->end)
				last->end = end;

			return;
		}
	}

	/* Otherwise it is a range of its own. */
	range = zc_vec_push(&interval->ranges);
	range->start = start;
	range->end = end;
}

/* Reverses the ranges of an interval into ascending order. */
static void
order_ranges(
	struct ra_interval *interval)
{
	struct ra_range *ranges;
	struct ra_range swap;
	size_t low;
	size_t high;

	/* Fewer than two ranges are in order already. */
	if (interval->ranges.count < 2)
		return;

	/* Swaps from both ends toward the middle. */
	ranges = interval->ranges.items;
	for (low = 0, high = interval->ranges.count - 1;
	     low < high;
	     low++, high--) {
		swap = ranges[low];
		ranges[low] = ranges[high];
		ranges[high] = swap;
	}
}

/* Sets the start, the end and the spill weight of an interval from its ranges. */
static void
finish_interval(
	struct ra_interval *interval)
{
	const struct ra_range *ranges;
	size_t range_number;

	/* A register with no range is not in the function. */
	if (interval->ranges.count == 0)
		return;

	interval->present = 1;
	ranges = interval->ranges.items;
	interval->start = ranges[0].start;
	interval->end = ranges[interval->ranges.count - 1].end;

	/* The positions the ranges cover. */
	interval->covered = 0;
	for (range_number = 0;
	     range_number < interval->ranges.count;
	     range_number++)
		interval->covered += (uint64_t)ranges[range_number].end - ranges[range_number].start + 1;

	/* The cost of spilling: the weighted references per position covered, in integers. */
	interval->weight = interval->reference_weight * RA_WEIGHT_SCALE / interval->covered;
}

/* Builds the ranges where each physical register is fixed by an instruction. */
static void
build_fixed_ranges(
	struct ra_state *state)
{
	const struct cg_func *func;
	const struct cg_block *block;
	const struct cg_inst *inst;
	struct cg_regset uses;
	struct cg_regset defs;
	size_t bit_count;
	uint32_t live_end[CG_VREG_BASE];
	unsigned char is_live[CG_VREG_BASE];
	uint32_t block_number;
	uint32_t inst_number;
	uint32_t next_number;
	uint32_t read_point;
	uint32_t write_point;
	unsigned preg;

	/* The register sets of one instruction are as wide as the liveness sets. */
	func = state->func;
	bit_count = (size_t)CG_VREG_BASE + func->vreg_count;
	cg_regset_init(&uses, bit_count);
	cg_regset_init(&defs, bit_count);

	/* Walks the blocks from the last to the first, so the ranges of a register are found from the highest position down. */
	for (next_number = cg_block_count(func);
	     next_number > 0;
	     next_number--) {
		block_number = next_number - 1;
		block = cg_block_at(func, block_number);

		/* A physical register live out of the block is live up to its last position. */
		memset(is_live, 0, sizeof(is_live));
		memset(live_end, 0, sizeof(live_end));
		for (preg = 1;
		     preg < CG_VREG_BASE;
		     preg++) {
			if (cg_regset_has(&state->liveness.live_out[block_number], preg)) {
				is_live[preg] = 1;
				live_end[preg] = state->block_last[block_number];
			}
		}

		/* Walks the instructions from the last to the first: a write ends a range, a read starts one. */
		for (inst_number = cg_inst_count(block);
		     inst_number > 0;
		     inst_number--) {
			inst = cg_inst_at(block, inst_number - 1);
			read_point = state->block_first[block_number] + 2 * (inst_number - 1);
			write_point = read_point + 1;

			memset(uses.words, 0, ((bit_count + 31) / 32) * sizeof(uint32_t));
			memset(defs.words, 0, ((bit_count + 31) / 32) * sizeof(uint32_t));
			cg_inst_regs(inst, state->ops, &uses, &defs);

			/* A register written here is busy from the write to its last read; one that is never read after the write, such as a destroyed one, is busy at the write only. */
			for (preg = 1;
			     preg < CG_VREG_BASE;
			     preg++) {
				if (((defs.words[preg >> 5] >> (preg & 31)) & 1U) == 0)
					continue;

				if (is_live[preg]) {
					add_fixed_range(state, preg, write_point, live_end[preg]);
					is_live[preg] = 0;
				} else {
					add_fixed_range(state, preg, write_point, write_point);
				}
			}

			/* A register read here is busy from an earlier write up to this read. */
			for (preg = 1;
			     preg < CG_VREG_BASE;
			     preg++) {
				if (((uses.words[preg >> 5] >> (preg & 31)) & 1U) == 0)
					continue;

				if (!is_live[preg]) {
					is_live[preg] = 1;
					live_end[preg] = read_point;
				}
			}
		}

		/* A register still live at the top of the block was live on entry and is busy from the block's first position. */
		for (preg = 1;
		     preg < CG_VREG_BASE;
		     preg++) {
			if (is_live[preg])
				add_fixed_range(state, preg, state->block_first[block_number], live_end[preg]);
		}
	}

	/* Puts the ranges of every register in order and merges the ones that touch. */
	normalize_fixed_ranges(state);

	/* Releases the per-instruction sets. */
	cg_regset_free(&uses);
	cg_regset_free(&defs);
}

/* Records the copy partners of intervals as allocation hints. */
static void
collect_hints(
	struct ra_state *state)
{
	const struct cg_block *block;
	const struct cg_inst *inst;
	struct cg_operand_info info;
	struct ra_interval *interval;
	uint32_t block_number;
	uint32_t inst_number;
	cg_reg first;
	cg_reg second;

	/* Looks at every copy instruction of the function. */
	for (block_number = 0;
	     block_number < cg_block_count(state->func);
	     block_number++) {
		block = cg_block_at(state->func, block_number);

		for (inst_number = 0;
		     inst_number < cg_inst_count(block);
		     inst_number++) {
			inst = cg_inst_at(block, inst_number);
			inst_info(state->ops, inst, &info);

			if (!info.is_copy)
				continue;

			if (inst->operand_count < 2)
				continue;

			if (inst->op[0].kind != CG_OPD_REG || inst->op[1].kind != CG_OPD_REG)
				continue;

			first = inst->op[0].u.reg;
			second = inst->op[1].u.reg;

			/* A copy between a virtual and a physical register suggests that register for the virtual one; the first suggestion stays. */
			if (cg_reg_is_virtual(first) && !cg_reg_is_virtual(second)) {
				interval = &state->intervals[first - CG_VREG_BASE];
				if (interval->hint == CG_REG_NONE)
					interval->hint = second;
			} else if (!cg_reg_is_virtual(first) && cg_reg_is_virtual(second)) {
				interval = &state->intervals[second - CG_VREG_BASE];
				if (interval->hint == CG_REG_NONE)
					interval->hint = first;
			} else if (cg_reg_is_virtual(first) && cg_reg_is_virtual(second)) {
				/* A copy between two virtual registers lets the later one take the earlier one's register. */
				add_copy_link(state, first, second);
				add_copy_link(state, second, first);
			}
		}
	}
}

/* Stable merge sort by (start, vreg) */
static void
sort_intervals(
	struct ra_interval **items,
	size_t count)
{
	struct ra_interval **buffer;
	struct ra_interval **source;
	struct ra_interval **target;
	struct ra_interval **swap;
	size_t width;
	size_t low;
	size_t middle;
	size_t high;
	size_t left_index;
	size_t right_index;
	size_t out_index;

	/* Fewer than two items are in order already. */
	if (count < 2)
		return;

	/* Merges runs of 1, 2, 4, ... items, moving between the array and a buffer. */
	buffer = zc_xcalloc(count, sizeof(struct ra_interval *));
	source = items;
	target = buffer;
	for (width = 1;
	     width < count;
	     width *= 2) {
		for (low = 0;
		     low < count;
		     low += 2 * width) {
			middle = low + width;
			if (middle > count)
				middle = count;

			high = low + 2 * width;
			if (high > count)
				high = count;

			left_index = low;
			right_index = middle;
			out_index = low;

			/* Takes the earlier item of the two runs each time; the left one on a tie, which keeps the sort stable. */
			while (left_index < middle && right_index < high) {
				if (interval_before(source[right_index], source[left_index])) {
					target[out_index] = source[right_index];
					right_index++;
				} else {
					target[out_index] = source[left_index];
					left_index++;
				}

				out_index++;
			}

			while (left_index < middle) {
				target[out_index] = source[left_index];
				left_index++;
				out_index++;
			}

			while (right_index < high) {
				target[out_index] = source[right_index];
				right_index++;
				out_index++;
			}
		}

		swap = source;
		source = target;
		target = swap;
	}

	/* Brings the result back into the caller's array if it ended in the buffer. */
	if (source != items)
		memcpy(items, source, count * sizeof(struct ra_interval *));

	free(buffer);
}

/* Scans the intervals of one class in order of their start and gives each a register, or spills some. */
static void
linear_scan(
	struct ra_state *state,
	unsigned reg_class)
{
	struct ra_interval *current;
	struct ra_interval **entry;
	size_t order_number;
	cg_reg preg;

	/* Starts with no interval holding a register. */
	zc_vec_truncate(&state->active, 0);
	zc_vec_truncate(&state->inactive, 0);

	/* Takes the intervals of the class in order of their start. */
	for (order_number = 0;
	     order_number < state->order_count;
	     order_number++) {
		current = state->order[order_number];
		if (current->reg_class != reg_class)
			continue;

		/* Sorts the intervals that hold registers into those live at this start and those in a hole, and frees the ones that ended. */
		update_sets(state, current);

		/* Gives the interval a free register, or spills when there is none. */
		preg = choose_preg(state, current);
		if (preg != CG_REG_NONE) {
			current->preg = preg;
			entry = zc_vec_push(&state->active);
			*entry = current;
		} else {
			spill_at(state, current);
		}
	}
}

/* Tells whether a position is inside one of the ranges of an interval; the positions asked for never go back. */
static int
interval_covers(
	struct ra_interval *interval,
	uint32_t position)
{
	const struct ra_range *ranges;

	/* Passes the ranges that ended before the position. */
	ranges = interval->ranges.items;
	while (interval->cursor < interval->ranges.count &&
	       ranges[interval->cursor].end < position)
		interval->cursor++;

	/* No range is left. */
	if (interval->cursor >= interval->ranges.count)
		return 0;

	/* The range that ends at or after the position holds it when it begins no later. */
	if (ranges[interval->cursor].start <= position)
		return 1;

	return 0;
}

/*
 * Tells whether any range of an inactive interval shares a position with a
 * range of the current one.
 *
 * The inactive interval's cursor was moved to the start of the current one
 * when the sets were sorted, and the ranges before it ended earlier; the
 * current interval has no range before its start, so the walk begins at the
 * cursor.
 */
static int
intervals_intersect(
	const struct ra_interval *inactive,
	const struct ra_interval *current)
{
	const struct ra_range *inactive_ranges;
	const struct ra_range *current_ranges;
	size_t inactive_index;
	size_t current_index;

	/* Walks both lists in order, always moving past the range that ends first. */
	inactive_ranges = inactive->ranges.items;
	current_ranges = current->ranges.items;
	inactive_index = inactive->cursor;
	current_index = 0;
	while (inactive_index < inactive->ranges.count &&
	       current_index < current->ranges.count) {
		if (inactive_ranges[inactive_index].end < current_ranges[current_index].start) {
			inactive_index++;
		} else if (current_ranges[current_index].end < inactive_ranges[inactive_index].start) {
			current_index++;
		} else {
			return 1;
		}
	}

	/* Succeeded: no two ranges meet. */
	return 0;
}

/*
 * Sorts the intervals that hold registers for the start of current: drops
 * those that ended, and moves the rest between the active list (live at the
 * start) and the inactive list (in a hole).
 *
 * Procedure referenced: [LIFETIME] 2005, "Optimized Interval Splitting in a
 * Linear Scan Register Allocator" (the active and inactive sets).
 */
static void
update_sets(
	struct ra_state *state,
	struct ra_interval *current)
{
	struct ra_interval **entries;
	struct ra_interval **entry;
	size_t entry_number;
	size_t kept_count;

	/* An active interval that ended is dropped, and one in a hole becomes inactive. */
	entries = state->active.items;
	kept_count = 0;
	for (entry_number = 0;
	     entry_number < state->active.count;
	     entry_number++) {
		if (entries[entry_number]->end < current->start)
			continue;

		if (!interval_covers(entries[entry_number], current->start)) {
			entry = zc_vec_push(&state->inactive);
			*entry = entries[entry_number];
			entries = state->active.items;
			continue;
		}

		entries[kept_count] = entries[entry_number];
		kept_count++;
	}

	zc_vec_truncate(&state->active, kept_count);

	/* An inactive interval that ended is dropped, and one whose next range has begun becomes active again. */
	entries = state->inactive.items;
	kept_count = 0;
	for (entry_number = 0;
	     entry_number < state->inactive.count;
	     entry_number++) {
		if (entries[entry_number]->end < current->start)
			continue;

		if (interval_covers(entries[entry_number], current->start)) {
			entry = zc_vec_push(&state->active);
			*entry = entries[entry_number];
			entries = state->inactive.items;
			continue;
		}

		entries[kept_count] = entries[entry_number];
		kept_count++;
	}

	zc_vec_truncate(&state->inactive, kept_count);
}

/* Tells whether preg can be given to the interval: no active interval holds it, no inactive interval holding it has a range that meets the interval's, and no fixed range of it meets the interval. */
static int
preg_free_for(
	struct ra_state *state,
	cg_reg preg,
	const struct ra_interval *interval)
{
	struct ra_interval **entries;
	size_t entry_number;
	int overlaps;

	/* A register an active interval holds is taken: that interval is live where this one starts. */
	entries = state->active.items;
	for (entry_number = 0;
	     entry_number < state->active.count;
	     entry_number++) {
		if (entries[entry_number]->preg == preg)
			return 0;
	}

	/* A register an inactive interval holds is taken when that interval is live again somewhere this one is live. */
	entries = state->inactive.items;
	for (entry_number = 0;
	     entry_number < state->inactive.count;
	     entry_number++) {
		if (entries[entry_number]->preg != preg)
			continue;

		if (intervals_intersect(entries[entry_number], interval))
			return 0;
	}

	/* A register that an instruction fixes during the interval is taken. */
	if (preg >= CG_VREG_BASE)
		return 0;

	overlaps = fixed_overlaps_interval(&state->fixed[preg], interval);
	if (overlaps)
		return 0;

	/* Succeeded: the register is free for the whole interval. */
	return 1;
}

/* Chooses the register for an interval: the hint, a register of a copy partner, then the class's order. */
static cg_reg
choose_preg(
	struct ra_state *state,
	const struct ra_interval *interval)
{
	const struct cg_reg_class *reg_class;
	const struct ra_copy *copy;
	const struct ra_interval *partner;
	uint32_t copy_index;
	int usable;
	size_t position;
	cg_reg preg;

	/* The register the interval is copied from or to, when it can be given. */
	reg_class = &state->ops->classes[interval->reg_class];
	if (interval->hint != CG_REG_NONE) {
		usable = try_candidate(state, interval->hint, interval);
		if (usable)
			return interval->hint;
	}

	/* The register of a virtual register the interval is copied from or to, when that one already has a register. */
	copy_index = interval->copy_head;
	while (copy_index != 0) {
		copy = zc_vec_at(&state->copies, copy_index - 1);
		partner = &state->intervals[copy->other - CG_VREG_BASE];

		if (!partner->spilled && partner->preg != CG_REG_NONE) {
			usable = try_candidate(state, partner->preg, interval);
			if (usable)
				return partner->preg;
		}

		copy_index = copy->next;
	}

	/* The first free register in the order the class prefers. */
	for (position = 0;
	     reg_class->allocatable[position] != CG_REG_NONE;
	     position++) {
		preg = reg_class->allocatable[position];
		usable = preg_free_for(state, preg, interval);
		if (usable)
			return preg;
	}

	/* Succeeded: no register is free, so the caller spills. */
	return CG_REG_NONE;
}

/* Drops the intervals that were spilled from a list. */
static void
remove_spilled(
	struct zc_vec *list)
{
	struct ra_interval **entries;
	size_t entry_number;
	size_t kept_count;

	/* Keeps the others in their order. */
	entries = list->items;
	kept_count = 0;
	for (entry_number = 0;
	     entry_number < list->count;
	     entry_number++) {
		if (entries[entry_number]->spilled)
			continue;

		entries[kept_count] = entries[entry_number];
		kept_count++;
	}

	zc_vec_truncate(list, kept_count);
}

/*
 * Finds a register for current when none is free: the register whose holders
 * that meet current cost least to spill together.  They are spilled and the
 * register goes to current when that costs less than spilling current (at
 * equal cost, when the holders end later); otherwise current is spilled.
 */
static void
spill_at(
	struct ra_state *state,
	struct ra_interval *current)
{
	const struct cg_reg_class *reg_class;
	struct ra_interval **entries;
	struct ra_interval **entry;
	size_t position;
	size_t entry_number;
	uint64_t cost;
	uint32_t latest_end;
	uint64_t best_cost;
	uint32_t best_end;
	cg_reg best_preg;
	cg_reg preg;

	/* Looks at each register the class hands out. */
	reg_class = &state->ops->classes[current->reg_class];
	best_preg = CG_REG_NONE;
	best_cost = 0;
	best_end = 0;
	for (position = 0;
	     reg_class->allocatable[position] != CG_REG_NONE;
	     position++) {
		preg = reg_class->allocatable[position];

		/* A register an instruction fixes during the interval cannot be taken at any cost. */
		if (fixed_overlaps_interval(&state->fixed[preg], current))
			continue;

		/* The cost is that of the intervals that hold the register and meet the interval. */
		cost = 0;
		latest_end = 0;
		entries = state->active.items;
		for (entry_number = 0;
		     entry_number < state->active.count;
		     entry_number++) {
			if (entries[entry_number]->preg != preg)
				continue;

			cost += entries[entry_number]->weight;
			if (entries[entry_number]->end > latest_end)
				latest_end = entries[entry_number]->end;
		}

		entries = state->inactive.items;
		for (entry_number = 0;
		     entry_number < state->inactive.count;
		     entry_number++) {
			if (entries[entry_number]->preg != preg)
				continue;

			if (!intervals_intersect(entries[entry_number], current))
				continue;

			cost += entries[entry_number]->weight;
			if (entries[entry_number]->end > latest_end)
				latest_end = entries[entry_number]->end;
		}

		/* The cheapest register wins; of equal cost, the one whose holders end last. */
		if (best_preg == CG_REG_NONE ||
		    cost < best_cost ||
		    (cost == best_cost && latest_end > best_end)) {
			best_preg = preg;
			best_cost = cost;
			best_end = latest_end;
		}
	}

	/* Takes the register from its holders when they are the cheaper to spill. */
	if (best_preg != CG_REG_NONE &&
	    (best_cost < current->weight ||
	     (best_cost == current->weight && best_end > current->end))) {
		entries = state->active.items;
		for (entry_number = 0;
		     entry_number < state->active.count;
		     entry_number++) {
			if (entries[entry_number]->preg != best_preg)
				continue;

			entries[entry_number]->preg = CG_REG_NONE;
			entries[entry_number]->spilled = 1;
		}

		entries = state->inactive.items;
		for (entry_number = 0;
		     entry_number < state->inactive.count;
		     entry_number++) {
			if (entries[entry_number]->preg != best_preg)
				continue;

			if (!intervals_intersect(entries[entry_number], current))
				continue;

			entries[entry_number]->preg = CG_REG_NONE;
			entries[entry_number]->spilled = 1;
		}

		remove_spilled(&state->active);
		remove_spilled(&state->inactive);
		current->preg = best_preg;
		entry = zc_vec_push(&state->active);
		*entry = current;
		return;
	}

	/* Otherwise the current interval itself lives in memory. */
	current->spilled = 1;
}

/* Tells whether any fixed range of a register meets the positions start to end. */
static int
fixed_overlaps(
	const struct ra_fixed *fixed,
	uint32_t start,
	uint32_t end)
{
	const struct ra_range *ranges;
	size_t low;
	size_t high;
	size_t middle;

	/* The ranges are in order and do not touch, so their ends are in order too: finds the first range that ends at or after start. */
	ranges = fixed->ranges.items;
	low = 0;
	high = fixed->ranges.count;
	while (low < high) {
		middle = low + (high - low) / 2;
		if (ranges[middle].end < start)
			low = middle + 1;
		else
			high = middle;
	}

	/* No range ends late enough. */
	if (low == fixed->ranges.count)
		return 0;

	/* That range meets the interval when it starts no later than the interval ends. */
	if (ranges[low].start <= end)
		return 1;

	/* Succeeded: no range meets the interval. */
	return 0;
}

/* Tells whether any fixed range of a register meets any range of an interval. */
static int
fixed_overlaps_interval(
	const struct ra_fixed *fixed,
	const struct ra_interval *interval)
{
	const struct ra_range *ranges;
	size_t range_number;

	/* One range that meets a fixed range is enough. */
	ranges = interval->ranges.items;
	for (range_number = 0;
	     range_number < interval->ranges.count;
	     range_number++) {
		if (fixed_overlaps(fixed, ranges[range_number].start, ranges[range_number].end))
			return 1;
	}

	/* Succeeded: no range meets a fixed range. */
	return 0;
}

/* Replaces the virtual registers of every instruction with their physical or scratch registers and adds the spill code. */
static void
rewrite(
	struct ra_state *state)
{
	struct cg_block *block;
	uint32_t block_number;
	uint32_t position;
	int status;

	/* Rewrites the instructions of each block; the position moves past the instructions added around each one. */
	for (block_number = 0;
	     block_number < cg_block_count(state->func);
	     block_number++) {
		block = cg_block_at(state->func, block_number);

		position = 0;
		while (position < cg_inst_count(block)) {
			status = rewrite_inst(state, block, &position);
			if (status != 0)
				zc_internal_error(__FILE__, __LINE__, "register allocation could not rewrite an instruction");
		}
	}
}

/* Rewrites the instruction at position and moves position past it and the spill code around it. */
static int
rewrite_inst(
	struct ra_state *state,
	struct cg_block *block,
	uint32_t *position)
{
	struct cg_inst *inst;
	struct cg_operand_info info;
	struct ra_ref refs[RA_MAX_REFS];
	unsigned char emitted[RA_MAX_REFS];
	unsigned use_mask[RA_MAX_CLASSES];
	unsigned def_mask[RA_MAX_CLASSES];
	unsigned ref_count;
	unsigned ref_number;
	unsigned operand_number;
	struct cg_operand *operand;
	struct zc_vec before;
	struct zc_vec after;
	struct zc_loc loc;
	const struct ra_ref *ref;

	/* Learns what the instruction reads and writes. */
	inst = cg_inst_at(block, *position);
	inst_info(state->ops, inst, &info);
	loc = inst->loc;

	/* The function makes calls, so its frame has to be a proper one. */
	if (info.is_call)
		state->func->has_calls = 1;

	/* Lists the virtual registers of the instruction that live in memory. */
	ref_count = 0;
	for (operand_number = 0;
	     operand_number < inst->operand_count;
	     operand_number++) {
		operand = &inst->op[operand_number];

		if (operand->kind == CG_OPD_REG && cg_reg_is_virtual(operand->u.reg)) {
			add_ref(state, refs, &ref_count, operand->u.reg,
				(info.flags[operand_number] & CG_USE) != 0,
				(info.flags[operand_number] & (CG_DEF | CG_EARLY_DEF)) != 0,
				(info.flags[operand_number] & CG_EARLY_DEF) != 0);
		}

		if (operand->kind == CG_OPD_MEM) {
			if (cg_reg_is_virtual(operand->u.mem.base))
				add_ref(state, refs, &ref_count, operand->u.mem.base, 1, 0, 0);

			if (cg_reg_is_virtual(operand->u.mem.index))
				add_ref(state, refs, &ref_count, operand->u.mem.index, 1, 0, 0);
		}
	}

	/* Prepares spill instruction lists and handles any class with three spilled inputs via address_code. */
	zc_vec_init(&before, sizeof(struct cg_inst));
	zc_vec_init(&after, sizeof(struct cg_inst));
	memset(emitted, 0, sizeof(emitted));
	memset(use_mask, 0, sizeof(use_mask));
	memset(def_mask, 0, sizeof(def_mask));
	fold_three_use_addresses(state, inst, refs, ref_count, &before, &after, use_mask, def_mask, emitted);

	/* Gives each remaining memory-resident register a scratch register for the time of the instruction. */
	assign_scratch_registers(state, refs, ref_count, use_mask, def_mask);

	/* Makes the loads that bring the remaining values in and the stores that put the results back. */
	for (ref_number = 0;
	     ref_number < ref_count;
	     ref_number++) {
		if (emitted[ref_number])
			continue;

		ref = &refs[ref_number];

		if (ref->is_use)
			state->ops->spill_code(state->func, &before, ref->scratch, ref->reg_class, ref->slot, 1);

		if (ref->is_def)
			state->ops->spill_code(state->func, &after, ref->scratch, ref->reg_class, ref->slot, 0);
	}

	/* Replaces every virtual register of the instruction. */
	for (operand_number = 0;
	     operand_number < inst->operand_count;
	     operand_number++) {
		operand = &inst->op[operand_number];

		if (operand->kind == CG_OPD_REG && cg_reg_is_virtual(operand->u.reg))
			operand->u.reg = replacement_register(state, refs, ref_count, operand->u.reg);

		if (operand->kind == CG_OPD_MEM) {
			if (cg_reg_is_virtual(operand->u.mem.base))
				operand->u.mem.base = replacement_register(state, refs, ref_count, operand->u.mem.base);

			if (cg_reg_is_virtual(operand->u.mem.index))
				operand->u.mem.index = replacement_register(state, refs, ref_count, operand->u.mem.index);
		}
	}

	/* Puts the loads in front of the instruction and the stores behind it. */
	insert_generated(block, *position, &before, &loc);
	insert_generated(block, *position + (uint32_t)before.count + 1, &after, &loc);

	/* Moves on to the instruction after the stores. */
	*position = *position + (uint32_t)before.count + 1 + (uint32_t)after.count;

	/* Releases the lists of generated instructions. */
	zc_vec_free(&before);
	zc_vec_free(&after);

	/* Succeeded: the instruction is rewritten. */
	return 0;
}

/* Records the callee-saved registers the allocation used. */
static void
record_callee_saved(
	struct ra_state *state)
{
	const struct ra_interval *interval;
	const struct cg_reg_class *reg_class;
	uint32_t vreg_number;
	uint64_t bit;

	/* Looks at each register that was given a physical register. */
	for (vreg_number = 0;
	     vreg_number < state->func->vreg_count;
	     vreg_number++) {
		interval = &state->intervals[vreg_number];
		if (!interval->present || interval->spilled || interval->preg == CG_REG_NONE)
			continue;

		/* A physical register the class keeps across calls has to be saved by the function that uses it. */
		if (interval->preg >= 64)
			continue;

		reg_class = &state->ops->classes[interval->reg_class];
		bit = (uint64_t)1 << interval->preg;
		if ((reg_class->callee_saved & bit) != 0)
			state->func->used_callee_saved |= bit;
	}
}

/* Removes the copies whose source and destination became the same register, for instructions the target marked as copies only. */
static void
remove_identity_copies(
	struct ra_state *state)
{
	struct cg_block *block;
	struct cg_inst *items;
	struct cg_inst *inst;
	struct cg_operand_info info;
	uint32_t block_number;
	uint32_t inst_number;
	size_t kept_count;
	int identity;

	/* Walks every block and keeps the instructions that are not identity copies. */
	for (block_number = 0;
	     block_number < cg_block_count(state->func);
	     block_number++) {
		block = cg_block_at(state->func, block_number);
		kept_count = 0;

		for (inst_number = 0;
		     inst_number < cg_inst_count(block);
		     inst_number++) {
			inst = cg_inst_at(block, inst_number);
			inst_info(state->ops, inst, &info);

			/* Only a copy, from a register to the same register, has no effect. */
			identity = 0;
			if (info.is_copy && inst->operand_count >= 2 &&
			    inst->op[0].kind == CG_OPD_REG && inst->op[1].kind == CG_OPD_REG &&
			    inst->op[0].u.reg == inst->op[1].u.reg)
				identity = 1;

			if (identity)
				continue;

			items = block->insts.items;
			if (kept_count != inst_number)
				items[kept_count] = items[inst_number];

			kept_count++;
		}

		zc_vec_truncate(&block->insts, kept_count);
	}
}

/* Asks the target about one instruction and starts from a neutral answer. */
static void
inst_info(
	const struct cg_target_ops *ops,
	const struct cg_inst *inst,
	struct cg_operand_info *info)
{
	unsigned position;

	/* Starts from an answer of no flags, no ties, no fixed registers and no implicit registers. */
	memset(info, 0, sizeof(*info));
	for (position = 0;
	     position < CG_MAX_OPERANDS;
	     position++)
		info->tied[position] = -1;

	/* Lets the target fill in what it knows about this instruction. */
	ops->operand_info(inst, info);
}

/* Adds one range to the fixed ranges of a physical register. */
static void
add_fixed_range(
	struct ra_state *state,
	cg_reg preg,
	uint32_t start,
	uint32_t end)
{
	struct ra_range *range;

	/* Appends the range; the ranges arrive from the highest position down and are put in order afterwards. */
	range = zc_vec_push(&state->fixed[preg].ranges);
	range->start = start;
	range->end = end;
}

/* Reverses each register's ranges into ascending order and merges the ranges that overlap. */
static void
normalize_fixed_ranges(
	struct ra_state *state)
{
	struct ra_range *ranges;
	struct ra_range swap;
	size_t count;
	size_t low;
	size_t high;
	size_t merged_count;
	size_t range_number;
	unsigned preg;

	/* Each register has its own list. */
	for (preg = 1;
	     preg < CG_VREG_BASE;
	     preg++) {
		ranges = state->fixed[preg].ranges.items;
		count = state->fixed[preg].ranges.count;
		if (count == 0)
			continue;

		/* Turns the descending order into the ascending one. */
		for (low = 0, high = count - 1;
		     low < high;
		     low++, high--) {
			swap = ranges[low];
			ranges[low] = ranges[high];
			ranges[high] = swap;
		}

		/* Merges each range into the one before it when they overlap. */
		merged_count = 1;
		for (range_number = 1;
		     range_number < count;
		     range_number++) {
			if (ranges[range_number].start <= ranges[merged_count - 1].end) {
				if (ranges[range_number].end > ranges[merged_count - 1].end)
					ranges[merged_count - 1].end = ranges[range_number].end;
			} else {
				ranges[merged_count] = ranges[range_number];
				merged_count++;
			}
		}

		zc_vec_truncate(&state->fixed[preg].ranges, merged_count);
	}
}

/* Links a virtual register to the register it is copied to or from. */
static void
add_copy_link(
	struct ra_state *state,
	cg_reg reg,
	cg_reg other)
{
	struct ra_interval *interval;
	struct ra_copy *copy;

	/* Adds a node in front of the register's list. */
	interval = &state->intervals[reg - CG_VREG_BASE];
	copy = zc_vec_push(&state->copies);
	copy->other = other;
	copy->next = interval->copy_head;
	interval->copy_head = (uint32_t)state->copies.count;
}

/* Tells whether a class lets the allocator hand out a register. */
static int
class_allows(
	const struct cg_reg_class *reg_class,
	cg_reg preg)
{
	size_t position;

	/* Looks for the register in the class's list. */
	for (position = 0;
	     reg_class->allocatable[position] != CG_REG_NONE;
	     position++) {
		if (reg_class->allocatable[position] == preg)
			return 1;
	}

	/* Succeeded: the class does not hand out that register. */
	return 0;
}

/* Tells whether a suggested register is one the interval's class hands out and is free for the interval. */
static int
try_candidate(
	struct ra_state *state,
	cg_reg preg,
	const struct ra_interval *interval)
{
	int allowed;
	int free_register;

	/* The class must hand out the register at all. */
	allowed = class_allows(&state->ops->classes[interval->reg_class], preg);
	if (!allowed)
		return 0;

	/* And nothing may hold it or fix it during the interval. */
	free_register = preg_free_for(state, preg, interval);
	if (!free_register)
		return 0;

	/* Succeeded: the register can be used. */
	return 1;
}

/* Makes a frame slot for every spilled interval, in register order. */
static int
assign_spill_slots(
	struct ra_state *state)
{
	struct ra_interval *interval;
	const struct cg_reg_class *reg_class;
	struct cg_slot *slot;
	uint32_t vreg_number;
	uint32_t slot_number;

	/* Walks the registers in order, so the numbering of the slots does not depend on anything else. */
	for (vreg_number = 0;
	     vreg_number < state->func->vreg_count;
	     vreg_number++) {
		interval = &state->intervals[vreg_number];
		if (!interval->present || !interval->spilled)
			continue;

		/* Spill code needs the two scratch registers of the class. */
		reg_class = &state->ops->classes[interval->reg_class];
		if (reg_class->scratch == NULL || reg_class->scratch[0] == CG_REG_NONE || reg_class->scratch[1] == CG_REG_NONE) {
			zc_error(state->diag, NULL, "%s: the register class %s needs spill code but has no two scratch registers", state->func->name, reg_class->name);
			return -1;
		}

		/* The slot holds one value of the class. */
		slot_number = cg_slot_new(state->func, reg_class->spill_size, reg_class->spill_size);
		slot = cg_slot_at(state->func, slot_number);
		slot->is_spill = 1;
		interval->slot = (int32_t)slot_number;
	}

	/* Succeeded: every spilled register has a slot. */
	return 0;
}

/* Tells whether left is scanned before right: by start, then by register number. */
static int
interval_before(
	const struct ra_interval *left,
	const struct ra_interval *right)
{
	/* The earlier start comes first. */
	if (left->start < right->start)
		return 1;

	if (left->start > right->start)
		return 0;

	/* Equal starts go by register number. */
	if (left->vreg < right->vreg)
		return 1;

	/* Succeeded: right comes first or they are the same. */
	return 0;
}

/* Adds a virtual register of an instruction to the list of those that live in memory, or merges it into the entry it already has. */
static void
add_ref(
	struct ra_state *state,
	struct ra_ref *refs,
	unsigned *ref_count,
	cg_reg reg,
	int is_use,
	int is_def,
	int is_early)
{
	const struct ra_interval *interval;
	struct ra_ref *ref;
	unsigned ref_number;

	/* A register that has a physical register needs no scratch register. */
	interval = &state->intervals[reg - CG_VREG_BASE];
	if (!interval->spilled)
		return;

	/* The same register named twice is one entry that is read, written, or both. */
	for (ref_number = 0;
	     ref_number < *ref_count;
	     ref_number++) {
		ref = &refs[ref_number];
		if (ref->vreg != reg)
			continue;

		if (is_use)
			ref->is_use = 1;

		if (is_def)
			ref->is_def = 1;

		if (is_early)
			ref->is_early = 1;

		return;
	}

	/* A new entry. */
	if (*ref_count >= RA_MAX_REFS)
		zc_internal_error(__FILE__, __LINE__, "instruction names too many registers");

	ref = &refs[*ref_count];
	memset(ref, 0, sizeof(*ref));
	ref->vreg = reg;
	ref->reg_class = interval->reg_class;
	ref->slot = interval->slot;
	ref->is_use = is_use;
	ref->is_def = is_def;
	ref->is_early = is_early;
	(*ref_count)++;
}

/* Returns the register that stands for reg in the rewritten instruction. */
static cg_reg
replacement_register(
	struct ra_state *state,
	const struct ra_ref *refs,
	unsigned ref_count,
	cg_reg reg)
{
	const struct ra_interval *interval;
	unsigned ref_number;

	/* A register that lives in memory is replaced by its scratch register. */
	for (ref_number = 0;
	     ref_number < ref_count;
	     ref_number++) {
		if (refs[ref_number].vreg == reg)
			return refs[ref_number].scratch;
	}

	/* Any other has its physical register. */
	interval = &state->intervals[reg - CG_VREG_BASE];
	if (interval->preg == CG_REG_NONE)
		zc_internal_error(__FILE__, __LINE__, "virtual register without a physical register");

	/* Succeeded: the physical register. */
	return interval->preg;
}

/* Finds the spill reference entry for reg, or NULL when reg is not spilled. */
static struct ra_ref *
find_ref(
	struct ra_ref *refs,
	unsigned ref_count,
	cg_reg reg)
{
	unsigned ref_number;

	for (ref_number = 0;
	     ref_number < ref_count;
	     ref_number++) {
		if (refs[ref_number].vreg == reg)
			return &refs[ref_number];
	}

	return NULL;
}

/* Rewrites any class with three spilled input registers by materializing a memory operand's address into scratch 0 first. */
static void
fold_three_use_addresses(
	struct ra_state *state,
	struct cg_inst *inst,
	struct ra_ref *refs,
	unsigned ref_count,
	struct zc_vec *before,
	struct zc_vec *after,
	unsigned *use_mask,
	unsigned *def_mask,
	unsigned char *emitted)
{
	unsigned class_uses[RA_MAX_CLASSES];
	unsigned reg_class;
	unsigned ref_number;
	unsigned operand_number;
	struct cg_operand *mem_op;
	struct cg_operand addr_op;
	struct ra_ref *base_ref;
	struct ra_ref *index_ref;
	struct ra_ref *other_ref;
	const struct cg_reg_class *class_info;
	cg_reg scratch0;
	cg_reg scratch1;

	/* Counts how many spilled inputs each register class needs. */
	memset(class_uses, 0, sizeof(class_uses));
	for (ref_number = 0;
	     ref_number < ref_count;
	     ref_number++) {
		if (refs[ref_number].is_use)
			class_uses[refs[ref_number].reg_class]++;
	}

	/* Handles each class with three spilled inputs by collapsing base + index * scale + disp into scratch 0. */
	for (reg_class = 0;
	     reg_class < state->ops->class_count;
	     reg_class++) {
		if (class_uses[reg_class] <= 2)
			continue;

		if (state->ops->address_code == NULL || class_uses[reg_class] > 3)
			zc_internal_error(__FILE__, __LINE__, "instruction reads more than two registers of one class from memory");

		/* Locates the memory operand whose base and index are two distinct spilled registers of reg_class. */
		mem_op = NULL;
		base_ref = NULL;
		index_ref = NULL;
		for (operand_number = 0;
		     operand_number < inst->operand_count;
		     operand_number++) {
			if (inst->op[operand_number].kind != CG_OPD_MEM)
				continue;

			if (!cg_reg_is_virtual(inst->op[operand_number].u.mem.base) ||
			    !cg_reg_is_virtual(inst->op[operand_number].u.mem.index))
				continue;

			if (inst->op[operand_number].u.mem.base == inst->op[operand_number].u.mem.index)
				continue;

			base_ref = find_ref(refs, ref_count, inst->op[operand_number].u.mem.base);
			index_ref = find_ref(refs, ref_count, inst->op[operand_number].u.mem.index);
			if (base_ref != NULL && index_ref != NULL &&
			    base_ref->reg_class == reg_class &&
			    index_ref->reg_class == reg_class) {
				mem_op = &inst->op[operand_number];
				break;
			}
		}

		if (mem_op == NULL || base_ref->is_def || index_ref->is_def)
			zc_internal_error(__FILE__, __LINE__, "instruction reads more than two registers of one class from memory");

		/* Finds the third spilled input of reg_class. */
		other_ref = NULL;
		for (ref_number = 0;
		     ref_number < ref_count;
		     ref_number++) {
			if (refs[ref_number].reg_class == reg_class &&
			    refs[ref_number].is_use &&
			    &refs[ref_number] != base_ref &&
			    &refs[ref_number] != index_ref) {
				other_ref = &refs[ref_number];
				break;
			}
		}

		if (other_ref == NULL)
			zc_internal_error(__FILE__, __LINE__, "instruction reads more than two registers of one class from memory");

		class_info = &state->ops->classes[reg_class];
		scratch0 = class_info->scratch[0];
		scratch1 = class_info->scratch[1];

		/* Loads base and index into scratch 0 and 1, builds the effective address in scratch 0, then loads the remaining value into scratch 1. */
		state->ops->spill_code(state->func, before, scratch0, reg_class, base_ref->slot, 1);
		state->ops->spill_code(state->func, before, scratch1, reg_class, index_ref->slot, 1);
		addr_op = *mem_op;
		addr_op.u.mem.base = scratch0;
		addr_op.u.mem.index = scratch1;
		state->ops->address_code(state->func, before, scratch0, &addr_op);
		state->ops->spill_code(state->func, before, scratch1, reg_class, other_ref->slot, 1);

		if (other_ref->is_def)
			state->ops->spill_code(state->func, after, scratch1, reg_class, other_ref->slot, 0);

		/* Rewrites the memory operand directly to (scratch0) and records scratch assignments. */
		mem_op->u.mem.base = scratch0;
		mem_op->u.mem.index = CG_REG_NONE;
		mem_op->u.mem.scale = 1;
		mem_op->u.mem.extend = CG_MEM_EXT_NONE;
		mem_op->u.mem.disp = 0;
		mem_op->u.mem.slot = -1;
		mem_op->u.mem.symbol = 0;

		base_ref->scratch = scratch0;
		base_ref->scratch_index = 0;
		base_ref->has_scratch = 1;
		emitted[(unsigned)(base_ref - refs)] = 1;

		index_ref->scratch = scratch1;
		index_ref->scratch_index = 1;
		index_ref->has_scratch = 1;
		emitted[(unsigned)(index_ref - refs)] = 1;

		other_ref->scratch = scratch1;
		other_ref->scratch_index = 1;
		other_ref->has_scratch = 1;
		emitted[(unsigned)(other_ref - refs)] = 1;

		use_mask[reg_class] |= 3U;
		if (other_ref->is_def)
			def_mask[reg_class] |= 2U;
	}
}

/* Gives each memory-resident register of an instruction a scratch register of its class. */
static void
assign_scratch_registers(
	struct ra_state *state,
	struct ra_ref *refs,
	unsigned ref_count,
	unsigned *use_mask,
	unsigned *def_mask)
{
	struct ra_ref *ref;
	const struct cg_reg_class *reg_class;
	unsigned ref_number;
	unsigned index;
	unsigned taken;

	/* The registers the instruction reads get the scratch registers in operand order. */
	for (ref_number = 0;
	     ref_number < ref_count;
	     ref_number++) {
		ref = &refs[ref_number];
		if (ref->has_scratch || !ref->is_use)
			continue;

		/* The first two registers of a class are served; a third is a fault of the target. */
		taken = use_mask[ref->reg_class];
		index = 0;
		while (index < 2 && (taken & (1U << index)) != 0)
			index++;

		if (index >= 2)
			zc_internal_error(__FILE__, __LINE__, "instruction reads more than two registers of one class from memory");

		use_mask[ref->reg_class] |= 1U << index;
		reg_class = &state->ops->classes[ref->reg_class];
		ref->scratch = reg_class->scratch[index];
		ref->scratch_index = index;
		ref->has_scratch = 1;

		/* A register that is also written keeps its scratch register until the store, so no other result may use it. */
		if (ref->is_def)
			def_mask[ref->reg_class] |= 1U << index;
	}

	/* An early definition is written before the reads, so it needs a scratch register no read uses. */
	for (ref_number = 0;
	     ref_number < ref_count;
	     ref_number++) {
		ref = &refs[ref_number];
		if (ref->has_scratch || !ref->is_early)
			continue;

		taken = use_mask[ref->reg_class] | def_mask[ref->reg_class];
		index = 0;
		while (index < 2 && (taken & (1U << index)) != 0)
			index++;

		if (index >= 2)
			zc_internal_error(__FILE__, __LINE__, "instruction needs more than two scratch registers of one class");

		def_mask[ref->reg_class] |= 1U << index;
		reg_class = &state->ops->classes[ref->reg_class];
		ref->scratch = reg_class->scratch[index];
		ref->scratch_index = index;
		ref->has_scratch = 1;
	}

	/* The other results are written after the reads, so they may reuse a scratch register a read used, but not one another result uses. */
	for (ref_number = 0;
	     ref_number < ref_count;
	     ref_number++) {
		ref = &refs[ref_number];
		if (ref->has_scratch)
			continue;

		taken = def_mask[ref->reg_class];
		index = 0;
		while (index < 2 && (taken & (1U << index)) != 0)
			index++;

		if (index >= 2)
			zc_internal_error(__FILE__, __LINE__, "instruction defines more than two registers of one class in memory");

		def_mask[ref->reg_class] |= 1U << index;
		reg_class = &state->ops->classes[ref->reg_class];
		ref->scratch = reg_class->scratch[index];
		ref->scratch_index = index;
		ref->has_scratch = 1;
	}
}

/* Inserts the generated instructions into a block before position, in order, with the source position of the instruction they serve. */
static void
insert_generated(
	struct cg_block *block,
	uint32_t position,
	const struct zc_vec *generated,
	const struct zc_loc *loc)
{
	const struct cg_inst *source;
	struct cg_inst *target;
	size_t generated_number;

	/* Puts each instruction at the next position. */
	for (generated_number = 0;
	     generated_number < generated->count;
	     generated_number++) {
		source = zc_vec_at(generated, generated_number);
		target = cg_insert(block, position + (uint32_t)generated_number, source->opcode, source->operand_count, loc);
		memcpy(target->op, source->op, sizeof(target->op));
	}
}

/* Releases everything the allocation state owns. */
static void
free_state(
	struct ra_state *state)
{
	uint32_t vreg_number;
	unsigned preg;

	/* Releases the tables and lists. */
	cg_liveness_free(&state->liveness);
	free(state->block_first);
	free(state->block_last);
	free(state->block_depth);
	for (vreg_number = 0;
	     state->intervals != NULL && vreg_number < state->func->vreg_count;
	     vreg_number++)
		zc_vec_free(&state->intervals[vreg_number].ranges);

	free(state->intervals);
	free(state->order);
	zc_vec_free(&state->active);
	zc_vec_free(&state->inactive);
	zc_vec_free(&state->copies);
	for (preg = 0;
	     preg < CG_VREG_BASE;
	     preg++)
		zc_vec_free(&state->fixed[preg].ranges);
}
