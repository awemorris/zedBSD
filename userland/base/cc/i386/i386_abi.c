/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The System V Intel386 calling convention.
 *
 * Every argument travels on the stack as whole 4-byte words, the first at the
 * lowest address, so the layout is a running offset and nothing is classified.
 * An aggregate result comes back in memory: the caller passes its address as
 * a hidden first argument and the callee pops it.  The exception is a
 * _Complex float, which comes back in edx:eax like a long long.  A
 * floating-point result is in st(0), or in eax and edx:eax when the code is
 * compiled for software floating point.  long double is binary64 on this target, so F80 and F128
 * never reach this file.
 *
 * Procedure referenced: [I386ABI] 1.0, 2.2.2 "The Stack Frame" (alignment of
 * the argument area), 2.2.3 "Parameter Passing and Returning Values" and
 * 2.2.4 "Variable Argument Lists".
 */

#include <string.h>
#include <stdint.h>

#include "lib/zc.h"
#include "ir/ir.h"
#include "cg/cg.h"
#include "as/as.h"
#include "i386/i386.h"

/* The size of one stack word, the unit every argument is rounded up to. */
#define I386_WORD_SIZE		4U

/* The alignment of the end of the argument area at a call. */
#define I386_ARGUMENT_AREA_ALIGN	16U

/* The distance from ebp to the first argument word: the saved ebp and the return address. */
#define I386_ARGUMENT_BASE	8U

/* The size of the hidden pointer that carries the address of an aggregate result. */
#define I386_HIDDEN_POINTER_SIZE	4U

/* The size of a _Complex float, the one aggregate that comes back in registers. */
#define I386_COMPLEX_FLOAT_SIZE		8U

static uint64_t i386_value_size(enum ir_type type, const struct ir_agg *agg);
static void i386_place_return(struct i386_call_layout *layout, enum ir_type ret_type, const struct ir_agg *ret_agg, int soft_float);

/*
 * Places the arguments and the return value of a call or of a function's parameters on the stack.
 *
 * An aggregate result puts a hidden pointer at offset 0, which the callee pops
 * (callee_pops is 4), and the named arguments start at offset 4.  The argument
 * area is rounded up to 16 bytes, which keeps esp a multiple of 16 at the call
 * for a caller that has it so; the convention itself asks for 4 only.
 */
void
i386_layout_call(
	unsigned count,
	const enum ir_type *types,
	const struct ir_agg *const *aggs,
	enum ir_type ret_type,
	const struct ir_agg *ret_agg,
	int soft_float,
	struct zc_arena *arena,
	struct i386_call_layout *layout)
{
	struct i386_arg_loc *loc;
	const struct ir_agg *agg;
	uint64_t size;
	unsigned arg_number;
	uint64_t offset;

	/* Starts from an empty layout. */
	memset(layout, 0, sizeof(*layout));
	layout->arg_count = count;
	offset = 0;

	/* Gives the arguments their places, in the arena of the caller, which hands out zeroed memory. */
	if (count > 0)
		layout->args = zc_arena_alloc(arena, (size_t)count * sizeof(struct i386_arg_loc), 8);

	/* Decides where the return value comes back. */
	i386_place_return(layout, ret_type, ret_agg, soft_float);

	/* The hidden pointer is the first word of the arguments, so the named ones start after it. */
	if (layout->ret.by_hidden_pointer)
		offset = I386_HIDDEN_POINTER_SIZE;

	/* Places the arguments from left to right, each at the next free word. */
	for (arg_number = 0;
	     arg_number < count;
	     arg_number++) {
		loc = &layout->args[arg_number];

		/* An argument cannot be void. */
		if (types[arg_number] == IR_VOID)
			zc_internal_error(__FILE__, __LINE__, "void argument");

		/* Finds the bytes the value takes before rounding. */
		agg = NULL;
		if (aggs != NULL)
			agg = aggs[arg_number];
		size = i386_value_size(types[arg_number], agg);

		/* The argument takes whole words from the running offset. */
		loc->stack_offset = offset;
		loc->stack_size = cg_align_up(size, I386_WORD_SIZE);
		offset += loc->stack_size;
	}

	/* The end of the argument area is rounded to 16 bytes, an extra that the convention does not ask for. */
	layout->stack_bytes = cg_align_up(offset, I386_ARGUMENT_AREA_ALIGN);
}

/*
 * Moves the first arguments of a stack layout into eax, edx and ecx by regparm(count).
 */
void
i386_layout_regparm(
	struct i386_call_layout *layout,
	const enum ir_type *types,
	const struct ir_agg *const *aggs,
	unsigned count)
{
	struct i386_arg_loc *loc;
	const struct ir_agg *agg;
	uint64_t offset;
	unsigned free_regs;
	unsigned words;
	unsigned arg_number;

	free_regs = count;
	offset = 0;
	if (layout->ret.by_hidden_pointer) {
		if (free_regs > 0) {
			layout->hidden_in_register = 1;
			layout->callee_pops = 0;
			layout->regs_used = 1;
			free_regs--;
		} else {
			offset = I386_HIDDEN_POINTER_SIZE;
		}
	}

	for (arg_number = 0;
	     arg_number < layout->arg_count;
	     arg_number++) {
		loc = &layout->args[arg_number];
		agg = NULL;
		if (aggs != NULL)
			agg = aggs[arg_number];
		words = (unsigned)(cg_align_up(i386_value_size(types[arg_number], agg), I386_WORD_SIZE) / I386_WORD_SIZE);
		if (free_regs > 0 && types[arg_number] != IR_F32 && types[arg_number] != IR_F64 && words > 0) {
			if (words <= free_regs) {
				loc->reg_count = words;
				loc->reg_index = layout->regs_used;
				loc->stack_offset = 0;
				loc->stack_size = 0;
				layout->regs_used += words;
				free_regs -= words;
				continue;
			}
			free_regs = 0;
		}

		loc->stack_offset = offset;
		offset += loc->stack_size;
	}

	layout->stack_bytes = cg_align_up(offset, I386_ARGUMENT_AREA_ALIGN);
}

/*
 * Returns the offset from ebp of the first variadic argument.
 *
 * It is the end of the named arguments, counting the hidden pointer of an
 * aggregate result, after the saved ebp and the return address.
 */
uint64_t
i386_va_start_offset(
	const struct i386_call_layout *layout)
{
	const struct i386_arg_loc *last;
	uint64_t named_end;

	/* With no named argument only the hidden pointer, if any, comes before the variadic part. */
	named_end = 0;
	if (layout->ret.by_hidden_pointer)
		named_end = I386_HIDDEN_POINTER_SIZE;

	/* Otherwise the variadic part starts where the last named argument ends. */
	if (layout->arg_count > 0) {
		last = &layout->args[layout->arg_count - 1];
		named_end = last->stack_offset + last->stack_size;
	}

	/* Succeeded: the distance from ebp. */
	return I386_ARGUMENT_BASE + named_end;
}

/*
 * Returns the bytes one variadic argument of type takes, rounded up to a multiple of 4.
 *
 * An aggregate is copied by value, so it takes its own size.
 */
uint64_t
i386_va_arg_size(
	enum ir_type type,
	const struct ir_agg *agg)
{
	/* A variadic argument cannot be void. */
	if (type == IR_VOID)
		zc_internal_error(__FILE__, __LINE__, "void variadic argument");

	/* The value is read from the argument area in whole words. */
	return cg_align_up(i386_value_size(type, agg), I386_WORD_SIZE);
}

/*
 * Places the parameters and the return value of an IR function.
 *
 * The types and aggregates are copied out of the function's parameter list into
 * arrays of the arena, since i386_layout_call takes them as arrays.
 */
void
i386_layout_params(
	const struct ir_module *module,
	const struct ir_func *func,
	struct zc_arena *arena,
	struct i386_call_layout *layout)
{
	const struct ir_param *param;
	enum ir_type *types;
	const struct ir_agg **aggs;
	unsigned count;
	unsigned number;
	int soft_float;

	/* One entry per parameter; the arrays are never empty so that the allocation has a size. */
	count = (unsigned)func->params.count;
	types = zc_arena_alloc(arena, ((size_t)count + 1) * sizeof(enum ir_type), sizeof(enum ir_type));
	aggs = zc_arena_alloc(arena, ((size_t)count + 1) * sizeof(const struct ir_agg *), sizeof(const struct ir_agg *));

	/* Takes the type and the aggregate layout of each parameter. */
	for (number = 0;
	     number < count;
	     number++) {
		param = ir_param_at(func, number);
		types[number] = param->type;
		aggs[number] = param->agg;
	}

	/* Software floating point is a property of the module: it decides where a float result comes back. */
	soft_float = 0;
	if ((module->features & ZC_FEAT_SOFT_FLOAT) != 0)
		soft_float = 1;

	/* The placement is the caller's. */
	i386_layout_call(count, types, (const struct ir_agg *const *)aggs, func->ret_type, func->ret_agg, soft_float, arena, layout);
	if (IR_CC_REGPARM_COUNT(func->call_conv) != 0 && !func->variadic)
		i386_layout_regparm(layout, types, (const struct ir_agg *const *)aggs, IR_CC_REGPARM_COUNT(func->call_conv));
}

/*
 * Returns the bytes a value of type takes before rounding to words.
 *
 * Integers narrower than a word are widened by the caller, so they take one
 * word after rounding; a double and a long long take two.  long double is
 * binary64 on this target, so F80 and F128 are a mistake of the caller.
 */
static uint64_t
i386_value_size(
	enum ir_type type,
	const struct ir_agg *agg)
{
	/* An aggregate is copied whole, and its size comes from the front end. */
	if (type == IR_BLK) {
		if (agg == NULL)
			zc_internal_error(__FILE__, __LINE__, "aggregate without layout");
		return agg->size;
	}

	/* The extended floating-point types have no place on this target. */
	if (type == IR_F80 || type == IR_F128)
		zc_internal_error(__FILE__, __LINE__, "extended float on i386");

	/* A scalar takes the size of its type. */
	return ir_type_size(type);
}

/*
 * Decides where a return value comes back and records it in layout.
 */
static void
i386_place_return(
	struct i386_call_layout *layout,
	enum ir_type ret_type,
	const struct ir_agg *ret_agg,
	int soft_float)
{
	/* Nothing comes back from a void function. */
	if (ret_type == IR_VOID)
		return;

	/* The extended floating-point types have no place on this target. */
	if (ret_type == IR_F80 || ret_type == IR_F128)
		zc_internal_error(__FILE__, __LINE__, "extended float on i386");

	/* A _Complex float (two floats, 8 bytes) comes back in edx:eax, the real part in eax, the same with and without x87. */
	if (ret_type == IR_BLK && ret_agg != NULL && (ret_agg->flags & IR_AGG_COMPLEX) != 0 && ret_agg->size == I386_COMPLEX_FLOAT_SIZE) {
		layout->ret.reg_count = 2;
		return;
	}

	/* An aggregate is written to memory the caller names with a hidden first argument, and the callee pops it. */
	if (ret_type == IR_BLK) {
		if (ret_agg == NULL)
			zc_internal_error(__FILE__, __LINE__, "aggregate result without layout");
		layout->ret.by_hidden_pointer = 1;
		layout->ret.stack_offset = 0;
		layout->ret.stack_size = I386_HIDDEN_POINTER_SIZE;
		layout->callee_pops = (int)I386_HIDDEN_POINTER_SIZE;
		return;
	}

	/* A float or a double comes back in st(0), or in eax and edx:eax when the code uses no x87 instruction. */
	if (ret_type == IR_F32 || ret_type == IR_F64) {
		if (!soft_float) {
			layout->ret.in_x87 = 1;
			return;
		}
		layout->ret.reg_count = (ret_type == IR_F64) ? 2 : 1;
		return;
	}

	/* A long long comes back in edx:eax, every other integer in eax. */
	if (ret_type == IR_I64) {
		layout->ret.reg_count = 2;
		return;
	}
	layout->ret.reg_count = 1;
}
