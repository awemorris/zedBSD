/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The AAPCS64 calling convention and the frame of an arm64 function.
 *
 * Arguments are placed by the standard's stages over the general register
 * count (NGRN), the SIMD and floating register count (NSRN) and the stacked
 * argument address (NSAA); a homogeneous floating-point aggregate goes in V
 * registers or wholly on the stack.  The frame record (x29, x30) sits at
 * the bottom of the frame above the outgoing argument area.
 *
 * Procedure referenced: [AAPCS64] 2026Q3, "Parameter Passing Rules".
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
#include "arm64/a64.h"

ZC_STUB_STATIC static unsigned a64_natural_align(enum ir_type type);
ZC_STUB_STATIC static unsigned a64_type_size(enum ir_type type);
ZC_STUB_STATIC static void a64_place_on_stack(struct a64_arg_loc *loc, uint64_t size, unsigned align, uint64_t *nsaa);
ZC_STUB_STATIC static void a64_assign_gpr(struct a64_arg_loc *loc, const struct a64_classification *cls, unsigned *ngrn, uint64_t *nsaa);
ZC_STUB_STATIC static void a64_assign_fpr(struct a64_arg_loc *loc, const struct a64_classification *cls, unsigned *nsrn, uint64_t *nsaa);
ZC_STUB_STATIC static void a64_layout_return(const struct a64_classification *cls, struct a64_arg_loc *ret);
ZC_STUB_STATIC static unsigned a64_callee_saved_list(const struct cg_func *func, cg_reg *list);
ZC_STUB_STATIC static uint64_t a64_layout_slots(struct cg_func *func, uint64_t start);
ZC_STUB_STATIC static uint64_t a64_outgoing_area(const struct cg_func *func);
ZC_STUB_STATIC static void a64_insert_prologue(struct cg_func *func, const cg_reg *saved, unsigned saved_count, uint64_t frame_size, uint64_t outgoing);
ZC_STUB_STATIC static void a64_insert_epilogues(struct cg_func *func, const cg_reg *saved, unsigned saved_count, uint64_t frame_size, uint64_t outgoing);
ZC_STUB_STATIC static void a64_fix_large_offsets(struct cg_func *func);
ZC_STUB_STATIC static int a64_offset_fits(const struct cg_inst *inst, int64_t disp);

/*
 * Classifies a scalar or an aggregate: general registers, one V register, an HFA in V registers, or indirect (a composite over 16 bytes).
 */
void
a64_classify(
	enum ir_type type,
	const struct ir_agg *agg,
	struct a64_classification *out)
{
	ZC_UNUSED_PARAMETER(type);
	ZC_UNUSED_PARAMETER(agg);
	ZC_UNUSED_PARAMETER(out);

	ZC_STUB();
}

/*
 * Tells whether an aggregate is a homogeneous floating-point aggregate of 1 to 4 members of one type (leaves at one offset and type counted once): 1 with the member type and count, or 0.
 */
int
a64_is_hfa(
	const struct ir_agg *agg,
	enum ir_type *member_type,
	unsigned *member_count)
{
	ZC_UNUSED_PARAMETER(agg);
	ZC_UNUSED_PARAMETER(member_type);
	ZC_UNUSED_PARAMETER(member_count);

	ZC_STUB();
	return 0;
}

/*
 * Places the arguments and the return value of a call or of a function's parameters by the AAPCS64 stages (NGRN, NSRN, NSAA); an indirect result takes x8.
 */
void
a64_layout_call(
	unsigned count,
	const enum ir_type *types,
	const struct ir_agg *const *aggs,
	enum ir_type ret_type,
	const struct ir_agg *ret_agg,
	struct zc_arena *arena,
	struct a64_call_layout *layout)
{
	ZC_UNUSED_PARAMETER(count);
	ZC_UNUSED_PARAMETER(types);
	ZC_UNUSED_PARAMETER(aggs);
	ZC_UNUSED_PARAMETER(ret_type);
	ZC_UNUSED_PARAMETER(ret_agg);
	ZC_UNUSED_PARAMETER(arena);
	ZC_UNUSED_PARAMETER(layout);

	ZC_STUB();
}

/*
 * Lays out the frame of an allocated function: the frame record at the bottom above the outgoing area, callee-saved saves, slots, prologue and epilogues, and large offsets through x15.
 */
void
a64_finish_frame(
	struct cg_func *func)
{
	ZC_UNUSED_PARAMETER(func);

	ZC_STUB();
}

/*
 * Appends the load or store of a physical register from or to a spill slot.
 */
void
a64_spill_code(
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

/* Returns the natural alignment of a scalar type. */
ZC_STUB_STATIC static unsigned
a64_natural_align(
	enum ir_type type)
{
	ZC_UNUSED_PARAMETER(type);

	ZC_STUB();
	return 0;
}

/* Returns the size of a scalar type. */
ZC_STUB_STATIC static unsigned
a64_type_size(
	enum ir_type type)
{
	ZC_UNUSED_PARAMETER(type);

	ZC_STUB();
	return 0;
}

/* Places an argument on the stack at the next aligned offset. */
ZC_STUB_STATIC static void
a64_place_on_stack(
	struct a64_arg_loc *loc,
	uint64_t size,
	unsigned align,
	uint64_t *nsaa)
{
	ZC_UNUSED_PARAMETER(loc);
	ZC_UNUSED_PARAMETER(size);
	ZC_UNUSED_PARAMETER(align);
	ZC_UNUSED_PARAMETER(nsaa);

	ZC_STUB();
}

/* Assigns general registers or stack space to an argument (the NGRN stage) */
ZC_STUB_STATIC static void
a64_assign_gpr(
	struct a64_arg_loc *loc,
	const struct a64_classification *cls,
	unsigned *ngrn,
	uint64_t *nsaa)
{
	ZC_UNUSED_PARAMETER(loc);
	ZC_UNUSED_PARAMETER(cls);
	ZC_UNUSED_PARAMETER(ngrn);
	ZC_UNUSED_PARAMETER(nsaa);

	ZC_STUB();
}

/* Assigns V registers or stack space to an argument (the NSRN stage) */
ZC_STUB_STATIC static void
a64_assign_fpr(
	struct a64_arg_loc *loc,
	const struct a64_classification *cls,
	unsigned *nsrn,
	uint64_t *nsaa)
{
	ZC_UNUSED_PARAMETER(loc);
	ZC_UNUSED_PARAMETER(cls);
	ZC_UNUSED_PARAMETER(nsrn);
	ZC_UNUSED_PARAMETER(nsaa);

	ZC_STUB();
}

/* Places the return value: x0 and x1, V registers, or the x8 result address. */
ZC_STUB_STATIC static void
a64_layout_return(
	const struct a64_classification *cls,
	struct a64_arg_loc *ret)
{
	ZC_UNUSED_PARAMETER(cls);
	ZC_UNUSED_PARAMETER(ret);

	ZC_STUB();
}

/* Lists the callee-saved registers the function uses, in register order. */
ZC_STUB_STATIC static unsigned
a64_callee_saved_list(
	const struct cg_func *func,
	cg_reg *list)
{
	ZC_UNUSED_PARAMETER(func);
	ZC_UNUSED_PARAMETER(list);

	ZC_STUB();
	return 0;
}

/* Assigns slot offsets above the callee-saved saves; returns the frame size. */
ZC_STUB_STATIC static uint64_t
a64_layout_slots(
	struct cg_func *func,
	uint64_t start)
{
	ZC_UNUSED_PARAMETER(func);
	ZC_UNUSED_PARAMETER(start);

	ZC_STUB();
	return 0;
}

/* Returns the size of the outgoing argument area of the function's calls. */
ZC_STUB_STATIC static uint64_t
a64_outgoing_area(
	const struct cg_func *func)
{
	ZC_UNUSED_PARAMETER(func);

	ZC_STUB();
	return 0;
}

/* Inserts the prologue: reserve the frame, store the frame record and the callee-saved registers. */
ZC_STUB_STATIC static void
a64_insert_prologue(
	struct cg_func *func,
	const cg_reg *saved,
	unsigned saved_count,
	uint64_t frame_size,
	uint64_t outgoing)
{
	ZC_UNUSED_PARAMETER(func);
	ZC_UNUSED_PARAMETER(saved);
	ZC_UNUSED_PARAMETER(saved_count);
	ZC_UNUSED_PARAMETER(frame_size);
	ZC_UNUSED_PARAMETER(outgoing);

	ZC_STUB();
}

/* Inserts an epilogue before every return. */
ZC_STUB_STATIC static void
a64_insert_epilogues(
	struct cg_func *func,
	const cg_reg *saved,
	unsigned saved_count,
	uint64_t frame_size,
	uint64_t outgoing)
{
	ZC_UNUSED_PARAMETER(func);
	ZC_UNUSED_PARAMETER(saved);
	ZC_UNUSED_PARAMETER(saved_count);
	ZC_UNUSED_PARAMETER(frame_size);
	ZC_UNUSED_PARAMETER(outgoing);

	ZC_STUB();
}

/* Rewrites slot accesses whose offsets an instruction cannot hold through x15. */
ZC_STUB_STATIC static void
a64_fix_large_offsets(
	struct cg_func *func)
{
	ZC_UNUSED_PARAMETER(func);

	ZC_STUB();
}

/* Tells whether an instruction's form can hold a displacement. */
ZC_STUB_STATIC static int
a64_offset_fits(
	const struct cg_inst *inst,
	int64_t disp)
{
	ZC_UNUSED_PARAMETER(inst);
	ZC_UNUSED_PARAMETER(disp);

	ZC_STUB();
	return 0;
}
