/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Aligning over-aligned frame slots for targets whose stack frames place slots
 * at most at 16 bytes (or 4 bytes on 32-bit targets).
 *
 * On x86_64 the instruction selector rounds over-aligned slot addresses
 * itself.  On every other target, any non-zero slot aligned above 16 bytes
 * (other than an aggregate parameter slot, which the prologue fills at the
 * frame's alignment) is padded by (align - guaranteed) bytes, its slot
 * alignment is lowered to what the frame keeps, and each IR_SLOTADDR for the
 * slot is followed by ADD (align - 1) and AND (-align) into the original
 * result register.
 *
 * Because every address lookup of the slot applies the same rounding to the
 * same frame address, repeated address evaluations of the same variable
 * produce equal pointers.
 */

#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "lib/zc.h"
#include "lib/zc_target.h"
#include "ir/ir.h"

/* The largest alignment a stack frame keeps without IR slot rounding. */
#define SLOT_ALIGN_DEFAULT	16U

/* The frame alignment of 32-bit targets whose frames align slots to 4 bytes. */
#define SLOT_ALIGN_32		4U

/* The guaranteed runtime alignment of the frame pointer on m68k. */
#define SLOT_GUARANTEED_M68K	2U

static void target_slot_align(const struct zc_target *target, unsigned *slot_align, unsigned *guaranteed);
static int check_omp_regions(struct ir_module *module, const struct ir_func *func);
static void align_function(struct ir_module *module, struct ir_func *func, unsigned slot_align, unsigned guaranteed);
static void rewrite_block(struct ir_func *func, struct ir_block *block, const unsigned *orig_align, uint32_t slot_count, enum ir_type pointer, uint64_t mask);

/*
 * Pads over-aligned frame slots and rounds their IR_SLOTADDR results for
 * targets other than x86_64.
 *
 * Runs after ir_opt_run and ir_lower_run and before cg_compile.  Diagnostics
 * are reported through module->diag rather than halting with an internal
 * error.
 */
void
ir_align_slots(
	struct ir_module *module)
{
	struct ir_symbol *symbol;
	size_t symbol_number;
	unsigned slot_align;
	unsigned guaranteed;

	/* Leaves empty modules and x86_64 unchanged, since x86_64 rounds slots in selection. */
	if (module == NULL || module->target == NULL)
		return;

	if (module->target->arch == ZC_ARCH_X86_64)
		return;

	/* Chooses the frame slot alignment and guaranteed runtime base alignment of the target. */
	target_slot_align(module->target, &slot_align, &guaranteed);

	/* Rewrites every defined function in the module. */
	for (symbol_number = 0;
	     symbol_number < module->symbols.count;
	     symbol_number++) {
		symbol = ir_symbol_at(module, (uint32_t)symbol_number);
		if (symbol->func == NULL)
			continue;

		align_function(module, symbol->func, slot_align, guaranteed);
	}
}

/* Determines the frame slot alignment limit and runtime base guarantee for target. */
static void
target_slot_align(
	const struct zc_target *target,
	unsigned *slot_align,
	unsigned *guaranteed)
{
	/* i386 and m68k keep 4-byte frame slots; a6 on m68k is only guaranteed 2-byte aligned. */
	if (target->arch == ZC_ARCH_I386) {
		*slot_align = SLOT_ALIGN_32;
		*guaranteed = SLOT_ALIGN_32;
		return;
	}

	if (target->arch == ZC_ARCH_M68K) {
		*slot_align = SLOT_ALIGN_32;
		*guaranteed = SLOT_GUARANTEED_M68K;
		return;
	}

	/* arm64, riscv64, ppc32 and ppc64 keep 16-byte aligned frames. */
	*slot_align = SLOT_ALIGN_DEFAULT;
	*guaranteed = SLOT_ALIGN_DEFAULT;
}

/* Checks that no un-outlined OpenMP region holds an over-aligned slot directly. */
static int
check_omp_regions(
	struct ir_module *module,
	const struct ir_func *func)
{
	const struct ir_omp_region *region;
	const struct ir_omp_copy *copy;
	const struct ir_slot *slot;
	uint32_t region_number;
	uint32_t slot_number;
	uint32_t copy_number;

	/* Any OpenMP region should have been outlined before lowering. */
	for (region_number = 0;
	     region_number < (uint32_t)func->omp_regions.count;
	     region_number++) {
		region = zc_vec_at(&func->omp_regions, region_number);

		/* Refuses over-aligned slots owned directly by the region. */
		for (slot_number = region->slot_begin;
		     slot_number < region->slot_end && slot_number < (uint32_t)func->slots.count;
		     slot_number++) {
			slot = ir_slot_at(func, slot_number);
			if (slot->size != 0 && slot->align > SLOT_ALIGN_DEFAULT) {
				if (module->diag != NULL)
					zc_error(module->diag, NULL, "over-aligned slot in an OpenMP region is not supported");
				return -1;
			}
		}

		/* Refuses task private-copy slots that cannot be reached through IR_SLOTADDR. */
		for (copy_number = 0;
		     copy_number < (uint32_t)region->copies.count;
		     copy_number++) {
			copy = zc_vec_at(&region->copies, copy_number);
			if (copy->private_slot < (uint32_t)func->slots.count) {
				slot = ir_slot_at(func, copy->private_slot);
				if (slot->size != 0 && slot->align > SLOT_ALIGN_DEFAULT) {
					if (module->diag != NULL)
						zc_error(module->diag, NULL, "over-aligned slot in an OpenMP region is not supported");
					return -1;
				}
			}
		}
	}

	/* Succeeded: no OpenMP region holds an over-aligned slot. */
	return 0;
}

/* Pads eligible over-aligned slots of func and inserts address rounding after their IR_SLOTADDR instructions. */
static void
align_function(
	struct ir_module *module,
	struct ir_func *func,
	unsigned slot_align,
	unsigned guaranteed)
{
	struct ir_slot *slot;
	const struct ir_param *param;
	struct ir_block *block;
	unsigned char *is_blk_param;
	unsigned *orig_align;
	enum ir_type pointer;
	uint64_t mask;
	uint64_t extra;
	uint64_t limit;
	uint32_t slot_count;
	uint32_t slot_number;
	uint32_t block_number;
	size_t param_number;
	int any_transformed;
	int power_of_two;
	int omp_status;

	slot_count = (uint32_t)func->slots.count;
	if (slot_count == 0)
		return;

	/* Rejects un-outlined OpenMP regions referencing over-aligned slots without an internal error. */
	if (func->omp_regions.count != 0) {
		omp_status = check_omp_regions(module, func);
		if (omp_status != 0)
			return;
	}

	/* Aggregate parameter slots are populated by the callee prologue and must not be altered. */
	is_blk_param = zc_xcalloc(slot_count, sizeof(*is_blk_param));
	orig_align = zc_xcalloc(slot_count, sizeof(*orig_align));
	for (param_number = 0;
	     param_number < func->params.count;
	     param_number++) {
		param = ir_param_at(func, (uint32_t)param_number);
		if (param->type == IR_BLK && param->slot < slot_count)
			is_blk_param[param->slot] = 1;
	}

	/* Identifies slots aligned above 16 bytes with non-zero size and lowers their frame alignment. */
	any_transformed = 0;
	limit = ~(uint64_t)0;
	for (slot_number = 0;
	     slot_number < slot_count;
	     slot_number++) {
		slot = ir_slot_at(func, slot_number);
		if (slot->size == 0 || slot->align <= SLOT_ALIGN_DEFAULT)
			continue;

		if (is_blk_param[slot_number] != 0)
			continue;

		power_of_two = zc_is_power_of_two(slot->align);
		if (power_of_two == 0) {
			if (module->diag != NULL)
				zc_error(module->diag, NULL, "slot alignment %u is not supported", slot->align);
			continue;
		}

		extra = (uint64_t)slot->align - (uint64_t)guaranteed;
		if (slot->size > limit - extra) {
			if (module->diag != NULL)
				zc_error(module->diag, NULL, "requested alignment %u for slot is not supported", slot->align);
			continue;
		}

		/*
		 * Marks address_taken so the IR verifier accepts the arithmetic
		 * rounding instructions consuming the raw IR_SLOTADDR register.
		 */
		orig_align[slot_number] = slot->align;
		slot->size += extra;
		slot->align = slot_align;
		slot->address_taken = 1;
		any_transformed = 1;
	}

	/* Skips rewriting blocks when no slot in this function needed alignment rounding. */
	if (any_transformed == 0) {
		free(is_blk_param);
		free(orig_align);
		return;
	}

	/* Computes the pointer type and bit mask for the target pointer width. */
	pointer = ir_pointer_type(module);
	mask = ~(uint64_t)0;
	if (pointer == IR_I32)
		mask = (uint64_t)0xffffffffU;

	/* Rewrites every IR_SLOTADDR of a transformed slot across all blocks. */
	for (block_number = 0;
	     block_number < ir_block_count(func);
	     block_number++) {
		block = ir_block_at(func, block_number);
		rewrite_block(func, block, orig_align, slot_count, pointer, mask);
	}

	free(is_blk_param);
	free(orig_align);
}

/* Rewrites IR_SLOTADDR instructions in block that refer to a transformed slot. */
static void
rewrite_block(
	struct ir_func *func,
	struct ir_block *block,
	const unsigned *orig_align,
	uint32_t slot_count,
	enum ir_type pointer,
	uint64_t mask)
{
	struct zc_vec out;
	const struct ir_inst *inst;
	struct ir_inst *copy;
	struct ir_inst *add_inst;
	struct ir_inst *and_inst;
	ir_vreg orig_vreg;
	ir_vreg raw_vreg;
	ir_vreg sum_vreg;
	uint32_t count;
	uint32_t index;
	unsigned align;
	int changed;

	zc_vec_init(&out, sizeof(struct ir_inst));
	changed = 0;
	count = ir_inst_count(block);

	/* Copies instructions, expanding transformed IR_SLOTADDR into slotaddr + add + and. */
	for (index = 0;
	     index < count;
	     index++) {
		inst = ir_inst_at(block, index);
		if (inst->op == IR_SLOTADDR &&
		    inst->slot < slot_count &&
		    orig_align[inst->slot] != 0 &&
		    inst->result != 0) {
			align = orig_align[inst->slot];
			orig_vreg = inst->result;
			raw_vreg = ir_vreg_new(func, pointer);
			sum_vreg = ir_vreg_new(func, pointer);

			/* Emits the raw slot address into a fresh register. */
			copy = zc_vec_push(&out);
			*copy = *inst;
			copy->result = raw_vreg;

			/* Adds (align - 1) before masking off the low bits. */
			add_inst = zc_vec_push(&out);
			memset(add_inst, 0, sizeof(*add_inst));
			add_inst->op = IR_ADD;
			add_inst->type = pointer;
			add_inst->result = sum_vreg;
			add_inst->a[0] = ir_opd_vreg(raw_vreg);
			add_inst->a[1] = ir_opd_imm((uint64_t)align - 1U);
			add_inst->loc = inst->loc;

			/* Clears the low bits into the original result register. */
			and_inst = zc_vec_push(&out);
			memset(and_inst, 0, sizeof(*and_inst));
			and_inst->op = IR_AND;
			and_inst->type = pointer;
			and_inst->result = orig_vreg;
			and_inst->a[0] = ir_opd_vreg(sum_vreg);
			and_inst->a[1] = ir_opd_imm((uint64_t)(-(int64_t)align) & mask);
			and_inst->loc = inst->loc;

			changed = 1;
			continue;
		}

		/* Keeps every other instruction unchanged. */
		copy = zc_vec_push(&out);
		*copy = *inst;
	}

	/* Keeps the original vector when nothing in this block changed. */
	if (changed == 0) {
		zc_vec_free(&out);
		return;
	}

	/* Installs the expanded instruction list on the block. */
	zc_vec_free(&block->insts);
	block->insts = out;
}
