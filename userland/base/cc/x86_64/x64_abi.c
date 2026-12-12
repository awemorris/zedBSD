/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The System V AMD64 calling convention and the frame of an x86_64
 * function.
 *
 * Aggregates are classified eightbyte by eightbyte from their leaves and
 * merged by the psABI rules; arguments then take registers in order, an
 * aggregate all in registers or all on the stack.  The frame is addressed
 * from rbp: callee-saved saves below it, then the slots, then the outgoing
 * argument area at rsp.
 *
 * Procedure referenced: [X64] 1.0, 3.2.3 "Parameter Passing" (classification).
 */

#include <string.h>
#include <stdint.h>

#include "lib/zc.h"
#include "lib/zc_target.h"
#include "ir/ir.h"
#include "cg/cg.h"
#include "as/as.h"
#include "x86_64/x64.h"

ZC_STUB_STATIC static enum x64_class x64_merge_class(enum x64_class left, enum x64_class right);
ZC_STUB_STATIC static void x64_post_merge(struct x64_classification *out, uint64_t size);
ZC_STUB_STATIC static unsigned x64_natural_align(enum ir_type type);
ZC_STUB_STATIC static void x64_place_on_stack(struct x64_call_layout *layout, struct x64_arg_loc *loc, uint64_t size, unsigned align, uint64_t *stack_cursor);
ZC_STUB_STATIC static void x64_classify_complex(const struct ir_agg *agg, struct x64_classification *out);
ZC_STUB_STATIC static unsigned x64_callee_saved_list(const struct cg_func *func, cg_reg *list);
ZC_STUB_STATIC static uint64_t x64_layout_slots(struct cg_func *func, uint64_t save_bytes);
ZC_STUB_STATIC static uint64_t x64_outgoing_area(const struct cg_func *func);
ZC_STUB_STATIC static void x64_insert_prologue(struct cg_func *func, const cg_reg *saved, unsigned saved_count, uint64_t frame_size);
ZC_STUB_STATIC static void x64_insert_epilogues(struct cg_func *func, const cg_reg *saved, unsigned saved_count);
ZC_STUB_STATIC static void x64_resolve_slots(struct cg_func *func, uint64_t outgoing);

/*
 * Classifies a scalar of type: INTEGER for I8 to I64, SSE for F32 and F64, X87 and X87UP for F80, no eightbyte for VOID.
 */
void
x64_classify_scalar(
	enum ir_type type,
	struct x64_classification *out)
{
	ZC_UNUSED_PARAMETER(type);
	ZC_UNUSED_PARAMETER(out);

	ZC_STUB();
}

/*
 * Classifies an aggregate by its leaves with the eightbyte merge rules of the AMD64 psABI (parameter passing, classification).
 */
void
x64_classify_agg(
	const struct ir_agg *agg,
	struct x64_classification *out)
{
	ZC_UNUSED_PARAMETER(agg);
	ZC_UNUSED_PARAMETER(out);

	ZC_STUB();
}

/*
 * Places the arguments and the return value of a call or of a function's parameters in registers and on the stack.
 */
void
x64_layout_call(
	unsigned count,
	const enum ir_type *types,
	const struct ir_agg *const *aggs,
	enum ir_type ret_type,
	const struct ir_agg *ret_agg,
	struct zc_arena *arena,
	struct x64_call_layout *layout)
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
 * Lays out the frame of an allocated function: slot offsets from rbp, callee-saved saves, the outgoing argument area, prologue and epilogues.
 */
void
x64_finish_frame(
	struct cg_func *func)
{
	ZC_UNUSED_PARAMETER(func);

	ZC_STUB();
}

/*
 * Appends the load or store of a physical register from or to a spill slot.
 */
void
x64_spill_code(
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

/* Merges two eightbyte classes by the psABI rules. */
ZC_STUB_STATIC static enum x64_class
x64_merge_class(
	enum x64_class left,
	enum x64_class right)
{
	ZC_UNUSED_PARAMETER(left);
	ZC_UNUSED_PARAMETER(right);

	ZC_STUB();
	return X64_CLASS_NO_CLASS;
}

/* Applies the psABI clean-up after merging (MEMORY, SSEUP and X87UP fixes) */
ZC_STUB_STATIC static void
x64_post_merge(
	struct x64_classification *out,
	uint64_t size)
{
	ZC_UNUSED_PARAMETER(out);
	ZC_UNUSED_PARAMETER(size);

	ZC_STUB();
}

/* Returns the natural alignment of a scalar type. */
ZC_STUB_STATIC static unsigned
x64_natural_align(
	enum ir_type type)
{
	ZC_UNUSED_PARAMETER(type);

	ZC_STUB();
	return 0;
}

/* Places an argument on the stack at the next aligned offset. */
ZC_STUB_STATIC static void
x64_place_on_stack(
	struct x64_call_layout *layout,
	struct x64_arg_loc *loc,
	uint64_t size,
	unsigned align,
	uint64_t *stack_cursor)
{
	ZC_UNUSED_PARAMETER(layout);
	ZC_UNUSED_PARAMETER(loc);
	ZC_UNUSED_PARAMETER(size);
	ZC_UNUSED_PARAMETER(align);
	ZC_UNUSED_PARAMETER(stack_cursor);

	ZC_STUB();
}

/* Classifies a C99 _Complex aggregate (COMPLEX_X87 for long double) */
ZC_STUB_STATIC static void
x64_classify_complex(
	const struct ir_agg *agg,
	struct x64_classification *out)
{
	ZC_UNUSED_PARAMETER(agg);
	ZC_UNUSED_PARAMETER(out);

	ZC_STUB();
}

/* Lists the callee-saved registers the function uses, in register order. */
ZC_STUB_STATIC static unsigned
x64_callee_saved_list(
	const struct cg_func *func,
	cg_reg *list)
{
	ZC_UNUSED_PARAMETER(func);
	ZC_UNUSED_PARAMETER(list);

	ZC_STUB();
	return 0;
}

/* Assigns slot offsets below the callee-saved saves; returns the frame size. */
ZC_STUB_STATIC static uint64_t
x64_layout_slots(
	struct cg_func *func,
	uint64_t save_bytes)
{
	ZC_UNUSED_PARAMETER(func);
	ZC_UNUSED_PARAMETER(save_bytes);

	ZC_STUB();
	return 0;
}

/* Returns the size of the outgoing argument area of the function's calls. */
ZC_STUB_STATIC static uint64_t
x64_outgoing_area(
	const struct cg_func *func)
{
	ZC_UNUSED_PARAMETER(func);

	ZC_STUB();
	return 0;
}

/* Inserts the prologue: push rbp, set rbp, save registers, reserve the frame. */
ZC_STUB_STATIC static void
x64_insert_prologue(
	struct cg_func *func,
	const cg_reg *saved,
	unsigned saved_count,
	uint64_t frame_size)
{
	ZC_UNUSED_PARAMETER(func);
	ZC_UNUSED_PARAMETER(saved);
	ZC_UNUSED_PARAMETER(saved_count);
	ZC_UNUSED_PARAMETER(frame_size);

	ZC_STUB();
}

/* Inserts an epilogue before every return. */
ZC_STUB_STATIC static void
x64_insert_epilogues(
	struct cg_func *func,
	const cg_reg *saved,
	unsigned saved_count)
{
	ZC_UNUSED_PARAMETER(func);
	ZC_UNUSED_PARAMETER(saved);
	ZC_UNUSED_PARAMETER(saved_count);

	ZC_STUB();
}

/* Rewrites slot operands to rbp-relative addresses and fixes alloca addresses. */
ZC_STUB_STATIC static void
x64_resolve_slots(
	struct cg_func *func,
	uint64_t outgoing)
{
	ZC_UNUSED_PARAMETER(func);
	ZC_UNUSED_PARAMETER(outgoing);

	ZC_STUB();
}
