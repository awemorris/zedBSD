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

/* How many general registers the arguments of a call can take. */
#define X64_ARG_GP_COUNT	6U

/* How many vector registers the arguments of a call can take. */
#define X64_ARG_SSE_COUNT	8U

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

	/* A front end that sends a small aggregate with nothing in it has made a mistake. */
	if (agg->size == 0 || agg->leaf_count == 0)
		zc_internal_error(__FILE__, __LINE__, "small aggregate without leaves");

	/* Prepares one class per eightbyte, all NO_CLASS. */
	eightbyte_count = (agg->size + 7) / 8;
	out->eightbyte_count = (unsigned)eightbyte_count;

	/* Merges the class of every leaf into the eightbytes it covers. */
	for (leaf_number = 0;
	     leaf_number < agg->leaf_count;
	     leaf_number++) {
		leaf = &agg->leaves[leaf_number];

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
			align = agg->align;
		} else {
			x64_classify_scalar(types[arg_number], &classification);
			size = ir_type_size(types[arg_number]);
			align = size;
		}

		/* MEMORY, and X87 which the passing rules also put in memory, go on the stack. */
		if (classification.in_memory || classification.is_x87) {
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
