/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The beginning and the end of OpenMP regions.
 */

#include <stddef.h>
#include <stdint.h>

#include "lib/zc.h"
#include "lib/zc_target.h"
#include "ir/ir.h"
#include "omp/om.h"

/* Static functions. */
static void check_count_operand(const struct ir_func *func, const struct ir_operand *operand);

/*
 * Checks that an operand of the options (num_threads or if_value) is
 * none, an immediate, or an I32 register.
 */
static void
check_count_operand(
	const struct ir_func *func,
	const struct ir_operand *operand)
{
	/* Only these three kinds make sense for a count or a condition. */
	if (operand->kind != IR_OPD_NONE && operand->kind != IR_OPD_IMM && operand->kind != IR_OPD_VREG)
		zc_internal_error(__FILE__, __LINE__, "OpenMP region description is malformed");

	/* A register holds an int. */
	if (operand->kind == IR_OPD_VREG && ir_vreg_type(func, operand->u.vreg) != IR_I32)
		zc_internal_error(__FILE__, __LINE__, "OpenMP region description is malformed");
}

/*
 * Begins a region and returns its index.
 */
uint32_t
om_region_begin(
	struct ir_builder *b,
	enum ir_omp_kind kind,
	const struct om_region_options *o)
{
	struct ir_omp_region *region;
	struct ir_block *entry;
	size_t i;
	uint32_t parent;
	uint32_t block_begin;
	uint32_t slot_begin;
	ir_vreg vreg_begin;

	/* The builder needs a block to branch from. */
	om_builder_ready(b);

	/* Only parallel regions are made now, and the description must be well formed. */
	if (kind != IR_OMP_PARALLEL)
		zc_internal_error(__FILE__, __LINE__, "OpenMP task regions are not supported yet");

	if (o == NULL)
		zc_internal_error(__FILE__, __LINE__, "OpenMP region description is malformed");

	check_count_operand(b->func, &o->num_threads);
	check_count_operand(b->func, &o->if_value);

	/* The parent is the innermost region that is still open. */
	parent = IR_NONE;
	for (i = b->func->omp_regions.count;
	     i > 0;
	     i--) {
		region = zc_vec_at(&b->func->omp_regions, i - 1);
		if (region->block_end == IR_NONE) {
			parent = (uint32_t)(i - 1);
			break;
		}
	}

	/*
	 * The numbers the next block, slot and register get.  A register is
	 * numbered from 1, so the next one is vreg_count + 1.
	 */
	block_begin = ir_block_count(b->func);
	slot_begin = (uint32_t)b->func->slots.count;
	vreg_begin = b->func->vreg_count + 1;

	/*
	 * Procedure referenced: [OMP52] 10.1 (parallel: the structured block
	 * is the code of the new entry block and what follows up to the exit).
	 */
	entry = ir_block_new(b->func);
	ir_emit_br(b, entry);
	ir_builder_set_block(b, entry);

	/* The description, open until om_region_end fills the ends. */
	region = zc_vec_push(&b->func->omp_regions);
	region->kind = kind;
	region->parent = parent;
	region->block_begin = block_begin;
	region->block_end = IR_NONE;
	region->slot_begin = slot_begin;
	region->slot_end = IR_NONE;
	region->vreg_begin = vreg_begin;
	region->vreg_end = IR_NONE;
	region->num_threads = o->num_threads;
	region->if_value = o->if_value;
	region->flags = o->flags;
	region->priority = o->priority;
	region->final_value = o->final_value;
	zc_vec_init(&region->copies, sizeof(struct ir_omp_copy));

	/* Succeeded: the number of the new description. */
	return (uint32_t)(b->func->omp_regions.count - 1);
}

/*
 * Ends a region.
 */
void
om_region_end(
	struct ir_builder *b,
	uint32_t region)
{
	struct ir_omp_region *description;
	struct ir_block *exit_block;
	size_t i;

	/* The builder needs a block to branch from. */
	om_builder_ready(b);

	/* The region must exist, be open, and be the innermost open one. */
	if ((size_t)region >= b->func->omp_regions.count)
		zc_internal_error(__FILE__, __LINE__, "OpenMP regions closed out of order");

	description = zc_vec_at(&b->func->omp_regions, region);
	if (description->block_end != IR_NONE)
		zc_internal_error(__FILE__, __LINE__, "OpenMP regions closed out of order");

	for (i = (size_t)region + 1;
	     i < b->func->omp_regions.count;
	     i++) {
		description = zc_vec_at(&b->func->omp_regions, i);
		if (description->block_end == IR_NONE)
			zc_internal_error(__FILE__, __LINE__, "OpenMP regions closed out of order");
	}

	/* The exit block: the region's code branches to it and the code after the region goes on in it. */
	exit_block = ir_block_new(b->func);
	ir_emit_br(b, exit_block);
	ir_builder_set_block(b, exit_block);

	/* The ends of the ranges. */
	description = zc_vec_at(&b->func->omp_regions, region);
	description->block_end = exit_block->index;
	description->slot_end = (uint32_t)b->func->slots.count;
	description->vreg_end = b->func->vreg_count + 1;
}
