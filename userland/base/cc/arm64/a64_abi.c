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
 * Procedure referenced: [AAPCS64] 2026Q3, "Parameter passing" (Stages A, B
 * and C), "Composite Types" with "Homogeneous Aggregates", and "Result
 * return".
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

/* How many general registers (x0 to x7) can carry arguments. */
#define A64_ARG_GPR_COUNT	8U

/* How many SIMD and floating-point registers (v0 to v7) can carry arguments. */
#define A64_ARG_FPR_COUNT	8U

/* The most members a homogeneous floating-point aggregate has. */
#define A64_HFA_MEMBER_LIMIT	4U

/* The largest composite, in bytes, that travels by value; a larger one is copied and passed by pointer. */
#define A64_COMPOSITE_BYTE_LIMIT	16U

/* The size of a general register and of one stacked argument slot, in bytes. */
#define A64_SLOT_BYTES	8U

/* The largest alignment of a stacked argument or of an even register pair; a larger natural alignment counts as this. */
#define A64_ALIGN_LIMIT	16U

/* The general registers that carry arguments and the first results, in the order the standard hands them out. */
static const cg_reg a64_gpr_registers[A64_ARG_GPR_COUNT] = {
	A64_X0, A64_X1, A64_X2, A64_X3, A64_X4, A64_X5, A64_X6, A64_X7
};

/* The SIMD and floating-point registers that carry arguments and results, in order. */
static const cg_reg a64_fpr_registers[A64_ARG_FPR_COUNT] = {
	A64_V0, A64_V1, A64_V2, A64_V3, A64_V4, A64_V5, A64_V6, A64_V7
};

static unsigned a64_natural_align(enum ir_type type);
static unsigned a64_type_size(enum ir_type type);
static uint64_t a64_round_up(uint64_t value, uint64_t multiple);
static void a64_classify_aggregate(const struct ir_agg *agg, struct a64_classification *out);
static void a64_place_on_stack(struct a64_arg_loc *loc, uint64_t size, unsigned align, uint64_t *nsaa);
static void a64_fill_gpr_parts(struct a64_arg_loc *loc, unsigned first, unsigned count, uint64_t size);
static void a64_fill_fpr_parts(struct a64_arg_loc *loc, unsigned first, unsigned count, unsigned member_size);
static void a64_assign_gpr(struct a64_arg_loc *loc, const struct a64_classification *cls, unsigned *ngrn, uint64_t *nsaa);
static void a64_assign_fpr(struct a64_arg_loc *loc, const struct a64_classification *cls, unsigned *nsrn, uint64_t *nsaa);
static void a64_layout_return(const struct a64_classification *cls, struct a64_arg_loc *ret);
ZC_STUB_STATIC static unsigned a64_callee_saved_list(const struct cg_func *func, cg_reg *list);
ZC_STUB_STATIC static uint64_t a64_layout_slots(struct cg_func *func, uint64_t start);
ZC_STUB_STATIC static uint64_t a64_outgoing_area(const struct cg_func *func);
ZC_STUB_STATIC static void a64_insert_prologue(struct cg_func *func, const cg_reg *saved, unsigned saved_count, uint64_t frame_size, uint64_t outgoing);
ZC_STUB_STATIC static void a64_insert_epilogues(struct cg_func *func, const cg_reg *saved, unsigned saved_count, uint64_t frame_size, uint64_t outgoing);
ZC_STUB_STATIC static void a64_fix_large_offsets(struct cg_func *func);
ZC_STUB_STATIC static int a64_offset_fits(const struct cg_inst *inst, int64_t disp);

/*
 * Classifies a scalar or an aggregate: general registers, one V register, an HFA in V registers, or indirect (a composite over 16 bytes).
 *
 * A void type and an empty aggregate classify as NONE.
 */
void
a64_classify(
	enum ir_type type,
	const struct ir_agg *agg,
	struct a64_classification *out)
{
	/* Starts from the classification of nothing. */
	memset(out, 0, sizeof(*out));
	out->kind = A64_ARG_NONE;

	/* Fills in the class the standard gives the type. */
	switch (type) {
	case IR_VOID:
		/* A void value has no register and no size. */
		break;
	case IR_I8:
	case IR_I16:
	case IR_I32:
	case IR_I64:
		/* An integer travels in the low bits of one general register. */
		out->kind = A64_ARG_GPR;
		out->reg_count = 1;
		out->size = a64_type_size(type);
		out->align = a64_natural_align(type);
		break;
	case IR_F32:
	case IR_F64:
	case IR_F128:
		/* A floating-point value travels in the low bits of one V register. */
		out->kind = A64_ARG_FPR;
		out->reg_count = 1;
		out->member_type = type;
		out->member_size = a64_type_size(type);
		out->size = out->member_size;
		out->align = a64_natural_align(type);
		break;
	case IR_BLK:
		/* An aggregate is classified from its layout. */
		if (agg == NULL)
			zc_internal_error(__FILE__, __LINE__, "aggregate without a layout");
		a64_classify_aggregate(agg, out);
		break;
	default:
		/* This target has no other type (no 80-bit extended format). */
		zc_internal_error(__FILE__, __LINE__, "type cannot be classified");
		break;
	}
}

/*
 * Tells whether an aggregate is a homogeneous floating-point aggregate of 1 to 4 members of one type (leaves at one offset and type counted once): 1 with the member type and count, or 0.
 *
 * The members are the distinct addresses the leaves have; members of a union at one address count once.  The aggregate must be exactly as large as its members side by side.
 */
int
a64_is_hfa(
	const struct ir_agg *agg,
	enum ir_type *member_type,
	unsigned *member_count)
{
	const struct ir_agg_leaf *leaf;
	enum ir_type base_type;
	unsigned base_size;
	unsigned count;
	unsigned leaf_number;
	uint64_t next_offset;
	uint64_t last_offset;
	int overlaps_previous;

	/* An aggregate with no leaves (a large one) is never an HFA. */
	if (agg == NULL || agg->leaf_count == 0 || agg->leaves == NULL)
		return 0;

	/* The first leaf names the base type, which must be a floating-point type. */
	base_type = agg->leaves[0].type;
	if (base_type != IR_F32 && base_type != IR_F64 && base_type != IR_F128)
		return 0;

	base_size = a64_type_size(base_type);

	/* Walks the leaves in offset order, counting each distinct address once. */
	count = 0;
	for (leaf_number = 0;
	     leaf_number < agg->leaf_count;
	     leaf_number++) {
		leaf = &agg->leaves[leaf_number];

		/* Refuses a leaf of another type: the aggregate is not homogeneous. */
		if (leaf->type != base_type)
			return 0;

		/* The next member would start right after the members counted so far. */
		next_offset = (uint64_t)count * base_size;
		last_offset = 0;
		if (count > 0)
			last_offset = next_offset - base_size;

		overlaps_previous = 0;
		if (count > 0 && leaf->offset == last_offset)
			overlaps_previous = 1;

		/* A leaf at the address of the previous member (a union overlapping it) is no new member; any other leaf must start the next member exactly. */
		if (overlaps_previous == 0) {
			if (leaf->offset != next_offset)
				return 0;

			count++;
		}

		/* More than four members is not an HFA. */
		if (count > A64_HFA_MEMBER_LIMIT)
			return 0;
	}

	/* The size must be the base type's size times the members, so no padding hides a member. */
	if (agg->size != (uint64_t)count * base_size)
		return 0;

	/* Succeeded: reports the base type and the member count. */
	*member_type = base_type;
	*member_count = count;
	return 1;
}

/*
 * Places the arguments and the return value of a call or of a function's parameters by the AAPCS64 stages (NGRN, NSRN, NSAA); an indirect result takes x8.
 *
 * The standard makes no difference between named and anonymous arguments, so a variadic call is laid out the same way.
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
	struct a64_classification cls;
	struct a64_arg_loc *loc;
	const struct ir_agg *agg;
	unsigned arg_number;
	unsigned ngrn;
	unsigned nsrn;
	uint64_t nsaa;

	/* Starts from an empty layout whose counters are the initial values of the standard. */
	memset(layout, 0, sizeof(*layout));
	layout->arg_count = count;
	ngrn = 0;
	nsrn = 0;
	nsaa = 0;

	/* Reserves a place for each argument in the arena of the caller. */
	if (count > 0)
		layout->args = zc_arena_alloc(arena, (size_t)count * sizeof(struct a64_arg_loc), 8);

	/* Decides where the return value comes back; it takes no argument register. */
	a64_classify(ret_type, ret_agg, &cls);
	a64_layout_return(&cls, &layout->ret);

	/* Places the arguments from left to right. */
	for (arg_number = 0;
	     arg_number < count;
	     arg_number++) {
		loc = &layout->args[arg_number];
		memset(loc, 0, sizeof(*loc));

		/* An argument cannot be void. */
		if (types[arg_number] == IR_VOID)
			zc_internal_error(__FILE__, __LINE__, "void argument");

		/* Classifies the argument, with the layout of an aggregate when it has one. */
		agg = NULL;
		if (aggs != NULL)
			agg = aggs[arg_number];
		a64_classify(types[arg_number], agg, &cls);

		/* Hands the argument to the general registers, the V registers or the stack by its class. */
		switch (cls.kind) {
		case A64_ARG_GPR:
		case A64_ARG_INDIRECT:
			a64_assign_gpr(loc, &cls, &ngrn, &nsaa);
			break;
		case A64_ARG_FPR:
		case A64_ARG_HFA:
			a64_assign_fpr(loc, &cls, &nsrn, &nsaa);
			break;
		default:
			/* An empty aggregate occupies nothing. */
			loc->cls = cls;
			break;
		}
	}

	/* Reports the counters at the end and the size of the outgoing argument area. */
	layout->gpr_used = ngrn;
	layout->fpr_used = nsrn;
	layout->nsaa = nsaa;
	layout->stack_bytes = a64_round_up(nsaa, A64_ALIGN_LIMIT);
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
static unsigned
a64_natural_align(
	enum ir_type type)
{
	/* A scalar is aligned to its own size on this target. */
	switch (type) {
	case IR_I8:
		return 1;
	case IR_I16:
		return 2;
	case IR_I32:
	case IR_F32:
		return 4;
	case IR_I64:
	case IR_F64:
		return 8;
	case IR_F128:
		return 16;
	default:
		/* Void, the 80-bit format and an aggregate have no scalar alignment here. */
		zc_internal_error(__FILE__, __LINE__, "type has no natural alignment");
		break;
	}

	/* Unreachable: the internal error aborts. */
	return 0;
}

/* Returns the size of a scalar type. */
static unsigned
a64_type_size(
	enum ir_type type)
{
	/* A scalar of this target has the size of its format. */
	switch (type) {
	case IR_I8:
		return 1;
	case IR_I16:
		return 2;
	case IR_I32:
	case IR_F32:
		return 4;
	case IR_I64:
	case IR_F64:
		return 8;
	case IR_F128:
		return 16;
	default:
		/* Void, the 80-bit format and an aggregate have no scalar size here. */
		zc_internal_error(__FILE__, __LINE__, "type has no scalar size");
		break;
	}

	/* Unreachable: the internal error aborts. */
	return 0;
}

/* Rounds value up to a multiple of multiple (which is not zero). */
static uint64_t
a64_round_up(
	uint64_t value,
	uint64_t multiple)
{
	uint64_t rounded;

	/* Adds what is missing to reach the next multiple. */
	rounded = ((value + multiple - 1) / multiple) * multiple;

	/* Succeeded: reports the rounded value. */
	return rounded;
}

/*
 * Classifies an aggregate: an HFA in V registers, a composite of up to 16 bytes in general registers, or a larger composite passed by pointer.
 */
static void
a64_classify_aggregate(
	const struct ir_agg *agg,
	struct a64_classification *out)
{
	enum ir_type member_type;
	unsigned member_count;
	int hfa;

	/* Records the size and the alignment of the layout, which already holds any alignment attribute. */
	out->size = agg->size;
	out->align = agg->align;

	/* An empty aggregate occupies nothing. */
	if (agg->size == 0) {
		out->kind = A64_ARG_NONE;
		return;
	}

	/* Asks whether the aggregate is homogeneous, because an HFA goes to V registers whatever its size. */
	hfa = a64_is_hfa(agg, &member_type, &member_count);

	/* An HFA takes one V register per member; a larger composite is copied and passed by pointer; the rest is split into double-words. */
	if (hfa) {
		out->kind = A64_ARG_HFA;
		out->reg_count = member_count;
		out->member_type = member_type;
		out->member_size = a64_type_size(member_type);
	} else if (agg->size > A64_COMPOSITE_BYTE_LIMIT) {
		out->kind = A64_ARG_INDIRECT;
		out->reg_count = 1;
	} else {
		out->kind = A64_ARG_GPR;
		out->reg_count = (unsigned)((agg->size + A64_SLOT_BYTES - 1) / A64_SLOT_BYTES);
	}
}

/* Places an argument on the stack at the next aligned offset. */
static void
a64_place_on_stack(
	struct a64_arg_loc *loc,
	uint64_t size,
	unsigned align,
	uint64_t *nsaa)
{
	unsigned slot_align;

	/* A stacked argument is aligned to the larger of 8 bytes and its natural alignment, at most 16. */
	slot_align = align;
	if (slot_align < A64_SLOT_BYTES)
		slot_align = A64_SLOT_BYTES;
	if (slot_align > A64_ALIGN_LIMIT)
		slot_align = A64_ALIGN_LIMIT;

	/* Rounds the next stacked argument address up to that alignment. */
	*nsaa = a64_round_up(*nsaa, slot_align);

	/* The argument takes whole 8-byte slots (a narrow value is widened to one) at that address. */
	loc->part_count = 0;
	loc->on_stack = 1;
	loc->stack_offset = *nsaa;
	loc->stack_size = a64_round_up(size, A64_SLOT_BYTES);
	*nsaa += loc->stack_size;
}

/*
 * Fills in the pieces of a value held in count consecutive general registers from the argument register number first: 8 bytes each, the last one the rest of the value.
 */
static void
a64_fill_gpr_parts(
	struct a64_arg_loc *loc,
	unsigned first,
	unsigned count,
	uint64_t size)
{
	unsigned piece;
	uint64_t offset;
	uint64_t rest;

	/* Gives each double-word of the value its register. */
	for (piece = 0;
	     piece < count;
	     piece++) {
		offset = (uint64_t)piece * A64_SLOT_BYTES;
		rest = size - offset;
		if (rest > A64_SLOT_BYTES)
			rest = A64_SLOT_BYTES;

		loc->parts[piece].reg = a64_gpr_registers[first + piece];
		loc->parts[piece].value_offset = offset;
		loc->parts[piece].size = (unsigned)rest;
	}

	loc->part_count = count;
}

/*
 * Fills in the pieces of a floating-point value or an HFA held in count consecutive V registers from the argument register number first: one member each.
 */
static void
a64_fill_fpr_parts(
	struct a64_arg_loc *loc,
	unsigned first,
	unsigned count,
	unsigned member_size)
{
	unsigned piece;

	/* Gives each member its own register, in the low bits. */
	for (piece = 0;
	     piece < count;
	     piece++) {
		loc->parts[piece].reg = a64_fpr_registers[first + piece];
		loc->parts[piece].value_offset = (uint64_t)piece * member_size;
		loc->parts[piece].size = member_size;
	}

	loc->part_count = count;
}

/* Assigns general registers or stack space to an argument (the NGRN stage) */
static void
a64_assign_gpr(
	struct a64_arg_loc *loc,
	const struct a64_classification *cls,
	unsigned *ngrn,
	uint64_t *nsaa)
{
	uint64_t value_size;
	unsigned value_align;

	/* Records the classification the argument was assigned by. */
	loc->cls = *cls;

	/* An indirect argument is a pointer to a copy, so the register or the slot holds 8 bytes. */
	value_size = cls->size;
	value_align = cls->align;
	if (cls->kind == A64_ARG_INDIRECT) {
		value_size = A64_SLOT_BYTES;
		value_align = A64_SLOT_BYTES;
		loc->by_reference = 1;
	}

	/* A value aligned to 16 bytes starts at an even register number. */
	if (cls->kind == A64_ARG_GPR && value_align >= A64_ALIGN_LIMIT)
		*ngrn = (unsigned)a64_round_up(*ngrn, 2);

	/* Takes consecutive registers when the whole value fits in the ones left. */
	if (*ngrn + cls->reg_count <= A64_ARG_GPR_COUNT) {
		a64_fill_gpr_parts(loc, *ngrn, cls->reg_count, value_size);
		*ngrn += cls->reg_count;
		return;
	}

	/* A value that does not fit goes wholly on the stack, and no later argument takes a register. */
	*ngrn = A64_ARG_GPR_COUNT;
	a64_place_on_stack(loc, value_size, value_align, nsaa);
}

/* Assigns V registers or stack space to an argument (the NSRN stage) */
static void
a64_assign_fpr(
	struct a64_arg_loc *loc,
	const struct a64_classification *cls,
	unsigned *nsrn,
	uint64_t *nsaa)
{
	/* Records the classification the argument was assigned by. */
	loc->cls = *cls;

	/* Takes one V register per member when enough are left. */
	if (*nsrn + cls->reg_count <= A64_ARG_FPR_COUNT) {
		a64_fill_fpr_parts(loc, *nsrn, cls->reg_count, cls->member_size);
		*nsrn += cls->reg_count;
		return;
	}

	/* An HFA is never split: it goes wholly on the stack and no later floating-point argument takes a register. */
	*nsrn = A64_ARG_FPR_COUNT;
	a64_place_on_stack(loc, cls->size, cls->align, nsaa);
}

/* Places the return value: x0 and x1, V registers, or the x8 result address. */
static void
a64_layout_return(
	const struct a64_classification *cls,
	struct a64_arg_loc *ret)
{
	/* Starts from a place with no register. */
	memset(ret, 0, sizeof(*ret));
	ret->cls = *cls;

	/* A value returns in the registers it would be passed in as the first argument. */
	switch (cls->kind) {
	case A64_ARG_NONE:
		/* Nothing returns. */
		break;
	case A64_ARG_GPR:
		/* Up to 16 bytes return in x0 and x1. */
		a64_fill_gpr_parts(ret, 0, cls->reg_count, cls->size);
		break;
	case A64_ARG_FPR:
	case A64_ARG_HFA:
		/* A floating-point value or an HFA returns in v0 and the registers after it. */
		a64_fill_fpr_parts(ret, 0, cls->reg_count, cls->member_size);
		break;
	case A64_ARG_INDIRECT:
		/* A larger composite is written to memory the caller reserved; the caller passes its address in x8, not in an argument register. */
		ret->indirect_result = 1;
		break;
	default:
		zc_internal_error(__FILE__, __LINE__, "unknown argument class");
		break;
	}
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
