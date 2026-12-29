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
 * argument area at rsp.  The saves are moves into the reserved frame, or, with
 * the push-saves pass, pushes right after rbp; either way they sit at the same
 * places.
 *
 * Procedure referenced: [X64] 1.0, 3.2.3 "Parameter Passing" (classification).
 *
 * The Microsoft x64 convention (x64_layout_call_ms and the frame of a
 * function that uses it) follows the Microsoft documents "x64 calling
 * convention" and "x64 ABI conventions" and the x64 part of the UEFI specification.
 */

#include <string.h>
#include <stdint.h>

#include "lib/zc.h"
#include "lib/zc_target.h"
#include "ir/ir.h"
#include "cg/cg.h"
#include "as/as.h"
#include "x86_64/x64.h"

/* How many general registers the arguments of a call can take. */
#define X64_ARG_GP_COUNT	6U

/* How many vector registers the arguments of a call can take. */
#define X64_ARG_SSE_COUNT	8U

/* The most registers a function can save in its prologue: rbx and r12 to r15, and rsi and rdi in the Microsoft convention. */
#define X64_CALLEE_SAVED_MAX	7U

/* How many argument slots the Microsoft convention keeps in registers. */
#define X64_MS_REGISTER_SLOTS	4U

/* The bytes of shadow space the caller reserves above the return address in the Microsoft convention. */
#define X64_MS_SHADOW_BYTES	32U

/* The first and last vector register the Microsoft convention makes the callee keep, and the bytes of their save area. */
#define X64_MS_FIRST_SAVED_XMM	6U
#define X64_MS_SAVED_XMM_COUNT	10U
#define X64_MS_XMM_SAVE_BYTES	(16U * X64_MS_SAVED_XMM_COUNT)

/* The general registers that carry the first four slots in the Microsoft convention. */
static const cg_reg x64_ms_gp_registers[X64_MS_REGISTER_SLOTS] = {
	X64_RCX, X64_RDX, X64_R8, X64_R9
};

/* The vector registers that carry the first four slots in the Microsoft convention. */
static const cg_reg x64_ms_sse_registers[X64_MS_REGISTER_SLOTS] = {
	X64_XMM0, X64_XMM1, X64_XMM2, X64_XMM3
};

/* The general registers that carry arguments, in the order the psABI hands them out. */
static const cg_reg x64_argument_gp_registers[X64_ARG_GP_COUNT] = {
	X64_RDI, X64_RSI, X64_RDX, X64_RCX, X64_R8, X64_R9
};

/* The vector registers that carry arguments, in order. */
static const cg_reg x64_argument_sse_registers[X64_ARG_SSE_COUNT] = {
	X64_XMM0, X64_XMM1, X64_XMM2, X64_XMM3, X64_XMM4, X64_XMM5, X64_XMM6, X64_XMM7
};

/* The general registers that carry a returned value, in order. */
static const cg_reg x64_return_gp_registers[2] = {
	X64_RAX, X64_RDX
};

/* The vector registers that carry a returned value, in order. */
static const cg_reg x64_return_sse_registers[2] = {
	X64_XMM0, X64_XMM1
};

static enum x64_class x64_merge_class(enum x64_class left, enum x64_class right);
static void x64_post_merge(struct x64_classification *out, uint64_t size);
static unsigned x64_natural_align(enum ir_type type);
static void x64_place_on_stack(struct x64_call_layout *layout, struct x64_arg_loc *loc, uint64_t size, unsigned align, uint64_t *stack_cursor);
static void x64_set_memory(struct x64_classification *out);
static enum x64_class x64_leaf_class(enum ir_type type, uint64_t eightbyte_in_leaf);
static void x64_count_classes(const struct x64_classification *classification, unsigned *gp_needed, unsigned *sse_needed);
static void x64_place_in_registers(struct x64_arg_loc *loc, const struct x64_classification *classification, uint64_t size, const cg_reg *gp_registers, unsigned *gp_next, const cg_reg *sse_registers, unsigned *sse_next);
static void x64_classify_complex(const struct ir_agg *agg, struct x64_classification *out);
static unsigned x64_callee_saved_list(const struct cg_func *func, cg_reg *list);
static uint64_t x64_layout_slots(struct cg_func *func, uint64_t save_bytes);
static uint64_t x64_outgoing_area(const struct cg_func *func);
static int x64_allocates_stack(const struct cg_func *func);
static void x64_insert_prologue(struct cg_func *func, const cg_reg *saved, unsigned saved_count, uint64_t frame_size, uint64_t xmm_depth, int push_saves);
static void x64_insert_epilogues(struct cg_func *func, const cg_reg *saved, unsigned saved_count, uint64_t xmm_depth, int push_saves, int keeps_rsp);
static int x64_ms_is_integer_aggregate(const struct ir_agg *agg);
static void x64_ms_place_slot(struct x64_call_layout *layout, struct x64_arg_loc *loc, unsigned slot, unsigned size, int is_sse);
static void x64_resolve_slots(struct cg_func *func, uint64_t outgoing);

/*
 * Classifies a scalar of type: INTEGER for I8 to I64, SSE for F32 and F64, X87 and X87UP for F80, no eightbyte for VOID.
 */
void
x64_classify_scalar(
	enum ir_type type,
	struct x64_classification *out)
{
	/* Starts from the classification of nothing: no eightbyte and no class in use. */
	memset(out, 0, sizeof(*out));
	out->classes[0] = X64_CLASS_NO_CLASS;
	out->classes[1] = X64_CLASS_NO_CLASS;

	/* Picks the classes the psABI gives the basic type. */
	switch (type) {
	case IR_VOID:
		/* A void value has no eightbyte, so nothing travels. */
		break;
	case IR_I8:
	case IR_I16:
	case IR_I32:
	case IR_I64:
		/* An integer fits one general register. */
		out->eightbyte_count = 1;
		out->classes[0] = X64_CLASS_INTEGER;
		break;
	case IR_F32:
	case IR_F64:
		/* A float or a double fits the low part of one vector register. */
		out->eightbyte_count = 1;
		out->classes[0] = X64_CLASS_SSE;
		break;
	case IR_F80:
		/* The 64-bit mantissa is X87 and the exponent with its padding is X87UP. */
		out->eightbyte_count = 2;
		out->classes[0] = X64_CLASS_X87;
		out->classes[1] = X64_CLASS_X87UP;
		out->is_x87 = 1;
		break;
	default:
		/* An aggregate goes through x64_classify_agg, and this target has no 128-bit float. */
		zc_internal_error(__FILE__, __LINE__, "type has no scalar class");
		break;
	}
}

/*
 * Classifies an aggregate by its leaves with the eightbyte merge rules of the AMD64 psABI (parameter passing, classification).
 *
 * An aggregate in MEMORY has no eightbyte, both classes MEMORY and in_memory set.
 * An eightbyte that holds no leaf stays NO_CLASS and takes no register.
 */
void
x64_classify_agg(
	const struct ir_agg *agg,
	struct x64_classification *out)
{
	const struct ir_agg_leaf *leaf;
	unsigned leaf_number;
	unsigned natural;
	unsigned leaf_size;
	uint64_t eightbyte_count;
	uint64_t first_eightbyte;
	uint64_t last_eightbyte;
	uint64_t index;
	enum x64_class leaf_class;

	/* Starts from the classification of nothing: no eightbyte and no class in use. */
	memset(out, 0, sizeof(*out));
	out->classes[0] = X64_CLASS_NO_CLASS;
	out->classes[1] = X64_CLASS_NO_CLASS;

	/* Hands a C99 complex value to its own rules. */
	if ((agg->flags & IR_AGG_COMPLEX) != 0) {
		x64_classify_complex(agg, out);
		return;
	}

	/* Puts an aggregate larger than two eightbytes in memory, since this target has no vector types. */
	if (agg->size > 16) {
		x64_set_memory(out);
		return;
	}

	/* An aggregate of size zero takes no eightbytes and no registers. */
	if (agg->size == 0) {
		out->eightbyte_count = 0;
		return;
	}

	/* A front end that sends a small aggregate with nothing in it has made a mistake. */
	if (agg->leaf_count == 0)
		zc_internal_error(__FILE__, __LINE__, "small aggregate without leaves");

	/* Prepares one class per eightbyte, all NO_CLASS. */
	eightbyte_count = (agg->size + 7) / 8;
	out->eightbyte_count = (unsigned)eightbyte_count;

	/* Merges the class of every leaf into the eightbytes it covers. */
	for (leaf_number = 0;
	     leaf_number < agg->leaf_count;
	     leaf_number++) {
		leaf = &agg->leaves[leaf_number];

		/* A bit-field is INTEGER in the eightbytes its bits touch, wherever its unit lies (the psABI never sees it as a misaligned scalar). */
		if (leaf->bit_bytes != 0) {
			first_eightbyte = leaf->offset / 8;
			last_eightbyte = (leaf->offset + leaf->bit_bytes - 1) / 8;
			if (last_eightbyte >= eightbyte_count)
				zc_internal_error(__FILE__, __LINE__, "leaf outside its aggregate");

			for (index = first_eightbyte;
			     index <= last_eightbyte;
			     index++)
				out->classes[index] = x64_merge_class(out->classes[index], X64_CLASS_INTEGER);

			continue;
		}

		/* A leaf that is not at a multiple of its own alignment puts the whole aggregate in memory. */
		natural = x64_natural_align(leaf->type);
		if ((leaf->offset % natural) != 0) {
			x64_set_memory(out);
			return;
		}

		/* Finds the first and last eightbyte the leaf covers. */
		leaf_size = ir_type_size(leaf->type);
		first_eightbyte = leaf->offset / 8;
		last_eightbyte = (leaf->offset + leaf_size - 1) / 8;
		if (last_eightbyte >= eightbyte_count)
			zc_internal_error(__FILE__, __LINE__, "leaf outside its aggregate");

		/* Merges the class the leaf has in each eightbyte it covers. */
		for (index = first_eightbyte;
		     index <= last_eightbyte;
		     index++) {
			leaf_class = x64_leaf_class(leaf->type, index - first_eightbyte);
			out->classes[index] = x64_merge_class(out->classes[index], leaf_class);
		}
	}

	/* Applies the clean-up that may still send the aggregate to memory. */
	x64_post_merge(out, agg->size);
}

/*
 * Places the arguments and the return value of a call or of a function's parameters in registers and on the stack.
 *
 * A value in registers is wholly in registers: when the registers that remain
 * cannot hold every eightbyte of an argument, it goes on the stack and the
 * registers stay free for the next argument.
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
	struct x64_classification classification;
	struct x64_arg_loc *loc;
	const struct ir_agg *agg;
	uint64_t size;
	unsigned align;
	unsigned arg_number;
	unsigned gp_next;
	unsigned sse_next;
	unsigned gp_needed;
	unsigned sse_needed;
	unsigned ret_gp_next;
	unsigned ret_sse_next;
	uint64_t stack_cursor;
	int fits;

	/* Starts from an empty layout. */
	memset(layout, 0, sizeof(*layout));
	layout->arg_count = count;
	gp_next = 0;
	sse_next = 0;
	stack_cursor = 0;

	/* Gives the arguments their places, in the arena of the caller. */
	if (count > 0)
		layout->args = zc_arena_alloc(arena, (size_t)count * sizeof(struct x64_arg_loc), 8);

	/* Classifies the return value and decides where it comes back. */
	if (ret_type != IR_VOID) {
		if (ret_type == IR_BLK) {
			x64_classify_agg(ret_agg, &classification);
			size = ret_agg->size;
		} else {
			x64_classify_scalar(ret_type, &classification);
			size = ir_type_size(ret_type);
		}

		if (classification.in_memory) {
			/* The caller passes the address of the result as the first argument, in rdi. */
			layout->ret.by_hidden_pointer = 1;
			gp_next = 1;
		} else if (classification.is_x87) {
			/* A long double comes back in st(0). */
			layout->ret.in_x87 = 1;
		} else if (classification.is_complex_x87) {
			/* A long double _Complex comes back in st(0) and st(1). */
			layout->ret.in_x87_pair = 1;
		} else {
			/* The eightbytes come back in rax, rdx and xmm0, xmm1, each sequence in order. */
			ret_gp_next = 0;
			ret_sse_next = 0;
			x64_place_in_registers(&layout->ret, &classification, size, x64_return_gp_registers, &ret_gp_next, x64_return_sse_registers, &ret_sse_next);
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

		/* Classifies the argument and finds its size and alignment in memory. */
		if (types[arg_number] == IR_BLK) {
			agg = aggs[arg_number];
			x64_classify_agg(agg, &classification);
			size = agg->size;
			align = agg->abi_align;
		} else {
			x64_classify_scalar(types[arg_number], &classification);
			size = ir_type_size(types[arg_number]);
			align = size;
		}

		/* MEMORY, and X87 and COMPLEX_X87 which the passing rules also put in memory, go on the stack. */
		if (classification.in_memory || classification.is_x87 || classification.is_complex_x87) {
			x64_place_on_stack(layout, loc, size, align, &stack_cursor);
			continue;
		}

		/* Counts the registers the eightbytes need and whether the ones left are enough for all of them. */
		x64_count_classes(&classification, &gp_needed, &sse_needed);
		fits = 1;
		if (gp_next + gp_needed > X64_ARG_GP_COUNT)
			fits = 0;
		if (sse_next + sse_needed > X64_ARG_SSE_COUNT)
			fits = 0;

		/* Sends the whole argument to the stack when one eightbyte would have no register. */
		if (!fits) {
			x64_place_on_stack(layout, loc, size, align, &stack_cursor);
			continue;
		}

		/* Takes the next registers of each kind. */
		x64_place_in_registers(loc, &classification, size, x64_argument_gp_registers, &gp_next, x64_argument_sse_registers, &sse_next);
	}

	/* Reports how many registers of each kind the arguments used. */
	layout->gp_used = gp_next;
	layout->sse_used = sse_next;
}

/*
 * Places the arguments and the return value of a call or of a function's parameters by the Microsoft x64 convention.
 *
 * Slot n is the nth argument, counted after the hidden result pointer when there is one.  Slots 0 to 3 are rcx, rdx, r8 and r9
 * (xmm0 to xmm3 for a float or double, by position and not by kind); slot n from 4 is at 8 * n above rsp at the call, which is
 * above the 32 bytes of shadow space the caller always reserves.  An aggregate of 1, 2, 4 or 8 bytes is an integer of that size;
 * any other aggregate is passed by the address of a copy.  A float or double from fixed_count on is also put in the integer
 * register of its slot.
 *
 * Procedure referenced: Microsoft "x64 calling convention" (parameter passing, return values, varargs).
 */
void
x64_layout_call_ms(
	unsigned count,
	const enum ir_type *types,
	const struct ir_agg *const *aggs,
	unsigned fixed_count,
	enum ir_type ret_type,
	const struct ir_agg *ret_agg,
	struct zc_arena *arena,
	struct x64_call_layout *layout)
{
	struct x64_arg_loc *loc;
	struct x64_part *part;
	const struct ir_agg *agg;
	unsigned arg_number;
	unsigned first_slot;
	unsigned slot;
	unsigned size;
	unsigned slot_count;

	/* Starts from an empty layout. */
	memset(layout, 0, sizeof(*layout));
	layout->arg_count = count;
	first_slot = 0;

	/* Gives the arguments their places, in the arena of the caller. */
	if (count > 0)
		layout->args = zc_arena_alloc(arena, (size_t)count * sizeof(struct x64_arg_loc), 8);

	for (arg_number = 0;
	     arg_number < count;
	     arg_number++)
		memset(&layout->args[arg_number], 0, sizeof(struct x64_arg_loc));

	/* Decides where the result comes back. */
	if (ret_type == IR_BLK) {
		if (x64_ms_is_integer_aggregate(ret_agg)) {
			/* An aggregate of 1, 2, 4 or 8 bytes comes back in rax whatever its members are. */
			part = &layout->ret.parts[0];
			part->reg = X64_RAX;
			part->value_offset = 0;
			part->size = (unsigned)ret_agg->size;
			part->is_sse = 0;
			layout->ret.part_count = 1;
		} else {
			/* Any other aggregate is written where rcx points, the first slot, and rax returns that address. */
			layout->ret.by_hidden_pointer = 1;
			first_slot = 1;
			layout->gp_mask |= 1U;
		}
	} else if (ret_type == IR_F32 || ret_type == IR_F64) {
		/* A float or double comes back in xmm0. */
		part = &layout->ret.parts[0];
		part->reg = X64_XMM0;
		part->value_offset = 0;
		part->size = ir_type_size(ret_type);
		part->is_sse = 1;
		layout->ret.part_count = 1;
	} else if (ret_type == IR_F80) {
		/* The front end refuses long double in a function of this convention. */
		zc_internal_error(__FILE__, __LINE__, "long double in a Microsoft x64 result");
	} else if (ret_type != IR_VOID) {
		/* An integer or pointer comes back in rax. */
		part = &layout->ret.parts[0];
		part->reg = X64_RAX;
		part->value_offset = 0;
		part->size = ir_type_size(ret_type);
		part->is_sse = 0;
		layout->ret.part_count = 1;
	}

	/* Places the arguments from left to right, one slot each. */
	for (arg_number = 0;
	     arg_number < count;
	     arg_number++) {
		loc = &layout->args[arg_number];
		slot = first_slot + arg_number;

		if (types[arg_number] == IR_VOID)
			zc_internal_error(__FILE__, __LINE__, "void argument");

		if (types[arg_number] == IR_F80)
			zc_internal_error(__FILE__, __LINE__, "long double in a Microsoft x64 argument");

		if (types[arg_number] == IR_BLK) {
			agg = aggs[arg_number];
			if (x64_ms_is_integer_aggregate(agg)) {
				/* A small aggregate is an integer of its own size. */
				size = (unsigned)agg->size;
			} else {
				/* Any other is a copy made by the caller, passed by its address. */
				loc->by_reference = 1;
				size = 8;
			}

			x64_ms_place_slot(layout, loc, slot, size, 0);
			if (!loc->by_reference && loc->on_stack)
				loc->stack_size = cg_align_up(agg->size, 8);

			continue;
		}

		size = ir_type_size(types[arg_number]);
		if (types[arg_number] == IR_F32 || types[arg_number] == IR_F64) {
			/* A floating value goes by its position to the vector register, and a variadic one is repeated in the integer register. */
			x64_ms_place_slot(layout, loc, slot, size, 1);
			if (!loc->on_stack && arg_number >= fixed_count) {
				part = &loc->parts[1];
				part->reg = x64_ms_gp_registers[slot];
				part->value_offset = 0;
				part->size = size;
				part->is_sse = 0;
				loc->part_count = 2;
				layout->gp_mask |= 1U << slot;
			}

			continue;
		}

		x64_ms_place_slot(layout, loc, slot, size, 0);
	}

	/* The area the caller builds holds every slot and is never smaller than the shadow space. */
	slot_count = first_slot + count;
	if (slot_count < X64_MS_REGISTER_SLOTS)
		slot_count = X64_MS_REGISTER_SLOTS;

	layout->stack_bytes = cg_align_up((uint64_t)slot_count * 8, 16);

	/* Reports how many registers of each kind carry arguments. */
	layout->gp_used = 0;
	layout->sse_used = 0;
	for (slot = 0;
	     slot < X64_MS_REGISTER_SLOTS;
	     slot++) {
		if ((layout->gp_mask & (1U << slot)) != 0)
			layout->gp_used++;

		if ((layout->sse_mask & (1U << slot)) != 0)
			layout->sse_used++;
	}
}

/*
 * Lays out the frame of an allocated function: slot offsets from rbp, callee-saved saves, the outgoing argument area, prologue and epilogues.
 *
 * rbp is the frame pointer of every function.  Below the saved rbp come the
 * saves of the preserved registers the allocation used, then the slots, then
 * the arguments of the calls at rsp; the whole is a multiple of 16 bytes so
 * that rsp stays aligned for the calls.
 */
void
x64_finish_frame(
	struct cg_func *func)
{
	cg_reg saved[X64_CALLEE_SAVED_MAX];
	unsigned saved_count;
	uint64_t save_bytes;
	uint64_t slots_depth;
	uint64_t outgoing;
	uint64_t frame_size;
	uint64_t xmm_depth;
	int push_saves;
	int keeps_rsp;
	int allocates;

	/* Finds the preserved registers the allocation used, which the prologue has to save. */
	saved_count = x64_callee_saved_list(func, saved);

	/* A function of the Microsoft convention also keeps rsi, rdi and xmm6 to xmm15, which this code generator treats as free. */
	xmm_depth = 0;
	if ((func->target_flags & X64_FUNC_MS_ABI) != 0) {
		saved[saved_count] = X64_RSI;
		saved_count++;
		saved[saved_count] = X64_RDI;
		saved_count++;
	}

	save_bytes = (uint64_t)saved_count * 8;

	/*
	 * The vector registers are saved below the general ones in a block that starts at a multiple of 16 below rbp, which is itself a multiple of 16.
	 * Code that keeps to the general registers touches none of them and saves none.
	 */
	if ((func->target_flags & (X64_FUNC_MS_ABI | X64_FUNC_GENERAL_REGS_ONLY)) == X64_FUNC_MS_ABI) {
		xmm_depth = cg_align_up(save_bytes, 16) + X64_MS_XMM_SAVE_BYTES;
		save_bytes = xmm_depth;
	}

	/* Places the slots below the saves and measures the arguments of the calls. */
	slots_depth = x64_layout_slots(func, save_bytes);
	outgoing = x64_outgoing_area(func);

	/* After the return address and the pushed rbp, rsp is a multiple of 16, so the rest of the frame has to be one too. */
	frame_size = cg_align_up(slots_depth + outgoing, 16);
	if (frame_size > 0x7fffffffUL)
		zc_internal_error(__FILE__, __LINE__, "frame larger than 2 GiB");

	/* The push-saves pass saves the registers by push; a function of the Microsoft convention keeps the moves. */
	push_saves = 0;
	if ((func->passes & IR_PASS_PUSH_SAVES) != 0 && (func->target_flags & X64_FUNC_MS_ABI) == 0)
		push_saves = 1;

	/*
	 * With nothing saved, nothing reserved and no stack allocation, rsp still
	 * equals rbp at a return, and the pushed form can leave out the move back.
	 */
	keeps_rsp = 0;
	if (push_saves != 0 && saved_count == 0 && frame_size == 0) {
		allocates = x64_allocates_stack(func);
		if (allocates == 0)
			keeps_rsp = 1;
	}

	/* Opens the entry block and closes every return. */
	x64_insert_prologue(func, saved, saved_count, frame_size, xmm_depth, push_saves);
	x64_insert_epilogues(func, saved, saved_count, xmm_depth, push_saves, keeps_rsp);

	/* Turns the slot operands into rbp offsets and points stack allocations above the arguments. */
	x64_resolve_slots(func, outgoing);

	/* The stack goes down by the pushed rbp and by the rest of the frame. */
	func->frame_size = frame_size + 8;
}

/*
 * Appends the load or store of a physical register from or to a spill slot.
 *
 * A general register moves as eight bytes and a vector register as the low
 * eight bytes, which hold a float or a double whole.  Neither changes the flags
 * a compare in front of a branch has set.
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
	struct cg_inst *inst;
	uint32_t opcode;

	ZC_UNUSED_PARAMETER(func);

	/* A vector register is moved with the scalar double move, a general register with the plain move. */
	opcode = X64_MOV;
	if (reg_class == X64_CLASS_XMM)
		opcode = X64_MOVSD;

	/* The instruction goes at the end; the allocator puts the list where it belongs. */
	inst = zc_vec_push(insts);
	inst->opcode = opcode;
	inst->operand_count = 2;

	/* A load reads the slot into the register and a store writes the register into the slot. */
	if (is_load) {
		inst->op[0] = cg_opd_reg(reg, 8);
		inst->op[1] = cg_opd_slot((uint32_t)slot, 0, 8);
	} else {
		inst->op[0] = cg_opd_slot((uint32_t)slot, 0, 8);
		inst->op[1] = cg_opd_reg(reg, 8);
	}
}

/*
 * Appends a lea instruction that computes memory's effective address into reg.
 */
void
x64_address_code(
	struct cg_func *func,
	struct zc_vec *insts,
	cg_reg reg,
	const struct cg_operand *memory)
{
	struct cg_inst *inst;

	ZC_UNUSED_PARAMETER(func);

	/* Computes the effective address of memory into the scratch register. */
	inst = zc_vec_push(insts);
	inst->opcode = X64_LEA;
	inst->operand_count = 2;
	inst->op[0] = cg_opd_reg(reg, 8);
	inst->op[1] = *memory;
	inst->op[1].size = 8;
}

/*
 * Merges two eightbyte classes by the psABI rules.
 *
 * The rules are tried in the order the psABI lists them: equal, NO_CLASS,
 * MEMORY, INTEGER, the x87 classes, and otherwise SSE.
 */
static enum x64_class
x64_merge_class(
	enum x64_class left,
	enum x64_class right)
{
	/* Equal classes are their own result. */
	if (left == right)
		return left;

	/* NO_CLASS yields to the other class. */
	if (left == X64_CLASS_NO_CLASS)
		return right;
	if (right == X64_CLASS_NO_CLASS)
		return left;

	/* MEMORY wins over everything. */
	if (left == X64_CLASS_MEMORY)
		return X64_CLASS_MEMORY;
	if (right == X64_CLASS_MEMORY)
		return X64_CLASS_MEMORY;

	/* INTEGER wins over what is left. */
	if (left == X64_CLASS_INTEGER)
		return X64_CLASS_INTEGER;
	if (right == X64_CLASS_INTEGER)
		return X64_CLASS_INTEGER;

	/* An x87 class cannot share an eightbyte with SSE, so the value goes to memory. */
	if (left == X64_CLASS_X87 || left == X64_CLASS_X87UP || left == X64_CLASS_COMPLEX_X87)
		return X64_CLASS_MEMORY;
	if (right == X64_CLASS_X87 || right == X64_CLASS_X87UP || right == X64_CLASS_COMPLEX_X87)
		return X64_CLASS_MEMORY;

	/* Only SSE and SSEUP remain, and they merge to SSE. */
	return X64_CLASS_SSE;
}

/*
 * Applies the psABI clean-up after merging (MEMORY, X87UP, SSEUP), and marks a long double pair.
 */
static void
x64_post_merge(
	struct x64_classification *out,
	uint64_t size)
{
	unsigned index;

	/* An aggregate of more than two eightbytes is in memory unless it is a vector, and this target has none. */
	if (size > 16) {
		x64_set_memory(out);
		return;
	}

	/* Examines each eightbyte against the one before it. */
	for (index = 0;
	     index < out->eightbyte_count;
	     index++) {
		/* One MEMORY eightbyte puts the whole argument in memory. */
		if (out->classes[index] == X64_CLASS_MEMORY) {
			x64_set_memory(out);
			return;
		}

		/* X87UP only means something after the X87 half of the same long double. */
		if (out->classes[index] == X64_CLASS_X87UP) {
			if (index == 0 || out->classes[index - 1] != X64_CLASS_X87) {
				x64_set_memory(out);
				return;
			}
		}

		/* An X87 half without its X87UP cannot travel in st(0). */
		if (out->classes[index] == X64_CLASS_X87) {
			if (index + 1 >= out->eightbyte_count || out->classes[index + 1] != X64_CLASS_X87UP) {
				x64_set_memory(out);
				return;
			}
		}

		/* SSEUP with no SSE before it is a plain SSE eightbyte. */
		if (out->classes[index] == X64_CLASS_SSEUP) {
			if (index == 0 || (out->classes[index - 1] != X64_CLASS_SSE && out->classes[index - 1] != X64_CLASS_SSEUP))
				out->classes[index] = X64_CLASS_SSE;
		}
	}

	/* Tells the caller that the pair X87, X87UP is one long double that comes back in st(0). */
	if (out->eightbyte_count == 2 && out->classes[0] == X64_CLASS_X87)
		out->is_x87 = 1;
}

/*
 * Returns the natural alignment of a scalar type.
 */
static unsigned
x64_natural_align(
	enum ir_type type)
{
	/* Picks the alignment of the type in the System V x86_64 data model. */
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
	case IR_F80:
		return 16;
	default:
		/* VOID and BLK are no leaves, and this target has no 128-bit float. */
		zc_internal_error(__FILE__, __LINE__, "leaf type has no alignment");
		break;
	}

	/* Not reached: the internal error stops the program. */
	return 1;
}

/*
 * Places an argument on the stack at the next aligned offset and grows the argument area to a multiple of 16.
 */
static void
x64_place_on_stack(
	struct x64_call_layout *layout,
	struct x64_arg_loc *loc,
	uint64_t size,
	unsigned align,
	uint64_t *stack_cursor)
{
	uint64_t placed_align;
	uint64_t offset;

	/* A stack argument starts at a multiple of eight, or of its own larger alignment. */
	placed_align = align;
	if (placed_align < 8)
		placed_align = 8;
	offset = cg_align_up(*stack_cursor, placed_align);

	/* Records the place and the room, rounded up to eightbytes. */
	loc->part_count = 0;
	loc->on_stack = 1;
	loc->stack_offset = offset;
	loc->stack_size = cg_align_up(size, 8);

	/* The next stack argument starts after this one. */
	*stack_cursor = offset + loc->stack_size;

	/* The call has to round rsp down to the largest alignment of its stack arguments. */
	if (placed_align > layout->stack_align)
		layout->stack_align = placed_align;

	/* The end of the argument area is aligned to 16 bytes at the call. */
	layout->stack_bytes = cg_align_up(*stack_cursor, 16);
}

/*
 * Marks a classification as MEMORY: no eightbyte and both classes MEMORY.
 */
static void
x64_set_memory(
	struct x64_classification *out)
{
	/* The value travels in memory, so no register part is described. */
	out->eightbyte_count = 0;
	out->classes[0] = X64_CLASS_MEMORY;
	out->classes[1] = X64_CLASS_MEMORY;
	out->in_memory = 1;
	out->is_x87 = 0;
}

/*
 * Returns the class a leaf of type gives the eightbyte_in_leaf-th eightbyte it covers.
 */
static enum x64_class
x64_leaf_class(
	enum ir_type type,
	uint64_t eightbyte_in_leaf)
{
	/* Picks the class by the kind of the type. */
	switch (type) {
	case IR_I8:
	case IR_I16:
	case IR_I32:
	case IR_I64:
		return X64_CLASS_INTEGER;
	case IR_F32:
	case IR_F64:
		return X64_CLASS_SSE;
	case IR_F80:
		/* The mantissa is the first eightbyte and the exponent with its padding the second. */
		if (eightbyte_in_leaf == 0)
			return X64_CLASS_X87;
		return X64_CLASS_X87UP;
	default:
		/* VOID and BLK are no leaves, and this target has no 128-bit float. */
		zc_internal_error(__FILE__, __LINE__, "leaf type has no class");
		break;
	}

	/* Not reached: the internal error stops the program. */
	return X64_CLASS_NO_CLASS;
}

/*
 * Counts the general and the vector registers the eightbytes of a classification need.
 */
static void
x64_count_classes(
	const struct x64_classification *classification,
	unsigned *gp_needed,
	unsigned *sse_needed)
{
	unsigned index;

	/* Counts each eightbyte by its class. */
	*gp_needed = 0;
	*sse_needed = 0;
	for (index = 0;
	     index < classification->eightbyte_count;
	     index++) {
		switch (classification->classes[index]) {
		case X64_CLASS_NO_CLASS:
			/* An eightbyte with no leaf needs nothing. */
			break;
		case X64_CLASS_INTEGER:
			(*gp_needed)++;
			break;
		case X64_CLASS_SSE:
			(*sse_needed)++;
			break;
		default:
			/* The other classes are in memory or in st(0) and never reach here. */
			zc_internal_error(__FILE__, __LINE__, "class has no register");
			break;
		}
	}
}

/*
 * Assigns the next registers of each sequence to the eightbytes of a value, and records which byte range each part carries.
 */
static void
x64_place_in_registers(
	struct x64_arg_loc *loc,
	const struct x64_classification *classification,
	uint64_t size,
	const cg_reg *gp_registers,
	unsigned *gp_next,
	const cg_reg *sse_registers,
	unsigned *sse_next)
{
	struct x64_part *part;
	unsigned index;
	uint64_t value_offset;

	/* Gives each eightbyte that has a leaf its own part. */
	loc->part_count = 0;
	for (index = 0;
	     index < classification->eightbyte_count;
	     index++) {
		/* An eightbyte with no leaf takes no register. */
		if (classification->classes[index] == X64_CLASS_NO_CLASS)
			continue;

		part = &loc->parts[loc->part_count];
		loc->part_count++;
		value_offset = (uint64_t)index * 8;

		/* The part carries the bytes of the value that fall in its eightbyte, so no byte outside the value is read. */
		part->value_offset = value_offset;
		part->size = 8;
		if (size - value_offset < 8)
			part->size = (unsigned)(size - value_offset);

		/* Takes the next register of the sequence the class names. */
		if (classification->classes[index] == X64_CLASS_INTEGER) {
			part->reg = gp_registers[*gp_next];
			part->is_sse = 0;
			(*gp_next)++;
		} else {
			part->reg = sse_registers[*sse_next];
			part->is_sse = 1;
			(*sse_next)++;
		}
	}
}

/*
 * Classifies a C99 _Complex aggregate (COMPLEX_X87 for long double).
 *
 * A complex float or double is classified as the struct of its two parts, which puts
 * float _Complex in one SSE eightbyte and double _Complex in two; a long double
 * _Complex is COMPLEX_X87, passed in memory and returned in st(0) and st(1).
 *
 * Procedure referenced: [X64] 3.2.3 "Parameter Passing" (classification, COMPLEX_X87) and
 * "Returning of Values" (rule 8 for complex long double).
 */
static void
x64_classify_complex(
	const struct ir_agg *agg,
	struct x64_classification *out)
{
	struct ir_agg plain;

	/* A complex value is the two parts of one floating type. */
	if (agg->leaf_count != 2 || agg->leaves[0].type != agg->leaves[1].type)
		zc_internal_error(__FILE__, __LINE__, "complex aggregate without two equal parts");

	/* A long double pair is the class of its own: no eightbyte, not in memory by itself. */
	if (agg->leaves[0].type == IR_F80) {
		memset(out, 0, sizeof(*out));
		out->eightbyte_count = 0;
		out->in_memory = 0;
		out->is_complex_x87 = 1;
		out->classes[0] = X64_CLASS_COMPLEX_X87;
		out->classes[1] = X64_CLASS_NO_CLASS;
		return;
	}

	/* A float or double pair is classified as the struct without the complex mark. */
	plain = *agg;
	plain.flags &= ~IR_AGG_COMPLEX;
	x64_classify_agg(&plain, out);
}

/* Tells whether an aggregate travels as an integer in the Microsoft convention: its size is 1, 2, 4 or 8. */
static int
x64_ms_is_integer_aggregate(
	const struct ir_agg *agg)
{
	/* Only these four sizes fit one register slot. */
	if (agg->size == 1 || agg->size == 2 || agg->size == 4 || agg->size == 8)
		return 1;

	return 0;
}

/*
 * Gives one argument its slot: a register part of size bytes in the register of its kind, or 8 bytes on the stack.
 *
 * The slot's bit is set in the layout's mask of the kind.
 */
static void
x64_ms_place_slot(
	struct x64_call_layout *layout,
	struct x64_arg_loc *loc,
	unsigned slot,
	unsigned size,
	int is_sse)
{
	struct x64_part *part;

	/* A slot from the fifth on is on the stack above the shadow space. */
	if (slot >= X64_MS_REGISTER_SLOTS) {
		loc->part_count = 0;
		loc->on_stack = 1;
		loc->stack_offset = (uint64_t)slot * 8;
		loc->stack_size = 8;
		return;
	}

	/* A slot of the first four has its own register of each kind. */
	part = &loc->parts[0];
	part->value_offset = 0;
	part->size = size;
	part->is_sse = is_sse;
	if (is_sse) {
		part->reg = x64_ms_sse_registers[slot];
		layout->sse_mask |= 1U << slot;
	} else {
		part->reg = x64_ms_gp_registers[slot];
		layout->gp_mask |= 1U << slot;
	}

	loc->part_count = 1;
}

/* Lists the callee-saved registers the function uses, in register order. */
static unsigned
x64_callee_saved_list(
	const struct cg_func *func,
	cg_reg *list)
{
	uint64_t callee_saved;
	uint64_t bit;
	unsigned count;
	cg_reg reg;

	/* The registers a call preserves are the ones the general class names, so the list and the allocator agree. */
	callee_saved = x64_cg_target_ops.classes[X64_CLASS_GPR].callee_saved;

	/* Takes each preserved register the allocation used, from the lowest number up. */
	count = 0;
	for (reg = X64_RAX;
	     reg <= X64_R15;
	     reg++) {
		bit = (uint64_t)1 << reg;
		if ((callee_saved & bit) == 0)
			continue;

		if ((func->used_callee_saved & bit) == 0)
			continue;

		list[count] = reg;
		count++;
	}

	/* Succeeded: how many registers the prologue saves. */
	return count;
}

/*
 * Assigns slot offsets from rbp below the callee-saved saves and returns how far the lowest slot byte is below rbp.
 *
 * The slots are placed as cg_frame_assign orders them, from the lowest address up, and the whole area is lowered
 * until its start is a multiple of the largest alignment, which is then also the alignment of every slot because
 * rbp is a multiple of 16.
 */
static uint64_t
x64_layout_slots(
	struct cg_func *func,
	uint64_t save_bytes)
{
	struct cg_slot *slot;
	uint64_t area_end;
	uint64_t depth;
	uint32_t slot_number;
	unsigned max_align;

	/* Places the slots upward from the lowest address of the area. */
	area_end = cg_frame_assign(func, 0, &max_align);

	/* rbp is only known to be a multiple of 16, so a larger alignment cannot be kept. */
	if (max_align > 16)
		zc_internal_error(__FILE__, __LINE__, "frame slot aligned to more than 16 bytes");

	/* The area ends where the saves begin, so its start is that far below rbp, rounded so that every offset keeps its alignment. */
	depth = cg_align_up(save_bytes + area_end, max_align);

	/* Turns each offset from the start of the area into an offset from rbp. */
	for (slot_number = 0;
	     slot_number < cg_slot_count(func);
	     slot_number++) {
		slot = cg_slot_at(func, slot_number);

		/* A slot of size zero has no place in the frame. */
		if (slot->size == 0)
			continue;

		slot->offset = slot->offset - (int64_t)depth;
	}

	/* Succeeded: the distance from rbp to the lowest slot byte. */
	return depth;
}

/* Returns the size of the outgoing argument area of the function's calls. */
static uint64_t
x64_outgoing_area(
	const struct cg_func *func)
{
	const struct cg_block *block;
	const struct cg_inst *inst;
	uint64_t largest;
	uint64_t stack_bytes;
	uint32_t block_number;
	uint32_t inst_number;

	/* Looks at every call, since each one builds its stack arguments at rsp. */
	largest = 0;
	for (block_number = 0;
	     block_number < cg_block_count(func);
	     block_number++) {
		block = cg_block_at(func, block_number);

		for (inst_number = 0;
		     inst_number < cg_inst_count(block);
		     inst_number++) {
			inst = cg_inst_at(block, inst_number);
			if (inst->opcode != X64_CALL)
				continue;

			/* The second operand packs the registers used and, above bit 16, the bytes of stack arguments. */
			stack_bytes = (uint64_t)inst->op[1].u.imm >> 16;
			if (stack_bytes > largest)
				largest = stack_bytes;
		}
	}

	/* Succeeded: the largest argument area of any call. */
	return largest;
}

/* Returns 1 when the function allocates on the stack, so that rsp moves below the frame. */
static int
x64_allocates_stack(
	const struct cg_func *func)
{
	const struct cg_block *block;
	const struct cg_inst *inst;
	uint32_t block_number;
	uint32_t inst_number;

	/* Every allocation, alloca or a variable length array, leaves an X64_ALLOCA_ADDR behind it. */
	for (block_number = 0;
	     block_number < cg_block_count(func);
	     block_number++) {
		block = cg_block_at(func, block_number);

		for (inst_number = 0;
		     inst_number < cg_inst_count(block);
		     inst_number++) {
			inst = cg_inst_at(block, inst_number);
			if (inst->opcode == X64_ALLOCA_ADDR)
				return 1;
		}
	}

	/* rsp stays where the prologue left it. */
	return 0;
}

/*
 * Inserts the prologue: push rbp, set rbp, save registers, reserve the frame.
 *
 * With push_saves the registers are pushed first, saved[i] landing at
 * -8(i+1)(%rbp) as the moves put it, and the reservation is the rest of the
 * frame.
 */
static void
x64_insert_prologue(
	struct cg_func *func,
	const cg_reg *saved,
	unsigned saved_count,
	uint64_t frame_size,
	uint64_t xmm_depth,
	int push_saves)
{
	struct cg_block *block;
	struct cg_inst *inst;
	uint64_t reserve;
	uint32_t position;
	unsigned saved_number;
	unsigned xmm_number;

	/* The entry block opens with the frame pointer chain. */
	block = cg_block_at(func, 0);
	position = 0;

	inst = cg_insert(block, position, X64_PUSH, 1, NULL);
	inst->op[0] = cg_opd_reg(X64_RBP, 8);
	position++;

	inst = cg_insert(block, position, X64_MOV, 2, NULL);
	inst->op[0] = cg_opd_reg(X64_RBP, 8);
	inst->op[1] = cg_opd_reg(X64_RSP, 8);
	position++;

	/* The pushes make the save part of the frame, which the subtraction then leaves out. */
	reserve = frame_size;
	if (push_saves != 0) {
		for (saved_number = 0;
		     saved_number < saved_count;
		     saved_number++) {
			inst = cg_insert(block, position, X64_PUSH, 1, NULL);
			inst->op[0] = cg_opd_reg(saved[saved_number], 8);
			position++;
		}

		reserve = frame_size - 8 * (uint64_t)saved_count;
	}

	/* Reserves the saves, the slots and the outgoing arguments below rbp; a frame of nothing needs no subtraction. */
	if (reserve != 0) {
		inst = cg_insert(block, position, X64_SUB, 2, NULL);
		inst->op[0] = cg_opd_reg(X64_RSP, 8);
		inst->op[1] = cg_opd_imm((int64_t)reserve, 8);
		position++;
	}

	/* Saves each preserved register the function uses just below the saved rbp, eight bytes each. */
	for (saved_number = 0;
	     push_saves == 0 && saved_number < saved_count;
	     saved_number++) {
		inst = cg_insert(block, position, X64_MOV, 2, NULL);
		inst->op[0] = cg_opd_mem(X64_RBP, CG_REG_NONE, 1, -8 * (int64_t)(saved_number + 1), 8);
		inst->op[1] = cg_opd_reg(saved[saved_number], 8);
		position++;
	}

	/* A function of the Microsoft convention saves xmm6 to xmm15, 16 bytes each, in the block below the general saves. */
	if (xmm_depth != 0) {
		for (xmm_number = 0;
		     xmm_number < X64_MS_SAVED_XMM_COUNT;
		     xmm_number++) {
			inst = cg_insert(block, position, X64_MOVAPS, 2, NULL);
			inst->op[0] = cg_opd_mem(X64_RBP, CG_REG_NONE, 1, -(int64_t)xmm_depth + 16 * (int64_t)xmm_number, 16);
			inst->op[1] = cg_opd_reg(X64_XMM0 + X64_MS_FIRST_SAVED_XMM + xmm_number, 16);
			position++;
		}
	}
}

/*
 * Inserts an epilogue before every return.
 *
 * With push_saves and two registers or more, rsp is set to the lowest pushed
 * one and they are popped; otherwise the registers are moved back and rsp is
 * taken from rbp, which keeps_rsp leaves out when rsp already equals it.
 */
static void
x64_insert_epilogues(
	struct cg_func *func,
	const cg_reg *saved,
	unsigned saved_count,
	uint64_t xmm_depth,
	int push_saves,
	int keeps_rsp)
{
	struct cg_block *block;
	struct cg_inst *inst;
	uint32_t block_number;
	uint32_t inst_number;
	uint32_t position;
	unsigned saved_number;
	unsigned xmm_number;

	/* Visits every block, since any of them may return. */
	for (block_number = 0;
	     block_number < cg_block_count(func);
	     block_number++) {
		block = cg_block_at(func, block_number);

		for (inst_number = 0;
		     inst_number < cg_inst_count(block);
		     inst_number++) {
			inst = cg_inst_at(block, inst_number);
			if (inst->opcode != X64_RET)
				continue;

			/* Restores the preserved registers from their saves. */
			position = inst_number;
			if (push_saves != 0 && saved_count >= 2) {
				/* rsp goes to the last push, wherever stack allocations took it, and the pops run back up. */
				inst = cg_insert(block, position, X64_LEA, 2, NULL);
				inst->op[0] = cg_opd_reg(X64_RSP, 8);
				inst->op[1] = cg_opd_mem(X64_RBP, CG_REG_NONE, 1, -8 * (int64_t)saved_count, 8);
				position++;

				for (saved_number = saved_count;
				     saved_number > 0;
				     saved_number--) {
					inst = cg_insert(block, position, X64_POP, 1, NULL);
					inst->op[0] = cg_opd_reg(saved[saved_number - 1], 8);
					position++;
				}
			} else {
				for (xmm_number = 0;
				     xmm_depth != 0 && xmm_number < X64_MS_SAVED_XMM_COUNT;
				     xmm_number++) {
					inst = cg_insert(block, position, X64_MOVAPS, 2, NULL);
					inst->op[0] = cg_opd_reg(X64_XMM0 + X64_MS_FIRST_SAVED_XMM + xmm_number, 16);
					inst->op[1] = cg_opd_mem(X64_RBP, CG_REG_NONE, 1, -(int64_t)xmm_depth + 16 * (int64_t)xmm_number, 16);
					position++;
				}

				for (saved_number = 0;
				     saved_number < saved_count;
				     saved_number++) {
					inst = cg_insert(block, position, X64_MOV, 2, NULL);
					inst->op[0] = cg_opd_reg(saved[saved_number], 8);
					inst->op[1] = cg_opd_mem(X64_RBP, CG_REG_NONE, 1, -8 * (int64_t)(saved_number + 1), 8);
					position++;
				}

				/* Drops the frame: rsp returns to the saved rbp, which is then restored. */
				if (keeps_rsp == 0) {
					inst = cg_insert(block, position, X64_MOV, 2, NULL);
					inst->op[0] = cg_opd_reg(X64_RSP, 8);
					inst->op[1] = cg_opd_reg(X64_RBP, 8);
					position++;
				}
			}

			inst = cg_insert(block, position, X64_POP, 1, NULL);
			inst->op[0] = cg_opd_reg(X64_RBP, 8);
			position++;

			/* The return itself is now at position; the loop moves on past it. */
			inst_number = position;
		}
	}
}

/* Rewrites slot operands to rbp-relative addresses and fixes alloca addresses. */
static void
x64_resolve_slots(
	struct cg_func *func,
	uint64_t outgoing)
{
	struct cg_block *block;
	struct cg_inst *inst;
	uint32_t block_number;
	uint32_t inst_number;

	/* Every slot is reached from rbp, whose distance to the slots does not change when rsp moves. */
	cg_frame_resolve_slots(func, X64_RBP, 0);

	/* Visits every instruction for the stack allocations. */
	for (block_number = 0;
	     block_number < cg_block_count(func);
	     block_number++) {
		block = cg_block_at(func, block_number);

		for (inst_number = 0;
		     inst_number < cg_inst_count(block);
		     inst_number++) {
			inst = cg_inst_at(block, inst_number);
			if (inst->opcode != X64_ALLOCA_ADDR)
				continue;

			/* The allocated block starts at rsp above the outgoing arguments, which are built at rsp itself. */
			inst->opcode = X64_LEA;
			inst->operand_count = 2;
			inst->op[1] = cg_opd_mem(X64_RSP, CG_REG_NONE, 1, (int64_t)outgoing, 8);
		}
	}
}
