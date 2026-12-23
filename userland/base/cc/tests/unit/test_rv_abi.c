/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the lp64d calling convention.
 *
 * Every expected value was worked out by hand from the rules of the
 * standard (the integer calling convention, the hardware floating-point
 * convention and the rule for variadic arguments), not from the output of
 * the code under test.  Each test says which rule decides the expectation.
 *
 * Values referenced: [RVPSABI] v1.0, "Integer Calling Convention" and
 * "Hardware Floating-point Calling Convention".
 */

#include <stdio.h>
#include <stdint.h>

#define CHECK_IMPLEMENTATION
#include "tests/check.h"
#include "lib/zc.h"
#include "lib/zc_target.h"
#include "ir/ir.h"
#include "cg/cg.h"
#include "as/as.h"
#include "ld/ld.h"
#include "riscv64/rv.h"

/* The integer argument registers a0 to a7 and the floating ones fa0 to fa7, by number. */
#define A(number)	((cg_reg)(RV_X10 + (number)))
#define FA(number)	((cg_reg)(RV_F10 + (number)))

/*
 * The leaves of the aggregates the tests pass, in offset order.  A union
 * lists the leaves of its members at the same offsets.
 */

/* struct { double a; } */
static const struct ir_agg_leaf leaves_one_double[] = { {0, IR_F64, 0} };

/* struct { float a; } */
static const struct ir_agg_leaf leaves_one_float[] = { {0, IR_F32, 0} };

/* struct { float a, b; } */
static const struct ir_agg_leaf leaves_two_floats[] = { {0, IR_F32, 0}, {4, IR_F32, 0} };

/* struct { float a; int b; } */
static const struct ir_agg_leaf leaves_float_int[] = { {0, IR_F32, 0}, {4, IR_I32, 0} };

/* struct { int a; double b; } */
static const struct ir_agg_leaf leaves_int_double[] = { {0, IR_I32, 0}, {8, IR_F64, 0} };

/* struct { double a; long b; } */
static const struct ir_agg_leaf leaves_double_long[] = { {0, IR_F64, 0}, {8, IR_I64, 0} };

/* struct { long a; double b; } */
static const struct ir_agg_leaf leaves_long_double[] = { {0, IR_I64, 0}, {8, IR_F64, 0} };

/* struct { double a, b; } */
static const struct ir_agg_leaf leaves_two_doubles[] = { {0, IR_F64, 0}, {8, IR_F64, 0} };

/* struct { double a; float b; } */
static const struct ir_agg_leaf leaves_double_float[] = { {0, IR_F64, 0}, {8, IR_F32, 0} };

/* struct { float a; float b __attribute__((aligned(8))); }: a gap between the two leaves */
static const struct ir_agg_leaf leaves_float_gap_float[] = { {0, IR_F32, 0}, {8, IR_F32, 0} };

/* struct { double a; double b __attribute__((aligned(32))); } */
static const struct ir_agg_leaf leaves_double_far_double[] = { {0, IR_F64, 0}, {32, IR_F64, 0} };

/* A malformed layout whose two leaves are not in offset order. */
static const struct ir_agg_leaf leaves_unordered[] = { {8, IR_F64, 0}, {0, IR_I64, 0} };

/* struct { float a, b, c; } */
static const struct ir_agg_leaf leaves_three_floats[] = { {0, IR_F32, 0}, {4, IR_F32, 0}, {8, IR_F32, 0} };

/* struct { int a, b; } */
static const struct ir_agg_leaf leaves_two_ints[] = { {0, IR_I32, 0}, {4, IR_I32, 0} };

/* struct { int a, b, c; } */
static const struct ir_agg_leaf leaves_three_ints[] = { {0, IR_I32, 0}, {4, IR_I32, 0}, {8, IR_I32, 0} };

/* struct { long a; } */
static const struct ir_agg_leaf leaves_one_long[] = { {0, IR_I64, 0} };

/* struct { long a, b; } */
static const struct ir_agg_leaf leaves_two_longs[] = { {0, IR_I64, 0}, {8, IR_I64, 0} };

/* struct { char a; } */
static const struct ir_agg_leaf leaves_one_char[] = { {0, IR_I8, 0} };

/* struct { long double a; } */
static const struct ir_agg_leaf leaves_one_long_double[] = { {0, IR_F128, 0} };

/* struct __attribute__((packed)) { float a; unsigned b : 24; }: b is one leaf of its declared type over the 3 bytes of its bits */
static const struct ir_agg_leaf leaves_packed_float_bits24[] = { {0, IR_F32, 0}, {4, IR_I32, 3} };

/* struct __attribute__((packed)) { unsigned a : 8; float b; }: the declared type of a reaches into b */
static const struct ir_agg_leaf leaves_packed_bits8_float[] = { {0, IR_I32, 1}, {1, IR_F32, 0} };

/* struct { float a; unsigned long long b : 24; }: b's bits start at byte 4, inside its unit of 8 at byte 0 */
static const struct ir_agg_leaf leaves_float_long_bits24[] = { {0, IR_F32, 0}, {4, IR_I64, 3} };

/* struct { float a; unsigned b : 4, c : 4; }: two bit-fields in one byte are two integer members */
static const struct ir_agg_leaf leaves_float_two_bitfields[] = { {0, IR_F32, 0}, {4, IR_I32, 1}, {4, IR_I32, 1} };

/* union { float a; int b; } */
static const struct ir_agg_leaf leaves_union_float_int[] = { {0, IR_F32, 0}, {0, IR_I32, 0} };

/* union { float a; } */
static const struct ir_agg_leaf leaves_union_float[] = { {0, IR_F32, 0} };

/*
 * The layouts of the aggregates: size, alignment, leaf count, leaves, flags.
 * An aggregate that no rule flattens and that is long lists no leaves, as
 * the front end does beyond 64 bytes.
 */

static const struct ir_agg agg_one_double = { 8, 8, 1, leaves_one_double, 0, 8 };
static const struct ir_agg agg_one_float = { 4, 4, 1, leaves_one_float, 0, 4 };
static const struct ir_agg agg_two_floats = { 8, 4, 2, leaves_two_floats, 0, 4 };
static const struct ir_agg agg_float_int = { 8, 4, 2, leaves_float_int, 0, 4 };
static const struct ir_agg agg_int_double = { 16, 8, 2, leaves_int_double, 0, 8 };
static const struct ir_agg agg_double_long = { 16, 8, 2, leaves_double_long, 0, 8 };
static const struct ir_agg agg_long_double = { 16, 8, 2, leaves_long_double, 0, 8 };
static const struct ir_agg agg_two_doubles = { 16, 8, 2, leaves_two_doubles, 0, 8 };
static const struct ir_agg agg_double_float = { 16, 8, 2, leaves_double_float, 0, 8 };
static const struct ir_agg agg_float_gap_float = { 16, 8, 2, leaves_float_gap_float, 0, 8 };
static const struct ir_agg agg_double_far_double = { 64, 32, 2, leaves_double_far_double, 0, 32 };
static const struct ir_agg agg_unordered = { 16, 8, 2, leaves_unordered, 0, 8 };
static const struct ir_agg agg_complex_double = { 16, 8, 2, leaves_two_doubles, IR_AGG_COMPLEX, 8 };
static const struct ir_agg agg_complex_float = { 8, 4, 2, leaves_two_floats, IR_AGG_COMPLEX, 4 };
static const struct ir_agg agg_three_floats = { 12, 4, 3, leaves_three_floats, 0, 4 };
static const struct ir_agg agg_two_ints = { 8, 4, 2, leaves_two_ints, 0, 4 };
static const struct ir_agg agg_three_ints = { 12, 4, 3, leaves_three_ints, 0, 4 };
static const struct ir_agg agg_one_long = { 8, 8, 1, leaves_one_long, 0, 8 };
static const struct ir_agg agg_one_long_aligned16 = { 8, 16, 1, leaves_one_long, 0, 16 };
static const struct ir_agg agg_two_longs = { 16, 8, 2, leaves_two_longs, 0, 8 };
static const struct ir_agg agg_two_longs_aligned16 = { 16, 16, 2, leaves_two_longs, 0, 16 };
static const struct ir_agg agg_two_longs_aligned32 = { 16, 32, 2, leaves_two_longs, 0, 32 };
static const struct ir_agg agg_one_char = { 1, 1, 1, leaves_one_char, 0, 1 };
static const struct ir_agg agg_one_long_double = { 16, 16, 1, leaves_one_long_double, 0, 16 };
static const struct ir_agg agg_packed_float_bits24 = { 7, 1, 2, leaves_packed_float_bits24, 0, 1 };
static const struct ir_agg agg_packed_bits8_float = { 5, 1, 2, leaves_packed_bits8_float, 0, 1 };
static const struct ir_agg agg_float_long_bits24 = { 8, 8, 2, leaves_float_long_bits24, 0, 8 };
static const struct ir_agg agg_float_two_bitfields = { 8, 4, 3, leaves_float_two_bitfields, 0, 4 };
static const struct ir_agg agg_union_float_int = { 4, 4, 2, leaves_union_float_int, IR_AGG_UNION, 4 };
static const struct ir_agg agg_union_float = { 4, 4, 1, leaves_union_float, IR_AGG_UNION, 4 };
static const struct ir_agg agg_overlap_without_flag = { 4, 4, 2, leaves_union_float_int, 0, 4 };
static const struct ir_agg agg_16_bytes = { 16, 1, 0, NULL, 0, 1 };
static const struct ir_agg agg_17_bytes = { 17, 1, 0, NULL, 0, 1 };
static const struct ir_agg agg_24_bytes = { 24, 1, 0, NULL, 0, 1 };
static const struct ir_agg agg_100_bytes = { 100, 4, 0, NULL, 0, 4 };
static const struct ir_agg agg_empty = { 0, 1, 0, NULL, 0, 1 };
static const struct ir_agg agg_no_leaf_count = { 8, 8, 0, leaves_one_double, 0, 8 };

/* Checks that an unsigned value is the expected one, naming the line of the test that asked. */
static void
expect_u64(
	int line,
	const char *what,
	uint64_t actual,
	uint64_t expected)
{
	/* Counts the check and reports a difference with the line of the caller. */
	check_count++;
	if (actual != expected)
		check_fail_u64(__FILE__, line, what, actual, expected);
}

/* Checks the shape of an argument: how many parts it has, whether an address travels, and how many stack bytes it takes. */
static void
expect_loc(
	int line,
	const struct rv_arg_loc *loc,
	unsigned part_count,
	int by_reference,
	uint64_t stack_size)
{
	/* Compares the three fields every argument has. */
	expect_u64(line, "part_count", loc->part_count, part_count);
	expect_u64(line, "by_reference", (uint64_t)loc->by_reference, (uint64_t)by_reference);
	expect_u64(line, "stack_size", loc->stack_size, stack_size);
}

/* Checks one part that travels in a register. */
static void
expect_reg_part(
	int line,
	const struct rv_arg_loc *loc,
	unsigned index,
	cg_reg reg,
	uint64_t value_offset,
	unsigned size,
	int is_float,
	enum ir_type type)
{
	/* Compares the register, the place inside the value, the bytes and the kind of the part. */
	expect_u64(line, "part reg", loc->parts[index].reg, reg);
	expect_u64(line, "part value_offset", loc->parts[index].value_offset, value_offset);
	expect_u64(line, "part size", loc->parts[index].size, size);
	expect_u64(line, "part is_float", (uint64_t)loc->parts[index].is_float, (uint64_t)is_float);
	expect_u64(line, "part type", (uint64_t)loc->parts[index].type, (uint64_t)type);
	expect_u64(line, "part stack_offset", loc->parts[index].stack_offset, 0);
}

/* Checks one part that travels on the stack. */
static void
expect_stack_part(
	int line,
	const struct rv_arg_loc *loc,
	unsigned index,
	uint64_t stack_offset,
	uint64_t value_offset,
	unsigned size,
	enum ir_type type)
{
	/* A stacked part has no register. */
	expect_u64(line, "part reg", loc->parts[index].reg, CG_REG_NONE);
	expect_u64(line, "part is_float", (uint64_t)loc->parts[index].is_float, 0);
	expect_u64(line, "stack_offset", loc->parts[index].stack_offset, stack_offset);
	expect_u64(line, "part value_offset", loc->parts[index].value_offset, value_offset);
	expect_u64(line, "part size", loc->parts[index].size, size);
	expect_u64(line, "part type", (uint64_t)loc->parts[index].type, (uint64_t)type);
}

/* Checks the counters a layout ends with. */
static void
expect_counts(
	int line,
	const struct rv_call_layout *layout,
	unsigned gp_used,
	unsigned fp_used,
	uint64_t stack_bytes)
{
	/* Compares the registers handed out and the size of the outgoing area. */
	expect_u64(line, "gp_used", layout->gp_used, gp_used);
	expect_u64(line, "fp_used", layout->fp_used, fp_used);
	expect_u64(line, "stack_bytes", layout->stack_bytes, stack_bytes);
}

/* Checks that a return value travels in nothing. */
static void
expect_void_return(
	int line,
	const struct rv_call_layout *layout)
{
	/* A void result has no part and no hidden address. */
	expect_loc(line, &layout->ret, 0, 0, 0);
	expect_u64(line, "hidden_result", (uint64_t)layout->ret.hidden_result, 0);
}

/* Checks rv scalar ints. */
static void
test_rv_scalar_ints(void)
{
	struct zc_arena arena;
	struct rv_call_layout layout;
	enum ir_type types[9];
	unsigned index;

	/* Nine 32-bit integers: the integer convention has eight argument registers. */
	zc_arena_init(&arena, 4096);
	for (index = 0;
	     index < 9;
	     index++)
		types[index] = IR_I32;

	rv_layout_call(9, types, NULL, NULL, IR_VOID, NULL, &arena, &layout);

	/* The first eight go to a0 to a7, one register each, 4 bytes of the register. */
	for (index = 0;
	     index < 8;
	     index++) {
		expect_loc(__LINE__, &layout.args[index], 1, 0, 0);
		expect_reg_part(__LINE__, &layout.args[index], 0, A(index), 0, 4, 0, IR_I32);
	}

	/* The ninth takes the first stack slot: the slot is 8 bytes though the value is 4. */
	expect_loc(__LINE__, &layout.args[8], 1, 0, 8);
	expect_stack_part(__LINE__, &layout.args[8], 0, 0, 0, 4, IR_I32);

	/* Eight integer registers, no floating one, and 8 stack bytes rounded up to the stack alignment. */
	expect_counts(__LINE__, &layout, 8, 0, 16);
	expect_void_return(__LINE__, &layout);

	zc_arena_free(&arena);
}

/* Checks rv scalar doubles. */
static void
test_rv_scalar_doubles(void)
{
	struct zc_arena arena;
	struct rv_call_layout layout;
	enum ir_type types[10];
	unsigned index;

	/* Ten doubles: the hardware convention has eight floating argument registers. */
	zc_arena_init(&arena, 4096);
	for (index = 0;
	     index < 10;
	     index++)
		types[index] = IR_F64;

	rv_layout_call(10, types, NULL, NULL, IR_VOID, NULL, &arena, &layout);

	/* The first eight go to fa0 to fa7. */
	for (index = 0;
	     index < 8;
	     index++) {
		expect_loc(__LINE__, &layout.args[index], 1, 0, 0);
		expect_reg_part(__LINE__, &layout.args[index], 0, FA(index), 0, 8, 1, IR_F64);
	}

	/* When the floating registers are used up, a double travels as an 8-byte integer in a0 and then a1. */
	expect_loc(__LINE__, &layout.args[8], 1, 0, 0);
	expect_reg_part(__LINE__, &layout.args[8], 0, A(0), 0, 8, 0, IR_F64);
	expect_loc(__LINE__, &layout.args[9], 1, 0, 0);
	expect_reg_part(__LINE__, &layout.args[9], 0, A(1), 0, 8, 0, IR_F64);

	expect_counts(__LINE__, &layout, 2, 8, 0);

	zc_arena_free(&arena);
}

/* Checks rv long double pair. */
static void
test_rv_long_double_pair(void)
{
	struct zc_arena arena;
	struct rv_call_layout layout;
	enum ir_type types[2];

	/* int, long double: a named 2*XLEN scalar is not aligned to an even register. */
	zc_arena_init(&arena, 4096);
	types[0] = IR_I32;
	types[1] = IR_F128;

	rv_layout_call(2, types, NULL, NULL, IR_VOID, NULL, &arena, &layout);

	expect_reg_part(__LINE__, &layout.args[0], 0, A(0), 0, 4, 0, IR_I32);

	/* The low 8 bytes are in the lower-numbered register and the high 8 bytes in the next one. */
	expect_loc(__LINE__, &layout.args[1], 2, 0, 0);
	expect_reg_part(__LINE__, &layout.args[1], 0, A(1), 0, 8, 0, IR_I64);
	expect_reg_part(__LINE__, &layout.args[1], 1, A(2), 8, 8, 0, IR_I64);

	expect_counts(__LINE__, &layout, 3, 0, 0);

	zc_arena_free(&arena);
}

/* Checks rv long double split. */
static void
test_rv_long_double_split(void)
{
	struct zc_arena arena;
	struct rv_call_layout layout;
	enum ir_type types[8];
	unsigned index;

	/* Seven integers leave exactly one register for a long double. */
	zc_arena_init(&arena, 4096);
	for (index = 0;
	     index < 7;
	     index++)
		types[index] = IR_I32;
	types[7] = IR_F128;

	rv_layout_call(8, types, NULL, NULL, IR_VOID, NULL, &arena, &layout);

	/* The low 8 bytes go in a7 and the high 8 bytes on the stack, at the start of the arguments. */
	expect_loc(__LINE__, &layout.args[7], 2, 0, 8);
	expect_reg_part(__LINE__, &layout.args[7], 0, A(7), 0, 8, 0, IR_I64);
	expect_stack_part(__LINE__, &layout.args[7], 1, 0, 8, 8, IR_I64);

	expect_counts(__LINE__, &layout, 8, 0, 16);

	zc_arena_free(&arena);
}

/* Checks rv flatten one double. */
static void
test_rv_flatten_one_double(void)
{
	struct zc_arena arena;
	struct rv_call_layout layout;
	struct rv_part parts[2];
	enum ir_type types[1];
	const struct ir_agg *aggs[1];
	unsigned count;
	int flat;

	/* A struct with one double is passed like a double: one floating register. */
	flat = rv_flatten_agg(&agg_one_double, parts, &count);
	expect_u64(__LINE__, "flatten", (uint64_t)flat, 1);
	expect_u64(__LINE__, "count", count, 1);
	expect_u64(__LINE__, "is_float", (uint64_t)parts[0].is_float, 1);
	expect_u64(__LINE__, "type", (uint64_t)parts[0].type, (uint64_t)IR_F64);
	expect_u64(__LINE__, "size", parts[0].size, 8);
	expect_u64(__LINE__, "value_offset", parts[0].value_offset, 0);

	/* The layout puts it in fa0. */
	zc_arena_init(&arena, 4096);
	types[0] = IR_BLK;
	aggs[0] = &agg_one_double;
	rv_layout_call(1, types, aggs, NULL, IR_VOID, NULL, &arena, &layout);
	expect_loc(__LINE__, &layout.args[0], 1, 0, 0);
	expect_reg_part(__LINE__, &layout.args[0], 0, FA(0), 0, 8, 1, IR_F64);
	expect_counts(__LINE__, &layout, 0, 1, 0);

	/* A struct with one float is the same with a 4-byte part. */
	flat = rv_flatten_agg(&agg_one_float, parts, &count);
	expect_u64(__LINE__, "flatten float", (uint64_t)flat, 1);
	expect_u64(__LINE__, "count float", count, 1);
	expect_u64(__LINE__, "type float", (uint64_t)parts[0].type, (uint64_t)IR_F32);
	expect_u64(__LINE__, "size float", parts[0].size, 4);

	zc_arena_free(&arena);
}

/* Checks rv flatten two floats. */
static void
test_rv_flatten_two_floats(void)
{
	struct zc_arena arena;
	struct rv_call_layout layout;
	struct rv_part parts[2];
	enum ir_type types[1];
	const struct ir_agg *aggs[1];
	unsigned count;
	int flat;

	/* Two floating leaves flatten to two floating parts in offset order. */
	flat = rv_flatten_agg(&agg_two_floats, parts, &count);
	expect_u64(__LINE__, "flatten", (uint64_t)flat, 1);
	expect_u64(__LINE__, "count", count, 2);
	expect_u64(__LINE__, "offset 0", parts[0].value_offset, 0);
	expect_u64(__LINE__, "offset 1", parts[1].value_offset, 4);
	expect_u64(__LINE__, "is_float 1", (uint64_t)parts[1].is_float, 1);

	/* The registers need not be an aligned pair: fa0 and fa1. */
	zc_arena_init(&arena, 4096);
	types[0] = IR_BLK;
	aggs[0] = &agg_two_floats;
	rv_layout_call(1, types, aggs, NULL, IR_VOID, NULL, &arena, &layout);
	expect_loc(__LINE__, &layout.args[0], 2, 0, 0);
	expect_reg_part(__LINE__, &layout.args[0], 0, FA(0), 0, 4, 1, IR_F32);
	expect_reg_part(__LINE__, &layout.args[0], 1, FA(1), 4, 4, 1, IR_F32);
	expect_counts(__LINE__, &layout, 0, 2, 0);

	/* A gap between the leaves (an alignment attribute) does not stop the flattening; the parts keep their offsets. */
	types[0] = IR_BLK;
	aggs[0] = &agg_float_gap_float;
	rv_layout_call(1, types, aggs, NULL, IR_VOID, NULL, &arena, &layout);
	expect_reg_part(__LINE__, &layout.args[0], 0, FA(0), 0, 4, 1, IR_F32);
	expect_reg_part(__LINE__, &layout.args[0], 1, FA(1), 8, 4, 1, IR_F32);

	/* A double and a float are two floating reals as well. */
	aggs[0] = &agg_double_float;
	rv_layout_call(1, types, aggs, NULL, IR_VOID, NULL, &arena, &layout);
	expect_reg_part(__LINE__, &layout.args[0], 0, FA(0), 0, 8, 1, IR_F64);
	expect_reg_part(__LINE__, &layout.args[0], 1, FA(1), 8, 4, 1, IR_F32);

	/* A complex double and a complex float travel as a struct of two reals. */
	flat = rv_flatten_agg(&agg_complex_double, parts, &count);
	expect_u64(__LINE__, "flatten complex double", (uint64_t)flat, 1);
	expect_u64(__LINE__, "count complex double", count, 2);
	expect_u64(__LINE__, "complex double type", (uint64_t)parts[1].type, (uint64_t)IR_F64);
	flat = rv_flatten_agg(&agg_complex_float, parts, &count);
	expect_u64(__LINE__, "flatten complex float", (uint64_t)flat, 1);
	expect_u64(__LINE__, "complex float type", (uint64_t)parts[0].type, (uint64_t)IR_F32);

	/* A struct of two doubles that is 64 bytes long (the second aligned far away) still flattens: the rule has no size limit. */
	aggs[0] = &agg_double_far_double;
	rv_layout_call(1, types, aggs, NULL, IR_VOID, NULL, &arena, &layout);
	expect_loc(__LINE__, &layout.args[0], 2, 0, 0);
	expect_reg_part(__LINE__, &layout.args[0], 0, FA(0), 0, 8, 1, IR_F64);
	expect_reg_part(__LINE__, &layout.args[0], 1, FA(1), 32, 8, 1, IR_F64);

	zc_arena_free(&arena);
}

/* Checks rv flatten float int. */
static void
test_rv_flatten_float_int(void)
{
	struct zc_arena arena;
	struct rv_call_layout layout;
	struct rv_part parts[2];
	enum ir_type types[2];
	const struct ir_agg *aggs[2];
	unsigned count;
	int flat;

	/* One floating and one integer leaf, in either order, flatten to two parts. */
	flat = rv_flatten_agg(&agg_float_int, parts, &count);
	expect_u64(__LINE__, "flatten float int", (uint64_t)flat, 1);
	expect_u64(__LINE__, "count", count, 2);
	expect_u64(__LINE__, "part 0 is_float", (uint64_t)parts[0].is_float, 1);
	expect_u64(__LINE__, "part 1 is_float", (uint64_t)parts[1].is_float, 0);
	expect_u64(__LINE__, "part 1 type", (uint64_t)parts[1].type, (uint64_t)IR_I32);
	expect_u64(__LINE__, "part 1 size", parts[1].size, 4);

	/* Leaves given out of order are taken in offset order. */
	flat = rv_flatten_agg(&agg_unordered, parts, &count);
	expect_u64(__LINE__, "flatten unordered", (uint64_t)flat, 1);
	expect_u64(__LINE__, "unordered part 0 offset", parts[0].value_offset, 0);
	expect_u64(__LINE__, "unordered part 0 is_float", (uint64_t)parts[0].is_float, 0);
	expect_u64(__LINE__, "unordered part 1 offset", parts[1].value_offset, 8);

	/* {float; int} travels in fa0 and a0. */
	zc_arena_init(&arena, 4096);
	types[0] = IR_BLK;
	aggs[0] = &agg_float_int;
	rv_layout_call(1, types, aggs, NULL, IR_VOID, NULL, &arena, &layout);
	expect_loc(__LINE__, &layout.args[0], 2, 0, 0);
	expect_reg_part(__LINE__, &layout.args[0], 0, FA(0), 0, 4, 1, IR_F32);
	expect_reg_part(__LINE__, &layout.args[0], 1, A(0), 4, 4, 0, IR_I32);
	expect_counts(__LINE__, &layout, 1, 1, 0);

	/* {int; double} travels in a0 and fa0, the integer first because it comes first in memory. */
	aggs[0] = &agg_int_double;
	rv_layout_call(1, types, aggs, NULL, IR_VOID, NULL, &arena, &layout);
	expect_reg_part(__LINE__, &layout.args[0], 0, A(0), 0, 4, 0, IR_I32);
	expect_reg_part(__LINE__, &layout.args[0], 1, FA(0), 8, 8, 1, IR_F64);

	/* {double; long}: fa0 and a0. */
	aggs[0] = &agg_double_long;
	rv_layout_call(1, types, aggs, NULL, IR_VOID, NULL, &arena, &layout);
	expect_reg_part(__LINE__, &layout.args[0], 0, FA(0), 0, 8, 1, IR_F64);
	expect_reg_part(__LINE__, &layout.args[0], 1, A(0), 8, 8, 0, IR_I64);

	/* Two integer leaves, one integer leaf, and a long double leaf are not flattened. */
	flat = rv_flatten_agg(&agg_two_ints, parts, &count);
	expect_u64(__LINE__, "two ints", (uint64_t)flat, 0);
	expect_u64(__LINE__, "two ints count", count, 0);
	flat = rv_flatten_agg(&agg_one_long, parts, &count);
	expect_u64(__LINE__, "one int", (uint64_t)flat, 0);
	flat = rv_flatten_agg(&agg_one_long_double, parts, &count);
	expect_u64(__LINE__, "one long double", (uint64_t)flat, 0);
	flat = rv_flatten_agg(&agg_24_bytes, parts, &count);
	expect_u64(__LINE__, "no leaves", (uint64_t)flat, 0);
	flat = rv_flatten_agg(&agg_no_leaf_count, parts, &count);
	expect_u64(__LINE__, "leaf count zero", (uint64_t)flat, 0);
	flat = rv_flatten_agg(NULL, parts, &count);
	expect_u64(__LINE__, "no layout", (uint64_t)flat, 0);
	expect_u64(__LINE__, "no layout count", count, 0);

	/* Two arguments each use the next registers of their own kind: {float; int} then {int; double}. */
	types[1] = IR_BLK;
	aggs[0] = &agg_float_int;
	aggs[1] = &agg_int_double;
	rv_layout_call(2, types, aggs, NULL, IR_VOID, NULL, &arena, &layout);
	expect_reg_part(__LINE__, &layout.args[1], 0, A(1), 0, 4, 0, IR_I32);
	expect_reg_part(__LINE__, &layout.args[1], 1, FA(1), 8, 8, 1, IR_F64);
	expect_counts(__LINE__, &layout, 2, 2, 0);

	zc_arena_free(&arena);
}

/* Checks that a bit-field flattens as one integer member of its declared type, carrying only the bytes of its bits. */
static void
test_rv_flatten_bitfield(void)
{
	struct zc_arena arena;
	struct rv_call_layout layout;
	struct rv_part parts[2];
	enum ir_type types[1];
	const struct ir_agg *aggs[1];
	unsigned count;
	int flat;

	/* packed {float a; unsigned b:24;} (7 bytes): fa0 and a0, the integer part the 3 bytes 4-6, not past the struct. */
	zc_arena_init(&arena, 4096);
	types[0] = IR_BLK;
	aggs[0] = &agg_packed_float_bits24;
	rv_layout_call(1, types, aggs, NULL, IR_VOID, NULL, &arena, &layout);
	expect_loc(__LINE__, &layout.args[0], 2, 0, 0);
	expect_reg_part(__LINE__, &layout.args[0], 0, FA(0), 0, 4, 1, IR_F32);
	expect_reg_part(__LINE__, &layout.args[0], 1, A(0), 4, 3, 0, IR_I32);
	expect_counts(__LINE__, &layout, 1, 1, 0);

	/* packed {unsigned a:8; float b;}: a0 carries byte 0 alone, so it neither reads nor writes the float's bytes. */
	flat = rv_flatten_agg(&agg_packed_bits8_float, parts, &count);
	expect_u64(__LINE__, "flatten bits8 float", (uint64_t)flat, 1);
	expect_u64(__LINE__, "bits8 float count", count, 2);
	expect_u64(__LINE__, "bits8 part 0 is_float", (uint64_t)parts[0].is_float, 0);
	expect_u64(__LINE__, "bits8 part 0 offset", parts[0].value_offset, 0);
	expect_u64(__LINE__, "bits8 part 0 size", parts[0].size, 1);
	expect_u64(__LINE__, "bits8 part 1 is_float", (uint64_t)parts[1].is_float, 1);
	expect_u64(__LINE__, "bits8 part 1 offset", parts[1].value_offset, 1);

	/* {float a; unsigned long long b:24;}: the member is at byte 4, so it does not overlap the float and the struct flattens. */
	flat = rv_flatten_agg(&agg_float_long_bits24, parts, &count);
	expect_u64(__LINE__, "flatten long bits24", (uint64_t)flat, 1);
	expect_u64(__LINE__, "long bits24 part 1 offset", parts[1].value_offset, 4);
	expect_u64(__LINE__, "long bits24 part 1 size", parts[1].size, 3);
	expect_u64(__LINE__, "long bits24 part 1 type", (uint64_t)parts[1].type, (uint64_t)IR_I64);

	/* {float a; unsigned b:4, c:4;}: three members, not flattened. */
	flat = rv_flatten_agg(&agg_float_two_bitfields, parts, &count);
	expect_u64(__LINE__, "two bit-fields", (uint64_t)flat, 0);
	zc_arena_free(&arena);
}

/* Checks rv flatten no fpr left. */
static void
test_rv_flatten_no_fpr_left(void)
{
	struct zc_arena arena;
	struct rv_call_layout layout;
	enum ir_type types[9];
	const struct ir_agg *aggs[9];
	unsigned index;

	/* Eight doubles use every floating register; {float; float} then needs two and falls back to the integer convention. */
	zc_arena_init(&arena, 4096);
	for (index = 0;
	     index < 8;
	     index++) {
		types[index] = IR_F64;
		aggs[index] = NULL;
	}
	types[8] = IR_BLK;
	aggs[8] = &agg_two_floats;

	rv_layout_call(9, types, aggs, NULL, IR_VOID, NULL, &arena, &layout);

	/* Its 8 bytes are one integer register: both floats together in a0. */
	expect_loc(__LINE__, &layout.args[8], 1, 0, 0);
	expect_reg_part(__LINE__, &layout.args[8], 0, A(0), 0, 8, 0, IR_I64);
	expect_counts(__LINE__, &layout, 1, 8, 0);

	/* With seven doubles one floating register is left, which is not the two a pair of floats needs: the struct still goes to a0, and fa7 stays free. */
	types[7] = IR_BLK;
	aggs[7] = &agg_two_floats;
	rv_layout_call(8, types, aggs, NULL, IR_VOID, NULL, &arena, &layout);
	expect_reg_part(__LINE__, &layout.args[7], 0, A(0), 0, 8, 0, IR_I64);
	expect_counts(__LINE__, &layout, 1, 7, 0);

	/* {float; int} needs a floating register and an integer register; with all eight integer registers used it goes on the stack as a whole. */
	for (index = 0;
	     index < 8;
	     index++) {
		types[index] = IR_I32;
		aggs[index] = NULL;
	}
	types[8] = IR_BLK;
	aggs[8] = &agg_float_int;
	rv_layout_call(9, types, aggs, NULL, IR_VOID, NULL, &arena, &layout);
	expect_loc(__LINE__, &layout.args[8], 1, 0, 8);
	expect_stack_part(__LINE__, &layout.args[8], 0, 0, 0, 8, IR_I64);
	expect_counts(__LINE__, &layout, 8, 0, 16);

	/* With all eight integer registers used, {float; float} needs no integer register and still takes fa0 and fa1. */
	for (index = 0;
	     index < 8;
	     index++)
		types[index] = IR_I32;
	aggs[8] = &agg_two_floats;
	rv_layout_call(9, types, aggs, NULL, IR_VOID, NULL, &arena, &layout);
	expect_loc(__LINE__, &layout.args[8], 2, 0, 0);
	expect_reg_part(__LINE__, &layout.args[8], 0, FA(0), 0, 4, 1, IR_F32);
	expect_reg_part(__LINE__, &layout.args[8], 1, FA(1), 4, 4, 1, IR_F32);
	expect_counts(__LINE__, &layout, 8, 2, 0);

	/* After six doubles exactly two floating registers are left: fa6 and fa7 are enough for the pair. */
	for (index = 0;
	     index < 6;
	     index++) {
		types[index] = IR_F64;
		aggs[index] = NULL;
	}
	types[6] = IR_BLK;
	aggs[6] = &agg_two_floats;
	rv_layout_call(7, types, aggs, NULL, IR_VOID, NULL, &arena, &layout);
	expect_reg_part(__LINE__, &layout.args[6], 0, FA(6), 0, 4, 1, IR_F32);
	expect_reg_part(__LINE__, &layout.args[6], 1, FA(7), 4, 4, 1, IR_F32);
	expect_counts(__LINE__, &layout, 0, 8, 0);

	/* After eight doubles {float; int} has no floating register: all 8 bytes go to a0 as an integer. */
	for (index = 0;
	     index < 8;
	     index++) {
		types[index] = IR_F64;
		aggs[index] = NULL;
	}
	types[8] = IR_BLK;
	aggs[8] = &agg_float_int;
	rv_layout_call(9, types, aggs, NULL, IR_VOID, NULL, &arena, &layout);
	expect_loc(__LINE__, &layout.args[8], 1, 0, 0);
	expect_reg_part(__LINE__, &layout.args[8], 0, A(0), 0, 8, 0, IR_I64);
	expect_counts(__LINE__, &layout, 1, 8, 0);

	zc_arena_free(&arena);
}

/* Checks rv flatten union not. */
static void
test_rv_flatten_union_not(void)
{
	struct zc_arena arena;
	struct rv_call_layout layout;
	struct rv_part parts[2];
	enum ir_type types[1];
	const struct ir_agg *aggs[1];
	unsigned count;
	int flat;

	/* A union is never flattened: the leaves of its members overlap and the flag says so. */
	flat = rv_flatten_agg(&agg_union_float_int, parts, &count);
	expect_u64(__LINE__, "union float int", (uint64_t)flat, 0);
	expect_u64(__LINE__, "union count", count, 0);

	/* A union of one float is a union all the same. */
	flat = rv_flatten_agg(&agg_union_float, parts, &count);
	expect_u64(__LINE__, "union float", (uint64_t)flat, 0);

	/* Overlapping leaves without the flag are not flattened either. */
	flat = rv_flatten_agg(&agg_overlap_without_flag, parts, &count);
	expect_u64(__LINE__, "overlap without flag", (uint64_t)flat, 0);

	/* The union {float; int} travels in a0 as 4 bytes of an integer register. */
	zc_arena_init(&arena, 4096);
	types[0] = IR_BLK;
	aggs[0] = &agg_union_float_int;
	rv_layout_call(1, types, aggs, NULL, IR_VOID, NULL, &arena, &layout);
	expect_loc(__LINE__, &layout.args[0], 1, 0, 0);
	expect_reg_part(__LINE__, &layout.args[0], 0, A(0), 0, 4, 0, IR_I32);
	expect_counts(__LINE__, &layout, 1, 0, 0);

	/* The union of a single float is an integer-register argument as well. */
	aggs[0] = &agg_union_float;
	rv_layout_call(1, types, aggs, NULL, IR_VOID, NULL, &arena, &layout);
	expect_reg_part(__LINE__, &layout.args[0], 0, A(0), 0, 4, 0, IR_I32);
	expect_counts(__LINE__, &layout, 1, 0, 0);

	zc_arena_free(&arena);
}

/* Checks rv flatten three floats. */
static void
test_rv_flatten_three_floats(void)
{
	struct zc_arena arena;
	struct rv_call_layout layout;
	struct rv_part parts[2];
	enum ir_type types[1];
	const struct ir_agg *aggs[1];
	unsigned count;
	int flat;

	/* Three floats are more than two reals: no flattening. */
	flat = rv_flatten_agg(&agg_three_floats, parts, &count);
	expect_u64(__LINE__, "flatten", (uint64_t)flat, 0);

	/* The 12 bytes travel in a0 (8 bytes) and a1 (4 bytes) as they are in memory. */
	zc_arena_init(&arena, 4096);
	types[0] = IR_BLK;
	aggs[0] = &agg_three_floats;
	rv_layout_call(1, types, aggs, NULL, IR_VOID, NULL, &arena, &layout);
	expect_loc(__LINE__, &layout.args[0], 2, 0, 0);
	expect_reg_part(__LINE__, &layout.args[0], 0, A(0), 0, 8, 0, IR_I64);
	expect_reg_part(__LINE__, &layout.args[0], 1, A(1), 8, 4, 0, IR_I32);
	expect_counts(__LINE__, &layout, 2, 0, 0);

	/* A struct of three ints has the same shape. */
	aggs[0] = &agg_three_ints;
	rv_layout_call(1, types, aggs, NULL, IR_VOID, NULL, &arena, &layout);
	expect_reg_part(__LINE__, &layout.args[0], 0, A(0), 0, 8, 0, IR_I64);
	expect_reg_part(__LINE__, &layout.args[0], 1, A(1), 8, 4, 0, IR_I32);

	/* A struct of one char is a single byte of a0. */
	aggs[0] = &agg_one_char;
	rv_layout_call(1, types, aggs, NULL, IR_VOID, NULL, &arena, &layout);
	expect_loc(__LINE__, &layout.args[0], 1, 0, 0);
	expect_reg_part(__LINE__, &layout.args[0], 0, A(0), 0, 1, 0, IR_I8);

	/* An empty struct (a compiler extension) is ignored: no register, no stack. */
	aggs[0] = &agg_empty;
	rv_layout_call(1, types, aggs, NULL, IR_VOID, NULL, &arena, &layout);
	expect_loc(__LINE__, &layout.args[0], 0, 0, 0);
	expect_counts(__LINE__, &layout, 0, 0, 0);

	zc_arena_free(&arena);
}

/* Checks rv struct by reference. */
static void
test_rv_struct_by_reference(void)
{
	struct zc_arena arena;
	struct rv_call_layout layout;
	enum ir_type types[9];
	const struct ir_agg *aggs[9];
	unsigned index;

	/* A 24-byte struct is larger than 2*XLEN: its address travels in a0. */
	zc_arena_init(&arena, 4096);
	types[0] = IR_BLK;
	aggs[0] = &agg_24_bytes;
	rv_layout_call(1, types, aggs, NULL, IR_VOID, NULL, &arena, &layout);
	expect_loc(__LINE__, &layout.args[0], 1, 1, 0);
	expect_reg_part(__LINE__, &layout.args[0], 0, A(0), 0, 8, 0, IR_I64);
	expect_counts(__LINE__, &layout, 1, 0, 0);

	/* 17 bytes is the smallest size by reference; 16 bytes is still passed by value in two registers. */
	aggs[0] = &agg_17_bytes;
	rv_layout_call(1, types, aggs, NULL, IR_VOID, NULL, &arena, &layout);
	expect_loc(__LINE__, &layout.args[0], 1, 1, 0);

	aggs[0] = &agg_16_bytes;
	rv_layout_call(1, types, aggs, NULL, IR_VOID, NULL, &arena, &layout);
	expect_loc(__LINE__, &layout.args[0], 2, 0, 0);
	expect_reg_part(__LINE__, &layout.args[0], 0, A(0), 0, 8, 0, IR_I64);
	expect_reg_part(__LINE__, &layout.args[0], 1, A(1), 8, 8, 0, IR_I64);

	/* A struct with no leaves (more than 64 bytes) is by reference. */
	aggs[0] = &agg_100_bytes;
	rv_layout_call(1, types, aggs, NULL, IR_VOID, NULL, &arena, &layout);
	expect_loc(__LINE__, &layout.args[0], 1, 1, 0);

	/* With all eight integer registers used, the address itself is on the stack. */
	for (index = 0;
	     index < 8;
	     index++) {
		types[index] = IR_I64;
		aggs[index] = NULL;
	}
	types[8] = IR_BLK;
	aggs[8] = &agg_24_bytes;
	rv_layout_call(9, types, aggs, NULL, IR_VOID, NULL, &arena, &layout);
	expect_loc(__LINE__, &layout.args[8], 1, 1, 8);
	expect_stack_part(__LINE__, &layout.args[8], 0, 0, 0, 8, IR_I64);
	expect_counts(__LINE__, &layout, 8, 0, 16);

	zc_arena_free(&arena);
}

/* Checks rv hidden result. */
static void
test_rv_hidden_result(void)
{
	struct zc_arena arena;
	struct rv_call_layout layout;
	enum ir_type types[1];

	/* A 24-byte result is returned in memory the caller provides; its address is the first argument, in a0. */
	zc_arena_init(&arena, 4096);
	types[0] = IR_I32;
	rv_layout_call(1, types, NULL, NULL, IR_BLK, &agg_24_bytes, &arena, &layout);

	expect_u64(__LINE__, "hidden_result", (uint64_t)layout.ret.hidden_result, 1);
	expect_loc(__LINE__, &layout.ret, 0, 0, 0);

	/* The first named argument is therefore in a1. */
	expect_reg_part(__LINE__, &layout.args[0], 0, A(1), 0, 4, 0, IR_I32);
	expect_counts(__LINE__, &layout, 2, 0, 0);

	/* With no arguments only the hidden address is used. */
	rv_layout_call(0, NULL, NULL, NULL, IR_BLK, &agg_24_bytes, &arena, &layout);
	expect_u64(__LINE__, "hidden_result without arguments", (uint64_t)layout.ret.hidden_result, 1);
	expect_counts(__LINE__, &layout, 1, 0, 0);

	/* A result that travels in registers has no hidden address. */
	rv_layout_call(0, NULL, NULL, NULL, IR_BLK, &agg_two_longs, &arena, &layout);
	expect_u64(__LINE__, "no hidden_result", (uint64_t)layout.ret.hidden_result, 0);
	expect_counts(__LINE__, &layout, 0, 0, 0);

	zc_arena_free(&arena);
}

/* Checks rv return float int. */
static void
test_rv_return_float_int(void)
{
	struct zc_arena arena;
	struct rv_call_layout layout;
	enum ir_type types[1];

	zc_arena_init(&arena, 4096);

	/* A result is placed like the first named argument: {double; long} in fa0 and a0. */
	rv_layout_call(0, NULL, NULL, NULL, IR_BLK, &agg_double_long, &arena, &layout);
	expect_loc(__LINE__, &layout.ret, 2, 0, 0);
	expect_reg_part(__LINE__, &layout.ret, 0, FA(0), 0, 8, 1, IR_F64);
	expect_reg_part(__LINE__, &layout.ret, 1, A(0), 8, 8, 0, IR_I64);

	/* {long; double}: a0 and fa0. */
	rv_layout_call(0, NULL, NULL, NULL, IR_BLK, &agg_long_double, &arena, &layout);
	expect_reg_part(__LINE__, &layout.ret, 0, A(0), 0, 8, 0, IR_I64);
	expect_reg_part(__LINE__, &layout.ret, 1, FA(0), 8, 8, 1, IR_F64);

	/* {float, float} and {double, double}: fa0 and fa1. */
	rv_layout_call(0, NULL, NULL, NULL, IR_BLK, &agg_two_floats, &arena, &layout);
	expect_reg_part(__LINE__, &layout.ret, 0, FA(0), 0, 4, 1, IR_F32);
	expect_reg_part(__LINE__, &layout.ret, 1, FA(1), 4, 4, 1, IR_F32);
	rv_layout_call(0, NULL, NULL, NULL, IR_BLK, &agg_two_doubles, &arena, &layout);
	expect_reg_part(__LINE__, &layout.ret, 0, FA(0), 0, 8, 1, IR_F64);
	expect_reg_part(__LINE__, &layout.ret, 1, FA(1), 8, 8, 1, IR_F64);

	/* A long double comes back in a0 and a1. */
	rv_layout_call(0, NULL, NULL, NULL, IR_F128, NULL, &arena, &layout);
	expect_loc(__LINE__, &layout.ret, 2, 0, 0);
	expect_reg_part(__LINE__, &layout.ret, 0, A(0), 0, 8, 0, IR_I64);
	expect_reg_part(__LINE__, &layout.ret, 1, A(1), 8, 8, 0, IR_I64);

	/* {long; long} in a0 and a1; {int; int; int} in a0 (8 bytes) and a1 (4 bytes); {float; float; float} the same. */
	rv_layout_call(0, NULL, NULL, NULL, IR_BLK, &agg_two_longs, &arena, &layout);
	expect_reg_part(__LINE__, &layout.ret, 0, A(0), 0, 8, 0, IR_I64);
	expect_reg_part(__LINE__, &layout.ret, 1, A(1), 8, 8, 0, IR_I64);
	rv_layout_call(0, NULL, NULL, NULL, IR_BLK, &agg_three_ints, &arena, &layout);
	expect_reg_part(__LINE__, &layout.ret, 0, A(0), 0, 8, 0, IR_I64);
	expect_reg_part(__LINE__, &layout.ret, 1, A(1), 8, 4, 0, IR_I32);
	rv_layout_call(0, NULL, NULL, NULL, IR_BLK, &agg_three_floats, &arena, &layout);
	expect_reg_part(__LINE__, &layout.ret, 0, A(0), 0, 8, 0, IR_I64);
	expect_reg_part(__LINE__, &layout.ret, 1, A(1), 8, 4, 0, IR_I32);

	/* Scalars: float and double in fa0, int in a0, a struct of one char in a0. */
	rv_layout_call(0, NULL, NULL, NULL, IR_F32, NULL, &arena, &layout);
	expect_loc(__LINE__, &layout.ret, 1, 0, 0);
	expect_reg_part(__LINE__, &layout.ret, 0, FA(0), 0, 4, 1, IR_F32);
	rv_layout_call(0, NULL, NULL, NULL, IR_F64, NULL, &arena, &layout);
	expect_reg_part(__LINE__, &layout.ret, 0, FA(0), 0, 8, 1, IR_F64);
	rv_layout_call(0, NULL, NULL, NULL, IR_I32, NULL, &arena, &layout);
	expect_reg_part(__LINE__, &layout.ret, 0, A(0), 0, 4, 0, IR_I32);
	rv_layout_call(0, NULL, NULL, NULL, IR_BLK, &agg_one_char, &arena, &layout);
	expect_reg_part(__LINE__, &layout.ret, 0, A(0), 0, 1, 0, IR_I8);

	/* The result takes no argument register: an argument list of one double is still in fa0 and the counts are the arguments'. */
	types[0] = IR_F64;
	rv_layout_call(1, types, NULL, NULL, IR_BLK, &agg_double_long, &arena, &layout);
	expect_reg_part(__LINE__, &layout.args[0], 0, FA(0), 0, 8, 1, IR_F64);
	expect_counts(__LINE__, &layout, 0, 1, 0);

	zc_arena_free(&arena);
}

/* Checks rv variadic double in gpr. */
static void
test_rv_variadic_double_in_gpr(void)
{
	struct zc_arena arena;
	struct rv_call_layout layout;
	enum ir_type types[2];
	const struct ir_agg *aggs[2];
	unsigned fixed;

	/* printf(fmt, 1.5): the name is named, the double is variadic and uses an integer register. */
	zc_arena_init(&arena, 4096);
	types[0] = IR_I64;
	types[1] = IR_F64;
	fixed = 1;
	rv_layout_call(2, types, NULL, &fixed, IR_I32, NULL, &arena, &layout);

	expect_reg_part(__LINE__, &layout.args[0], 0, A(0), 0, 8, 0, IR_I64);
	expect_loc(__LINE__, &layout.args[1], 1, 0, 0);
	expect_reg_part(__LINE__, &layout.args[1], 0, A(1), 0, 8, 0, IR_F64);
	expect_counts(__LINE__, &layout, 2, 0, 0);

	/* Without a count of named arguments the double is named and uses fa0. */
	rv_layout_call(2, types, NULL, NULL, IR_I32, NULL, &arena, &layout);
	expect_reg_part(__LINE__, &layout.args[1], 0, FA(0), 0, 8, 1, IR_F64);

	/* A variadic struct of two doubles is not flattened: it is two integer registers. */
	types[1] = IR_BLK;
	aggs[0] = NULL;
	aggs[1] = &agg_two_doubles;
	rv_layout_call(2, types, aggs, &fixed, IR_VOID, NULL, &arena, &layout);
	expect_loc(__LINE__, &layout.args[1], 2, 0, 0);
	expect_reg_part(__LINE__, &layout.args[1], 0, A(1), 0, 8, 0, IR_I64);
	expect_reg_part(__LINE__, &layout.args[1], 1, A(2), 8, 8, 0, IR_I64);
	expect_counts(__LINE__, &layout, 3, 0, 0);

	/* A variadic {float; int} is one integer register as well. */
	aggs[1] = &agg_float_int;
	rv_layout_call(2, types, aggs, &fixed, IR_VOID, NULL, &arena, &layout);
	expect_loc(__LINE__, &layout.args[1], 1, 0, 0);
	expect_reg_part(__LINE__, &layout.args[1], 0, A(1), 0, 8, 0, IR_I64);

	/* A float that reaches a variadic call as a float is 4 bytes of an integer register. */
	types[1] = IR_F32;
	rv_layout_call(2, types, NULL, &fixed, IR_VOID, NULL, &arena, &layout);
	expect_reg_part(__LINE__, &layout.args[1], 0, A(1), 0, 4, 0, IR_F32);
	expect_counts(__LINE__, &layout, 2, 0, 0);

	zc_arena_free(&arena);
}

/* Checks rv variadic long double even. */
static void
test_rv_variadic_long_double_even(void)
{
	struct zc_arena arena;
	struct rv_call_layout layout;
	enum ir_type types[3];
	const struct ir_agg *aggs[3];
	unsigned fixed;

	/* One named argument in a0, then a variadic long double: its pair must start at an even register, so a1 is skipped. */
	zc_arena_init(&arena, 4096);
	types[0] = IR_I64;
	types[1] = IR_F128;
	fixed = 1;
	rv_layout_call(2, types, NULL, &fixed, IR_VOID, NULL, &arena, &layout);

	expect_loc(__LINE__, &layout.args[1], 2, 0, 0);
	expect_reg_part(__LINE__, &layout.args[1], 0, A(2), 0, 8, 0, IR_I64);
	expect_reg_part(__LINE__, &layout.args[1], 1, A(3), 8, 8, 0, IR_I64);
	expect_counts(__LINE__, &layout, 4, 0, 0);

	/* With two named arguments the next register is already even: nothing is skipped. */
	types[0] = IR_I64;
	types[1] = IR_I64;
	types[2] = IR_F128;
	fixed = 2;
	rv_layout_call(3, types, NULL, &fixed, IR_VOID, NULL, &arena, &layout);
	expect_reg_part(__LINE__, &layout.args[2], 0, A(2), 0, 8, 0, IR_I64);
	expect_reg_part(__LINE__, &layout.args[2], 1, A(3), 8, 8, 0, IR_I64);
	expect_counts(__LINE__, &layout, 4, 0, 0);

	/* A variadic struct aligned to 16 (size 16) is in the even pair too. */
	types[0] = IR_I64;
	types[1] = IR_BLK;
	aggs[0] = NULL;
	aggs[1] = &agg_two_longs_aligned16;
	fixed = 1;
	rv_layout_call(2, types, aggs, &fixed, IR_VOID, NULL, &arena, &layout);
	expect_reg_part(__LINE__, &layout.args[1], 0, A(2), 0, 8, 0, IR_I64);
	expect_reg_part(__LINE__, &layout.args[1], 1, A(3), 8, 8, 0, IR_I64);

	/* A struct of 8 bytes aligned to 16 starts at an even register and takes only that one. */
	aggs[1] = &agg_one_long_aligned16;
	rv_layout_call(2, types, aggs, &fixed, IR_VOID, NULL, &arena, &layout);
	expect_loc(__LINE__, &layout.args[1], 1, 0, 0);
	expect_reg_part(__LINE__, &layout.args[1], 0, A(2), 0, 8, 0, IR_I64);
	expect_counts(__LINE__, &layout, 3, 0, 0);

	/* The same struct as a named argument is not aligned to an even register. */
	rv_layout_call(2, types, aggs, NULL, IR_VOID, NULL, &arena, &layout);
	expect_reg_part(__LINE__, &layout.args[1], 0, A(1), 0, 8, 0, IR_I64);

	/* A variadic struct aligned to only 8 bytes is not aligned to an even register. */
	aggs[1] = &agg_two_longs;
	rv_layout_call(2, types, aggs, &fixed, IR_VOID, NULL, &arena, &layout);
	expect_reg_part(__LINE__, &layout.args[1], 0, A(1), 0, 8, 0, IR_I64);
	expect_reg_part(__LINE__, &layout.args[1], 1, A(2), 8, 8, 0, IR_I64);

	zc_arena_free(&arena);
}

/* Checks where long f(int, __int128) and long f(int, ...) put a __int128, and where a __int128 result comes back. */
static void
test_rv_int128(void)
{
	static const enum ir_type types[2] = {
		IR_I32, IR_BLK
	};
	const struct ir_agg *aggs[2];
	struct zc_arena arena;
	struct rv_call_layout layout;
	unsigned fixed;

	/*
	 * A named __int128 takes the next two registers, a1 and a2: the even
	 * pair is only required of variadic arguments.
	 */
	memset(aggs, 0, sizeof(aggs));
	aggs[1] = &agg_two_longs_aligned16;
	zc_arena_init(&arena, 4096);
	rv_layout_call(2, types, aggs, NULL, IR_I64, NULL, &arena, &layout);
	expect_reg_part(__LINE__, &layout.args[1], 0, A(1), 0, 8, 0, IR_I64);
	expect_reg_part(__LINE__, &layout.args[1], 1, A(2), 8, 8, 0, IR_I64);
	expect_counts(__LINE__, &layout, 3, 0, 0);

	/* A variadic __int128 is aligned to 16: a1 is skipped and it takes a2 and a3. */
	fixed = 1;
	rv_layout_call(2, types, aggs, &fixed, IR_I64, NULL, &arena, &layout);
	expect_reg_part(__LINE__, &layout.args[1], 0, A(2), 0, 8, 0, IR_I64);
	expect_reg_part(__LINE__, &layout.args[1], 1, A(3), 8, 8, 0, IR_I64);
	expect_counts(__LINE__, &layout, 4, 0, 0);

	/* A __int128 result comes back in a0 (the low half) and a1. */
	rv_layout_call(0, NULL, NULL, NULL, IR_BLK, &agg_two_longs_aligned16, &arena, &layout);
	expect_reg_part(__LINE__, &layout.ret, 0, A(0), 0, 8, 0, IR_I64);
	expect_reg_part(__LINE__, &layout.ret, 1, A(1), 8, 8, 0, IR_I64);

	zc_arena_free(&arena);
}

/* Checks rv variadic after stack. */
static void
test_rv_variadic_after_stack(void)
{
	struct zc_arena arena;
	struct rv_call_layout layout;
	enum ir_type types[9];
	unsigned fixed;
	unsigned index;

	/* One named integer, six variadic integers (a1 to a6), a variadic long double and a variadic integer. */
	zc_arena_init(&arena, 4096);
	for (index = 0;
	     index < 7;
	     index++)
		types[index] = IR_I64;
	types[7] = IR_F128;
	types[8] = IR_I64;
	fixed = 1;
	rv_layout_call(9, types, NULL, &fixed, IR_VOID, NULL, &arena, &layout);

	for (index = 0;
	     index < 7;
	     index++)
		expect_reg_part(__LINE__, &layout.args[index], 0, A(index), 0, 8, 0, IR_I64);

	/* The long double needs an even pair; the next even register is the ninth, so it goes on the stack aligned to 16, and a7 stays unused. */
	expect_loc(__LINE__, &layout.args[7], 2, 0, 16);
	expect_stack_part(__LINE__, &layout.args[7], 0, 0, 0, 8, IR_I64);
	expect_stack_part(__LINE__, &layout.args[7], 1, 8, 8, 8, IR_I64);

	/* Once a variadic argument is on the stack, all later ones are, though a7 is free. */
	expect_loc(__LINE__, &layout.args[8], 1, 0, 8);
	expect_stack_part(__LINE__, &layout.args[8], 0, 16, 0, 8, IR_I64);

	/* a0 to a6 were used: seven; the stack holds 24 bytes, rounded to 32. */
	expect_counts(__LINE__, &layout, 7, 0, 32);

	/* With one register fewer in use, a6 and a7 make the even pair and the long double is in registers; the next integer is then on the stack. */
	types[6] = IR_F128;
	types[7] = IR_I64;
	rv_layout_call(8, types, NULL, &fixed, IR_VOID, NULL, &arena, &layout);
	expect_reg_part(__LINE__, &layout.args[5], 0, A(5), 0, 8, 0, IR_I64);
	expect_reg_part(__LINE__, &layout.args[6], 0, A(6), 0, 8, 0, IR_I64);
	expect_reg_part(__LINE__, &layout.args[6], 1, A(7), 8, 8, 0, IR_I64);
	expect_loc(__LINE__, &layout.args[7], 1, 0, 8);
	expect_stack_part(__LINE__, &layout.args[7], 0, 0, 0, 8, IR_I64);
	expect_counts(__LINE__, &layout, 8, 0, 16);

	zc_arena_free(&arena);
}

/*
 * A struct whose typedef lowered its alignment to 1 is placed by the alignment
 * of its tag (abi_align 16), as Clang 19 places it: named, it takes a1 and a2;
 * variadic, the even pair a2 and a3; and on the stack it starts at a multiple
 * of 16.
 */
static void
test_rv_lowered_typedef(void)
{
	static const struct ir_agg lowered = { 16, 1, 2, leaves_two_longs, 0, 16 };
	struct zc_arena arena;
	struct rv_call_layout layout;
	enum ir_type types[10];
	const struct ir_agg *aggs[10];
	unsigned fixed;
	unsigned index;

	zc_arena_init(&arena, 4096);
	for (index = 0;
	     index < 10;
	     index++) {
		types[index] = IR_I64;
		aggs[index] = NULL;
	}

	/* As a named argument after an int it takes a1 and a2; as a variadic one the even pair a2 and a3. */
	types[1] = IR_BLK;
	aggs[1] = &lowered;
	rv_layout_call(2, types, aggs, NULL, IR_VOID, NULL, &arena, &layout);
	expect_reg_part(__LINE__, &layout.args[1], 0, A(1), 0, 8, 0, IR_I64);
	expect_reg_part(__LINE__, &layout.args[1], 1, A(2), 8, 8, 0, IR_I64);
	fixed = 1;
	rv_layout_call(2, types, aggs, &fixed, IR_VOID, NULL, &arena, &layout);
	expect_reg_part(__LINE__, &layout.args[1], 0, A(2), 0, 8, 0, IR_I64);
	expect_reg_part(__LINE__, &layout.args[1], 1, A(3), 8, 8, 0, IR_I64);

	/* Eight longs take a0 to a7, the ninth is at offset 0, the struct at 16. */
	types[1] = IR_I64;
	aggs[1] = NULL;
	types[9] = IR_BLK;
	aggs[9] = &lowered;
	rv_layout_call(10, types, aggs, NULL, IR_VOID, NULL, &arena, &layout);
	expect_stack_part(__LINE__, &layout.args[9], 0, 16, 0, 8, IR_I64);
	expect_stack_part(__LINE__, &layout.args[9], 1, 24, 8, 8, IR_I64);

	zc_arena_free(&arena);
}

/* Checks rv stack alignment. */
static void
test_rv_stack_alignment(void)
{
	struct zc_arena arena;
	struct rv_call_layout layout;
	enum ir_type types[16];
	const struct ir_agg *aggs[16];
	unsigned index;

	/* Eight integers use every register; then the arguments are placed on the stack in turn. */
	zc_arena_init(&arena, 4096);
	for (index = 0;
	     index < 16;
	     index++)
		aggs[index] = NULL;
	for (index = 0;
	     index < 8;
	     index++)
		types[index] = IR_I64;
	types[8] = IR_I8;
	types[9] = IR_F128;
	types[10] = IR_I32;
	types[11] = IR_BLK;
	aggs[11] = &agg_two_longs_aligned16;
	types[12] = IR_I8;
	types[13] = IR_BLK;
	aggs[13] = &agg_two_longs_aligned32;
	types[14] = IR_BLK;
	aggs[14] = &agg_three_ints;
	types[15] = IR_BLK;
	aggs[15] = &agg_24_bytes;

	rv_layout_call(16, types, aggs, NULL, IR_VOID, NULL, &arena, &layout);

	/* A char takes a whole 8-byte slot at offset 0. */
	expect_loc(__LINE__, &layout.args[8], 1, 0, 8);
	expect_stack_part(__LINE__, &layout.args[8], 0, 0, 0, 1, IR_I8);

	/* A long double is aligned to 16: the cursor 8 moves to 16; it is two slots. */
	expect_loc(__LINE__, &layout.args[9], 2, 0, 16);
	expect_stack_part(__LINE__, &layout.args[9], 0, 16, 0, 8, IR_I64);
	expect_stack_part(__LINE__, &layout.args[9], 1, 24, 8, 8, IR_I64);

	/* An int at 32 takes 8 bytes. */
	expect_stack_part(__LINE__, &layout.args[10], 0, 32, 0, 4, IR_I32);

	/* A struct aligned to 16: the cursor 40 moves to 48. */
	expect_loc(__LINE__, &layout.args[11], 2, 0, 16);
	expect_stack_part(__LINE__, &layout.args[11], 0, 48, 0, 8, IR_I64);
	expect_stack_part(__LINE__, &layout.args[11], 1, 56, 8, 8, IR_I64);

	/* A char at 64. */
	expect_stack_part(__LINE__, &layout.args[12], 0, 64, 0, 1, IR_I8);

	/* A struct aligned to 32 is aligned to 16 only (the stack alignment): the cursor 72 moves to 80, not to 96. */
	expect_loc(__LINE__, &layout.args[13], 2, 0, 16);
	expect_stack_part(__LINE__, &layout.args[13], 0, 80, 0, 8, IR_I64);
	expect_stack_part(__LINE__, &layout.args[13], 1, 88, 8, 8, IR_I64);

	/* A struct of three ints (12 bytes, aligned to 4) is aligned to 8 and takes 16 bytes. */
	expect_loc(__LINE__, &layout.args[14], 2, 0, 16);
	expect_stack_part(__LINE__, &layout.args[14], 0, 96, 0, 8, IR_I64);
	expect_stack_part(__LINE__, &layout.args[14], 1, 104, 8, 4, IR_I32);

	/* The address of a 24-byte struct takes 8 bytes at 112. */
	expect_loc(__LINE__, &layout.args[15], 1, 1, 8);
	expect_stack_part(__LINE__, &layout.args[15], 0, 112, 0, 8, IR_I64);

	/* The cursor ends at 120, which is rounded up to 128. */
	expect_counts(__LINE__, &layout, 8, 0, 128);

	/* Nine integers leave one 8-byte stack slot, which is rounded up to 16. */
	types[8] = IR_I64;
	rv_layout_call(9, types, NULL, NULL, IR_VOID, NULL, &arena, &layout);
	expect_counts(__LINE__, &layout, 8, 0, 16);

	zc_arena_free(&arena);
}

/* Checks rv part types. */
static void
test_rv_part_types(void)
{
	struct zc_arena arena;
	struct rv_call_layout layout;
	enum ir_type types[1];
	const struct ir_agg *aggs[1];
	struct ir_agg sized;

	/* A part that is not 1, 2, 4 or 8 bytes takes the smallest integer type that covers it, and its size is its real size. */
	zc_arena_init(&arena, 4096);
	types[0] = IR_BLK;
	aggs[0] = &sized;
	sized.align = 1;
	sized.abi_align = 1;
	sized.leaf_count = 0;
	sized.leaves = NULL;
	sized.flags = 0;

	sized.size = 2;
	rv_layout_call(1, types, aggs, NULL, IR_VOID, NULL, &arena, &layout);
	expect_reg_part(__LINE__, &layout.args[0], 0, A(0), 0, 2, 0, IR_I16);

	sized.size = 3;
	rv_layout_call(1, types, aggs, NULL, IR_VOID, NULL, &arena, &layout);
	expect_reg_part(__LINE__, &layout.args[0], 0, A(0), 0, 3, 0, IR_I32);

	sized.size = 5;
	rv_layout_call(1, types, aggs, NULL, IR_VOID, NULL, &arena, &layout);
	expect_reg_part(__LINE__, &layout.args[0], 0, A(0), 0, 5, 0, IR_I64);

	sized.size = 7;
	rv_layout_call(1, types, aggs, NULL, IR_VOID, NULL, &arena, &layout);
	expect_reg_part(__LINE__, &layout.args[0], 0, A(0), 0, 7, 0, IR_I64);

	/* The second word of a 9-byte struct is one byte; a 16-byte struct has two whole words. */
	sized.size = 9;
	rv_layout_call(1, types, aggs, NULL, IR_VOID, NULL, &arena, &layout);
	expect_loc(__LINE__, &layout.args[0], 2, 0, 0);
	expect_reg_part(__LINE__, &layout.args[0], 0, A(0), 0, 8, 0, IR_I64);
	expect_reg_part(__LINE__, &layout.args[0], 1, A(1), 8, 1, 0, IR_I8);

	sized.size = 14;
	rv_layout_call(1, types, aggs, NULL, IR_VOID, NULL, &arena, &layout);
	expect_reg_part(__LINE__, &layout.args[0], 1, A(1), 8, 6, 0, IR_I64);

	zc_arena_free(&arena);
}

/* Checks rv counts. */
static void
test_rv_counts(void)
{
	struct zc_arena arena;
	struct rv_call_layout layout;
	enum ir_type types[5];
	enum ir_type one_type[1];

	/* int, double, float, long, double: a0, fa0, fa1, a1, fa2. */
	zc_arena_init(&arena, 4096);
	types[0] = IR_I32;
	types[1] = IR_F64;
	types[2] = IR_F32;
	types[3] = IR_I64;
	types[4] = IR_F64;
	rv_layout_call(5, types, NULL, NULL, IR_VOID, NULL, &arena, &layout);

	expect_u64(__LINE__, "arg_count", layout.arg_count, 5);
	expect_reg_part(__LINE__, &layout.args[0], 0, A(0), 0, 4, 0, IR_I32);
	expect_reg_part(__LINE__, &layout.args[1], 0, FA(0), 0, 8, 1, IR_F64);
	expect_reg_part(__LINE__, &layout.args[2], 0, FA(1), 0, 4, 1, IR_F32);
	expect_reg_part(__LINE__, &layout.args[3], 0, A(1), 0, 8, 0, IR_I64);
	expect_reg_part(__LINE__, &layout.args[4], 0, FA(2), 0, 8, 1, IR_F64);
	expect_counts(__LINE__, &layout, 2, 3, 0);

	/* The hidden result address counts as an integer register used. */
	one_type[0] = IR_I32;
	rv_layout_call(1, one_type, NULL, NULL, IR_BLK, &agg_24_bytes, &arena, &layout);
	expect_counts(__LINE__, &layout, 2, 0, 0);

	/* No arguments and no result: everything is zero. */
	rv_layout_call(0, NULL, NULL, NULL, IR_VOID, NULL, &arena, &layout);
	expect_u64(__LINE__, "arg_count zero", layout.arg_count, 0);
	expect_counts(__LINE__, &layout, 0, 0, 0);
	expect_void_return(__LINE__, &layout);

	zc_arena_free(&arena);
}

/*
 * Runs every test of this program and reports the counts.
 */
int
main(void)
{
	int status;

	/* Runs the tests in the order they are written. */
	test_rv_scalar_ints();
	test_rv_scalar_doubles();
	test_rv_long_double_pair();
	test_rv_long_double_split();
	test_rv_flatten_one_double();
	test_rv_flatten_two_floats();
	test_rv_flatten_float_int();
	test_rv_flatten_bitfield();
	test_rv_flatten_no_fpr_left();
	test_rv_flatten_union_not();
	test_rv_flatten_three_floats();
	test_rv_struct_by_reference();
	test_rv_hidden_result();
	test_rv_return_float_int();
	test_rv_variadic_double_in_gpr();
	test_rv_variadic_long_double_even();
	test_rv_int128();
	test_rv_variadic_after_stack();
	test_rv_lowered_typedef();
	test_rv_stack_alignment();
	test_rv_part_types();
	test_rv_counts();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_rv_abi");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
