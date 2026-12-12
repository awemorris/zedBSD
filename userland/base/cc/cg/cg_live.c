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

ZC_STUB_STATIC static void block_use_def(const struct cg_block *block, const struct cg_target_ops *ops, struct cg_regset *use, struct cg_regset *def);
ZC_STUB_STATIC static void add_reg_if_register(struct cg_regset *set, cg_reg reg);

/*
 * Initializes an empty set of bit_count registers.
 */
void
cg_regset_init(
	struct cg_regset *set,
	size_t bit_count)
{
	ZC_UNUSED_PARAMETER(set);
	ZC_UNUSED_PARAMETER(bit_count);

	ZC_STUB();
}

/*
 * Frees a set's words.
 */
void
cg_regset_free(
	struct cg_regset *set)
{
	ZC_UNUSED_PARAMETER(set);

	ZC_STUB();
}

/*
 * Adds reg to a set.
 */
void
cg_regset_add(
	struct cg_regset *set,
	cg_reg reg)
{
	ZC_UNUSED_PARAMETER(set);
	ZC_UNUSED_PARAMETER(reg);

	ZC_STUB();
}

/*
 * Removes reg from a set.
 */
void
cg_regset_remove(
	struct cg_regset *set,
	cg_reg reg)
{
	ZC_UNUSED_PARAMETER(set);
	ZC_UNUSED_PARAMETER(reg);

	ZC_STUB();
}

/*
 * Tells whether reg is in a set: 1 or 0.
 */
int
cg_regset_has(
	const struct cg_regset *set,
	cg_reg reg)
{
	ZC_UNUSED_PARAMETER(set);
	ZC_UNUSED_PARAMETER(reg);

	ZC_STUB();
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
	ZC_UNUSED_PARAMETER(target);
	ZC_UNUSED_PARAMETER(source);

	ZC_STUB();
}

/*
 * Returns whether target changed.
 */
int
cg_regset_union(
	struct cg_regset *target,
	const struct cg_regset *source)
{
	ZC_UNUSED_PARAMETER(target);
	ZC_UNUSED_PARAMETER(source);

	ZC_STUB();
	return 0;
}

/*
 * Tells whether two sets hold the same registers: 1 or 0.
 */
int
cg_regset_equal(
	const struct cg_regset *left,
	const struct cg_regset *right)
{
	ZC_UNUSED_PARAMETER(left);
	ZC_UNUSED_PARAMETER(right);

	ZC_STUB();
	return 0;
}

/*
 * Incl.
 */
void
cg_inst_regs(
	const struct cg_inst *inst,
	const struct cg_target_ops *ops,
	struct cg_regset *uses,
	struct cg_regset *defs)
{
	ZC_UNUSED_PARAMETER(inst);
	ZC_UNUSED_PARAMETER(ops);
	ZC_UNUSED_PARAMETER(uses);
	ZC_UNUSED_PARAMETER(defs);

	ZC_STUB();
}

/*
 * Computes the live registers at every block boundary by backward data flow to a fixed point.
 */
void
cg_liveness_compute(
	const struct cg_func *func,
	const struct cg_target_ops *ops,
	struct cg_liveness *liveness)
{
	ZC_UNUSED_PARAMETER(func);
	ZC_UNUSED_PARAMETER(ops);
	ZC_UNUSED_PARAMETER(liveness);

	ZC_STUB();
}

/*
 * Frees the sets of a liveness result.
 */
void
cg_liveness_free(
	struct cg_liveness *liveness)
{
	ZC_UNUSED_PARAMETER(liveness);

	ZC_STUB();
}

/* Collects the registers a block reads before writing and the ones it writes. */
ZC_STUB_STATIC static void
block_use_def(
	const struct cg_block *block,
	const struct cg_target_ops *ops,
	struct cg_regset *use,
	struct cg_regset *def)
{
	ZC_UNUSED_PARAMETER(block);
	ZC_UNUSED_PARAMETER(ops);
	ZC_UNUSED_PARAMETER(use);
	ZC_UNUSED_PARAMETER(def);

	ZC_STUB();
}

/* Adds reg to a set unless it is CG_REG_NONE. */
ZC_STUB_STATIC static void
add_reg_if_register(
	struct cg_regset *set,
	cg_reg reg)
{
	ZC_UNUSED_PARAMETER(set);
	ZC_UNUSED_PARAMETER(reg);

	ZC_STUB();
}
