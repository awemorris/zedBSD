/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Linear scan register allocation with spilling.
 *
 * Instructions are numbered, every virtual register gets one live interval
 * over those positions, and the intervals are scanned in order of their
 * start; physical registers a calling convention fixes are fixed ranges
 * that intervals must avoid.  When no register is free, the interval that
 * ends last is spilled to a slot and its uses are rewritten to reload
 * through the class's two scratch registers.  Copies between registers that
 * end up equal are removed only for instructions the target marks as
 * copies.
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
 * start and end, the assigned physical register or spill slot, the hint,
 * and whether it was spilled.
 *
 * It also keeps what the interval was built from (the first read and write,
 * the last reference, the first block it enters live and the last it leaves
 * live), and the head of the list of the registers it is copied to or from.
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
	uint32_t first_write;
	uint32_t first_read;
	uint32_t last_use;
	uint32_t first_live_in;
	uint32_t last_live_out;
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
 * instruction positions, the intervals, the fixed ranges, the active list
 * and the diagnostics.  It lives for one cg_allocate call.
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
	struct ra_interval *intervals;
	struct ra_interval **order;
	size_t order_count;
	struct ra_fixed fixed[CG_VREG_BASE];
	struct zc_vec active;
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
static void build_intervals(struct ra_state *state);
static void build_fixed_ranges(struct ra_state *state);
static void collect_hints(struct ra_state *state);
static void sort_intervals(struct ra_interval **items, size_t count);
static void linear_scan(struct ra_state *state, unsigned reg_class);
static void expire_old(struct ra_state *state, struct ra_interval *current);
static int preg_free_for(struct ra_state *state, cg_reg preg, const struct ra_interval *interval);
static cg_reg choose_preg(struct ra_state *state, const struct ra_interval *interval);
static void spill_at(struct ra_state *state, struct ra_interval *current);
static int fixed_overlaps(const struct ra_fixed *fixed, uint32_t start, uint32_t end);
static void rewrite(struct ra_state *state);
static int rewrite_inst(struct ra_state *state, struct cg_block *block, uint32_t *position);
static void record_callee_saved(struct ra_state *state);
static void remove_identity_copies(struct ra_state *state);
static void inst_info(const struct cg_target_ops *ops, const struct cg_inst *inst, struct cg_operand_info *info);
static void note_read(struct ra_state *state, cg_reg reg, uint32_t position);
static void note_write(struct ra_state *state, cg_reg reg, uint32_t position);
static void add_fixed_range(struct ra_state *state, cg_reg preg, uint32_t start, uint32_t end);
static void normalize_fixed_ranges(struct ra_state *state);
static void add_copy_link(struct ra_state *state, cg_reg reg, cg_reg other);
static int class_allows(const struct cg_reg_class *reg_class, cg_reg preg);
static int try_candidate(struct ra_state *state, cg_reg preg, const struct ra_interval *interval);
static int assign_spill_slots(struct ra_state *state);
static int interval_before(const struct ra_interval *left, const struct ra_interval *right);
static void add_ref(struct ra_state *state, struct ra_ref *refs, unsigned *ref_count, cg_reg reg, int is_use, int is_def, int is_early);
static cg_reg replacement_register(struct ra_state *state, const struct ra_ref *refs, unsigned ref_count, cg_reg reg);
static void assign_scratch_registers(struct ra_state *state, struct ra_ref *refs, unsigned ref_count);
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

/* Builds the live interval of every virtual register. */
static void
build_intervals(
	struct ra_state *state)
{
	const struct cg_func *func;
	const struct cg_block *block;
	const struct cg_inst *inst;
	const struct cg_operand *operand;
	struct cg_operand_info info;
	struct ra_interval *interval;
	uint32_t vreg_count;
	uint32_t vreg_number;
	uint32_t block_number;
	uint32_t inst_number;
	unsigned position;
	uint32_t read_point;
	uint32_t write_point;
	cg_reg reg;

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
		interval->first_write = RA_NO_POSITION;
		interval->first_read = RA_NO_POSITION;
		interval->first_live_in = RA_NO_POSITION;
	}

	/* Notes where every instruction reads and writes each virtual register. */
	for (block_number = 0;
	     block_number < cg_block_count(func);
	     block_number++) {
		block = cg_block_at(func, block_number);

		for (inst_number = 0;
		     inst_number < cg_inst_count(block);
		     inst_number++) {
			inst = cg_inst_at(block, inst_number);
			inst_info(state->ops, inst, &info);
			read_point = state->block_first[block_number] + 2 * inst_number;
			write_point = read_point + 1;

			for (position = 0;
			     position < inst->operand_count;
			     position++) {
				operand = &inst->op[position];

				/* A register operand is read, written, or both. */
				if (operand->kind == CG_OPD_REG) {
					if ((info.flags[position] & CG_USE) != 0)
						note_read(state, operand->u.reg, read_point);

					/* An early definition is written before the instruction reads, so its register cannot be one the instruction reads. */
					if ((info.flags[position] & CG_EARLY_DEF) != 0)
						note_write(state, operand->u.reg, read_point);
					else if ((info.flags[position] & CG_DEF) != 0)
						note_write(state, operand->u.reg, write_point);
				}

				/* The base and the index of a memory operand are read. */
				if (operand->kind == CG_OPD_MEM) {
					note_read(state, operand->u.mem.base, read_point);
					note_read(state, operand->u.mem.index, read_point);
				}
			}
		}
	}

	/* Extends the intervals over the blocks a register enters or leaves live. */
	for (block_number = 0;
	     block_number < cg_block_count(func);
	     block_number++) {
		for (vreg_number = 0;
		     vreg_number < vreg_count;
		     vreg_number++) {
			reg = CG_VREG_BASE + vreg_number;
			interval = &state->intervals[vreg_number];

			if (cg_regset_has(&state->liveness.live_in[block_number], reg)) {
				interval->present = 1;
				if (state->block_first[block_number] < interval->first_live_in)
					interval->first_live_in = state->block_first[block_number];
			}

			if (cg_regset_has(&state->liveness.live_out[block_number], reg)) {
				interval->present = 1;
				if (state->block_last[block_number] > interval->last_live_out)
					interval->last_live_out = state->block_last[block_number];
			}
		}
	}

	/* Fixes the start and the end: one range from the first write (or the first read of a register nothing writes) to the last read or the end of the last block it leaves live. */
	for (vreg_number = 0;
	     vreg_number < vreg_count;
	     vreg_number++) {
		interval = &state->intervals[vreg_number];
		if (!interval->present)
			continue;

		if (interval->first_write == RA_NO_POSITION) {
			interval->start = interval->first_read;
		} else {
			interval->start = interval->first_write;
			if (interval->first_live_in < interval->start)
				interval->start = interval->first_live_in;

			if (interval->first_read < interval->start)
				interval->start = interval->first_read;
		}

		/* A register seen only through the live sets starts where it first enters live. */
		if (interval->start == RA_NO_POSITION)
			interval->start = interval->first_live_in;

		interval->end = interval->last_use;
		if (interval->last_live_out > interval->end)
			interval->end = interval->last_live_out;

		if (interval->end < interval->start)
			interval->end = interval->start;
	}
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

/* Scans the intervals of one class in order of their start and gives each a register, or spills one. */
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

	/* Takes the intervals of the class in order of their start. */
	for (order_number = 0;
	     order_number < state->order_count;
	     order_number++) {
		current = state->order[order_number];
		if (current->reg_class != reg_class)
			continue;

		/* Frees the registers of the intervals that ended before this one starts. */
		expire_old(state, current);

		/* Gives the interval a free register, or spills one interval when there is none. */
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

/* Drops the active intervals that end before current starts. */
static void
expire_old(
	struct ra_state *state,
	struct ra_interval *current)
{
	struct ra_interval **entries;
	size_t entry_number;
	size_t kept_count;

	/* Keeps the intervals that still hold their register, in the order they were given it. */
	entries = state->active.items;
	kept_count = 0;
	for (entry_number = 0;
	     entry_number < state->active.count;
	     entry_number++) {
		if (entries[entry_number]->end < current->start)
			continue;

		entries[kept_count] = entries[entry_number];
		kept_count++;
	}

	zc_vec_truncate(&state->active, kept_count);
}

/* Tells whether preg can be given to the interval: no active interval holds it and no fixed range of it meets the interval. */
static int
preg_free_for(
	struct ra_state *state,
	cg_reg preg,
	const struct ra_interval *interval)
{
	struct ra_interval **entries;
	size_t entry_number;
	int overlaps;

	/* A register an active interval holds is taken. */
	entries = state->active.items;
	for (entry_number = 0;
	     entry_number < state->active.count;
	     entry_number++) {
		if (entries[entry_number]->preg == preg)
			return 0;
	}

	/* A register that an instruction fixes during the interval is taken. */
	if (preg >= CG_VREG_BASE)
		return 0;

	overlaps = fixed_overlaps(&state->fixed[preg], interval->start, interval->end);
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

/* Spills the interval that ends last: the current one, or an active one whose register the current one takes. */
static void
spill_at(
	struct ra_state *state,
	struct ra_interval *current)
{
	struct ra_interval **entries;
	struct ra_interval *victim;
	size_t entry_number;
	size_t victim_number;
	int overlaps;
	cg_reg preg;

	/* Finds the active interval that ends last; of equal ends, the one of the higher register number. */
	entries = state->active.items;
	victim = NULL;
	victim_number = 0;
	for (entry_number = 0;
	     entry_number < state->active.count;
	     entry_number++) {
		if (victim == NULL ||
		    entries[entry_number]->end > victim->end ||
		    (entries[entry_number]->end == victim->end &&
		     entries[entry_number]->vreg > victim->vreg)) {
			victim = entries[entry_number];
			victim_number = entry_number;
		}
	}

	/* The current interval takes the victim's register when the victim lives longer and the register is not fixed during the current interval. */
	if (victim != NULL && victim->end > current->end) {
		preg = victim->preg;
		overlaps = fixed_overlaps(&state->fixed[preg], current->start, current->end);
		if (!overlaps) {
			current->preg = preg;
			victim->preg = CG_REG_NONE;
			victim->spilled = 1;
			entries[victim_number] = current;
			return;
		}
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

	/* Gives each of them a scratch register for the time of the instruction. */
	assign_scratch_registers(state, refs, ref_count);

	/* Makes the loads that bring the values in and the stores that put the results back. */
	zc_vec_init(&before, sizeof(struct cg_inst));
	zc_vec_init(&after, sizeof(struct cg_inst));
	for (ref_number = 0;
	     ref_number < ref_count;
	     ref_number++) {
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

/* Notes that a virtual register is read at a position. */
static void
note_read(
	struct ra_state *state,
	cg_reg reg,
	uint32_t position)
{
	struct ra_interval *interval;

	/* Only a virtual register has an interval. */
	if (!cg_reg_is_virtual(reg))
		return;

	/* Keeps the first read and the last reference. */
	interval = &state->intervals[reg - CG_VREG_BASE];
	interval->present = 1;
	if (position < interval->first_read)
		interval->first_read = position;

	if (position > interval->last_use)
		interval->last_use = position;
}

/* Notes that a virtual register is written at a position. */
static void
note_write(
	struct ra_state *state,
	cg_reg reg,
	uint32_t position)
{
	struct ra_interval *interval;

	/* Only a virtual register has an interval. */
	if (!cg_reg_is_virtual(reg))
		return;

	/* Keeps the first write and the last reference. */
	interval = &state->intervals[reg - CG_VREG_BASE];
	interval->present = 1;
	if (position < interval->first_write)
		interval->first_write = position;

	if (position > interval->last_use)
		interval->last_use = position;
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

/* Gives each memory-resident register of an instruction a scratch register of its class. */
static void
assign_scratch_registers(
	struct ra_state *state,
	struct ra_ref *refs,
	unsigned ref_count)
{
	unsigned use_mask[RA_MAX_CLASSES];
	unsigned def_mask[RA_MAX_CLASSES];
	struct ra_ref *ref;
	const struct cg_reg_class *reg_class;
	unsigned ref_number;
	unsigned index;
	unsigned taken;

	/* No scratch register is taken yet. */
	memset(use_mask, 0, sizeof(use_mask));
	memset(def_mask, 0, sizeof(def_mask));

	/* The registers the instruction reads get the scratch registers in operand order. */
	for (ref_number = 0;
	     ref_number < ref_count;
	     ref_number++) {
		ref = &refs[ref_number];
		if (!ref->is_use)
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
	unsigned preg;

	/* Releases the tables and lists. */
	cg_liveness_free(&state->liveness);
	free(state->block_first);
	free(state->block_last);
	free(state->intervals);
	free(state->order);
	zc_vec_free(&state->active);
	zc_vec_free(&state->copies);
	for (preg = 0;
	     preg < CG_VREG_BASE;
	     preg++)
		zc_vec_free(&state->fixed[preg].ranges);
}
