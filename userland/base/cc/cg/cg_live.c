/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Register sets and liveness at block boundaries: the classic backward
 * data-flow over the control-flow graph to a fixed point.
 *
 * Procedure referenced: [DRAGON] 10.6, live-variable analysis.
 */

#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#include "lib/zc.h"
#include "lib/zc_target.h"
#include "ir/ir.h"
#include "cg/cg.h"

static void block_use_def(const struct cg_block *block, const struct cg_target_ops *ops, struct cg_regset *use, struct cg_regset *def);
static void add_reg_if_register(struct cg_regset *set, cg_reg reg);
static void regset_clear(struct cg_regset *set);
static void inst_info(const struct cg_target_ops *ops, const struct cg_inst *inst, struct cg_operand_info *info);
static void add_register_list(struct cg_regset *set, const cg_reg *list);
static int block_transfer(struct cg_regset *live_in, const struct cg_regset *live_out, const struct cg_regset *use, const struct cg_regset *def);

/*
 * Initializes an empty set of bit_count registers.
 */
void
cg_regset_init(
	struct cg_regset *set,
	size_t bit_count)
{
	size_t word_count;

	/* Sizes the set: one 32-bit word per 32 registers, and at least one word. */
	word_count = (bit_count + 31) / 32;
	if (word_count == 0)
		word_count = 1;

	/* Allocates the words, all clear. */
	set->words = zc_xcalloc(word_count, sizeof(uint32_t));
	set->bit_count = bit_count;
}

/*
 * Frees a set's words.
 */
void
cg_regset_free(
	struct cg_regset *set)
{
	/* Releases the words and makes the set empty and unusable. */
	free(set->words);
	set->words = NULL;
	set->bit_count = 0;
}

/*
 * Adds reg to a set.
 */
void
cg_regset_add(
	struct cg_regset *set,
	cg_reg reg)
{
	/* A register outside the set is a bug of the caller. */
	if (reg >= set->bit_count)
		zc_internal_error(__FILE__, __LINE__, "register outside the register set");

	/* Sets the register's bit. */
	set->words[reg >> 5] |= (uint32_t)1 << (reg & 31);
}

/*
 * Removes reg from a set.
 */
void
cg_regset_remove(
	struct cg_regset *set,
	cg_reg reg)
{
	/* A register outside the set is a bug of the caller. */
	if (reg >= set->bit_count)
		zc_internal_error(__FILE__, __LINE__, "register outside the register set");

	/* Clears the register's bit. */
	set->words[reg >> 5] &= ~((uint32_t)1 << (reg & 31));
}

/*
 * Tells whether reg is in a set: 1 or 0.
 */
int
cg_regset_has(
	const struct cg_regset *set,
	cg_reg reg)
{
	uint32_t bit;

	/* A register outside the set is not in it. */
	if (reg >= set->bit_count)
		return 0;

	/* Reads the register's bit. */
	bit = (set->words[reg >> 5] >> (reg & 31)) & 1U;
	if (bit != 0)
		return 1;

	/* Succeeded: the register is absent. */
	return 0;
}

/*
 * Copies source into target (same size).
 */
void
cg_regset_copy(
	struct cg_regset *target,
	const struct cg_regset *source)
{
	size_t word_count;

	/* Two sets of different sizes cannot be copied into each other. */
	if (target->bit_count != source->bit_count)
		zc_internal_error(__FILE__, __LINE__, "register sets of different sizes");

	/* Copies every word. */
	word_count = (source->bit_count + 31) / 32;
	if (word_count == 0)
		word_count = 1;

	memcpy(target->words, source->words, word_count * sizeof(uint32_t));
}

/*
 * Returns whether target changed.
 */
int
cg_regset_union(
	struct cg_regset *target,
	const struct cg_regset *source)
{
	size_t word_count;
	size_t word_number;
	uint32_t merged;
	int changed;

	/* Two sets of different sizes cannot be merged. */
	if (target->bit_count != source->bit_count)
		zc_internal_error(__FILE__, __LINE__, "register sets of different sizes");

	/* Adds every register of the source and notes whether any was new. */
	word_count = (source->bit_count + 31) / 32;
	if (word_count == 0)
		word_count = 1;

	changed = 0;
	for (word_number = 0;
	     word_number < word_count;
	     word_number++) {
		merged = target->words[word_number] | source->words[word_number];
		if (merged != target->words[word_number])
			changed = 1;

		target->words[word_number] = merged;
	}

	/* Succeeded: whether the target grew. */
	return changed;
}

/*
 * Tells whether two sets hold the same registers: 1 or 0.
 */
int
cg_regset_equal(
	const struct cg_regset *left,
	const struct cg_regset *right)
{
	size_t word_count;
	size_t word_number;

	/* Sets of different sizes are different. */
	if (left->bit_count != right->bit_count)
		return 0;

	/* Compares every word. */
	word_count = (left->bit_count + 31) / 32;
	if (word_count == 0)
		word_count = 1;

	for (word_number = 0;
	     word_number < word_count;
	     word_number++) {
		if (left->words[word_number] != right->words[word_number])
			return 0;
	}

	/* Succeeded: every word is the same. */
	return 1;
}

/*
 * Adds the registers an instruction reads to uses and the ones it writes to defs.
 *
 * Both sets are added to, not cleared first.  A register operand is read or
 * written as the target's operand information says, the base and index of a
 * memory operand are read, the implicit registers follow their lists, and
 * the registers a call or another instruction destroys count as written.
 */
void
cg_inst_regs(
	const struct cg_inst *inst,
	const struct cg_target_ops *ops,
	struct cg_regset *uses,
	struct cg_regset *defs)
{
	struct cg_operand_info info;
	const struct cg_operand *operand;
	unsigned position;

	/* Asks the target what the instruction does with its operands. */
	inst_info(ops, inst, &info);

	/* Sorts each operand's registers into the read and written sets. */
	for (position = 0;
	     position < inst->operand_count;
	     position++) {
		operand = &inst->op[position];

		/* A register operand is read, written, or both. */
		if (operand->kind == CG_OPD_REG) {
			if ((info.flags[position] & CG_USE) != 0)
				add_reg_if_register(uses, operand->u.reg);

			if ((info.flags[position] & (CG_DEF | CG_EARLY_DEF)) != 0)
				add_reg_if_register(defs, operand->u.reg);
		}

		/* The base and the index of a memory operand are always read. */
		if (operand->kind == CG_OPD_MEM) {
			add_reg_if_register(uses, operand->u.mem.base);
			add_reg_if_register(uses, operand->u.mem.index);
		}
	}

	/* Adds the registers the instruction touches without naming them. */
	add_register_list(uses, info.implicit_uses);
	add_register_list(defs, info.implicit_defs);
	add_register_list(defs, info.clobbers);
}

/*
 * Computes the live registers at every block boundary by backward data flow to a fixed point.
 *
 * Procedure referenced: [DRAGON] 10.6, live-variable analysis.
 */
void
cg_liveness_compute(
	const struct cg_func *func,
	const struct cg_target_ops *ops,
	struct cg_liveness *liveness)
{
	struct cg_regset *use;
	struct cg_regset *def;
	const struct cg_block *block;
	const uint32_t *successor;
	size_t bit_count;
	uint32_t block_count;
	uint32_t block_number;
	uint32_t next_number;
	size_t successor_number;
	int changed;
	int grew;

	/* Sizes the sets by the physical numbers plus the function's virtual registers. */
	block_count = cg_block_count(func);
	bit_count = (size_t)CG_VREG_BASE + func->vreg_count;
	liveness->block_count = block_count;
	liveness->live_in = zc_xcalloc(block_count + 1, sizeof(struct cg_regset));
	liveness->live_out = zc_xcalloc(block_count + 1, sizeof(struct cg_regset));
	use = zc_xcalloc(block_count + 1, sizeof(struct cg_regset));
	def = zc_xcalloc(block_count + 1, sizeof(struct cg_regset));

	/* Starts every set empty and finds what each block reads before it writes and what it writes. */
	for (block_number = 0;
	     block_number < block_count;
	     block_number++) {
		cg_regset_init(&liveness->live_in[block_number], bit_count);
		cg_regset_init(&liveness->live_out[block_number], bit_count);
		cg_regset_init(&use[block_number], bit_count);
		cg_regset_init(&def[block_number], bit_count);
		block_use_def(cg_block_at(func, block_number), ops, &use[block_number], &def[block_number]);
	}

	/* Repeats the backward flow until no set grows: out is the union of the successors' in, in is use plus out without def. */
	changed = 1;
	while (changed) {
		changed = 0;

		for (next_number = block_count;
		     next_number > 0;
		     next_number--) {
			block_number = next_number - 1;
			block = cg_block_at(func, block_number);

			/* Merges the successors' live-in registers into this block's live-out set. */
			for (successor_number = 0;
			     successor_number < block->succs.count;
			     successor_number++) {
				successor = zc_vec_at(&block->succs, successor_number);
				if (*successor >= block_count)
					zc_internal_error(__FILE__, __LINE__, "successor block does not exist");

				grew = cg_regset_union(&liveness->live_out[block_number], &liveness->live_in[*successor]);
				if (grew)
					changed = 1;
			}

			/* Recomputes the block's live-in set from its live-out set. */
			grew = block_transfer(&liveness->live_in[block_number], &liveness->live_out[block_number], &use[block_number], &def[block_number]);
			if (grew)
				changed = 1;
		}
	}

	/* Releases the per-block read and write sets. */
	for (block_number = 0;
	     block_number < block_count;
	     block_number++) {
		cg_regset_free(&use[block_number]);
		cg_regset_free(&def[block_number]);
	}

	free(use);
	free(def);
}

/*
 * Frees the sets of a liveness result.
 */
void
cg_liveness_free(
	struct cg_liveness *liveness)
{
	uint32_t block_number;

	/* Releases the two sets of every block. */
	for (block_number = 0;
	     block_number < liveness->block_count;
	     block_number++) {
		cg_regset_free(&liveness->live_in[block_number]);
		cg_regset_free(&liveness->live_out[block_number]);
	}

	/* Releases the arrays and makes the result empty. */
	free(liveness->live_in);
	free(liveness->live_out);
	liveness->live_in = NULL;
	liveness->live_out = NULL;
	liveness->block_count = 0;
}

/* Collects the registers a block reads before writing and the ones it writes. */
static void
block_use_def(
	const struct cg_block *block,
	const struct cg_target_ops *ops,
	struct cg_regset *use,
	struct cg_regset *def)
{
	struct cg_regset inst_uses;
	struct cg_regset inst_defs;
	const struct cg_inst *inst;
	size_t word_count;
	size_t word_number;
	uint32_t inst_number;

	/* Gives each instruction its own small sets, so what it reads can be told from what the block wrote earlier. */
	cg_regset_init(&inst_uses, use->bit_count);
	cg_regset_init(&inst_defs, use->bit_count);
	word_count = (use->bit_count + 31) / 32;
	if (word_count == 0)
		word_count = 1;

	/* Walks the instructions in order; an instruction reads before it writes. */
	for (inst_number = 0;
	     inst_number < cg_inst_count(block);
	     inst_number++) {
		inst = cg_inst_at(block, inst_number);
		regset_clear(&inst_uses);
		regset_clear(&inst_defs);
		cg_inst_regs(inst, ops, &inst_uses, &inst_defs);

		/* What the instruction reads that no earlier instruction of the block wrote comes from outside the block. */
		for (word_number = 0;
		     word_number < word_count;
		     word_number++) {
			use->words[word_number] |= inst_uses.words[word_number] & ~def->words[word_number];
			def->words[word_number] |= inst_defs.words[word_number];
		}
	}

	/* Releases the per-instruction sets. */
	cg_regset_free(&inst_uses);
	cg_regset_free(&inst_defs);
}

/* Adds reg to a set unless it is the no-register value. */
static void
add_reg_if_register(
	struct cg_regset *set,
	cg_reg reg)
{
	/* No register means the operand names none. */
	if (reg == CG_REG_NONE)
		return;

	/* Adds the register. */
	cg_regset_add(set, reg);
}

/* Empties a set. */
static void
regset_clear(
	struct cg_regset *set)
{
	size_t word_count;

	/* Zeroes every word. */
	word_count = (set->bit_count + 31) / 32;
	if (word_count == 0)
		word_count = 1;

	memset(set->words, 0, word_count * sizeof(uint32_t));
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

/* Adds every register of a list that ends with the no-register value. */
static void
add_register_list(
	struct cg_regset *set,
	const cg_reg *list)
{
	/* A target with no such registers leaves the list out. */
	if (list == NULL)
		return;

	/* Adds the registers up to the end mark. */
	while (*list != CG_REG_NONE) {
		cg_regset_add(set, *list);
		list++;
	}
}

/* Sets live_in to use plus live_out without def, and tells whether it changed. */
static int
block_transfer(
	struct cg_regset *live_in,
	const struct cg_regset *live_out,
	const struct cg_regset *use,
	const struct cg_regset *def)
{
	size_t word_count;
	size_t word_number;
	uint32_t computed;
	int changed;

	/* Computes each word and notes whether the live-in set grew. */
	word_count = (live_in->bit_count + 31) / 32;
	if (word_count == 0)
		word_count = 1;

	changed = 0;
	for (word_number = 0;
	     word_number < word_count;
	     word_number++) {
		computed = use->words[word_number] | (live_out->words[word_number] & ~def->words[word_number]);
		computed |= live_in->words[word_number];
		if (computed != live_in->words[word_number])
			changed = 1;

		live_in->words[word_number] = computed;
	}

	/* Succeeded: whether the live-in set grew. */
	return changed;
}
