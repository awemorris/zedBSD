/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Frame helpers the targets' frame layouts share: slot offsets in a
 * deterministic order (by the tree of scopes when the function shares slots,
 * then larger alignment first, then index) and the rewriting of slot operands
 * to frame-register addresses.
 */

#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#include "lib/zc.h"
#include "lib/zc_target.h"
#include "ir/ir.h"
#include "cg/cg.h"

/*
 * Offsets upward from start; returns the end.
 *
 * The slots are placed by ir_frame_place: a function whose scopes are given
 * places a scope's slots above its parents' and lets scopes that do not hold
 * one another share bytes.  Within one scope the larger alignment comes first
 * and, among equal alignments, the lower slot number.  A slot of size zero is
 * a marker the target places itself and keeps its offset.  The end returned
 * is the end of the slot that reaches furthest, not rounded up.
 */
uint64_t
cg_frame_assign(
	struct cg_func *func,
	uint64_t start,
	unsigned *max_align)
{
	struct ir_frame_object *objects;
	struct cg_slot *slot;
	const uint32_t *parents;
	uint32_t scope_count;
	uint32_t slot_count;
	uint32_t slot_number;
	uint64_t end;

	/* Describes each slot to the placing. */
	slot_count = cg_slot_count(func);
	objects = zc_xcalloc((size_t)slot_count + 1, sizeof(*objects));
	for (slot_number = 0;
	     slot_number < slot_count;
	     slot_number++) {
		slot = cg_slot_at(func, slot_number);
		objects[slot_number].size = slot->size;
		objects[slot_number].align = slot->align;
		objects[slot_number].scope = slot->scope;
	}

	/* A function that does not share slots has no scopes here, and every slot gets its own bytes. */
	parents = NULL;
	scope_count = 0;
	if (func->scopes != NULL) {
		parents = func->scopes->items;
		scope_count = (uint32_t)func->scopes->count;
	}

	end = ir_frame_place(objects, slot_count, parents, scope_count, start, max_align);

	/* Gives each placed slot its offset. */
	for (slot_number = 0;
	     slot_number < slot_count;
	     slot_number++) {
		slot = cg_slot_at(func, slot_number);
		if (slot->size != 0)
			slot->offset = (int64_t)objects[slot_number].offset;
	}

	free(objects);

	/* Succeeded: the end of the slot that reaches furthest. */
	return end;
}

/*
 * Rewrites every slot memory operand to frame_reg + slot offset + bias + displacement.
 */
void
cg_frame_resolve_slots(
	struct cg_func *func,
	cg_reg frame_reg,
	int64_t bias)
{
	struct cg_block *block;
	struct cg_inst *inst;
	struct cg_operand *operand;
	const struct cg_slot *slot;
	uint32_t block_number;
	uint32_t inst_number;
	unsigned position;

	/* Visits every operand of every instruction. */
	for (block_number = 0;
	     block_number < cg_block_count(func);
	     block_number++) {
		block = cg_block_at(func, block_number);

		for (inst_number = 0;
		     inst_number < cg_inst_count(block);
		     inst_number++) {
			inst = cg_inst_at(block, inst_number);

			for (position = 0;
			     position < inst->operand_count;
			     position++) {
				operand = &inst->op[position];

				/* Only a memory operand on a slot is rewritten. */
				if (operand->kind != CG_OPD_MEM)
					continue;

				if (operand->u.mem.slot < 0)
					continue;

				/* A slot operand has no base register of its own to be replaced. */
				if (operand->u.mem.base != CG_REG_NONE)
					zc_internal_error(__FILE__, __LINE__, "slot operand with a base register");

				/* Addresses the slot from the frame register: its offset and the bias join the displacement. */
				slot = cg_slot_at(func, (uint32_t)operand->u.mem.slot);
				operand->u.mem.base = frame_reg;
				operand->u.mem.disp += slot->offset + bias;
				operand->u.mem.slot = -1;
			}
		}
	}
}

/*
 * Rounds value up to a multiple of align (a power of two).
 */
uint64_t
cg_align_up(
	uint64_t value,
	uint64_t align)
{
	uint64_t mask;
	int power_of_two;

	/* An alignment is a power of two. */
	power_of_two = zc_is_power_of_two(align);
	if (!power_of_two)
		zc_internal_error(__FILE__, __LINE__, "alignment that is not a power of two");

	/* A value too close to the top cannot be rounded up. */
	mask = align - 1;
	if (value > UINT64_MAX - mask)
		zc_internal_error(__FILE__, __LINE__, "rounded value does not fit 64 bits");

	/* Succeeded: the next multiple of the alignment. */
	return (value + mask) & ~mask;
}
