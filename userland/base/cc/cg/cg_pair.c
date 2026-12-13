/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The shared table of register pairs for the 64-bit values of 32-bit
 * targets.
 *
 * A back end that has no 64-bit registers keeps each 64-bit IR value (and
 * a soft-float double) in two virtual registers, the low half and the high
 * half.  The map gives both halves of every such value in a function, in a
 * deterministic order, so that every target numbers its halves the same way.
 */

#include <stdint.h>

#include "lib/zc.h"
#include "ir/ir.h"
#include "cg/cg.h"

/*
 * Makes the pair map of ir: two new virtual registers of reg_class in func for each IR virtual register is_pair accepts.
 */
void
cg_pair_map_init(
	struct cg_pair_map *map,
	struct cg_func *func,
	const struct ir_func *ir,
	unsigned reg_class,
	int (*is_pair)(enum ir_type type))
{
	struct cg_pair *entry;
	const enum ir_type *type;
	ir_vreg vreg;

	/* The table has one entry for every IR register, so it is indexed by the register itself; index 0 is no register. */
	zc_vec_init(&map->pairs, sizeof(struct cg_pair));
	map->reg_class = reg_class;
	entry = zc_vec_push(&map->pairs);
	entry->low = CG_REG_NONE;
	entry->high = CG_REG_NONE;

	/* Gives each register of a pair type its two halves, the low one first, in the order of the registers. */
	for (vreg = 1;
	     vreg <= ir->vreg_count;
	     vreg++) {
		type = zc_vec_at(&ir->vreg_types, vreg);
		entry = zc_vec_push(&map->pairs);
		entry->low = CG_REG_NONE;
		entry->high = CG_REG_NONE;
		if (!is_pair(*type))
			continue;

		entry->low = cg_vreg_new(func, reg_class);
		entry->high = cg_vreg_new(func, reg_class);
	}
}

/*
 * Frees the map.
 */
void
cg_pair_map_free(
	struct cg_pair_map *map)
{
	zc_vec_free(&map->pairs);
}

/*
 * Returns the pair of an IR virtual register; one that is not a pair is an internal error.
 */
struct cg_pair
cg_pair_of(
	const struct cg_pair_map *map,
	ir_vreg vreg)
{
	const struct cg_pair *entry;

	/* A register outside the table, or one that holds no pair, is a bug of the caller. */
	if (vreg >= map->pairs.count)
		zc_internal_error(__FILE__, __LINE__, "pair of a register that does not exist");
	entry = zc_vec_at(&map->pairs, vreg);
	if (entry->low == CG_REG_NONE)
		zc_internal_error(__FILE__, __LINE__, "pair of a register that is not a pair");

	/* Succeeded: both halves. */
	return *entry;
}

/*
 * Tells whether an IR virtual register lives in a pair: 1 or 0.
 */
int
cg_pair_is(
	const struct cg_pair_map *map,
	ir_vreg vreg)
{
	const struct cg_pair *entry;

	/* A register outside the table is not a pair. */
	if (vreg >= map->pairs.count)
		return 0;
	entry = zc_vec_at(&map->pairs, vreg);
	if (entry->low == CG_REG_NONE)
		return 0;

	/* Succeeded: the register has two halves. */
	return 1;
}

/*
 * Returns the byte offsets of the halves of a 64-bit value in memory for the target's byte order.
 */
void
cg_pair_offsets(
	const struct zc_target *target,
	int64_t *low,
	int64_t *high)
{
	/* The half at the lower address is the low one on a little-endian target and the high one on a big-endian target. */
	if (target->big_endian) {
		*low = 4;
		*high = 0;
		return;
	}
	*low = 0;
	*high = 4;
}
