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

/* The bytes of the frame record, x29 and x30, that sits above the outgoing argument area. */
#define A64_FRAME_RECORD_BYTES	16U

/* The most callee-saved registers a function saves: x19 to x28 and the low halves of v8 to v15. */
#define A64_SAVED_LIMIT	18U

/* The bit of a call's packed operand where the outgoing argument bytes start. */
#define A64_CALL_STACK_SHIFT	20U

/* The largest and the smallest displacement of a pair load or store, in bytes (a signed 7-bit field scaled by 8). */
#define A64_PAIR_OFFSET_MAX	504
#define A64_PAIR_OFFSET_MIN	(-512)

/* The least and the most a load or store holds as an unscaled displacement. */
#define A64_UNSCALED_MIN	(-256)
#define A64_UNSCALED_MAX	255

/* The most a load or store holds as a scaled displacement, in units of its access size. */
#define A64_SCALED_UNITS_MAX	4095U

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
static unsigned a64_callee_saved_list(const struct cg_func *func, cg_reg *list);
static uint64_t a64_layout_slots(struct cg_func *func, uint64_t start);
static uint64_t a64_outgoing_area(const struct cg_func *func);
static void a64_insert_prologue(struct cg_func *func, const cg_reg *saved, unsigned saved_count, uint64_t frame_size, uint64_t outgoing);
static void a64_insert_epilogues(struct cg_func *func, const cg_reg *saved, unsigned saved_count, uint64_t frame_size, uint64_t outgoing);
static void a64_put_saves(struct cg_block *block, uint32_t *position, const struct cg_func *func, const cg_reg *saved, unsigned saved_count, int is_load);
static int a64_can_pair_save(const cg_reg *saved, unsigned saved_count, unsigned index, int64_t disp);
static void a64_fix_large_offsets(struct cg_func *func);
static int a64_offset_fits(const struct cg_inst *inst, int64_t disp);
static struct cg_inst *a64_put(struct cg_block *block, uint32_t *position, uint32_t opcode, unsigned operand_count);
static void a64_put_constant(struct cg_block *block, uint32_t *position, cg_reg reg, uint64_t value);
static void a64_put_adjust(struct cg_block *block, uint32_t *position, cg_reg dst, cg_reg src, int64_t amount);
static void a64_put_save(struct cg_block *block, uint32_t *position, cg_reg reg, int64_t disp, int is_load);
static const struct cg_operand *a64_memory_operand(const struct cg_inst *inst);
static int a64_slot_displacement(const struct cg_func *func, const struct cg_inst *inst, int64_t *disp);
static void a64_fix_slot_memory(struct cg_func *func, struct cg_block *block, uint32_t *position);
static void a64_fix_slot_address(struct cg_func *func, struct cg_block *block, uint32_t *position, uint64_t outgoing);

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
 *
 * From the stack pointer upward: the outgoing argument area, the frame record (x29 points at it), the callee-saved registers, then the slots.  The caller's stack arguments start where this frame ends.
 *
 * Values referenced: [AAPCS64] 2026Q3, "The Stack" (sp is a multiple of 16 at every public interface) and "The Frame Pointer" (the frame record holds the caller's x29 and the return address).
 */
void
a64_finish_frame(
	struct cg_func *func)
{
	cg_reg saved[A64_SAVED_LIMIT];
	unsigned saved_count;
	uint64_t outgoing;
	uint64_t above;
	uint64_t frame_size;

	/* Finds the callee-saved registers the allocation used and the outgoing argument area the calls need. */
	saved_count = a64_callee_saved_list(func, saved);
	outgoing = a64_outgoing_area(func);

	/* Places the slots above the frame record and the saves; this is what lies between the outgoing area and the caller's arguments. */
	above = a64_layout_slots(func, A64_FRAME_RECORD_BYTES + (uint64_t)saved_count * A64_SLOT_BYTES);
	frame_size = outgoing + above;

	/* Moves the accesses whose displacement an instruction cannot hold through x15, then names every slot by x29 and a displacement. */
	a64_fix_large_offsets(func);
	cg_frame_resolve_slots(func, A64_X29, 0);

	/* Adds the epilogues first, so that the prologue's insertion at the top of block 0 cannot move the returns it looks for. */
	a64_insert_epilogues(func, saved, saved_count, frame_size, outgoing);
	a64_insert_prologue(func, saved, saved_count, frame_size, outgoing);

	/* The stack goes down by the whole frame, the frame record in it. */
	func->frame_size = frame_size;
}

/*
 * Appends the load or store of a physical register from or to a spill slot.
 *
 * A V register of a spill is a float or a double, so the access is eight bytes (a d register).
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
	struct cg_inst *inst;
	uint32_t load_opcode;
	uint32_t store_opcode;

	ZC_UNUSED_PARAMETER(func);

	/* The two classes differ only in the instruction that moves the register. */
	load_opcode = A64_LDR;
	store_opcode = A64_STR;
	if (reg_class == A64_CLASS_FPR) {
		load_opcode = A64_LDR_FP;
		store_opcode = A64_STR_FP;
	}

	/* A load reads the slot into the register; a store writes the register to the slot. */
	inst = zc_vec_push(insts);
	memset(inst, 0, sizeof(*inst));
	inst->operand_count = 2;
	if (is_load) {
		inst->opcode = load_opcode;
		inst->op[0] = cg_opd_reg(reg, 8);
		inst->op[1] = cg_opd_slot((uint32_t)slot, 0, 8);
	} else {
		inst->opcode = store_opcode;
		inst->op[0] = cg_opd_reg(reg, 8);
		inst->op[1] = cg_opd_slot((uint32_t)slot, 0, 8);
	}
}

/*
 * Appends an add instruction that computes memory's effective address into reg.
 *
 * Values referenced: [ARMARM] "ADD (shifted register)" and "ADD (extended register)".
 */
void
a64_address_code(
	struct cg_func *func,
	struct zc_vec *insts,
	cg_reg reg,
	const struct cg_operand *memory)
{
	struct cg_inst *inst;
	unsigned scale;
	unsigned shift;

	ZC_UNUSED_PARAMETER(func);

	/* Computes base + index{, lsl|sxtw|uxtw #n} into reg. */
	inst = zc_vec_push(insts);
	memset(inst, 0, sizeof(*inst));
	inst->opcode = A64_ADD;
	inst->op[0] = cg_opd_reg(reg, 8);
	inst->op[1] = cg_opd_reg(memory->u.mem.base, 8);

	shift = 0;
	scale = memory->u.mem.scale;
	while (scale > 1) {
		scale >>= 1;
		shift++;
	}

	if (memory->u.mem.extend == CG_MEM_EXT_SXTW ||
	    memory->u.mem.extend == CG_MEM_EXT_UXTW) {
		inst->operand_count = 4;
		inst->op[2] = cg_opd_reg(memory->u.mem.index, 4);
		inst->op[3] = cg_opd_imm((int64_t)shift, memory->u.mem.extend);
	} else if (shift != 0) {
		inst->operand_count = 4;
		inst->op[2] = cg_opd_reg(memory->u.mem.index, 8);
		inst->op[3] = cg_opd_imm((int64_t)shift, CG_MEM_EXT_NONE);
	} else {
		inst->operand_count = 3;
		inst->op[2] = cg_opd_reg(memory->u.mem.index, 8);
	}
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

	/* Records the size and the alignment the calling convention places the value by. */
	out->size = agg->size;
	out->align = agg->abi_align;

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

/*
 * Lists the callee-saved registers the function uses, in register order: x19 to x28, then v8 to v15.
 *
 * Values referenced: [AAPCS64] 2026Q3, "General-purpose Registers" (x19 to x28 are callee-saved) and "SIMD and Floating-Point Registers" (the low 64 bits of v8 to v15).
 */
static unsigned
a64_callee_saved_list(
	const struct cg_func *func,
	cg_reg *list)
{
	cg_reg reg;
	unsigned count;

	/* Takes each used general register from x19 up to x28. */
	count = 0;
	for (reg = A64_X19;
	     reg <= A64_X28;
	     reg++) {
		if ((func->used_callee_saved & ((uint64_t)1 << reg)) != 0) {
			list[count] = reg;
			count++;
		}
	}

	/* Then each used V register from v8 up to v15, saved as eight-byte doubles. */
	for (reg = A64_V8;
	     reg <= A64_V15;
	     reg++) {
		if ((func->used_callee_saved & ((uint64_t)1 << reg)) != 0) {
			list[count] = reg;
			count++;
		}
	}

	/* Succeeded: the count of registers listed. */
	return count;
}

/*
 * Assigns slot offsets from x29 above the callee-saved saves; returns the bytes from x29 to the end of the frame, a multiple of 16.
 *
 * A slot of size zero marks where the caller's stack arguments begin, which is the end of the frame.
 */
static uint64_t
a64_layout_slots(
	struct cg_func *func,
	uint64_t start)
{
	struct cg_slot *slot;
	uint64_t end;
	uint64_t above;
	uint32_t slot_number;
	unsigned max_align;

	/* Places the slots from the end of the saves; the frame stays a multiple of 16 bytes. */
	end = cg_frame_assign(func, start, &max_align);

	/* sp is only known to be a multiple of 16, so a larger alignment cannot be kept. */
	if (max_align > 16)
		zc_internal_error(__FILE__, __LINE__, "frame slot aligned to more than 16 bytes");

	above = cg_align_up(end, 16);

	/* The marker slots of size zero point at the caller's first stack argument. */
	for (slot_number = 0;
	     slot_number < cg_slot_count(func);
	     slot_number++) {
		slot = cg_slot_at(func, slot_number);
		if (slot->size == 0)
			slot->offset = (int64_t)above;
	}

	/* Succeeded: the bytes of the frame above the outgoing area. */
	return above;
}

/* Returns the size of the outgoing argument area of the function's calls, a multiple of 16. */
static uint64_t
a64_outgoing_area(
	const struct cg_func *func)
{
	const struct cg_block *block;
	const struct cg_inst *inst;
	uint64_t largest;
	uint64_t bytes;
	uint32_t block_number;
	uint32_t inst_number;

	/* A call carries the bytes of its stack arguments in the upper bits of its packed operand. */
	largest = 0;
	for (block_number = 0;
	     block_number < cg_block_count(func);
	     block_number++) {
		block = cg_block_at(func, block_number);
		for (inst_number = 0;
		     inst_number < cg_inst_count(block);
		     inst_number++) {
			inst = cg_inst_at(block, inst_number);
			if (inst->opcode != A64_BL)
				continue;

			bytes = (uint64_t)inst->op[1].u.imm >> A64_CALL_STACK_SHIFT;
			if (bytes > largest)
				largest = bytes;
		}
	}

	/* Succeeded: the stack pointer keeps its 16-byte alignment. */
	return cg_align_up(largest, 16);
}

/*
 * Inserts the prologue: reserve the frame, store the frame record and the callee-saved registers.
 *
 * The frame record sits at sp + outgoing, so the stores of x29 and x30 are at the pair's largest reach when the outgoing area is small, and go through x15 when it is not.
 *
 * Values referenced: [ARMARM] STP (signed offset): a 7-bit signed offset scaled by 8, -512 to 504.
 */
static void
a64_insert_prologue(
	struct cg_func *func,
	const cg_reg *saved,
	unsigned saved_count,
	uint64_t frame_size,
	uint64_t outgoing)
{
	struct cg_block *block;
	struct cg_inst *inst;
	uint32_t position;

	/* The prologue opens the entry block. */
	block = cg_block_at(func, 0);
	position = 0;

	/* Reserves the whole frame. */
	a64_put_adjust(block, &position, A64_SP, A64_SP, -(int64_t)frame_size);

	/* Stores the caller's x29 and x30 where the frame pointer will point, then points x29 at them. */
	if (outgoing <= (uint64_t)A64_PAIR_OFFSET_MAX) {
		inst = a64_put(block, &position, A64_STP, 3);
		inst->op[0] = cg_opd_reg(A64_X29, 8);
		inst->op[1] = cg_opd_reg(A64_X30, 8);
		inst->op[2] = cg_opd_mem(A64_SP, CG_REG_NONE, 1, (int64_t)outgoing, 8);

		a64_put_adjust(block, &position, A64_X29, A64_SP, (int64_t)outgoing);
	} else {
		/* The record is too far from sp for the pair's offset: x15 holds its address. */
		a64_put_adjust(block, &position, A64_X15, A64_SP, (int64_t)outgoing);

		inst = a64_put(block, &position, A64_STP, 3);
		inst->op[0] = cg_opd_reg(A64_X29, 8);
		inst->op[1] = cg_opd_reg(A64_X30, 8);
		inst->op[2] = cg_opd_mem(A64_X15, CG_REG_NONE, 1, 0, 8);

		inst = a64_put(block, &position, A64_MOV, 2);
		inst->op[0] = cg_opd_reg(A64_X29, 8);
		inst->op[1] = cg_opd_reg(A64_X15, 8);
	}

	/* Saves each callee-saved register right above the frame record. */
	a64_put_saves(block, &position, func, saved, saved_count, 0);
}

/*
 * Inserts an epilogue before every return: restore the callee-saved registers, pop the frame and reload x29 and x30.
 *
 * x29 is the one register every slot and save is addressed by, so sp is rebuilt from it before the pair is reloaded.
 */
static void
a64_insert_epilogues(
	struct cg_func *func,
	const cg_reg *saved,
	unsigned saved_count,
	uint64_t frame_size,
	uint64_t outgoing)
{
	struct cg_block *block;
	struct cg_inst *inst;
	uint32_t block_number;
	uint32_t inst_count;
	uint32_t position;

	/* Visits every block; a return is a terminator so it is the first terminator of its block. */
	for (block_number = 0;
	     block_number < cg_block_count(func);
	     block_number++) {
		block = cg_block_at(func, block_number);
		position = 0;

		/* Walks the instructions, counting the ones the epilogue adds. */
		inst_count = cg_inst_count(block);
		while (position < inst_count) {
			inst = cg_inst_at(block, position);
			if (inst->opcode != A64_RET) {
				position++;
				continue;
			}

			/* Restores the callee-saved registers from their saves. */
			a64_put_saves(block, &position, func, saved, saved_count, 1);

			/* Moves sp to the frame record and reloads the caller's x29 and x30 from it. */
			a64_put_adjust(block, &position, A64_SP, A64_X29, 0);

			inst = a64_put(block, &position, A64_LDP, 3);
			inst->op[0] = cg_opd_reg(A64_X29, 8);
			inst->op[1] = cg_opd_reg(A64_X30, 8);
			inst->op[2] = cg_opd_mem(A64_SP, CG_REG_NONE, 1, 0, 8);

			/* Pops the rest of the frame, which leaves sp where the caller had it. */
			a64_put_adjust(block, &position, A64_SP, A64_SP, (int64_t)(frame_size - outgoing));

			/* Steps over the return itself; the block is longer by what was inserted. */
			position++;
			inst_count = cg_inst_count(block);
		}
	}
}

/*
 * Inserts callee-saved saves or restores above x29, pairing adjacent same-class registers into STP or LDP when push-saves is enabled.
 *
 * Values referenced: [ARMARM] "STP (signed offset)", "LDP (signed offset)", "STP (SIMD&FP)" and "LDP (SIMD&FP)" (a 7-bit signed offset scaled by 8, -512 to 504).
 */
static void
a64_put_saves(
	struct cg_block *block,
	uint32_t *position,
	const struct cg_func *func,
	const cg_reg *saved,
	unsigned saved_count,
	int is_load)
{
	struct cg_inst *inst;
	uint32_t opcode;
	int64_t disp;
	unsigned number;
	int pair;

	/* Walks the saved registers, pairing adjacent entries of the same class when allowed. */
	number = 0;
	while (number < saved_count) {
		disp = (int64_t)(A64_FRAME_RECORD_BYTES + number * A64_SLOT_BYTES);
		pair = 0;
		if ((func->passes & IR_PASS_PUSH_SAVES) != 0)
			pair = a64_can_pair_save(saved, saved_count, number, disp);

		if (pair) {
			opcode = A64_STP;
			if (is_load)
				opcode = A64_LDP;

			inst = a64_put(block, position, opcode, 3);
			inst->op[0] = cg_opd_reg(saved[number], 8);
			inst->op[1] = cg_opd_reg(saved[number + 1], 8);
			inst->op[2] = cg_opd_mem(A64_X29, CG_REG_NONE, 1, disp, 8);
			number += 2;
		} else {
			a64_put_save(block, position, saved[number], disp, is_load);
			number++;
		}
	}
}

/* Tells whether two adjacent saved registers share a register class and fit a pair offset. */
static int
a64_can_pair_save(
	const cg_reg *saved,
	unsigned saved_count,
	unsigned index,
	int64_t disp)
{
	int first_fp;
	int second_fp;

	if (index + 1 >= saved_count)
		return 0;

	/* Pairs stay within one register class so x and d registers never share an STP or LDP. */
	first_fp = saved[index] >= A64_V0;
	second_fp = saved[index + 1] >= A64_V0;
	if (first_fp != second_fp)
		return 0;

	if ((disp % 8) != 0)
		return 0;

	if (disp < A64_PAIR_OFFSET_MIN || disp > A64_PAIR_OFFSET_MAX)
		return 0;

	return 1;
}

/*
 * Rewrites the accesses to slots whose offsets an instruction cannot hold, and the address forms of slots and of the alloca block.
 *
 * Runs after the slot offsets are known and before they are folded into the displacements.
 */
static void
a64_fix_large_offsets(
	struct cg_func *func)
{
	struct cg_block *block;
	struct cg_inst *inst;
	uint64_t outgoing;
	int64_t disp;
	uint32_t opcode;
	uint32_t block_number;
	uint32_t inst_count;
	uint32_t position;
	int has_slot;
	int fits;

	outgoing = a64_outgoing_area(func);

	/* Visits every instruction of every block. */
	for (block_number = 0;
	     block_number < cg_block_count(func);
	     block_number++) {
		block = cg_block_at(func, block_number);
		position = 0;

		/* Walks the instructions, which may grow by what a rewrite inserts. */
		inst_count = cg_inst_count(block);
		while (position < inst_count) {
			inst = cg_inst_at(block, position);
			opcode = inst->opcode;

			/* A load or store of a slot is moved through x15 when the final displacement does not fit. */
			if (opcode == A64_LDR || opcode == A64_STR ||
			    opcode == A64_LDR_FP || opcode == A64_STR_FP ||
			    opcode == A64_LDP || opcode == A64_STP) {
				has_slot = a64_slot_displacement(func, inst, &disp);
				if (has_slot) {
					fits = a64_offset_fits(inst, disp);
					if (!fits)
						a64_fix_slot_memory(func, block, &position);
				}
			} else if (opcode == A64_ADD && inst->operand_count == 2) {
				/* The address of a slot becomes an add from x29. */
				a64_fix_slot_address(func, block, &position, outgoing);
			} else if (opcode == A64_ALLOCA_ADDR) {
				/* The address of the alloca block becomes an add from sp. */
				a64_fix_slot_address(func, block, &position, outgoing);
			}

			position++;
			inst_count = cg_inst_count(block);
		}
	}
}

/* Tells whether an instruction's form can hold a displacement. */
static int
a64_offset_fits(
	const struct cg_inst *inst,
	int64_t disp)
{
	const struct cg_operand *memory;
	int64_t size;

	/* The access size of the instruction is the size of its memory operand. */
	memory = a64_memory_operand(inst);
	if (memory == NULL)
		return 0;

	size = (int64_t)memory->size;

	/* A pair holds a multiple of eight in a signed 7-bit field. */
	if (inst->opcode == A64_LDP || inst->opcode == A64_STP) {
		if ((disp % 8) != 0)
			return 0;

		if (disp < A64_PAIR_OFFSET_MIN || disp > A64_PAIR_OFFSET_MAX)
			return 0;

		return 1;
	}

	/* The unscaled form holds a signed byte of any alignment. */
	if (disp >= A64_UNSCALED_MIN && disp <= A64_UNSCALED_MAX)
		return 1;

	/* The scaled form holds an unsigned 12-bit count of the access size. */
	if (disp < 0)
		return 0;

	if ((disp % size) != 0)
		return 0;

	if ((disp / size) > (int64_t)A64_SCALED_UNITS_MAX)
		return 0;

	/* Succeeded: the access is encodable as it is. */
	return 1;
}

/* Inserts one instruction at a position of a block, advances the position past it and returns it with empty operands. */
static struct cg_inst *
a64_put(
	struct cg_block *block,
	uint32_t *position,
	uint32_t opcode,
	unsigned operand_count)
{
	struct cg_inst *inst;

	/* Inserts before the instruction now at the position. */
	inst = cg_insert(block, *position, opcode, operand_count, NULL);
	*position += 1;

	/* Succeeded: the caller fills the operands before the next change to the block. */
	return inst;
}

/*
 * Inserts the shortest instructions that make a 64-bit constant in a register, by the same rules as the instruction selection: one movz, one movn, a logical immediate, then movn or movz with movk for the chunks that differ.
 *
 * Values referenced: [ARMARM] MOVZ, MOVN, MOVK (16-bit chunks at shifts 0, 16, 32 and 48) and ORR (immediate).
 */
static void
a64_put_constant(
	struct cg_block *block,
	uint32_t *position,
	cg_reg reg,
	uint64_t value)
{
	struct cg_inst *inst;
	unsigned chunk[4];
	unsigned zero_count;
	unsigned ones_count;
	unsigned logical_n;
	unsigned logical_immr;
	unsigned logical_imms;
	unsigned first;
	unsigned number;
	unsigned count;
	int is_logical;
	int use_not;

	/* Splits the value into four 16-bit chunks and counts the all-zero and the all-one ones. */
	zero_count = 0;
	ones_count = 0;
	for (number = 0;
	     number < 4;
	     number++) {
		chunk[number] = (unsigned)((value >> (16 * number)) & 0xffffU);
		if (chunk[number] == 0)
			zero_count++;

		if (chunk[number] == 0xffffU)
			ones_count++;
	}

	/* A value with at most one nonzero chunk is one movz. */
	if (zero_count >= 3) {
		first = 0;
		for (number = 0;
		     number < 4;
		     number++) {
			if (chunk[number] != 0)
				first = number;
		}

		inst = a64_put(block, position, A64_MOVZ, 3);
		inst->op[0] = cg_opd_reg(reg, 8);
		inst->op[1] = cg_opd_imm((int64_t)chunk[first], 8);
		inst->op[2] = cg_opd_imm((int64_t)(16 * first), 8);
		return;
	}

	/* A value with at most one chunk that is not all ones is one movn of that chunk inverted. */
	if (ones_count >= 3) {
		first = 0;
		for (number = 0;
		     number < 4;
		     number++) {
			if (chunk[number] != 0xffffU)
				first = number;
		}

		inst = a64_put(block, position, A64_MOVN, 3);
		inst->op[0] = cg_opd_reg(reg, 8);
		inst->op[1] = cg_opd_imm((int64_t)((~chunk[first]) & 0xffffU), 8);
		inst->op[2] = cg_opd_imm((int64_t)(16 * first), 8);
		return;
	}

	/* A repeating run of ones is one orr with a logical immediate. */
	is_logical = a64_logical_immediate(value, 64, &logical_n, &logical_immr, &logical_imms);
	if (is_logical) {
		inst = a64_put(block, position, A64_ORR_IMM_ZR, 2);
		inst->op[0] = cg_opd_reg(reg, 8);
		inst->op[1] = cg_opd_imm((int64_t)value, 8);
		return;
	}

	/* Starts from the kind of move that makes the most chunks right at once, then patches the others in with movk. */
	use_not = 0;
	if (ones_count > zero_count)
		use_not = 1;

	count = 0;
	for (number = 0;
	     number < 4;
	     number++) {
		/* The chunks that the first move leaves as they are need no movk. */
		if (use_not && chunk[number] == 0xffffU)
			continue;

		if (!use_not && chunk[number] == 0)
			continue;

		if (count == 0) {
			if (use_not)
				inst = a64_put(block, position, A64_MOVN, 3);
			else
				inst = a64_put(block, position, A64_MOVZ, 3);

			inst->op[0] = cg_opd_reg(reg, 8);
			if (use_not)
				inst->op[1] = cg_opd_imm((int64_t)((~chunk[number]) & 0xffffU), 8);
			else
				inst->op[1] = cg_opd_imm((int64_t)chunk[number], 8);
		} else {
			inst = a64_put(block, position, A64_MOVK, 3);
			inst->op[0] = cg_opd_reg(reg, 8);
			inst->op[1] = cg_opd_imm((int64_t)chunk[number], 8);
		}

		inst->op[2] = cg_opd_imm((int64_t)(16 * number), 8);
		count++;
	}
}

/*
 * Inserts dst = src + amount: one add or sub with an immediate when the magnitude is encodable, else the magnitude is made in x15 first.
 *
 * Values referenced: [ARMARM] ADD and SUB (immediate): a 12-bit value, optionally shifted left by 12.
 */
static void
a64_put_adjust(
	struct cg_block *block,
	uint32_t *position,
	cg_reg dst,
	cg_reg src,
	int64_t amount)
{
	struct cg_inst *inst;
	uint64_t magnitude;
	uint32_t opcode;
	unsigned imm12;
	unsigned shift12;
	int encodable;

	/* A negative amount subtracts its magnitude. */
	opcode = A64_ADD;
	magnitude = (uint64_t)amount;
	if (amount < 0) {
		opcode = A64_SUB;
		magnitude = (uint64_t)(-amount);
	}

	/* A magnitude that does not fit the immediate is made in x15 and added as a register. */
	encodable = a64_add_immediate(magnitude, &imm12, &shift12);
	if (!encodable) {
		a64_put_constant(block, position, A64_X15, magnitude);

		inst = a64_put(block, position, opcode, 3);
		inst->op[0] = cg_opd_reg(dst, 8);
		inst->op[1] = cg_opd_reg(src, 8);
		inst->op[2] = cg_opd_reg(A64_X15, 8);
		return;
	}

	/* The immediate form is one instruction. */
	inst = a64_put(block, position, opcode, 3);
	inst->op[0] = cg_opd_reg(dst, 8);
	inst->op[1] = cg_opd_reg(src, 8);
	inst->op[2] = cg_opd_imm((int64_t)magnitude, 8);
}

/* Inserts the store or the load of one callee-saved register, eight bytes at a displacement from x29. */
static void
a64_put_save(
	struct cg_block *block,
	uint32_t *position,
	cg_reg reg,
	int64_t disp,
	int is_load)
{
	struct cg_inst *inst;
	uint32_t opcode;

	/* A V register is saved as a double. */
	if (reg >= A64_V0)
		opcode = A64_STR_FP;
	else
		opcode = A64_STR;

	if (is_load) {
		if (reg >= A64_V0)
			opcode = A64_LDR_FP;
		else
			opcode = A64_LDR;
	}

	inst = a64_put(block, position, opcode, 2);
	inst->op[0] = cg_opd_reg(reg, 8);
	inst->op[1] = cg_opd_mem(A64_X29, CG_REG_NONE, 1, disp, 8);
}

/* Returns the first memory operand of an instruction, or NULL. */
static const struct cg_operand *
a64_memory_operand(
	const struct cg_inst *inst)
{
	unsigned number;

	/* The memory operand is the second operand of a load or store and the third of a pair. */
	for (number = 0;
	     number < inst->operand_count;
	     number++) {
		if (inst->op[number].kind == CG_OPD_MEM)
			return &inst->op[number];
	}

	/* Succeeded: there is none. */
	return NULL;
}

/* Reports whether an instruction addresses a slot and, if so, the displacement it would have once the slot is placed. */
static int
a64_slot_displacement(
	const struct cg_func *func,
	const struct cg_inst *inst,
	int64_t *disp)
{
	const struct cg_operand *memory;
	const struct cg_slot *slot;

	/* Only a memory operand on a slot is of interest. */
	memory = a64_memory_operand(inst);
	if (memory == NULL)
		return 0;

	if (memory->u.mem.slot < 0)
		return 0;

	/* The slot's place in the frame plus the displacement inside it. */
	slot = cg_slot_at(func, (uint32_t)memory->u.mem.slot);
	*disp = slot->offset + memory->u.mem.disp;

	/* Succeeded: the displacement is known. */
	return 1;
}

/*
 * Makes the address of a slot access in x15 before the instruction at *position and points the instruction at x15.
 *
 * *position is moved past the inserted instructions, so it names the access again.
 */
static void
a64_fix_slot_memory(
	struct cg_func *func,
	struct cg_block *block,
	uint32_t *position)
{
	struct cg_inst *inst;
	struct cg_operand *memory;
	unsigned number;
	int64_t disp;

	/* The address of the slot is x29 plus its final displacement. */
	inst = cg_inst_at(block, *position);
	a64_slot_displacement(func, inst, &disp);
	a64_put_adjust(block, position, A64_X15, A64_X29, disp);

	/* The access itself is now at the position and reads through x15. */
	inst = cg_inst_at(block, *position);
	memory = NULL;
	for (number = 0;
	     number < inst->operand_count;
	     number++) {
		if (inst->op[number].kind == CG_OPD_MEM)
			memory = &inst->op[number];
	}

	memory->u.mem.base = A64_X15;
	memory->u.mem.disp = 0;
	memory->u.mem.slot = -1;
}

/*
 * Rewrites the address of a slot, or of the alloca block, as an add from x29 or from sp.
 *
 * The alloca block starts right above the outgoing argument area at the current sp.  A distance that is not an add immediate is made in x15 before the add, and *position is moved past those instructions so that it still names the add.
 *
 * Values referenced: [ARMARM] ADD and SUB (immediate): a 12-bit value, optionally shifted left by 12.
 */
static void
a64_fix_slot_address(
	struct cg_func *func,
	struct cg_block *block,
	uint32_t *position,
	uint64_t outgoing)
{
	struct cg_inst *inst;
	cg_reg result;
	cg_reg base;
	int64_t amount;
	uint64_t magnitude;
	uint32_t opcode;
	unsigned imm12;
	unsigned shift12;
	int encodable;

	/* The result register, the register the address is counted from, and the distance. */
	inst = cg_inst_at(block, *position);
	result = inst->op[0].u.reg;
	if (inst->opcode == A64_ALLOCA_ADDR) {
		base = A64_SP;
		amount = (int64_t)outgoing;
	} else {
		base = A64_X29;
		a64_slot_displacement(func, inst, &amount);
	}

	/* A negative distance subtracts its magnitude. */
	opcode = A64_ADD;
	magnitude = (uint64_t)amount;
	if (amount < 0) {
		opcode = A64_SUB;
		magnitude = (uint64_t)(-amount);
	}

	/* A magnitude that does not fit the immediate is made in x15 first. */
	encodable = a64_add_immediate(magnitude, &imm12, &shift12);
	if (!encodable) {
		a64_put_constant(block, position, A64_X15, magnitude);
		inst = cg_inst_at(block, *position);
	}

	/* The instruction becomes the three-operand add or sub. */
	inst->opcode = opcode;
	inst->operand_count = 3;
	inst->op[0] = cg_opd_reg(result, 8);
	inst->op[1] = cg_opd_reg(base, 8);
	if (encodable)
		inst->op[2] = cg_opd_imm((int64_t)magnitude, 8);
	else
		inst->op[2] = cg_opd_reg(A64_X15, 8);
}
