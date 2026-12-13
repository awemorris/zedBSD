/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The calling convention of the GNU m68k ABI (68030 and 68040).
 *
 * Every argument travels on the stack in slots of whole 4-byte words, the
 * first at the lowest address, so the layout is a running offset and nothing
 * is classified.  A value narrower than a word sits at the end of its slot (a
 * char at slot + 3, a short at slot + 2, an aggregate of 1 to 3 bytes at
 * slot + 4 - size), and the callee widens it itself.  Integers and pointers
 * come back in d0 and a long long in d0:d1.  A floating-point result is in
 * fp0, or in d0 and d0:d1 when the code is compiled for software floating
 * point.  A struct or union whose size and alignment match an integer type
 * comes back in d0 or d0:d1; a struct that is one float or one double comes
 * back in fp0 with hardware floating point; any other aggregate is written to
 * a buffer whose address the caller passes in a0 and the callee returns in d0.
 * The caller pops the arguments.  long double is binary64 on this target, so
 * F80 and F128 never reach this file.
 *
 * Facts referenced: the GNU Compiler Collection manual, "M680x0 Options"
 * (-mno-rtd, -malign-int) and "Code Gen Options" (-fpcc-struct-return: the
 * short structures and unions returned like an integer), and the layouts
 * observed in objects compiled by GCC 14.4.0 for m68k-elf.
 */

#include <string.h>
#include <stdint.h>

#include "lib/zc.h"
#include "ir/ir.h"
#include "cg/cg.h"
#include "as/as.h"
#include "m68k/m68k.h"

/* The size of one stack word, the unit every argument slot is a multiple of. */
#define M68K_WORD_SIZE		4U

/* The distance from a6 to the first argument word: the saved a6 and the return address. */
#define M68K_ARGUMENT_BASE	8U

/* Where a char and a short sit inside their slot, which is the end of the slot on a big endian machine. */
#define M68K_CHAR_VALUE_OFFSET	3U
#define M68K_SHORT_VALUE_OFFSET	2U

/* The sizes of the integer types an aggregate result can match, and the alignment below which it cannot match a 2, 4 or 8 byte type. */
#define M68K_SIZE_BYTE		1U
#define M68K_SIZE_SHORT		2U
#define M68K_SIZE_LONG		4U
#define M68K_SIZE_LONGLONG	8U
#define M68K_MIN_SCALAR_ALIGN	2U

static uint64_t m68k_value_size(enum ir_type type, const struct ir_agg *agg);
static unsigned m68k_value_offset(enum ir_type type, uint64_t size);
static int m68k_aggregate_is_one_float(const struct ir_agg *agg);
static unsigned m68k_aggregate_register_count(const struct ir_agg *agg);
static void m68k_place_return(struct m68k_call_layout *layout, enum ir_type ret_type, const struct ir_agg *ret_agg, int soft_float);

/*
 * Places the arguments and the return value of a call or of a function's parameters on the stack.
 *
 * Offsets count from the first argument word, which is at 4(sp) in the callee
 * on entry and at 0(sp) in the caller at the call.  The address of an
 * aggregate result travels in a0, not on the stack, so it does not move the
 * arguments.  The argument area is a multiple of 4 bytes: the caller pops it.
 */
void
m68k_layout_call(
	unsigned count,
	const enum ir_type *types,
	const struct ir_agg *const *aggs,
	enum ir_type ret_type,
	const struct ir_agg *ret_agg,
	int soft_float,
	struct zc_arena *arena,
	struct m68k_call_layout *layout)
{
	struct m68k_arg_loc *loc;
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
		layout->args = zc_arena_alloc(arena, (size_t)count * sizeof(struct m68k_arg_loc), 8);

	/* Decides where the return value comes back. */
	m68k_place_return(layout, ret_type, ret_agg, soft_float);

	/* Places the arguments from left to right, each in the next slot. */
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
		size = m68k_value_size(types[arg_number], agg);

		/* The slot is whole words from the running offset, and the value sits at its end when it is narrower than a word. */
		loc->stack_offset = offset;
		loc->stack_size = cg_align_up(size, M68K_WORD_SIZE);
		loc->value_offset = m68k_value_offset(types[arg_number], size);
		offset += loc->stack_size;
	}

	/* The argument area is the end of the last slot. */
	layout->stack_bytes = offset;
}

/*
 * Returns the offset from a6 of the first variadic argument.
 *
 * It is the end of the named arguments, after the saved a6 and the return
 * address.
 */
uint64_t
m68k_va_start_offset(
	const struct m68k_call_layout *layout)
{
	/* Succeeded: the variadic part starts where the argument area of the named arguments ends. */
	return M68K_ARGUMENT_BASE + layout->stack_bytes;
}

/*
 * Returns the bytes one variadic argument of type takes: its size rounded up to a multiple of 4.
 *
 * An aggregate is copied by value, so it takes its own size; one of less than
 * 4 bytes takes a whole word.
 */
uint64_t
m68k_va_arg_size(
	enum ir_type type,
	const struct ir_agg *agg)
{
	/* A variadic argument cannot be void. */
	if (type == IR_VOID)
		zc_internal_error(__FILE__, __LINE__, "void variadic argument");

	/* The value is read from the argument area in whole words. */
	return cg_align_up(m68k_value_size(type, agg), M68K_WORD_SIZE);
}

/*
 * Places the parameters and the return value of an IR function.
 *
 * The types and aggregates are copied out of the function's parameter list into
 * arrays of the arena, since m68k_layout_call takes them as arrays.
 */
void
m68k_layout_params(
	const struct ir_module *module,
	const struct ir_func *func,
	struct zc_arena *arena,
	struct m68k_call_layout *layout)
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
	m68k_layout_call(count, types, (const struct ir_agg *const *)aggs, func->ret_type, func->ret_agg, soft_float, arena, layout);
}

/*
 * Returns the bytes a value of type takes before rounding to words.
 *
 * long double is binary64 on this target, so F80 and F128 are a mistake of the
 * caller.
 */
static uint64_t
m68k_value_size(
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
		zc_internal_error(__FILE__, __LINE__, "extended float on m68k");

	/* A scalar takes the size of its type. */
	return ir_type_size(type);
}

/*
 * Returns the byte of its slot where a value starts.
 *
 * A char and a short, and an aggregate of 1 to 3 bytes, are right-justified in
 * the slot; every other value starts at the beginning of its slot.
 */
static unsigned
m68k_value_offset(
	enum ir_type type,
	uint64_t size)
{
	/* A char sits in the last byte of its slot. */
	if (type == IR_I8)
		return M68K_CHAR_VALUE_OFFSET;

	/* A short sits in the last two bytes. */
	if (type == IR_I16)
		return M68K_SHORT_VALUE_OFFSET;

	/* An aggregate narrower than a word is right-justified too; a larger one is left-justified. */
	if (type == IR_BLK && size >= 1 && size < M68K_WORD_SIZE)
		return (unsigned)(M68K_WORD_SIZE - size);

	/* Everything else starts at the beginning. */
	return 0;
}

/*
 * Tells whether an aggregate result comes back in fp0 with hardware floating point.
 *
 * That is a struct (not a union) whose only scalar is one float or one double
 * at offset 0 and which is exactly as large as that float or double.
 */
static int
m68k_aggregate_is_one_float(
	const struct ir_agg *agg)
{
	/* A union, or a struct that contains one, goes through the integer rule. */
	if ((agg->flags & IR_AGG_UNION) != 0)
		return 0;

	/* It must be exactly one scalar. */
	if (agg->leaf_count != 1 || agg->leaves == NULL)
		return 0;

	/* A float and a double are the cases, and the struct must not be larger than the scalar (so the scalar is at offset 0). */
	if (agg->leaves[0].type == IR_F32 && agg->size == 4)
		return 1;
	if (agg->leaves[0].type == IR_F64 && agg->size == 8)
		return 1;
	return 0;
}

/*
 * Returns how many data registers carry an aggregate result: 1 (d0), 2 (d0:d1) or 0 when it goes through memory.
 *
 * Only a size and alignment that match an integer type come back in registers:
 * 1 byte, or 2, 4 or 8 bytes with an alignment of at least 2.
 */
static unsigned
m68k_aggregate_register_count(
	const struct ir_agg *agg)
{
	/* A single byte matches a char, whatever its alignment. */
	if (agg->size == M68K_SIZE_BYTE)
		return 1;

	/* The wider integer types need the alignment of a short at least: an array of chars is in memory. */
	if (agg->align < M68K_MIN_SCALAR_ALIGN)
		return 0;
	if (agg->size == M68K_SIZE_SHORT || agg->size == M68K_SIZE_LONG)
		return 1;
	if (agg->size == M68K_SIZE_LONGLONG)
		return 2;

	/* Any other size is in memory. */
	return 0;
}

/*
 * Decides where a return value comes back and records it in layout.
 */
static void
m68k_place_return(
	struct m68k_call_layout *layout,
	enum ir_type ret_type,
	const struct ir_agg *ret_agg,
	int soft_float)
{
	unsigned registers;

	/* Nothing comes back from a void function. */
	if (ret_type == IR_VOID)
		return;

	/* The extended floating-point types have no place on this target. */
	if (ret_type == IR_F80 || ret_type == IR_F128)
		zc_internal_error(__FILE__, __LINE__, "extended float on m68k");

	/* An aggregate is in registers, in fp0 or in a buffer the caller names in a0. */
	if (ret_type == IR_BLK) {
		if (ret_agg == NULL)
			zc_internal_error(__FILE__, __LINE__, "aggregate result without layout");

		/* With hardware floating point a struct that is one float or double behaves like that scalar. */
		if (!soft_float && m68k_aggregate_is_one_float(ret_agg)) {
			layout->ret.in_fp0 = 1;
			return;
		}

		/* A short aggregate that matches an integer type comes back in d0 or d0:d1. */
		registers = m68k_aggregate_register_count(ret_agg);
		if (registers > 0) {
			layout->ret.reg_count = registers;
			return;
		}

		/* The rest are written to the caller's buffer, and the callee returns its address in d0. */
		layout->ret.by_hidden_pointer = 1;
		return;
	}

	/* A float or a double comes back in fp0, or in d0 and d0:d1 when the code uses no FPU instruction. */
	if (ret_type == IR_F32 || ret_type == IR_F64) {
		if (!soft_float) {
			layout->ret.in_fp0 = 1;
			return;
		}
		layout->ret.reg_count = (ret_type == IR_F64) ? 2 : 1;
		return;
	}

	/* A long long comes back in d0:d1, every other integer and a pointer in d0. */
	if (ret_type == IR_I64) {
		layout->ret.reg_count = 2;
		return;
	}
	layout->ret.reg_count = 1;
}
