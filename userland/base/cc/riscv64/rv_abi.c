/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The lp64d calling convention and the frame of a riscv64 function.
 *
 * Scalars go in integer or floating registers in order; a small struct of
 * one or two floating leaves (or one floating and one integer leaf) may
 * travel in floating registers when enough are left; larger arguments
 * travel by reference.  Variadic arguments use integer registers only, and
 * a 2*XLEN-aligned one starts at an even register.  The frame is addressed
 * from s0.
 *
 * Procedure referenced: [RVPSABI] v1.0, "Integer Calling Convention" and "Hardware
 * Floating-point Calling Convention".
 */

#include <string.h>
#include <stdint.h>

#include "lib/zc.h"
#include "lib/zc_elf.h"
#include "lib/zc_target.h"
#include "ir/ir.h"
#include "cg/cg.h"
#include "as/as.h"
#include "ld/ld.h"
#include "riscv64/rv.h"

ZC_STUB_STATIC static int rv_leaves_overlap(const struct ir_agg *agg);
ZC_STUB_STATIC static unsigned rv_natural_align(enum ir_type type);
ZC_STUB_STATIC static void rv_place_integer(struct rv_call_layout *layout, struct rv_arg_loc *loc, uint64_t size, unsigned align, int variadic, unsigned *next_gp, uint64_t *stack_cursor, int *stack_only);
ZC_STUB_STATIC static void rv_place_float_struct(struct rv_call_layout *layout, struct rv_arg_loc *loc, const struct rv_part *flat, unsigned flat_count, unsigned *next_gp, unsigned *next_fp);
ZC_STUB_STATIC static void rv_place_stack(struct rv_arg_loc *loc, uint64_t size, unsigned align, uint64_t *stack_cursor);
ZC_STUB_STATIC static unsigned rv_callee_saved_list(const struct cg_func *func, cg_reg *list);
ZC_STUB_STATIC static uint64_t rv_outgoing_area(const struct cg_func *func);
ZC_STUB_STATIC static void rv_insert_prologue(struct cg_func *func, const cg_reg *saved, unsigned saved_count, uint64_t frame_size, uint64_t vararg_size);
ZC_STUB_STATIC static void rv_insert_epilogues(struct cg_func *func, const cg_reg *saved, unsigned saved_count, uint64_t vararg_size);
ZC_STUB_STATIC static void rv_fix_large_offsets(struct cg_func *func);
ZC_STUB_STATIC static void rv_resolve_alloca(struct cg_func *func, uint64_t outgoing);

/*
 * Places the arguments and the return value of a call or of a function's parameters by the lp64d convention: integer and floating registers, flattened small structs, arguments larger than 2*XLEN by reference.
 */
void
rv_layout_call(
	unsigned count,
	const enum ir_type *types,
	const struct ir_agg *const *aggs,
	const unsigned *fixed_count,
	enum ir_type ret_type,
	const struct ir_agg *ret_agg,
	struct zc_arena *arena,
	struct rv_call_layout *layout)
{
	ZC_UNUSED_PARAMETER(count);
	ZC_UNUSED_PARAMETER(types);
	ZC_UNUSED_PARAMETER(aggs);
	ZC_UNUSED_PARAMETER(fixed_count);
	ZC_UNUSED_PARAMETER(ret_type);
	ZC_UNUSED_PARAMETER(ret_agg);
	ZC_UNUSED_PARAMETER(arena);
	ZC_UNUSED_PARAMETER(layout);

	ZC_STUB();
}

/*
 * Tells whether an aggregate flattens into at most two parts that may travel in floating registers (the psABI hardware floating-point rules): 1 with the parts, or 0.
 */
int
rv_flatten_agg(
	const struct ir_agg *agg,
	struct rv_part parts[2],
	unsigned *count)
{
	ZC_UNUSED_PARAMETER(agg);
	ZC_UNUSED_PARAMETER(parts);
	ZC_UNUSED_PARAMETER(count);

	ZC_STUB();
	return 0;
}

/*
 * Lays out the frame of an allocated function: ra and s0, callee-saved saves, the variadic save area, slots, prologue and epilogues, and large offsets through t4.
 */
void
rv_finish_frame(
	struct cg_func *func)
{
	ZC_UNUSED_PARAMETER(func);

	ZC_STUB();
}

/*
 * Appends the load or store of a physical register from or to a spill slot.
 */
void
rv_spill_code(
	struct cg_func *func,
	struct zc_vec *insts,
	cg_reg reg,
	unsigned reg_class,
	int32_t slot,
	int is_load)
{
	ZC_UNUSED_PARAMETER(func);
	ZC_UNUSED_PARAMETER(insts);
	ZC_UNUSED_PARAMETER(reg);
	ZC_UNUSED_PARAMETER(reg_class);
	ZC_UNUSED_PARAMETER(slot);
	ZC_UNUSED_PARAMETER(is_load);

	ZC_STUB();
}

/* Tells whether an aggregate's leaves overlap (a union): such aggregates are not flattened. */
ZC_STUB_STATIC static int
rv_leaves_overlap(
	const struct ir_agg *agg)
{
	ZC_UNUSED_PARAMETER(agg);

	ZC_STUB();
	return 0;
}

/* Returns the natural alignment of a scalar type. */
ZC_STUB_STATIC static unsigned
rv_natural_align(
	enum ir_type type)
{
	ZC_UNUSED_PARAMETER(type);

	ZC_STUB();
	return 0;
}

/* Places an argument in integer registers or on the stack, aligning variadic 2*XLEN values to an even register. */
ZC_STUB_STATIC static void
rv_place_integer(
	struct rv_call_layout *layout,
	struct rv_arg_loc *loc,
	uint64_t size,
	unsigned align,
	int variadic,
	unsigned *next_gp,
	uint64_t *stack_cursor,
	int *stack_only)
{
	ZC_UNUSED_PARAMETER(layout);
	ZC_UNUSED_PARAMETER(loc);
	ZC_UNUSED_PARAMETER(size);
	ZC_UNUSED_PARAMETER(align);
	ZC_UNUSED_PARAMETER(variadic);
	ZC_UNUSED_PARAMETER(next_gp);
	ZC_UNUSED_PARAMETER(stack_cursor);
	ZC_UNUSED_PARAMETER(stack_only);

	ZC_STUB();
}

/* Places a flattened struct in floating registers, or one floating and one integer register. */
ZC_STUB_STATIC static void
rv_place_float_struct(
	struct rv_call_layout *layout,
	struct rv_arg_loc *loc,
	const struct rv_part *flat,
	unsigned flat_count,
	unsigned *next_gp,
	unsigned *next_fp)
{
	ZC_UNUSED_PARAMETER(layout);
	ZC_UNUSED_PARAMETER(loc);
	ZC_UNUSED_PARAMETER(flat);
	ZC_UNUSED_PARAMETER(flat_count);
	ZC_UNUSED_PARAMETER(next_gp);
	ZC_UNUSED_PARAMETER(next_fp);

	ZC_STUB();
}

/* Places an argument on the stack at the next aligned offset. */
ZC_STUB_STATIC static void
rv_place_stack(
	struct rv_arg_loc *loc,
	uint64_t size,
	unsigned align,
	uint64_t *stack_cursor)
{
	ZC_UNUSED_PARAMETER(loc);
	ZC_UNUSED_PARAMETER(size);
	ZC_UNUSED_PARAMETER(align);
	ZC_UNUSED_PARAMETER(stack_cursor);

	ZC_STUB();
}

/* Lists the callee-saved registers the function uses, in register order. */
ZC_STUB_STATIC static unsigned
rv_callee_saved_list(
	const struct cg_func *func,
	cg_reg *list)
{
	ZC_UNUSED_PARAMETER(func);
	ZC_UNUSED_PARAMETER(list);

	ZC_STUB();
	return 0;
}

/* Returns the size of the outgoing argument area of the function's calls. */
ZC_STUB_STATIC static uint64_t
rv_outgoing_area(
	const struct cg_func *func)
{
	ZC_UNUSED_PARAMETER(func);

	ZC_STUB();
	return 0;
}

/* Inserts the prologue: reserve the frame, save ra, s0 and the callee-saved registers, set s0, save the variadic registers. */
ZC_STUB_STATIC static void
rv_insert_prologue(
	struct cg_func *func,
	const cg_reg *saved,
	unsigned saved_count,
	uint64_t frame_size,
	uint64_t vararg_size)
{
	ZC_UNUSED_PARAMETER(func);
	ZC_UNUSED_PARAMETER(saved);
	ZC_UNUSED_PARAMETER(saved_count);
	ZC_UNUSED_PARAMETER(frame_size);
	ZC_UNUSED_PARAMETER(vararg_size);

	ZC_STUB();
}

/* Inserts an epilogue before every return. */
ZC_STUB_STATIC static void
rv_insert_epilogues(
	struct cg_func *func,
	const cg_reg *saved,
	unsigned saved_count,
	uint64_t vararg_size)
{
	ZC_UNUSED_PARAMETER(func);
	ZC_UNUSED_PARAMETER(saved);
	ZC_UNUSED_PARAMETER(saved_count);
	ZC_UNUSED_PARAMETER(vararg_size);

	ZC_STUB();
}

/* Rewrites slot accesses whose offsets an instruction cannot hold through x15. */
ZC_STUB_STATIC static void
rv_fix_large_offsets(
	struct cg_func *func)
{
	ZC_UNUSED_PARAMETER(func);

	ZC_STUB();
}

/* Rewrites alloca addresses above the outgoing argument area. */
ZC_STUB_STATIC static void
rv_resolve_alloca(
	struct cg_func *func,
	uint64_t outgoing)
{
	ZC_UNUSED_PARAMETER(func);
	ZC_UNUSED_PARAMETER(outgoing);

	ZC_STUB();
}
