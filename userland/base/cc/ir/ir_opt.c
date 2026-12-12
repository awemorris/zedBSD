/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The -O1 passes: control-flow simplification, promotion of scalar slots to
 * registers without SSA, constant folding, copy propagation and dead code
 * removal.
 *
 * Liveness is the classic backward data-flow over blocks with bit sets
 * (Procedure referenced: [DRAGON] 10.6, live-variable analysis).  Folding
 * never removes an operation that would trap at run time, so the
 * interpreter sees the same traps at -O0 and -O1.
 */

#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#include "lib/zc.h"
#include "lib/zc_num.h"
#include "ir/ir.h"

/*
 * A set of registers or blocks as a bit array: the words and the number of
 * bits.  Freed by bitset_free.
 */
struct opt_bitset;

ZC_STUB_STATIC static void bitset_init(struct opt_bitset *set, size_t bits);
ZC_STUB_STATIC static void bitset_free(struct opt_bitset *set);
ZC_STUB_STATIC static int bitset_union_into(struct opt_bitset *target, const struct opt_bitset *source);
ZC_STUB_STATIC static void compute_liveness(const struct ir_func *func, struct opt_bitset *live_out);
ZC_STUB_STATIC static void collect_use_def(const struct ir_block *block, struct opt_bitset *use, struct opt_bitset *def);
ZC_STUB_STATIC static void inst_uses(const struct ir_inst *inst, ir_vreg *uses, unsigned *count);
ZC_STUB_STATIC static int inst_has_side_effect(const struct ir_inst *inst);
ZC_STUB_STATIC static unsigned remove_unreachable(struct ir_func *func);
ZC_STUB_STATIC static void renumber_blocks(struct ir_func *func, const uint32_t *new_index);
ZC_STUB_STATIC static unsigned thread_empty_blocks(struct ir_func *func);
ZC_STUB_STATIC static unsigned merge_straight_blocks(struct ir_func *func);
ZC_STUB_STATIC static int slot_promotable(const struct ir_func *func, uint32_t slot, enum ir_type *type);
ZC_STUB_STATIC static int fold_inst(const struct ir_module *module, struct ir_inst *inst, const uint64_t *known, const unsigned char *is_known);
ZC_STUB_STATIC static int simplify_identity(struct ir_inst *inst, const uint64_t *known, const unsigned char *is_known);
ZC_STUB_STATIC static void remove_unused_slots(struct ir_func *func);
ZC_STUB_STATIC static void delete_inst(struct ir_block *block, uint32_t index);

/*
 * Optimizes every function of the module at level.
 */
void
ir_opt_run(
	struct ir_module *module,
	int level)
{
	ZC_UNUSED_PARAMETER(module);
	ZC_UNUSED_PARAMETER(level);

	ZC_STUB();
}

/*
 * Removes unreachable blocks, folds constant branches, threads empty blocks and merges straight-line blocks; returns the change count.
 */
unsigned
ir_opt_simplify_cfg(
	struct ir_func *func)
{
	ZC_UNUSED_PARAMETER(func);

	ZC_STUB();
	return 0;
}

/*
 * Folds operations on known constants, keeping operations that would trap; returns the change count.
 */
unsigned
ir_opt_fold(
	const struct ir_module *module,
	struct ir_func *func)
{
	ZC_UNUSED_PARAMETER(module);
	ZC_UNUSED_PARAMETER(func);

	ZC_STUB();
	return 0;
}

/*
 * Promotes scalar slots whose address does not escape to registers; returns the change count.
 */
unsigned
ir_opt_promote(
	struct ir_func *func)
{
	ZC_UNUSED_PARAMETER(func);

	ZC_STUB();
	return 0;
}

/*
 * Propagates copies within each block; returns the change count.
 */
unsigned
ir_opt_copy_propagate(
	struct ir_func *func)
{
	ZC_UNUSED_PARAMETER(func);

	ZC_STUB();
	return 0;
}

/*
 * Removes computations whose results are never used and that have no side effect; returns the change count.
 */
unsigned
ir_opt_dead_code(
	struct ir_func *func)
{
	ZC_UNUSED_PARAMETER(func);

	ZC_STUB();
	return 0;
}

/* Initializes an empty bit set of bits bits. */
ZC_STUB_STATIC static void
bitset_init(
	struct opt_bitset *set,
	size_t bits)
{
	ZC_UNUSED_PARAMETER(set);
	ZC_UNUSED_PARAMETER(bits);

	ZC_STUB();
}

/* Frees a bit set's words. */
ZC_STUB_STATIC static void
bitset_free(
	struct opt_bitset *set)
{
	ZC_UNUSED_PARAMETER(set);

	ZC_STUB();
}

/* Returns changed. */
ZC_STUB_STATIC static int
bitset_union_into(
	struct opt_bitset *target,
	const struct opt_bitset *source)
{
	ZC_UNUSED_PARAMETER(target);
	ZC_UNUSED_PARAMETER(source);

	ZC_STUB();
	return 0;
}

/* Per block. */
ZC_STUB_STATIC static void
compute_liveness(
	const struct ir_func *func,
	struct opt_bitset *live_out)
{
	ZC_UNUSED_PARAMETER(func);
	ZC_UNUSED_PARAMETER(live_out);

	ZC_STUB();
}

/* Collects the registers a block reads before writing and the ones it writes. */
ZC_STUB_STATIC static void
collect_use_def(
	const struct ir_block *block,
	struct opt_bitset *use,
	struct opt_bitset *def)
{
	ZC_UNUSED_PARAMETER(block);
	ZC_UNUSED_PARAMETER(use);
	ZC_UNUSED_PARAMETER(def);

	ZC_STUB();
}

/* All VREG operands incl. call args, switch value. */
ZC_STUB_STATIC static void
inst_uses(
	const struct ir_inst *inst,
	ir_vreg *uses,
	unsigned *count)
{
	ZC_UNUSED_PARAMETER(inst);
	ZC_UNUSED_PARAMETER(uses);
	ZC_UNUSED_PARAMETER(count);

	ZC_STUB();
}

/* Tells whether an instruction must be kept even when its result is unused. */
ZC_STUB_STATIC static int
inst_has_side_effect(
	const struct ir_inst *inst)
{
	ZC_UNUSED_PARAMETER(inst);

	ZC_STUB();
	return 0;
}

/* Removes blocks no path from the entry reaches. */
ZC_STUB_STATIC static unsigned
remove_unreachable(
	struct ir_func *func)
{
	ZC_UNUSED_PARAMETER(func);

	ZC_STUB();
	return 0;
}

/* Renumbers blocks and every block operand after removals. */
ZC_STUB_STATIC static void
renumber_blocks(
	struct ir_func *func,
	const uint32_t *new_index)
{
	ZC_UNUSED_PARAMETER(func);
	ZC_UNUSED_PARAMETER(new_index);

	ZC_STUB();
}

/* Redirects branches through blocks that only branch. */
ZC_STUB_STATIC static unsigned
thread_empty_blocks(
	struct ir_func *func)
{
	ZC_UNUSED_PARAMETER(func);

	ZC_STUB();
	return 0;
}

/* Merges a block into its only predecessor when that one only branches to it. */
ZC_STUB_STATIC static unsigned
merge_straight_blocks(
	struct ir_func *func)
{
	ZC_UNUSED_PARAMETER(func);

	ZC_STUB();
	return 0;
}

/* Tells whether a slot is accessed only by whole loads and stores of one type. */
ZC_STUB_STATIC static int
slot_promotable(
	const struct ir_func *func,
	uint32_t slot,
	enum ir_type *type)
{
	ZC_UNUSED_PARAMETER(func);
	ZC_UNUSED_PARAMETER(slot);
	ZC_UNUSED_PARAMETER(type);

	ZC_STUB();
	return 0;
}

/* Folds one instruction whose operands are known constants. */
ZC_STUB_STATIC static int
fold_inst(
	const struct ir_module *module,
	struct ir_inst *inst,
	const uint64_t *known,
	const unsigned char *is_known)
{
	ZC_UNUSED_PARAMETER(module);
	ZC_UNUSED_PARAMETER(inst);
	ZC_UNUSED_PARAMETER(known);
	ZC_UNUSED_PARAMETER(is_known);

	ZC_STUB();
	return 0;
}

/* Replaces an operation with an identity operand by a copy. */
ZC_STUB_STATIC static int
simplify_identity(
	struct ir_inst *inst,
	const uint64_t *known,
	const unsigned char *is_known)
{
	ZC_UNUSED_PARAMETER(inst);
	ZC_UNUSED_PARAMETER(known);
	ZC_UNUSED_PARAMETER(is_known);

	ZC_STUB();
	return 0;
}

/* Drops slots no instruction refers to. */
ZC_STUB_STATIC static void
remove_unused_slots(
	struct ir_func *func)
{
	ZC_UNUSED_PARAMETER(func);

	ZC_STUB();
}

/* Removes one instruction from a block. */
ZC_STUB_STATIC static void
delete_inst(
	struct ir_block *block,
	uint32_t index)
{
	ZC_UNUSED_PARAMETER(block);
	ZC_UNUSED_PARAMETER(index);

	ZC_STUB();
}
