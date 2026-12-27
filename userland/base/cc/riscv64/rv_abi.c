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
 * The frame, from the highest address down: the caller's stack arguments
 * start at s0; a variadic function's register save area (a0 to a7, 64
 * bytes) sits just below s0 so it is contiguous with them; then the saved
 * ra and the caller's s0, the callee-saved registers, the slots, and the
 * outgoing argument area at sp.  A variadic function's lowering creates one
 * slot of size zero and alignment 64 as the mark of the save area; the
 * frame places that slot at s0 - 64 so that an access to the mark with
 * displacement 8 * n is the save of register a(n).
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

/* How many integer registers (a0 to a7) and how many floating registers (fa0 to fa7) carry arguments. */
#define RV_ARG_REG_COUNT	8U

/* The size of a register and of one stacked argument slot, in bytes (XLEN). */
#define RV_SLOT_BYTES	8U

/* The largest aggregate, in bytes, that travels by value (2*XLEN); a larger one is copied and passed by its address. */
#define RV_VALUE_BYTE_LIMIT	16U

/* The stack alignment, and the largest alignment of a stacked argument or of an even register pair. */
#define RV_ALIGN_LIMIT	16U

/* The alignment the mark of the variadic register save area carries; a real slot is never this aligned. */
#define RV_SAVE_MARK_ALIGN	64U

/* The size of the saved ra and caller's s0 pair. */
#define RV_LINK_BYTES	16U

/* The range of the immediate of an I-type or S-type instruction. */
#define RV_IMM12_MIN	(-2048)
#define RV_IMM12_MAX	2047

/* The largest number of callee-saved registers a function saves: s1 to s11 and fs0 to fs11. */
#define RV_SAVED_LIMIT	32U

/* The integer registers that carry arguments and the first results, in the order the convention hands them out. */
static const cg_reg rv_gp_registers[RV_ARG_REG_COUNT] = {
	RV_X10, RV_X11, RV_X12, RV_X13, RV_X14, RV_X15, RV_X16, RV_X17
};

/* The floating registers that carry arguments and the first results, in order. */
static const cg_reg rv_fp_registers[RV_ARG_REG_COUNT] = {
	RV_F10, RV_F11, RV_F12, RV_F13, RV_F14, RV_F15, RV_F16, RV_F17
};

static int rv_leaves_overlap(const struct ir_agg *agg);
static unsigned rv_leaf_bytes(const struct ir_agg_leaf *leaf);
static unsigned rv_natural_align(enum ir_type type);
static void rv_place_integer(struct rv_call_layout *layout, struct rv_arg_loc *loc, uint64_t size, unsigned align, int variadic, unsigned *next_gp, uint64_t *stack_cursor, int *stack_only);
static void rv_place_float_struct(struct rv_call_layout *layout, struct rv_arg_loc *loc, const struct rv_part *flat, unsigned flat_count, unsigned *next_gp, unsigned *next_fp);
static void rv_place_stack(struct rv_arg_loc *loc, uint64_t size, unsigned align, uint64_t *stack_cursor);
static unsigned rv_callee_saved_list(const struct cg_func *func, cg_reg *list);
static uint64_t rv_outgoing_area(const struct cg_func *func);
static void rv_insert_prologue(struct cg_func *func, const cg_reg *saved, unsigned saved_count, uint64_t frame_size, uint64_t vararg_size);
static void rv_insert_epilogues(struct cg_func *func, const cg_reg *saved, unsigned saved_count, uint64_t vararg_size);
static void rv_prefer_fallthrough(struct cg_func *func);
static void rv_fix_large_offsets(struct cg_func *func);
static void rv_resolve_alloca(struct cg_func *func, uint64_t outgoing);
static uint64_t rv_round_up(uint64_t value, uint64_t align);
static enum ir_type rv_int_type_for_size(uint64_t size);
static void rv_place_value(struct rv_call_layout *layout, struct rv_arg_loc *loc, enum ir_type type, const struct ir_agg *agg, int variadic, unsigned *next_gp, unsigned *next_fp, uint64_t *stack_cursor, int *stack_only);
static uint64_t rv_save_area_size(const struct cg_func *func);
static void rv_split_offset(int64_t offset, int64_t *high, int64_t *low);
static int rv_offset_fits(int64_t offset);
static void rv_put_addi(struct cg_block *block, uint32_t *position, cg_reg dest, cg_reg source, int64_t immediate);
static void rv_put_memory(struct cg_block *block, uint32_t *position, uint32_t opcode, cg_reg reg, cg_reg base, int64_t disp);
static void rv_put_constant(struct cg_block *block, uint32_t *position, cg_reg dest, int64_t value);
static void rv_put_add(struct cg_block *block, uint32_t *position, uint32_t opcode, cg_reg dest, cg_reg left, cg_reg right);

/*
 * Places the arguments and the return value of a call or of a function's parameters by the lp64d convention: integer and floating registers, flattened small structs, arguments larger than 2*XLEN by reference.
 *
 * An argument at or after *fixed_count is a variadic one: it uses integer registers only.  A return value that travels by reference takes a0 for the caller's result address.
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
	struct rv_arg_loc *loc;
	const struct ir_agg *agg;
	unsigned arg_number;
	unsigned next_gp;
	unsigned next_fp;
	unsigned ret_gp;
	unsigned ret_fp;
	uint64_t stack_cursor;
	uint64_t ret_cursor;
	int stack_only;
	int ret_stack_only;
	int variadic;

	/* Starts from an empty layout with every counter at zero. */
	memset(layout, 0, sizeof(*layout));
	layout->arg_count = count;
	next_gp = 0;
	next_fp = 0;
	stack_cursor = 0;
	stack_only = 0;

	/* Reserves a place for each argument in the arena of the caller. */
	if (count > 0)
		layout->args = zc_arena_alloc(arena, (size_t)count * sizeof(struct rv_arg_loc), 8);

	/* Decides where the return value comes back: the place of a first named argument of the same type. */
	if (ret_type != IR_VOID) {
		ret_gp = 0;
		ret_fp = 0;
		ret_cursor = 0;
		ret_stack_only = 0;
		rv_place_value(layout, &layout->ret, ret_type, ret_agg, 0, &ret_gp, &ret_fp, &ret_cursor, &ret_stack_only);

		/* A value that would be passed by reference comes back through an address the caller hands over in a0, as the first argument. */
		if (layout->ret.by_reference) {
			memset(&layout->ret, 0, sizeof(layout->ret));
			layout->ret.hidden_result = 1;
			next_gp = 1;
		}
	}

	/* Places the arguments from left to right. */
	for (arg_number = 0;
	     arg_number < count;
	     arg_number++) {
		loc = &layout->args[arg_number];

		/* An argument cannot be void. */
		if (types[arg_number] == IR_VOID)
			zc_internal_error(__FILE__, __LINE__, "void argument");

		/* The arguments from the first one past the named ones are variadic. */
		variadic = 0;
		if (fixed_count != NULL && arg_number >= *fixed_count)
			variadic = 1;

		/* Passes the layout of the aggregate along when the argument has one. */
		agg = NULL;
		if (aggs != NULL)
			agg = aggs[arg_number];

		rv_place_value(layout, loc, types[arg_number], agg, variadic, &next_gp, &next_fp, &stack_cursor, &stack_only);
	}

	/* Reports the counters at the end and the size of the outgoing argument area. */
	layout->gp_used = next_gp;
	layout->fp_used = next_fp;
	layout->stack_bytes = rv_round_up(stack_cursor, RV_ALIGN_LIMIT);
}

/*
 * Tells whether an aggregate flattens into one or two parts that may travel in floating registers (the psABI hardware floating-point rules): 1 with the parts, or 0.
 *
 * The parts are one floating leaf, two floating leaves, or one floating and one integer leaf, in offset order.  A union, a floating leaf wider than a double, and an aggregate of any other shape are not flattened.
 *
 * A bit-field, named or unnamed (but not of zero width), is one integer leaf of its declared type, as the psABI counts it; its part carries only the bytes that hold its bits, so it neither reads past the value nor overwrites a neighbouring member.
 */
int
rv_flatten_agg(
	const struct ir_agg *agg,
	struct rv_part parts[2],
	unsigned *count)
{
	struct ir_agg_leaf leaves[2];
	unsigned leaf_number;
	unsigned float_count;
	int is_float;
	int overlaps;

	/* Starts from nothing flattened. */
	*count = 0;
	memset(parts, 0, 2 * sizeof(struct rv_part));
	memset(leaves, 0, sizeof(leaves));

	/* An aggregate with no leaves (a large one) has nothing to flatten. */
	if (agg == NULL || agg->leaf_count == 0 || agg->leaves == NULL)
		return 0;

	/* A union is never flattened, whatever its members are. */
	if ((agg->flags & IR_AGG_UNION) != 0)
		return 0;

	/* Only one or two leaves can travel in the floating registers. */
	if (agg->leaf_count > 2)
		return 0;

	/* Leaves that cover the same bytes are the members of a union. */
	overlaps = rv_leaves_overlap(agg);
	if (overlaps)
		return 0;

	/* Takes the leaves in offset order. */
	leaves[0] = agg->leaves[0];
	if (agg->leaf_count == 2) {
		leaves[1] = agg->leaves[1];
		if (leaves[1].offset < leaves[0].offset) {
			leaves[0] = agg->leaves[1];
			leaves[1] = agg->leaves[0];
		}
	}

	/* Counts the floating leaves; a leaf that is neither a floating type no wider than a double nor an integer cannot travel this way. */
	float_count = 0;
	for (leaf_number = 0;
	     leaf_number < agg->leaf_count;
	     leaf_number++) {
		if (leaves[leaf_number].type == IR_F32 || leaves[leaf_number].type == IR_F64)
			float_count++;
		else if (!ir_type_is_int(leaves[leaf_number].type))
			return 0;
	}

	/* One leaf must be floating; two leaves need at least one floating leaf (two integers travel as integers). */
	if (float_count == 0)
		return 0;

	/* Describes each leaf as a part of the value. */
	for (leaf_number = 0;
	     leaf_number < agg->leaf_count;
	     leaf_number++) {
		is_float = 0;
		if (leaves[leaf_number].type == IR_F32 || leaves[leaf_number].type == IR_F64)
			is_float = 1;

		parts[leaf_number].reg = CG_REG_NONE;
		parts[leaf_number].value_offset = leaves[leaf_number].offset;
		parts[leaf_number].size = rv_leaf_bytes(&leaves[leaf_number]);
		parts[leaf_number].is_float = is_float;
		parts[leaf_number].type = leaves[leaf_number].type;
		parts[leaf_number].stack_offset = 0;
	}

	/* Succeeded: reports how many parts there are. */
	*count = agg->leaf_count;
	return 1;
}

/*
 * Lays out the frame of an allocated function: ra and s0, callee-saved saves, the variadic save area, slots, prologue and epilogues, and large offsets through t4.
 *
 * s0 equals the stack pointer at entry.  Below s0 come the variadic save area (when the function has one), the saved ra and s0, the callee-saved registers, the slots and the outgoing argument area; the frame is a multiple of 16 bytes.
 *
 * Under the block placement pass this also chooses, for each block that ends in a conditional branch, which of its two successors is reached by falling through.
 */
void
rv_finish_frame(
	struct cg_func *func)
{
	cg_reg saved[RV_SAVED_LIMIT];
	struct cg_slot *slot;
	uint64_t vararg_size;
	uint64_t top;
	uint64_t slots_end;
	uint64_t slots_size;
	uint64_t outgoing;
	uint64_t frame_size;
	uint32_t slot_number;
	unsigned saved_count;
	unsigned max_align;
	int64_t base;

	/* Finds the registers to save and whether the function keeps a register save area. */
	saved_count = rv_callee_saved_list(func, saved);
	vararg_size = rv_save_area_size(func);

	/* The part of the frame above the slots: the save area, the ra and s0 pair and the saved registers, rounded to the stack alignment. */
	top = rv_round_up(vararg_size + RV_LINK_BYTES + (uint64_t)saved_count * RV_SLOT_BYTES, RV_ALIGN_LIMIT);

	/* Places the slots upward from zero, then moves them below the saved registers. */
	slots_end = cg_frame_assign(func, 0, &max_align);
	if (max_align > RV_ALIGN_LIMIT)
		zc_internal_error(__FILE__, __LINE__, "frame slot aligned more than the stack");
	slots_size = rv_round_up(slots_end, max_align);

	/* The outgoing argument area and the size of the whole frame. */
	outgoing = rv_outgoing_area(func);
	frame_size = rv_round_up(top + slots_size + outgoing, RV_ALIGN_LIMIT);
	if (frame_size > (uint64_t)0x7FFFF000)
		zc_internal_error(__FILE__, __LINE__, "frame too large");

	/* Gives every slot its offset from s0: below the saved registers, and the mark of the save area at its fixed place. */
	base = 0 - (int64_t)(top + slots_size);
	for (slot_number = 0;
	     slot_number < cg_slot_count(func);
	     slot_number++) {
		slot = cg_slot_at(func, slot_number);

		if (vararg_size != 0 && slot->size == 0 && slot->align == RV_SAVE_MARK_ALIGN)
			slot->offset = 0 - (int64_t)RV_SAVE_AREA_BYTES;
		else if (slot->size == 0)
			slot->offset = base;
		else
			slot->offset = base + slot->offset;
	}

	/* Addresses the slots from s0, then rewrites what an instruction cannot hold. */
	cg_frame_resolve_slots(func, RV_S0, 0);
	rv_resolve_alloca(func, outgoing);
	rv_fix_large_offsets(func);

	/* Adds the prologue and the epilogues last, so the rewriting above does not see them. */
	rv_insert_prologue(func, saved, saved_count, frame_size, vararg_size);
	rv_insert_epilogues(func, saved, saved_count, vararg_size);

	/* Turns branches to the following block around, after every instruction has been added, so the writer and its count of branch distances see the final targets. */
	if ((func->passes & IR_PASS_PLACE) != 0)
		rv_prefer_fallthrough(func);

	/* The stack goes down by the whole frame, the saved registers and the save area in it. */
	func->frame_size = frame_size;
}

/*
 * Appends the load or store of a physical register from or to a spill slot.
 *
 * A floating register is stored whole (8 bytes), which keeps the NaN-boxing of a single.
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
	struct cg_inst *inst;

	ZC_UNUSED_PARAMETER(func);

	/* The instruction is added with its operands empty; the slot operand is resolved by the frame layout. */
	inst = zc_vec_push(insts);
	inst->operand_count = 2;

	if (is_load) {
		/* A load reads the slot into the register. */
		if (reg_class == RV_CLASS_FPR)
			inst->opcode = RV_FLD;
		else
			inst->opcode = RV_LD;
		inst->op[0] = cg_opd_reg(reg, 8);
		inst->op[1] = cg_opd_slot((uint32_t)slot, 0, 8);
	} else {
		/* A store writes the register to the slot. */
		if (reg_class == RV_CLASS_FPR)
			inst->opcode = RV_FSD;
		else
			inst->opcode = RV_SD;
		inst->op[0] = cg_opd_slot((uint32_t)slot, 0, 8);
		inst->op[1] = cg_opd_reg(reg, 8);
	}
}

/* Tells whether an aggregate's leaves overlap (a union): such aggregates are not flattened. */
static int
rv_leaves_overlap(
	const struct ir_agg *agg)
{
	unsigned first;
	unsigned second;
	uint64_t first_end;
	uint64_t second_end;

	/* Compares every pair of leaves: two overlap when each starts before the other ends. */
	for (first = 0;
	     first < agg->leaf_count;
	     first++) {
		first_end = agg->leaves[first].offset + rv_leaf_bytes(&agg->leaves[first]);

		for (second = first + 1;
		     second < agg->leaf_count;
		     second++) {
			second_end = agg->leaves[second].offset + rv_leaf_bytes(&agg->leaves[second]);

			if (agg->leaves[first].offset < second_end && agg->leaves[second].offset < first_end)
				return 1;
		}
	}

	/* No two leaves share a byte. */
	return 0;
}

/* Returns the bytes of a value a leaf stands for: those that hold a bit-field's bits, or the size of its type. */
static unsigned
rv_leaf_bytes(
	const struct ir_agg_leaf *leaf)
{
	unsigned size;

	/* A bit-field's declared type may reach past its bits, into another member or past the value. */
	if (leaf->bit_bytes != 0)
		return leaf->bit_bytes;

	size = ir_type_size(leaf->type);
	return size;
}

/* Returns the natural alignment of a scalar type. */
static unsigned
rv_natural_align(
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

/*
 * Places an argument in integer registers or on the stack, aligning variadic 2*XLEN values to an even register.
 *
 * The value is one or two words.  When one register is left for two words the first goes in it and the second on the stack.  A variadic argument that reaches the stack makes every later variadic argument go to the stack too.
 */
static void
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
	uint64_t words;
	uint64_t word_size;
	unsigned start;
	unsigned word_number;

	/* A value here has one or two words; anything larger travels by reference. */
	if (size == 0 || size > RV_VALUE_BYTE_LIMIT)
		zc_internal_error(__FILE__, __LINE__, "value that cannot travel in integer registers");

	words = (size + RV_SLOT_BYTES - 1) / RV_SLOT_BYTES;
	loc->part_count = 0;

	/* A variadic value aligned to 2*XLEN starts at an even register, leaving an odd one unused. */
	start = *next_gp;
	if (variadic && align >= RV_ALIGN_LIMIT && (start & 1U) != 0)
		start++;

	if (!*stack_only && start + words <= RV_ARG_REG_COUNT) {
		/* Every word has a register. */
		for (word_number = 0;
		     word_number < words;
		     word_number++) {
			word_size = size - (uint64_t)word_number * RV_SLOT_BYTES;
			if (word_size > RV_SLOT_BYTES)
				word_size = RV_SLOT_BYTES;

			loc->parts[word_number].reg = rv_gp_registers[start + word_number];
			loc->parts[word_number].value_offset = (uint64_t)word_number * RV_SLOT_BYTES;
			loc->parts[word_number].size = (unsigned)word_size;
			loc->parts[word_number].is_float = 0;
			loc->parts[word_number].type = rv_int_type_for_size(word_size);
			loc->parts[word_number].stack_offset = 0;
		}

		loc->part_count = (unsigned)words;
		*next_gp = start + (unsigned)words;
	} else if (!*stack_only && start < RV_ARG_REG_COUNT) {
		/* Exactly one register is left for two words: the low word goes in it and the high word on the stack. */
		loc->parts[0].reg = rv_gp_registers[start];
		loc->parts[0].value_offset = 0;
		loc->parts[0].size = RV_SLOT_BYTES;
		loc->parts[0].is_float = 0;
		loc->parts[0].type = IR_I64;
		loc->parts[0].stack_offset = 0;
		loc->part_count = 1;
		*next_gp = RV_ARG_REG_COUNT;

		rv_place_stack(loc, size, RV_SLOT_BYTES, stack_cursor);
		if (variadic)
			*stack_only = 1;
	} else {
		/* No register is left, or a variadic value passed the stack already: all of it goes on the stack. */
		rv_place_stack(loc, size, align, stack_cursor);
		if (variadic)
			*stack_only = 1;
	}

	/* The layout counts the registers handed out so far. */
	layout->gp_used = *next_gp;
}

/*
 * Places a flattened struct in floating registers, or one floating and one integer register.
 *
 * The caller has checked that enough registers of each kind are left.
 */
static void
rv_place_float_struct(
	struct rv_call_layout *layout,
	struct rv_arg_loc *loc,
	const struct rv_part *flat,
	unsigned flat_count,
	unsigned *next_gp,
	unsigned *next_fp)
{
	unsigned part_number;

	/* Gives each part the next register of its kind. */
	for (part_number = 0;
	     part_number < flat_count;
	     part_number++) {
		loc->parts[part_number] = flat[part_number];

		if (flat[part_number].is_float) {
			loc->parts[part_number].reg = rv_fp_registers[*next_fp];
			(*next_fp)++;
		} else {
			loc->parts[part_number].reg = rv_gp_registers[*next_gp];
			(*next_gp)++;
		}
	}

	loc->part_count = flat_count;

	/* The layout counts the registers handed out so far. */
	layout->gp_used = *next_gp;
	layout->fp_used = *next_fp;
}

/*
 * Places an argument on the stack at the next aligned offset.
 *
 * Words of the value that already have a register (loc->part_count of them) are skipped; the rest are placed from the next offset aligned to the larger of 8 and the alignment, at most 16.
 */
static void
rv_place_stack(
	struct rv_arg_loc *loc,
	uint64_t size,
	unsigned align,
	uint64_t *stack_cursor)
{
	uint64_t words;
	uint64_t word_size;
	uint64_t first_word;
	uint64_t stack_align;
	uint64_t word_number;

	words = (size + RV_SLOT_BYTES - 1) / RV_SLOT_BYTES;
	first_word = loc->part_count;

	/* A stacked value is aligned to the greater of its own alignment and XLEN, but never more than the stack. */
	stack_align = align;
	if (stack_align < RV_SLOT_BYTES)
		stack_align = RV_SLOT_BYTES;
	if (stack_align > RV_ALIGN_LIMIT)
		stack_align = RV_ALIGN_LIMIT;
	*stack_cursor = rv_round_up(*stack_cursor, stack_align);

	/* Each remaining word takes one slot. */
	for (word_number = first_word;
	     word_number < words;
	     word_number++) {
		word_size = size - word_number * RV_SLOT_BYTES;
		if (word_size > RV_SLOT_BYTES)
			word_size = RV_SLOT_BYTES;

		loc->parts[loc->part_count].reg = CG_REG_NONE;
		loc->parts[loc->part_count].value_offset = word_number * RV_SLOT_BYTES;
		loc->parts[loc->part_count].size = (unsigned)word_size;
		loc->parts[loc->part_count].is_float = 0;
		loc->parts[loc->part_count].type = rv_int_type_for_size(word_size);
		loc->parts[loc->part_count].stack_offset = *stack_cursor + (word_number - first_word) * RV_SLOT_BYTES;
		loc->part_count++;
	}

	/* The stack takes the words as whole slots. */
	loc->stack_size = (words - first_word) * RV_SLOT_BYTES;
	*stack_cursor += loc->stack_size;
}

/* Lists the callee-saved registers the function uses, in register order. */
static unsigned
rv_callee_saved_list(
	const struct cg_func *func,
	cg_reg *list)
{
	unsigned count;
	cg_reg reg;

	/* The allocation set one bit per callee-saved register it used, numbered by register. */
	count = 0;
	for (reg = 1;
	     reg < 64;
	     reg++) {
		if ((func->used_callee_saved & ((uint64_t)1 << reg)) == 0)
			continue;

		if (count >= RV_SAVED_LIMIT)
			zc_internal_error(__FILE__, __LINE__, "more callee-saved registers than the target has");

		list[count] = reg;
		count++;
	}

	/* Succeeded: how many there are. */
	return count;
}

/* Returns the size of the outgoing argument area of the function's calls. */
static uint64_t
rv_outgoing_area(
	const struct cg_func *func)
{
	const struct cg_block *block;
	const struct cg_inst *inst;
	uint32_t block_number;
	uint32_t inst_number;
	uint64_t area;
	uint64_t bytes;

	/* Every call carries the stack bytes of its arguments in its packed operand, above the register counts. */
	area = 0;
	for (block_number = 0;
	     block_number < cg_block_count(func);
	     block_number++) {
		block = cg_block_at(func, block_number);

		for (inst_number = 0;
		     inst_number < cg_inst_count(block);
		     inst_number++) {
			inst = cg_inst_at(block, inst_number);

			if (inst->opcode != RV_CALL && inst->opcode != RV_CALLR)
				continue;

			bytes = (uint64_t)inst->op[1].u.imm >> 8;
			if (bytes > area)
				area = bytes;
		}
	}

	/* Succeeded: the largest of them. */
	return area;
}

/*
 * Inserts the prologue: reserve the frame, save ra, s0 and the callee-saved registers, set s0.
 *
 * The first step lowers sp by the link pair and the save area; the frame register is then the entry sp, and the rest of the frame is taken in one step (through t4 when it does not fit an immediate).
 */
static void
rv_insert_prologue(
	struct cg_func *func,
	const cg_reg *saved,
	unsigned saved_count,
	uint64_t frame_size,
	uint64_t vararg_size)
{
	struct cg_block *block;
	uint32_t position;
	uint64_t link_size;
	uint64_t rest;
	unsigned saved_number;
	uint32_t opcode;
	int64_t disp;

	block = cg_block_at(func, 0);
	position = 0;
	link_size = vararg_size + RV_LINK_BYTES;

	/* Opens the frame down to the saved pair, and saves ra and the caller's s0 there (rv_saved_ra_offset names this place of ra). */
	rv_put_addi(block, &position, RV_SP, RV_SP, 0 - (int64_t)link_size);
	rv_put_memory(block, &position, RV_SD, RV_RA, RV_SP, 8);
	rv_put_memory(block, &position, RV_SD, RV_S0, RV_SP, 0);

	/* Makes s0 the stack pointer of the entry. */
	rv_put_addi(block, &position, RV_S0, RV_SP, (int64_t)link_size);

	/* Takes the rest of the frame: one addi when it fits, otherwise through t4. */
	rest = frame_size - link_size;
	if (rest > 0 && rest <= 2048) {
		rv_put_addi(block, &position, RV_SP, RV_SP, 0 - (int64_t)rest);
	} else if (rest > 0) {
		rv_put_constant(block, &position, RV_T4, (int64_t)rest);
		rv_put_add(block, &position, RV_SUB, RV_SP, RV_SP, RV_T4);
	}

	/* Saves each callee-saved register below the saved pair. */
	for (saved_number = 0;
	     saved_number < saved_count;
	     saved_number++) {
		disp = 0 - (int64_t)(vararg_size + 24 + (uint64_t)saved_number * RV_SLOT_BYTES);
		opcode = RV_SD;
		if (saved[saved_number] >= RV_F0)
			opcode = RV_FSD;

		rv_put_memory(block, &position, opcode, saved[saved_number], RV_S0, disp);
	}
}

/*
 * Inserts an epilogue before every return: restore the callee-saved registers, return sp to the saved pair through s0 (which survives alloca), reload ra and s0 and drop the pair.
 */
static void
rv_insert_epilogues(
	struct cg_func *func,
	const cg_reg *saved,
	unsigned saved_count,
	uint64_t vararg_size)
{
	struct cg_block *block;
	uint32_t block_number;
	uint32_t position;
	uint64_t link_size;
	unsigned saved_number;
	uint32_t opcode;
	int64_t disp;

	link_size = vararg_size + RV_LINK_BYTES;

	/* Visits every block; a return is the instruction whose opcode is RV_RET. */
	for (block_number = 0;
	     block_number < cg_block_count(func);
	     block_number++) {
		block = cg_block_at(func, block_number);

		for (position = 0;
		     position < cg_inst_count(block);
		     position++) {
			if (cg_inst_at(block, position)->opcode != RV_RET)
				continue;

			/* Restores the callee-saved registers from below s0. */
			for (saved_number = 0;
			     saved_number < saved_count;
			     saved_number++) {
				disp = 0 - (int64_t)(vararg_size + 24 + (uint64_t)saved_number * RV_SLOT_BYTES);
				opcode = RV_LD;
				if (saved[saved_number] >= RV_F0)
					opcode = RV_FLD;

				rv_put_memory(block, &position, opcode, saved[saved_number], RV_S0, disp);
			}

			/* Returns sp to the saved pair, reloads ra and the caller's s0, and drops the pair. */
			rv_put_addi(block, &position, RV_SP, RV_S0, 0 - (int64_t)link_size);
			rv_put_memory(block, &position, RV_LD, RV_RA, RV_SP, 8);
			rv_put_memory(block, &position, RV_LD, RV_S0, RV_SP, 0);
			rv_put_addi(block, &position, RV_SP, RV_SP, (int64_t)link_size);

			/* The return itself is now at position; the loop moves on past it. */
		}
	}
}

/*
 * Inverts each conditional branch whose target is the following block: "b<cond> next; j other" becomes "b<!cond> other; j next".
 *
 * The writer leaves out a jump to the following block, so that block is then reached by falling through, not by a taken branch followed by a second jump.  The two blocks reached are the same as before, so the flow the allocator used still holds.
 */
static void
rv_prefer_fallthrough(
	struct cg_func *func)
{
	struct cg_block *block;
	struct cg_inst *branch;
	struct cg_inst *jump;
	uint32_t block_count;
	uint32_t block_number;
	uint32_t inst_count;
	uint32_t next_block;
	uint32_t other_block;
	unsigned cond;
	unsigned inverse;

	/* Visits every block; only its last two instructions matter. */
	block_count = cg_block_count(func);
	for (block_number = 0;
	     block_number < block_count;
	     block_number++) {
		block = cg_block_at(func, block_number);

		/* A block with a single instruction has no branch before its jump. */
		inst_count = cg_inst_count(block);
		if (inst_count < 2)
			continue;

		/* Only a conditional branch followed by a jump offers two ways to lay out the successors. */
		branch = cg_inst_at(block, inst_count - 2);
		jump = cg_inst_at(block, inst_count - 1);
		if (branch->opcode != RV_BCC || jump->opcode != RV_J)
			continue;

		/* A branch that does not go to the following block already leaves the fall through to the jump. */
		next_block = block_number + 1;
		if (branch->op[3].u.block != next_block)
			continue;

		/* A jump that also goes to the following block is left out already, so nothing is gained. */
		other_block = jump->op[0].u.block;
		if (other_block == next_block)
			continue;

		/* Branches to the other block on the opposite condition and lets the following block be reached by the jump that is left out. */
		cond = (unsigned)branch->op[0].u.imm;
		inverse = rv_inverse_condition(cond);
		branch->op[0].u.imm = (int64_t)inverse;
		branch->op[3].u.block = other_block;
		jump->op[0].u.block = next_block;
	}
}

/*
 * Rewrites slot accesses whose offsets an instruction cannot hold through t4.
 *
 * A memory operand on s0 whose displacement is out of the 12-bit range gets lui and add in front of it that form the address in t4; a slot address is turned into addi (or a constant and an add).
 */
static void
rv_fix_large_offsets(
	struct cg_func *func)
{
	struct cg_block *block;
	struct cg_inst *inst;
	uint32_t block_number;
	uint32_t position;
	unsigned operand_number;
	int64_t high;
	int64_t low;
	int64_t offset;
	cg_reg dest;

	for (block_number = 0;
	     block_number < cg_block_count(func);
	     block_number++) {
		block = cg_block_at(func, block_number);

		for (position = 0;
		     position < cg_inst_count(block);
		     position++) {
			inst = cg_inst_at(block, position);

			/* The address of a slot is s0 plus the offset: addi when it fits, otherwise the offset is built in t4 and added. */
			if (inst->opcode == RV_SLOTADDR) {
				dest = inst->op[0].u.reg;
				offset = inst->op[1].u.mem.disp;

				if (rv_offset_fits(offset)) {
					inst->opcode = RV_ADDI;
					inst->operand_count = 3;
					inst->op[1] = cg_opd_reg(RV_S0, 8);
					inst->op[2] = cg_opd_imm(offset, 8);
				} else {
					inst->opcode = RV_LI;
					inst->operand_count = 2;
					inst->op[0] = cg_opd_reg(RV_T4, 8);
					inst->op[1] = cg_opd_imm(offset, 8);
					position++;
					rv_put_add(block, &position, RV_ADD, dest, RV_S0, RV_T4);
					position--;
				}

				continue;
			}

			/* A memory operand on s0 that cannot hold its displacement. */
			for (operand_number = 0;
			     operand_number < inst->operand_count;
			     operand_number++) {
				if (inst->op[operand_number].kind != CG_OPD_MEM)
					continue;

				if (inst->op[operand_number].u.mem.slot >= 0 || inst->op[operand_number].u.mem.base != RV_S0)
					continue;

				offset = inst->op[operand_number].u.mem.disp;
				if (rv_offset_fits(offset))
					continue;

				/* Forms s0 + (offset - low) in t4 and keeps the low 12 bits in the instruction. */
				rv_split_offset(offset, &high, &low);
				inst->op[operand_number].u.mem.base = RV_T4;
				inst->op[operand_number].u.mem.disp = low;

				/* The instruction moves down by the two inserted ones. */
				inst = cg_insert(block, position, RV_LUI, 2, NULL);
				inst->op[0] = cg_opd_reg(RV_T4, 8);
				inst->op[1] = cg_opd_imm(high, 8);
				inst = cg_insert(block, position + 1, RV_ADD, 3, NULL);
				inst->op[0] = cg_opd_reg(RV_T4, 8);
				inst->op[1] = cg_opd_reg(RV_T4, 8);
				inst->op[2] = cg_opd_reg(RV_S0, 8);
				position += 2;
				break;
			}
		}
	}
}

/*
 * Rewrites alloca addresses above the outgoing argument area.
 *
 * Dynamic allocation moves sp down, and the new object sits above the area a call's stack arguments use.
 */
static void
rv_resolve_alloca(
	struct cg_func *func,
	uint64_t outgoing)
{
	struct cg_block *block;
	struct cg_inst *inst;
	uint32_t block_number;
	uint32_t position;
	cg_reg dest;

	for (block_number = 0;
	     block_number < cg_block_count(func);
	     block_number++) {
		block = cg_block_at(func, block_number);

		for (position = 0;
		     position < cg_inst_count(block);
		     position++) {
			inst = cg_inst_at(block, position);
			if (inst->opcode != RV_ALLOCA_ADDR)
				continue;

			dest = inst->op[0].u.reg;

			if (outgoing <= (uint64_t)RV_IMM12_MAX) {
				/* The area size fits an immediate. */
				inst->opcode = RV_ADDI;
				inst->operand_count = 3;
				inst->op[1] = cg_opd_reg(RV_SP, 8);
				inst->op[2] = cg_opd_imm((int64_t)outgoing, 8);
			} else {
				/* The area size goes through t4. */
				inst->opcode = RV_LI;
				inst->operand_count = 2;
				inst->op[0] = cg_opd_reg(RV_T4, 8);
				inst->op[1] = cg_opd_imm((int64_t)outgoing, 8);
				position++;
				rv_put_add(block, &position, RV_ADD, dest, RV_SP, RV_T4);
				position--;
			}
		}
	}
}

/* Rounds value up to a multiple of align (a power of two, or 1). */
static uint64_t
rv_round_up(
	uint64_t value,
	uint64_t align)
{
	uint64_t rounded;

	/* The shared helper does the arithmetic and checks the alignment. */
	rounded = cg_align_up(value, align);

	/* Succeeded: the next multiple. */
	return rounded;
}

/* Returns the smallest integer type that holds size bytes (1 to 8). */
static enum ir_type
rv_int_type_for_size(
	uint64_t size)
{
	/* A part of a value is 1 to 8 bytes; an odd size takes the type that covers it. */
	if (size <= 1)
		return IR_I8;
	if (size <= 2)
		return IR_I16;
	if (size <= 4)
		return IR_I32;
	return IR_I64;
}

/*
 * Places one argument or result by the lp64d rules.
 *
 * Scalars take the next register of their kind; an aggregate that flattens takes floating registers when enough of both kinds are left; every other aggregate of at most 2*XLEN travels in integer registers, and a larger one by reference.
 */
static void
rv_place_value(
	struct rv_call_layout *layout,
	struct rv_arg_loc *loc,
	enum ir_type type,
	const struct ir_agg *agg,
	int variadic,
	unsigned *next_gp,
	unsigned *next_fp,
	uint64_t *stack_cursor,
	int *stack_only)
{
	struct rv_part flat[2];
	unsigned flat_count;
	unsigned flat_float;
	unsigned flat_integer;
	unsigned part_number;
	unsigned size;
	int flattened;

	memset(loc, 0, sizeof(*loc));
	flat_count = 0;

	switch (type) {
	case IR_I8:
	case IR_I16:
	case IR_I32:
	case IR_I64:
		/* An integer takes one integer register or one stack slot. */
		size = ir_type_size(type);
		rv_place_integer(layout, loc, size, rv_natural_align(type), variadic, next_gp, stack_cursor, stack_only);
		loc->parts[0].type = type;
		break;

	case IR_F32:
	case IR_F64:
		size = ir_type_size(type);
		if (!variadic && *next_fp < RV_ARG_REG_COUNT) {
			/* A named floating value takes the next floating register while one is left. */
			loc->parts[0].reg = rv_fp_registers[*next_fp];
			loc->parts[0].value_offset = 0;
			loc->parts[0].size = size;
			loc->parts[0].is_float = 1;
			loc->parts[0].type = type;
			loc->part_count = 1;
			(*next_fp)++;
			layout->fp_used = *next_fp;
		} else {
			/* Otherwise it travels like an integer of its size, with its own type kept so the lowering knows what the bits are. */
			rv_place_integer(layout, loc, size, rv_natural_align(type), variadic, next_gp, stack_cursor, stack_only);
			loc->parts[0].type = type;
		}
		break;

	case IR_F128:
		/* A binary128 value is a 2*XLEN scalar: a pair of integer registers. */
		rv_place_integer(layout, loc, 16, 16, variadic, next_gp, stack_cursor, stack_only);
		break;

	case IR_BLK:
		if (agg == NULL)
			zc_internal_error(__FILE__, __LINE__, "aggregate without a layout");

		/* An empty aggregate (a compiler extension) is ignored. */
		if (agg->size == 0)
			break;

		/* A named aggregate of one or two floating leaves, or one floating and one integer leaf, uses floating registers when enough of each kind are left. */
		flattened = 0;
		if (!variadic)
			flattened = rv_flatten_agg(agg, flat, &flat_count);

		if (flattened) {
			flat_float = 0;
			flat_integer = 0;
			for (part_number = 0;
			     part_number < flat_count;
			     part_number++) {
				if (flat[part_number].is_float)
					flat_float++;
				else
					flat_integer++;
			}

			if (*next_fp + flat_float <= RV_ARG_REG_COUNT && *next_gp + flat_integer <= RV_ARG_REG_COUNT) {
				rv_place_float_struct(layout, loc, flat, flat_count, next_gp, next_fp);
				break;
			}
		}

		if (agg->size > RV_VALUE_BYTE_LIMIT) {
			/* Larger than 2*XLEN: the caller makes a copy and an address travels like an integer. */
			rv_place_integer(layout, loc, RV_SLOT_BYTES, RV_SLOT_BYTES, variadic, next_gp, stack_cursor, stack_only);
			loc->by_reference = 1;
			loc->parts[0].type = IR_I64;
		} else {
			/* Up to 2*XLEN: the bytes travel in one or two integer registers, as they are in memory. */
			rv_place_integer(layout, loc, agg->size, agg->abi_align, variadic, next_gp, stack_cursor, stack_only);
		}
		break;

	default:
		/* The 80-bit format does not exist on this target and void is no value. */
		zc_internal_error(__FILE__, __LINE__, "type cannot be passed");
		break;
	}
}

/* Returns the size of the variadic register save area the function keeps below s0: RV_SAVE_AREA_BYTES, or 0 without one. */
static uint64_t
rv_save_area_size(
	const struct cg_func *func)
{
	if ((func->target_flags & RV_FUNC_SAVE_AREA) != 0)
		return RV_SAVE_AREA_BYTES;

	/* The function is not variadic. */
	return 0;
}

/*
 * Returns the offset from s0 of the saved ra: the prologue opens the frame by
 * the save area and the link pair and stores ra 8 bytes above the new sp.
 */
int64_t
rv_saved_ra_offset(
	const struct cg_func *func)
{
	return 8 - (int64_t)(rv_save_area_size(func) + RV_LINK_BYTES);
}

/*
 * Splits an offset into the part lui supplies and the signed 12 bits the instruction holds.
 *
 * high is the 20-bit lui field (the offset less low, divided by 4096, in 20 bits); low is in [-2048, 2047].
 */
static void
rv_split_offset(
	int64_t offset,
	int64_t *high,
	int64_t *low)
{
	int64_t low_part;
	int64_t high_part;

	/* The low 12 bits as a signed number. */
	low_part = (int64_t)((uint64_t)offset & 0xFFF);
	if (low_part >= 2048)
		low_part -= 4096;

	/* What is left is a multiple of 4096 that lui must produce; it must fit the field. */
	high_part = (offset - low_part) / 4096;
	if (high_part < -524288 || high_part > 524287)
		zc_internal_error(__FILE__, __LINE__, "frame offset out of reach of lui");

	*low = low_part;
	*high = (int64_t)((uint64_t)high_part & 0xFFFFF);
}

/* Tells whether an offset fits the signed 12-bit immediate of an instruction. */
static int
rv_offset_fits(
	int64_t offset)
{
	/* The immediate is a signed 12-bit number. */
	if (offset < RV_IMM12_MIN || offset > RV_IMM12_MAX)
		return 0;

	/* It fits. */
	return 1;
}

/* Inserts addi dest, source, immediate at position and moves position past it. */
static void
rv_put_addi(
	struct cg_block *block,
	uint32_t *position,
	cg_reg dest,
	cg_reg source,
	int64_t immediate)
{
	struct cg_inst *inst;

	inst = cg_insert(block, *position, RV_ADDI, 3, NULL);
	inst->op[0] = cg_opd_reg(dest, 8);
	inst->op[1] = cg_opd_reg(source, 8);
	inst->op[2] = cg_opd_imm(immediate, 8);
	(*position)++;
}

/* Inserts a load or store of reg at base + disp (opcode says which) at position and moves position past it. */
static void
rv_put_memory(
	struct cg_block *block,
	uint32_t *position,
	uint32_t opcode,
	cg_reg reg,
	cg_reg base,
	int64_t disp)
{
	struct cg_inst *inst;

	inst = cg_insert(block, *position, opcode, 2, NULL);

	if (opcode == RV_LD || opcode == RV_FLD) {
		/* A load names the destination first. */
		inst->op[0] = cg_opd_reg(reg, 8);
		inst->op[1] = cg_opd_mem(base, CG_REG_NONE, 1, disp, 8);
	} else {
		/* A store names the memory first. */
		inst->op[0] = cg_opd_mem(base, CG_REG_NONE, 1, disp, 8);
		inst->op[1] = cg_opd_reg(reg, 8);
	}

	(*position)++;
}

/* Inserts li dest, value at position and moves position past it. */
static void
rv_put_constant(
	struct cg_block *block,
	uint32_t *position,
	cg_reg dest,
	int64_t value)
{
	struct cg_inst *inst;

	inst = cg_insert(block, *position, RV_LI, 2, NULL);
	inst->op[0] = cg_opd_reg(dest, 8);
	inst->op[1] = cg_opd_imm(value, 8);
	(*position)++;
}

/* Inserts a three-register instruction (opcode) dest = left op right at position and moves position past it. */
static void
rv_put_add(
	struct cg_block *block,
	uint32_t *position,
	uint32_t opcode,
	cg_reg dest,
	cg_reg left,
	cg_reg right)
{
	struct cg_inst *inst;

	inst = cg_insert(block, *position, opcode, 3, NULL);
	inst->op[0] = cg_opd_reg(dest, 8);
	inst->op[1] = cg_opd_reg(left, 8);
	inst->op[2] = cg_opd_reg(right, 8);
	(*position)++;
}
