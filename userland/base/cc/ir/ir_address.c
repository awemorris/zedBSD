/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Address offset folding within each basic block.
 *
 * Walks each block forward and records for each 64-bit register defined as
 * base + constant the underlying base register, accumulated offset, block
 * epoch, and definition generations of both the result and the base.
 * Subsequent 64-bit additions reuse the underlying base when the sum stays
 * within bounds, and scalar loads and stores fold the accumulated offset
 * directly into their instruction offset when the target encoding accepts
 * the combined displacement.
 */

#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>

#include "lib/zc.h"
#include "ir/ir.h"

/* Maximum combined offset allowed when rewriting a chained 64-bit add. */
#define ADDRESS_ADD_OFFSET_LIMIT	1000000

/*
 * Recorded base + offset derivation for one virtual register inside the
 * current basic block, validated against generation counters because the IR
 * is not in SSA form.
 */
struct addr_entry {
	ir_vreg base;
	int64_t offset;
	uint32_t epoch;
	uint32_t result_gen;
	uint32_t base_gen;
};

static int add_i64_checked(int64_t left, int64_t right, int64_t *sum);
static int entry_is_valid(const struct addr_entry *entries, const uint32_t *gen, uint32_t vreg_count, uint32_t epoch, ir_vreg vreg);
static int offset_fits_target(const struct zc_target *target, const struct ir_inst *inst, int64_t offset);
static int match_add_const(const struct ir_inst *inst, ir_vreg *src, int64_t *constant);
static unsigned fold_block(const struct zc_target *target, struct ir_block *block, uint32_t epoch, struct addr_entry *entries, uint32_t *gen, uint32_t vreg_count);

/*
 * Folds constant address arithmetic into subsequent 64-bit additions and
 * scalar load/store offsets within each basic block, returning how many
 * instructions were rewritten.
 *
 * Only runs when func->passes includes IR_PASS_ADDRESS.
 */
unsigned
ir_fold_offsets(
	const struct ir_module *module,
	struct ir_func *func)
{
	struct addr_entry *entries;
	uint32_t *gen;
	uint32_t block_count;
	uint32_t block_number;
	unsigned changed;
	unsigned block_changes;

	/* Skips functions that do not enable address folding. */
	if ((func->passes & IR_PASS_ADDRESS) == 0)
		return 0;

	/* Nothing to track when the function defines no virtual registers. */
	if (func->vreg_count == 0)
		return 0;

	/* Allocates one derivation entry and one generation counter per register. */
	entries = zc_xcalloc((size_t)func->vreg_count + 1, sizeof(*entries));
	gen = zc_xcalloc((size_t)func->vreg_count + 1, sizeof(*gen));

	/* Processes each basic block independently in forward instruction order. */
	changed = 0;
	block_count = ir_block_count(func);
	for (block_number = 0;
	     block_number < block_count;
	     block_number++) {
		block_changes = fold_block(module->target,
					   ir_block_at(func, block_number),
					   block_number + 1,
					   entries,
					   gen,
					   func->vreg_count);
		changed += block_changes;
	}

	/* Releases the per-register tracking arrays. */
	free(entries);
	free(gen);

	/* Sweeps dead address arithmetic left behind by folded accesses. */
	if (changed != 0)
		(void)ir_opt_dead_code(func);

	/* Succeeded: reports how many instructions were rewritten. */
	return changed;
}

/* Adds two signed 64-bit integers without overflow, returning 1 on success. */
static int
add_i64_checked(
	int64_t left,
	int64_t right,
	int64_t *sum)
{
	/* Guards against positive and negative signed overflow before adding. */
	if (right > 0 && left > INT64_MAX - right)
		return 0;

	if (right < 0 && left < INT64_MIN - right)
		return 0;

	*sum = left + right;

	/* Succeeded: the sum fits in int64_t. */
	return 1;
}

/* Tells whether vreg currently holds a valid base + offset derivation in epoch. */
static int
entry_is_valid(
	const struct addr_entry *entries,
	const uint32_t *gen,
	uint32_t vreg_count,
	uint32_t epoch,
	ir_vreg vreg)
{
	const struct addr_entry *entry;

	/* Ignores out-of-range or empty register numbers. */
	if (vreg == 0 || vreg > vreg_count)
		return 0;

	/* The entry must belong to the current block and match both generation stamps. */
	entry = &entries[vreg];
	if (entry->epoch != epoch)
		return 0;

	if (entry->result_gen != gen[vreg])
		return 0;

	if (entry->base_gen != gen[entry->base])
		return 0;

	/* Succeeded: neither result nor base was redefined since recording. */
	return 1;
}

/* Tells whether offset fits in a single load or store instruction of target. */
static int
offset_fits_target(
	const struct zc_target *target,
	const struct ir_inst *inst,
	int64_t offset)
{
	unsigned size;
	unsigned align;
	int64_t x64_min;
	int64_t x64_max;

	size = ir_type_size(inst->type);
	if (size == 0)
		return 0;

	/* Checks the target's single-instruction displacement encoding limits. */
	switch (target->arch) {
	case ZC_ARCH_X86_64:
		x64_min = -(int64_t)2147483647 - 1;
		x64_max = (int64_t)2147483647;
		if (offset < x64_min || offset > x64_max)
			return 0;

		return 1;

	case ZC_ARCH_ARM64:
		if (offset >= -256 && offset <= 255)
			return 1;

		if (offset < 0)
			return 0;

		if ((offset % (int64_t)size) != 0)
			return 0;

		if (offset / (int64_t)size > 4095)
			return 0;

		return 1;

	case ZC_ARCH_RISCV64:
		align = inst->align;
		if (align == 0)
			align = size;

		if (offset < -2048 || offset > 2040)
			return 0;

		if (align < size && offset + (int64_t)size - 1 > 2047)
			return 0;

		return 1;

	default:
		return 0;
	}
}

/* Matches an I64 addition of a virtual register and an integer constant. */
static int
match_add_const(
	const struct ir_inst *inst,
	ir_vreg *src,
	int64_t *constant)
{
	/* Only 64-bit integer additions carry pointer offsets. */
	if (inst->op != IR_ADD || inst->type != IR_I64)
		return 0;

	if (inst->a[0].kind == IR_OPD_VREG && inst->a[1].kind == IR_OPD_IMM) {
		*src = inst->a[0].u.vreg;
		*constant = (int64_t)inst->a[1].u.imm;
		return 1;
	}

	if (inst->a[0].kind == IR_OPD_IMM && inst->a[1].kind == IR_OPD_VREG) {
		*src = inst->a[1].u.vreg;
		*constant = (int64_t)inst->a[0].u.imm;
		return 1;
	}

	/* Anything else is not register plus constant. */
	return 0;
}

/* Folds constant address offsets inside one basic block and returns the rewrite count. */
static unsigned
fold_block(
	const struct zc_target *target,
	struct ir_block *block,
	uint32_t epoch,
	struct addr_entry *entries,
	uint32_t *gen,
	uint32_t vreg_count)
{
	struct ir_inst *inst;
	uint32_t inst_count;
	uint32_t inst_number;
	ir_vreg src;
	ir_vreg new_base;
	int64_t constant;
	int64_t new_offset;
	int64_t sum;
	unsigned changed;
	int matched;
	int valid;
	int added;
	int fits;

	changed = 0;
	inst_count = ir_inst_count(block);

	/* Scans instructions from front to back: use inputs, bump result generation, then record any new derivation. */
	for (inst_number = 0;
	     inst_number < inst_count;
	     inst_number++) {
		inst = ir_inst_at(block, inst_number);

		matched = match_add_const(inst, &src, &constant);
		if (matched) {
			new_base = src;
			new_offset = constant;

			/* Chains onto an existing valid base + offset when the combined offset stays within bounds. */
			valid = entry_is_valid(entries, gen, vreg_count, epoch, src);
			if (valid) {
				added = add_i64_checked(entries[src].offset, constant, &sum);
				if (added &&
				    sum >= -ADDRESS_ADD_OFFSET_LIMIT &&
				    sum <= ADDRESS_ADD_OFFSET_LIMIT) {
					inst->a[0].kind = IR_OPD_VREG;
					inst->a[0].u.vreg = entries[src].base;
					inst->a[1].kind = IR_OPD_IMM;
					inst->a[1].u.imm = (uint64_t)sum;
					new_base = entries[src].base;
					new_offset = sum;
					changed++;
				}
			}

			/* Advances the result generation before recording so self-referential definitions stay invalid. */
			if (inst->result != 0 && inst->result <= vreg_count) {
				gen[inst->result]++;

				if (inst->result != new_base && new_base != 0 && new_base <= vreg_count) {
					entries[inst->result].base = new_base;
					entries[inst->result].offset = new_offset;
					entries[inst->result].epoch = epoch;
					entries[inst->result].result_gen = gen[inst->result];
					entries[inst->result].base_gen = gen[new_base];
				}
			}

			continue;
		}

		/* Folds a valid base + offset into scalar loads and stores when the target can encode the combined displacement. */
		if ((inst->op == IR_LOAD || inst->op == IR_STORE) &&
		    inst->type != IR_F80 &&
		    inst->type != IR_F128 &&
		    inst->a[0].kind == IR_OPD_VREG) {
			valid = entry_is_valid(entries, gen, vreg_count, epoch, inst->a[0].u.vreg);
			if (valid) {
				src = inst->a[0].u.vreg;
				added = add_i64_checked(inst->offset, entries[src].offset, &sum);
				if (added) {
					fits = offset_fits_target(target, inst, sum);
					if (fits) {
						inst->a[0].u.vreg = entries[src].base;
						inst->offset = sum;
						changed++;
					}
				}
			}
		}

		/* Advances the generation of any defined result so stale derivations are invalidated. */
		if (inst->result != 0 && inst->result <= vreg_count)
			gen[inst->result]++;
	}

	/* Succeeded: reports rewrites performed in this block. */
	return changed;
}
