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
	ZC_UNUSED_PARAMETER(map);
	ZC_UNUSED_PARAMETER(func);
	ZC_UNUSED_PARAMETER(ir);
	ZC_UNUSED_PARAMETER(reg_class);
	ZC_UNUSED_PARAMETER(is_pair);

	ZC_STUB();
}

/*
 * Frees the map.
 */
void
cg_pair_map_free(
	struct cg_pair_map *map)
{
	ZC_UNUSED_PARAMETER(map);

	ZC_STUB();
}

/*
 * Returns the pair of an IR virtual register; one that is not a pair is an internal error.
 */
struct cg_pair
cg_pair_of(
	const struct cg_pair_map *map,
	ir_vreg vreg)
{
	struct cg_pair pair;

	ZC_UNUSED_PARAMETER(map);
	ZC_UNUSED_PARAMETER(vreg);

	ZC_STUB();
	pair.low = CG_REG_NONE;
	pair.high = CG_REG_NONE;
	return pair;
}

/*
 * Tells whether an IR virtual register lives in a pair: 1 or 0.
 */
int
cg_pair_is(
	const struct cg_pair_map *map,
	ir_vreg vreg)
{
	ZC_UNUSED_PARAMETER(map);
	ZC_UNUSED_PARAMETER(vreg);

	ZC_STUB();
	return 0;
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
	ZC_UNUSED_PARAMETER(target);
	ZC_UNUSED_PARAMETER(low);
	ZC_UNUSED_PARAMETER(high);

	ZC_STUB();
}
