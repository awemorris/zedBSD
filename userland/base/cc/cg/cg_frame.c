/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Frame helpers the targets' frame layouts share: slot offsets in a
 * deterministic order (larger alignment first, then index) and the
 * rewriting of slot operands to frame-register addresses.
 */

#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#include "lib/zc.h"
#include "lib/zc_target.h"
#include "ir/ir.h"
#include "cg/cg.h"

static void order_slots(const struct cg_func *func, uint32_t *order);

/*
 * Offsets upward from start; returns the end.
 *
 * Slots are placed larger alignment first and, among equal alignments, in
 * slot number order.  A slot of size zero is a marker the target places
 * itself and keeps its offset.  The end returned is the end of the last slot
 * placed, not rounded up.
 */
uint64_t
cg_frame_assign(
	struct cg_func *func,
	uint64_t start,
	unsigned *max_align)
{
	uint32_t *order;
	struct cg_slot *slot;
	uint32_t slot_count;
	uint32_t order_number;
	uint64_t position;
	uint64_t offset;
	unsigned largest_align;

	/* Puts the slots in the order they are laid out in. */
	slot_count = cg_slot_count(func);
	order = zc_xcalloc(slot_count + 1, sizeof(uint32_t));
	order_slots(func, order);

	/* Places each slot at the next offset that suits its alignment. */
	position = start;
	largest_align = 1;
	for (order_number = 0;
	     order_number < slot_count;
	     order_number++) {
		slot = cg_slot_at(func, order[order_number]);

		/* A slot of size zero has no place in the frame of this function. */
		if (slot->size == 0)
			continue;

		offset = cg_align_up(position, slot->align);
		slot->offset = (int64_t)offset;
		position = offset + slot->size;

		if (slot->align > largest_align)
			largest_align = slot->align;
	}

	/* Hands the largest alignment to a caller that wants it. */
	if (max_align != NULL)
		*max_align = largest_align;

	/* Releases the order list. */
	free(order);

	/* Succeeded: the end of the last slot. */
	return position;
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

/* Insertion sort by (align desc, index) */
static void
order_slots(
	const struct cg_func *func,
	uint32_t *order)
{
	uint32_t slot_count;
	uint32_t slot_number;
	uint32_t sorted_count;
	uint32_t scan_number;
	uint32_t moving;

	/* Starts from the slot numbers in order. */
	slot_count = cg_slot_count(func);
	for (slot_number = 0;
	     slot_number < slot_count;
	     slot_number++)
		order[slot_number] = slot_number;

	/* Inserts each slot behind the slots whose alignment is at least as large, which keeps equal alignments in number order. */
	for (sorted_count = 1;
	     sorted_count < slot_count;
	     sorted_count++) {
		moving = order[sorted_count];
		scan_number = sorted_count;

		while (scan_number > 0 && cg_slot_at(func, order[scan_number - 1])->align < cg_slot_at(func, moving)->align) {
			order[scan_number] = order[scan_number - 1];
			scan_number--;
		}

		order[scan_number] = moving;
	}
}
