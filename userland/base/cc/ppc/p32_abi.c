/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The 32-bit PowerPC System V calling convention.
 *
 * The first eight integer words travel in r3..r10 and the first eight
 * floating-point values in f1..f8.  Everything else goes to the parameter
 * area at 8(r1), the first word after the back chain and the LR save word.
 * The layout is a walk over the arguments from left to right that keeps the
 * number of the next general register (gr), of the next floating-point
 * register (fr) and the offset of the next stack word:
 *
 * - An integer of up to 32 bits and a pointer take one general register, or
 *   one stack word.
 * - A long long takes an odd-even pair of general registers (r3:r4, r5:r6,
 *   r7:r8, r9:r10), the lower-addressed word in the lower register, or a
 *   doubleword aligned to 8 bytes on the stack.  A long long that does not
 *   fit also uses up the general registers that are left (gr becomes 11), so
 *   a later int goes to the stack as well.
 * - A float and a double take one floating-point register, or a stack slot of
 *   their own size and alignment (4 and 4, 8 and 8).
 * - A struct or union is copied by the caller and passed by the address of the
 *   copy, like a pointer.
 * - long double is binary64 on this target, so F80 and F128 never reach this
 *   file.
 *
 * An integer result is in r3 and a long long in r3:r4, the lower-addressed
 * word in r3.  A float or a double is in f1.  A struct or union of up to 8
 * bytes comes back in r3:r4, as if it were stored in an 8-byte aligned memory
 * area and the lower-addressed word were loaded into r3, and a larger one
 * through a buffer of the caller whose address is a hidden first argument in
 * r3.  This is the variant of the ABI that the BSD targets use; the variant
 * for Linux returns every aggregate through the buffer.
 *
 * A call of a variadic or an unprototyped function must set bit 6 of the
 * condition register (creqv 6,6,6 when a floating-point register carries an
 * argument, crxor 6,6,6 otherwise), which the layout reports in sets_cr6.
 *
 * The va_list is one structure of 12 bytes: the unsigned char index of the
 * next general register, the unsigned char index of the next floating-point
 * register, two bytes of padding, the pointer to the next stack argument and
 * the pointer to the register save area (r3..r10, then f1..f8).  The offsets
 * are the P32_VA_* constants of ppc.h.
 *
 * Procedure referenced: [PPC32ABI] 1.0, 3.2.3.1 "Parameter Passing Register
 * Selection Algorithm" (SINGLE_GP, DUAL_GP, SINGLE_FP, OTHER), 3.2.4
 * "Variable Argument Lists", 3.2.5 "Return Values", Table 3-5 "Fundamental
 * Types" and 6.1.3 "Types Defined In Standard Header" (va_list).
 */

#include <string.h>
#include <stdint.h>

#include "lib/zc.h"
#include "ir/ir.h"
#include "cg/cg.h"
#include "as/as.h"
#include "ppc/ppc.h"

/* The first and the last general register that carries an argument, and the one after the last. */
#define P32_GPR_FIRST		3U
#define P32_GPR_LAST		10U
#define P32_GPR_EXHAUSTED	11U

/* The first general register of an argument when a hidden pointer to the result is passed in r3. */
#define P32_GPR_FIRST_AFTER_HIDDEN	4U

/* The first and the last floating-point register that carries an argument, and the one after the last. */
#define P32_FPR_FIRST		1U
#define P32_FPR_LAST		8U

/* The register that returns an integer, and the floating-point register that returns a float. */
#define P32_RETURN_GPR		3U
#define P32_RETURN_FPR		1U

/* The size of one stack word, and the size and alignment of a doubleword. */
#define P32_WORD_SIZE		4U
#define P32_DOUBLEWORD_SIZE	8U

/* The largest aggregate that comes back in r3:r4. */
#define P32_SMALL_AGGREGATE_MAX	8U

/* Where the next argument goes: the next general and floating-point register numbers, and the next offset in the parameter area. */
struct p32_cursor {
	unsigned gpr;
	unsigned fpr;
	uint64_t stack;
};

static void p32_place_word(struct p32_cursor *cursor, struct p32_arg_loc *loc);
static void p32_place_pair(struct p32_cursor *cursor, struct p32_arg_loc *loc);
static void p32_place_float(struct p32_cursor *cursor, struct p32_arg_loc *loc, unsigned size);
static void p32_place_argument(struct p32_cursor *cursor, struct p32_arg_loc *loc, enum ir_type type, const struct ir_agg *agg);
static void p32_place_return(struct p32_call_layout *layout, enum ir_type ret_type, const struct ir_agg *ret_agg);

/*
 * Places the arguments and the return value of a call or of a function's parameters.
 *
 * The offsets of stack arguments are counted from the start of the parameter
 * area, which is at 8(r1) and so has the same alignment modulo 8 as r1.  An
 * aggregate result takes r3 as a hidden first argument, so the named
 * arguments start at r4.  param_bytes is the end of the last stack argument,
 * zero when every argument is in a register.
 */
void
p32_layout_call(
	unsigned count,
	const enum ir_type *types,
	const struct ir_agg *const *aggs,
	unsigned fixed_count,
	int unprototyped,
	enum ir_type ret_type,
	const struct ir_agg *ret_agg,
	struct zc_arena *arena,
	struct p32_call_layout *layout)
{
	struct p32_cursor cursor;
	const struct ir_agg *agg;
	unsigned arg_number;

	/* Starts from an empty layout. */
	memset(layout, 0, sizeof(*layout));
	layout->arg_count = count;

	/* Gives the arguments their places, in the arena of the caller, which hands out zeroed memory. */
	if (count > 0)
		layout->args = zc_arena_alloc(arena, (size_t)count * sizeof(struct p32_arg_loc), 8);

	/* Decides where the return value comes back. */
	p32_place_return(layout, ret_type, ret_agg);

	/* Starts the walk at r3, or at r4 when r3 carries the address of the result. */
	cursor.gpr = P32_GPR_FIRST;
	if (layout->ret.by_hidden_pointer)
		cursor.gpr = P32_GPR_FIRST_AFTER_HIDDEN;
	cursor.fpr = P32_FPR_FIRST;
	cursor.stack = 0;

	/* Places the arguments from left to right. */
	for (arg_number = 0;
	     arg_number < count;
	     arg_number++) {
		agg = NULL;
		if (aggs != NULL)
			agg = aggs[arg_number];
		p32_place_argument(&cursor, &layout->args[arg_number], types[arg_number], agg);
	}

	/* The registers used are the ones from the first to the next free one, which counts those given up by a long long on the stack. */
	layout->gpr_used = cursor.gpr - P32_GPR_FIRST;
	layout->fpr_used = cursor.fpr - P32_FPR_FIRST;
	layout->param_bytes = cursor.stack;

	/* A variadic call with extra arguments and a call with no prototype set bit 6 of the condition register. */
	if (unprototyped)
		layout->sets_cr6 = 1;
	if (fixed_count < count)
		layout->sets_cr6 = 1;
}

/*
 * Places an integer of up to 32 bits, a pointer or the address of an aggregate: one general register or one stack word.
 */
static void
p32_place_word(
	struct p32_cursor *cursor,
	struct p32_arg_loc *loc)
{
	/* The next general register takes it while there is one. */
	if (cursor->gpr <= P32_GPR_LAST) {
		loc->reg = cursor->gpr;
		loc->reg_count = 1;
		cursor->gpr++;
		return;
	}

	/* Otherwise it is one word at the next stack offset, which is always word aligned here. */
	loc->on_stack = 1;
	loc->stack_offset = cursor->stack;
	loc->stack_size = P32_WORD_SIZE;
	cursor->stack += P32_WORD_SIZE;
}

/*
 * Places a long long: an odd-even pair of general registers, or an aligned doubleword on the stack.
 */
static void
p32_place_pair(
	struct p32_cursor *cursor,
	struct p32_arg_loc *loc)
{
	/* The pair starts at an odd register number, and fits only when the lower register is at most r9. */
	if (cursor->gpr < P32_GPR_LAST) {
		if (cursor->gpr % 2 == 0)
			cursor->gpr++;
		loc->reg = cursor->gpr;
		loc->reg_count = 2;
		cursor->gpr += 2;
		return;
	}

	/* A pair that does not fit goes to the stack at an offset aligned to 8 bytes, and the registers that are left are given up. */
	cursor->stack = cg_align_up(cursor->stack, P32_DOUBLEWORD_SIZE);
	loc->on_stack = 1;
	loc->stack_offset = cursor->stack;
	loc->stack_size = P32_DOUBLEWORD_SIZE;
	cursor->stack += P32_DOUBLEWORD_SIZE;
	cursor->gpr = P32_GPR_EXHAUSTED;
}

/*
 * Places a float or a double of size 4 or 8: the next floating-point register, or a stack slot of its own size and alignment.
 */
static void
p32_place_float(
	struct p32_cursor *cursor,
	struct p32_arg_loc *loc,
	unsigned size)
{
	/* The next floating-point register takes it while there is one. */
	if (cursor->fpr <= P32_FPR_LAST) {
		loc->reg = cursor->fpr;
		loc->reg_count = 1;
		loc->is_fpr = 1;
		cursor->fpr++;
		return;
	}

	/* Otherwise it goes to the stack, aligned to its own size. */
	cursor->stack = cg_align_up(cursor->stack, size);
	loc->on_stack = 1;
	loc->stack_offset = cursor->stack;
	loc->stack_size = size;
	cursor->stack += size;
}

/*
 * Places one argument of a type and records where it goes in loc.
 */
static void
p32_place_argument(
	struct p32_cursor *cursor,
	struct p32_arg_loc *loc,
	enum ir_type type,
	const struct ir_agg *agg)
{
	/* Starts from an empty place. */
	memset(loc, 0, sizeof(*loc));

	/* Sends the argument to the rule of its type. */
	switch (type) {
	case IR_I8:
	case IR_I16:
	case IR_I32:
		p32_place_word(cursor, loc);
		break;
	case IR_I64:
		p32_place_pair(cursor, loc);
		break;
	case IR_F32:
		p32_place_float(cursor, loc, 4);
		break;
	case IR_F64:
		p32_place_float(cursor, loc, 8);
		break;
	case IR_BLK:
		/* An aggregate is passed by the address of the caller's copy, like a pointer. */
		if (agg == NULL)
			zc_internal_error(__FILE__, __LINE__, "aggregate without layout");
		loc->by_reference = 1;
		p32_place_word(cursor, loc);
		break;
	case IR_F80:
	case IR_F128:
		/* long double is binary64 on this target, so an extended float is a mistake of the caller. */
		zc_internal_error(__FILE__, __LINE__, "extended float on ppc32");
		break;
	case IR_VOID:
	default:
		/* An argument cannot be void. */
		zc_internal_error(__FILE__, __LINE__, "void argument");
		break;
	}
}

/*
 * Decides where a return value comes back and records it in layout.
 */
static void
p32_place_return(
	struct p32_call_layout *layout,
	enum ir_type ret_type,
	const struct ir_agg *ret_agg)
{
	struct p32_arg_loc *ret;

	ret = &layout->ret;

	/* Sends the result to the rule of its type. */
	switch (ret_type) {
	case IR_VOID:
		/* Nothing comes back from a void function. */
		break;
	case IR_I8:
	case IR_I16:
	case IR_I32:
		ret->reg = P32_RETURN_GPR;
		ret->reg_count = 1;
		break;
	case IR_I64:
		/* The lower-addressed word is in r3 and the higher in r4. */
		ret->reg = P32_RETURN_GPR;
		ret->reg_count = 2;
		break;
	case IR_F32:
	case IR_F64:
		ret->reg = P32_RETURN_FPR;
		ret->reg_count = 1;
		ret->is_fpr = 1;
		break;
	case IR_BLK:
		if (ret_agg == NULL)
			zc_internal_error(__FILE__, __LINE__, "aggregate result without layout");

		/* A small aggregate is loaded into r3 and r4 from an 8-byte aligned memory image of it, as many words as it has. */
		if (ret_agg->size <= P32_SMALL_AGGREGATE_MAX) {
			ret->reg = P32_RETURN_GPR;
			if (ret_agg->size > 0)
				ret->reg_count = 1;
			if (ret_agg->size > P32_WORD_SIZE)
				ret->reg_count = 2;
			break;
		}

		/* Any other aggregate is written to a buffer whose address the caller passes as a hidden first argument in r3. */
		ret->reg = P32_RETURN_GPR;
		ret->reg_count = 1;
		ret->by_hidden_pointer = 1;
		break;
	case IR_F80:
	case IR_F128:
	default:
		/* long double is binary64 on this target, so an extended float is a mistake of the caller. */
		zc_internal_error(__FILE__, __LINE__, "extended float on ppc32");
		break;
	}
}
