/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the m68k calling convention.
 */

#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <signal.h>
#include <unistd.h>
#include <sys/types.h>
#include <sys/wait.h>

#define CHECK_IMPLEMENTATION
#include "tests/check.h"
#include "lib/zc.h"
#include "lib/zc_target.h"
#include "ir/ir.h"
#include "cg/cg.h"
#include "as/as.h"
#include "m68k/m68k.h"

/*
 * Every expectation below is derived by hand from the GNU m68k ABI as the
 * design states it: arguments are in slots of whole 4-byte words from the
 * lowest address with no padding before an 8-byte value, a char or a short or
 * an aggregate of 1 to 3 bytes sits at the end of its slot, the caller pops the
 * area, integers are returned in d0 (d0:d1 for 8 bytes), floating point in fp0
 * or in d0 and d0:d1 with software floating point, and an aggregate is returned
 * in registers only when its size and alignment match an integer type, and
 * otherwise through a buffer whose address is in a0.  Only the expected
 * offsets, sizes and totals are written down, never the output of the code.
 */

/* The most arguments any case below passes. */
#define MAX_ARGS	16

/* One expected argument place: the slot offset, the slot size and where the value starts in the slot. */
struct place {
	uint64_t offset;
	uint64_t size;
	unsigned value_offset;
};

/* One aggregate result case: its layout, whether hard float is on, and where it comes back. */
struct result_case {
	const char *name;
	uint64_t size;
	unsigned align;
	unsigned flags;
	unsigned leaf_count;
	const struct ir_agg_leaf *leaves;
	int soft_float;
	unsigned reg_count;
	int in_fp0;
	int by_hidden_pointer;
};

/* A float at offset 0, a double at offset 0, and two floats at offsets 0 and 4. */
static const struct ir_agg_leaf leaf_float[1] = {
	{0, IR_F32, 0}
};
static const struct ir_agg_leaf leaf_double[1] = {
	{0, IR_F64, 0}
};
static const struct ir_agg_leaf leaf_two_floats[2] = {
	{0, IR_F32, 0}, {4, IR_F32, 0}
};
static const struct ir_agg_leaf leaf_float_char[2] = {
	{0, IR_F32, 0}, {4, IR_I8, 0}
};
static const struct ir_agg_leaf leaf_int[1] = {
	{0, IR_I32, 0}
};
static const struct ir_agg_leaf leaf_float_late[1] = {
	{4, IR_F32, 0}
};

/* Prints the case a failed check belongs to, since a check in a helper names the helper's line. */
static void
note_case(
	const char *name,
	unsigned long failures_before)
{
	/* Names the case only when one of its checks failed. */
	if (check_failures != failures_before)
		printf("  in case %s\n", name);
}

/* Makes an aggregate layout of a size with no leaves, which the integer rule does not look at. */
static void
make_agg(
	struct ir_agg *agg,
	uint64_t size,
	unsigned align)
{
	/* The size and the alignment are what the integer rule reads. */
	agg->size = size;
	agg->align = align;
	agg->leaf_count = 0;
	agg->leaves = NULL;
	agg->flags = 0;
}

/* Checks the places of the arguments and the size of the argument area. */
static void
check_layout(
	const char *name,
	const struct m68k_call_layout *layout,
	unsigned count,
	const struct place *places,
	uint64_t stack_bytes)
{
	unsigned long failures_before;
	unsigned index;

	/* Compares every argument place with the one expected. */
	failures_before = check_failures;
	CHECK_U64(layout->arg_count, count);
	for (index = 0;
	     index < count;
	     index++) {
		CHECK_U64(layout->args[index].stack_offset, places[index].offset);
		CHECK_U64(layout->args[index].stack_size, places[index].size);
		CHECK_U64(layout->args[index].value_offset, places[index].value_offset);
		CHECK_U64(layout->args[index].reg_count, 0);
		CHECK_I64(layout->args[index].in_fp0, 0);
		CHECK_I64(layout->args[index].by_hidden_pointer, 0);
	}

	/* The total follows. */
	CHECK_U64(layout->stack_bytes, stack_bytes);
	note_case(name, failures_before);
}

/* Checks where a value comes back. */
static void
check_return(
	const char *name,
	const struct m68k_arg_loc *ret,
	unsigned reg_count,
	int in_fp0,
	int by_hidden_pointer)
{
	unsigned long failures_before;

	/* Compares the three ways a value can come back. */
	failures_before = check_failures;
	CHECK_U64(ret->reg_count, reg_count);
	CHECK_I64(ret->in_fp0, in_fp0);
	CHECK_I64(ret->by_hidden_pointer, by_hidden_pointer);
	note_case(name, failures_before);
}

/* Checks the result and the places of a plain list of scalar arguments. */
static void
test_scalar_arguments(void)
{
	struct zc_arena arena;
	struct m68k_call_layout layout;
	enum ir_type types[MAX_ARGS];
	/* int, char, short, long long, double, float: slots of 4, 4, 4, 8, 8, 4 bytes one after the other, 32 in all; the char is at slot + 3 and the short at slot + 2. */
	static const struct place expected[6] = {
		{0, 4, 0}, {4, 4, 3}, {8, 4, 2}, {12, 8, 0}, {20, 8, 0}, {28, 4, 0}
	};
	/* char, short, int, long long, float, double: 0, 4, 8, 12, 20, 24 (a long long takes no padding), 32 in all. */
	static const struct place expected_gcc[6] = {
		{0, 4, 3}, {4, 4, 2}, {8, 4, 0}, {12, 8, 0}, {20, 4, 0}, {24, 8, 0}
	};

	/* A char and a short take a whole word, at its end. */
	types[0] = IR_I32;
	types[1] = IR_I8;
	types[2] = IR_I16;
	types[3] = IR_I64;
	types[4] = IR_F64;
	types[5] = IR_F32;
	zc_arena_init(&arena, 0);
	m68k_layout_call(6, types, NULL, IR_VOID, NULL, 0, &arena, &layout);
	check_layout("scalars", &layout, 6, expected, 32);
	check_return("void result", &layout.ret, 0, 0, 0);

	/* Software floating point changes where a result comes back, not where an argument goes. */
	m68k_layout_call(6, types, NULL, IR_VOID, NULL, 1, &arena, &layout);
	check_layout("scalars soft", &layout, 6, expected, 32);

	/* The order of the ABI's own example: no padding before the 8-byte values. */
	types[0] = IR_I8;
	types[1] = IR_I16;
	types[2] = IR_I32;
	types[3] = IR_I64;
	types[4] = IR_F32;
	types[5] = IR_F64;
	m68k_layout_call(6, types, NULL, IR_VOID, NULL, 0, &arena, &layout);
	check_layout("scalars gcc order", &layout, 6, expected_gcc, 32);
	zc_arena_free(&arena);
}

/* Checks aggregates passed by value: sizes under 4 are right-justified in a word, larger ones are rounded up to words. */
static void
test_aggregate_arguments(void)
{
	struct zc_arena arena;
	struct m68k_call_layout layout;
	struct ir_agg one;
	struct ir_agg two;
	struct ir_agg three;
	struct ir_agg four;
	struct ir_agg five;
	struct ir_agg six;
	struct ir_agg seven;
	struct ir_agg eight;
	struct ir_agg twelve;
	struct ir_agg empty;
	enum ir_type types[MAX_ARGS];
	const struct ir_agg *aggs[MAX_ARGS];
	/* 1, 2 and 3 bytes take one word each and sit at 3, 2 and 1: the end is 12. */
	static const struct place small[3] = {
		{0, 4, 3}, {4, 4, 2}, {8, 4, 1}
	};
	/* 4, 5, 6, 7, 8 and 12 bytes round up to 4, 8, 8, 8, 8 and 12 and start at the beginning: 0, 4, 12, 20, 28, 36 and the end is 48. */
	static const struct place large[6] = {
		{0, 4, 0}, {4, 8, 0}, {12, 8, 0}, {20, 8, 0}, {28, 8, 0}, {36, 12, 0}
	};
	/* int, then a 3 byte and a 5 byte struct, then a 12 byte one: 4, 4, 8 and 12 take 28 in all. */
	static const struct place mixed[4] = {
		{0, 4, 0}, {4, 4, 1}, {8, 8, 0}, {16, 12, 0}
	};
	/* An empty struct takes no slot, so the int after it is at 0. */
	static const struct place with_empty[2] = {
		{0, 0, 0}, {0, 4, 0}
	};

	make_agg(&one, 1, 1);
	make_agg(&two, 2, 2);
	make_agg(&three, 3, 1);
	make_agg(&four, 4, 2);
	make_agg(&five, 5, 1);
	make_agg(&six, 6, 2);
	make_agg(&seven, 7, 1);
	make_agg(&eight, 8, 2);
	make_agg(&twelve, 12, 2);
	make_agg(&empty, 0, 1);
	memset((void *)aggs, 0, sizeof(aggs));
	zc_arena_init(&arena, 0);

	/* Aggregates under a word are right-justified. */
	types[0] = IR_BLK;
	types[1] = IR_BLK;
	types[2] = IR_BLK;
	aggs[0] = &one;
	aggs[1] = &two;
	aggs[2] = &three;
	m68k_layout_call(3, types, aggs, IR_VOID, NULL, 0, &arena, &layout);
	check_layout("small structs", &layout, 3, small, 12);

	/* A word or more is left-justified and rounded up to words. */
	types[0] = IR_BLK;
	types[1] = IR_BLK;
	types[2] = IR_BLK;
	types[3] = IR_BLK;
	types[4] = IR_BLK;
	types[5] = IR_BLK;
	aggs[0] = &four;
	aggs[1] = &five;
	aggs[2] = &six;
	aggs[3] = &seven;
	aggs[4] = &eight;
	aggs[5] = &twelve;
	m68k_layout_call(6, types, aggs, IR_VOID, NULL, 0, &arena, &layout);
	check_layout("large structs", &layout, 6, large, 48);

	/* A scalar then three structs. */
	types[0] = IR_I32;
	types[1] = IR_BLK;
	types[2] = IR_BLK;
	types[3] = IR_BLK;
	aggs[0] = NULL;
	aggs[1] = &three;
	aggs[2] = &five;
	aggs[3] = &twelve;
	m68k_layout_call(4, types, aggs, IR_VOID, NULL, 0, &arena, &layout);
	check_layout("struct mix", &layout, 4, mixed, 28);

	/* An aggregate of no bytes takes no slot. */
	types[0] = IR_BLK;
	types[1] = IR_I32;
	aggs[0] = &empty;
	aggs[1] = NULL;
	m68k_layout_call(2, types, aggs, IR_VOID, NULL, 0, &arena, &layout);
	check_layout("empty struct", &layout, 2, with_empty, 4);
	zc_arena_free(&arena);
}

/* Checks that the argument area is exactly the words the arguments take. */
static void
test_stack_bytes(void)
{
	struct zc_arena arena;
	struct m68k_call_layout layout;
	enum ir_type types[MAX_ARGS];
	unsigned index;
	/* The number of int arguments and the argument area they need: 4 bytes each, with no rounding up to 16. */
	static const unsigned counts[6] = {0, 1, 3, 4, 5, 12};
	static const uint64_t area[6] = {0, 4, 12, 16, 20, 48};

	/* Fills the type list once; every case takes its first n entries. */
	for (index = 0;
	     index < MAX_ARGS;
	     index++)
		types[index] = IR_I32;

	/* Runs the cases. */
	zc_arena_init(&arena, 0);
	for (index = 0;
	     index < 6;
	     index++) {
		m68k_layout_call(counts[index], types, NULL, IR_VOID, NULL, 0, &arena, &layout);
		CHECK_U64(layout.stack_bytes, area[index]);
		CHECK_U64(layout.arg_count, counts[index]);
		if (counts[index] == 0)
			CHECK(layout.args == NULL);
		else
			CHECK(layout.args != NULL);
	}

	/* A char alone is a whole word. */
	types[0] = IR_I8;
	m68k_layout_call(1, types, NULL, IR_VOID, NULL, 0, &arena, &layout);
	CHECK_U64(layout.stack_bytes, 4);
	zc_arena_free(&arena);
}

/* Checks where each scalar result comes back, in the hard and the soft float form. */
static void
test_scalar_results(void)
{
	struct zc_arena arena;
	struct m68k_call_layout layout;

	zc_arena_init(&arena, 0);

	/* Integers narrower than a word, a word and a pointer are in d0. */
	m68k_layout_call(0, NULL, NULL, IR_I8, NULL, 0, &arena, &layout);
	check_return("i8", &layout.ret, 1, 0, 0);
	m68k_layout_call(0, NULL, NULL, IR_I16, NULL, 0, &arena, &layout);
	check_return("i16", &layout.ret, 1, 0, 0);
	m68k_layout_call(0, NULL, NULL, IR_I32, NULL, 0, &arena, &layout);
	check_return("i32", &layout.ret, 1, 0, 0);

	/* A long long is in d0:d1 either way. */
	m68k_layout_call(0, NULL, NULL, IR_I64, NULL, 0, &arena, &layout);
	check_return("i64", &layout.ret, 2, 0, 0);
	m68k_layout_call(0, NULL, NULL, IR_I64, NULL, 1, &arena, &layout);
	check_return("i64 soft", &layout.ret, 2, 0, 0);

	/* A float and a double are in fp0 with hardware floating point. */
	m68k_layout_call(0, NULL, NULL, IR_F32, NULL, 0, &arena, &layout);
	check_return("f32 hard", &layout.ret, 0, 1, 0);
	m68k_layout_call(0, NULL, NULL, IR_F64, NULL, 0, &arena, &layout);
	check_return("f64 hard", &layout.ret, 0, 1, 0);

	/* A float is in d0 and a double in d0:d1 with software floating point. */
	m68k_layout_call(0, NULL, NULL, IR_F32, NULL, 1, &arena, &layout);
	check_return("f32 soft", &layout.ret, 1, 0, 0);
	m68k_layout_call(0, NULL, NULL, IR_F64, NULL, 1, &arena, &layout);
	check_return("f64 soft", &layout.ret, 2, 0, 0);

	/* The argument area of a scalar result is empty. */
	CHECK_U64(layout.stack_bytes, 0);
	zc_arena_free(&arena);
}

/* Checks where an aggregate result comes back for every size, alignment and floating-point shape that matters. */
static void
test_aggregate_results(void)
{
	struct zc_arena arena;
	struct m68k_call_layout layout;
	struct ir_agg agg;
	unsigned index;
	/*
	 * Size 1 is d0 whatever the alignment; 2, 4 and 8 bytes are d0, d0 and d0:d1
	 * when the alignment is 2 or more and memory when it is 1; every other size is
	 * memory.  With hardware floating point a struct that is one float or one
	 * double is fp0; a union, a struct larger than its float, two floats, a float
	 * and a char, a float that is not at offset 0 and a software-float build go
	 * through the integer rule.
	 */
	static const struct result_case cases[] = {
		{"size 0", 0, 1, 0, 0, NULL, 0, 0, 0, 1},
		{"size 1", 1, 1, 0, 0, NULL, 0, 1, 0, 0},
		{"size 2 align 2", 2, 2, 0, 0, NULL, 0, 1, 0, 0},
		{"size 2 align 1", 2, 1, 0, 0, NULL, 0, 0, 0, 1},
		{"size 3 align 1", 3, 1, 0, 0, NULL, 0, 0, 0, 1},
		{"size 3 align 2", 3, 2, 0, 0, NULL, 0, 0, 0, 1},
		{"size 4 align 2", 4, 2, 0, 0, NULL, 0, 1, 0, 0},
		{"size 4 align 4", 4, 4, 0, 0, NULL, 0, 1, 0, 0},
		{"size 4 align 1", 4, 1, 0, 0, NULL, 0, 0, 0, 1},
		{"size 5", 5, 1, 0, 0, NULL, 0, 0, 0, 1},
		{"size 6 align 2", 6, 2, 0, 0, NULL, 0, 0, 0, 1},
		{"size 7", 7, 1, 0, 0, NULL, 0, 0, 0, 1},
		{"size 8 align 2", 8, 2, 0, 0, NULL, 0, 2, 0, 0},
		{"size 8 align 4", 8, 4, 0, 0, NULL, 0, 2, 0, 0},
		{"size 8 align 1", 8, 1, 0, 0, NULL, 0, 0, 0, 1},
		{"size 12", 12, 2, 0, 0, NULL, 0, 0, 0, 1},
		{"size 16", 16, 4, 0, 0, NULL, 0, 0, 0, 1},
		{"one float hard", 4, 2, 0, 1, leaf_float, 0, 0, 1, 0},
		{"one float soft", 4, 2, 0, 1, leaf_float, 1, 1, 0, 0},
		{"one double hard", 8, 2, 0, 1, leaf_double, 0, 0, 1, 0},
		{"one double soft", 8, 2, 0, 1, leaf_double, 1, 2, 0, 0},
		{"union float hard", 4, 2, IR_AGG_UNION, 1, leaf_float, 0, 1, 0, 0},
		{"union double hard", 8, 2, IR_AGG_UNION, 1, leaf_double, 0, 2, 0, 0},
		{"float padded to 8 hard", 8, 8, 0, 1, leaf_float, 0, 2, 0, 0},
		{"double padded to 16 hard", 16, 8, 0, 1, leaf_double, 0, 0, 0, 1},
		{"two floats hard", 8, 2, 0, 2, leaf_two_floats, 0, 2, 0, 0},
		{"float and char hard", 6, 2, 0, 2, leaf_float_char, 0, 0, 0, 1},
		{"one int hard", 4, 2, 0, 1, leaf_int, 0, 1, 0, 0},
		{"float not at start hard", 8, 2, 0, 1, leaf_float_late, 0, 2, 0, 0}
	};
	/* The argument places of a call that returns through memory: the buffer is in a0, so they start at 0. */
	static const struct place after_buffer[2] = {
		{0, 4, 0}, {4, 8, 0}
	};
	enum ir_type types[MAX_ARGS];

	zc_arena_init(&arena, 0);

	/* Runs every case. */
	for (index = 0;
	     index < sizeof(cases) / sizeof(cases[0]);
	     index++) {
		make_agg(&agg, cases[index].size, cases[index].align);
		agg.flags = cases[index].flags;
		agg.leaf_count = cases[index].leaf_count;
		agg.leaves = cases[index].leaves;
		m68k_layout_call(0, NULL, NULL, IR_BLK, &agg, cases[index].soft_float, &arena, &layout);
		check_return(cases[index].name, &layout.ret, cases[index].reg_count, cases[index].in_fp0, cases[index].by_hidden_pointer);

		/* The result never takes stack space: the buffer is passed in a0 and the callee does not pop. */
		CHECK_U64(layout.ret.stack_size, 0);
		CHECK_U64(layout.stack_bytes, 0);
	}

	/* A result in memory leaves the arguments where they would be without it. */
	make_agg(&agg, 12, 2);
	types[0] = IR_I32;
	types[1] = IR_F64;
	m68k_layout_call(2, types, NULL, IR_BLK, &agg, 0, &arena, &layout);
	check_layout("buffer then arguments", &layout, 2, after_buffer, 12);
	check_return("buffer then arguments result", &layout.ret, 0, 0, 1);
	zc_arena_free(&arena);
}

/* Checks where the variable part of an argument list starts and how much each variadic argument takes. */
static void
test_variadic(void)
{
	struct zc_arena arena;
	struct m68k_call_layout layout;
	struct ir_agg result;
	struct ir_agg zero;
	struct ir_agg one;
	struct ir_agg three;
	struct ir_agg four;
	struct ir_agg five;
	struct ir_agg twelve;
	struct ir_agg sixteen;
	enum ir_type types[MAX_ARGS];
	const struct ir_agg *aggs[MAX_ARGS];

	make_agg(&result, 12, 2);
	make_agg(&zero, 0, 1);
	make_agg(&one, 1, 1);
	make_agg(&three, 3, 1);
	make_agg(&four, 4, 2);
	make_agg(&five, 5, 1);
	make_agg(&twelve, 12, 2);
	make_agg(&sixteen, 16, 2);
	memset((void *)aggs, 0, sizeof(aggs));
	zc_arena_init(&arena, 0);

	/* Nothing named: the arguments start at a6 + 8 (saved a6 and return address). */
	m68k_layout_call(0, NULL, NULL, IR_VOID, NULL, 0, &arena, &layout);
	CHECK_U64(m68k_va_start_offset(&layout), 8);

	/* A buffer for the result is in a0, so it does not move the start. */
	m68k_layout_call(0, NULL, NULL, IR_BLK, &result, 0, &arena, &layout);
	CHECK_U64(m68k_va_start_offset(&layout), 8);

	/* One char takes a word: a6 + 12. */
	types[0] = IR_I8;
	m68k_layout_call(1, types, NULL, IR_VOID, NULL, 0, &arena, &layout);
	CHECK_U64(m68k_va_start_offset(&layout), 12);

	/* An int and a long long end at 12: a6 + 20. */
	types[0] = IR_I32;
	types[1] = IR_I64;
	m68k_layout_call(2, types, NULL, IR_VOID, NULL, 0, &arena, &layout);
	CHECK_U64(m68k_va_start_offset(&layout), 20);

	/* A buffer and an int: the buffer takes no word, so a6 + 12. */
	types[0] = IR_I32;
	m68k_layout_call(1, types, NULL, IR_BLK, &result, 0, &arena, &layout);
	CHECK_U64(m68k_va_start_offset(&layout), 12);

	/* A 5 byte struct takes 8: a6 + 16. */
	types[0] = IR_BLK;
	aggs[0] = &five;
	m68k_layout_call(1, types, aggs, IR_VOID, NULL, 0, &arena, &layout);
	CHECK_U64(m68k_va_start_offset(&layout), 16);

	/* A variadic argument takes whole words, an aggregate its own size rounded up and at least a word. */
	CHECK_U64(m68k_va_arg_size(IR_I8, NULL), 4);
	CHECK_U64(m68k_va_arg_size(IR_I16, NULL), 4);
	CHECK_U64(m68k_va_arg_size(IR_I32, NULL), 4);
	CHECK_U64(m68k_va_arg_size(IR_I64, NULL), 8);
	CHECK_U64(m68k_va_arg_size(IR_F32, NULL), 4);
	CHECK_U64(m68k_va_arg_size(IR_F64, NULL), 8);
	CHECK_U64(m68k_va_arg_size(IR_BLK, &zero), 0);
	CHECK_U64(m68k_va_arg_size(IR_BLK, &one), 4);
	CHECK_U64(m68k_va_arg_size(IR_BLK, &three), 4);
	CHECK_U64(m68k_va_arg_size(IR_BLK, &four), 4);
	CHECK_U64(m68k_va_arg_size(IR_BLK, &five), 8);
	CHECK_U64(m68k_va_arg_size(IR_BLK, &twelve), 12);
	CHECK_U64(m68k_va_arg_size(IR_BLK, &sixteen), 16);
	zc_arena_free(&arena);
}

/* Which call the child process makes in the abort cases. */
enum abort_case {
	ABORT_CASE_VALID,
	ABORT_CASE_VOID_ARGUMENT,
	ABORT_CASE_F80_ARGUMENT,
	ABORT_CASE_F128_ARGUMENT,
	ABORT_CASE_F80_RESULT,
	ABORT_CASE_F128_RESULT,
	ABORT_CASE_BLK_WITHOUT_LAYOUT,
	ABORT_CASE_BLK_RESULT_WITHOUT_LAYOUT,
	ABORT_CASE_VA_F80,
	ABORT_CASE_VA_VOID,
	ABORT_CASE_VA_BLK_WITHOUT_LAYOUT
};

/* Makes the call of one abort case. */
static void
make_abort_call(
	enum abort_case which)
{
	struct zc_arena arena;
	struct m68k_call_layout layout;
	enum ir_type types[2];
	const struct ir_agg *aggs[2];

	/* Every case passes an int then the type under test. */
	types[0] = IR_I32;
	types[1] = IR_I32;
	aggs[0] = NULL;
	aggs[1] = NULL;
	zc_arena_init(&arena, 0);

	/* Picks the call. */
	switch (which) {
	case ABORT_CASE_VALID:
		m68k_layout_call(2, types, aggs, IR_I32, NULL, 0, &arena, &layout);
		break;
	case ABORT_CASE_VOID_ARGUMENT:
		types[1] = IR_VOID;
		m68k_layout_call(2, types, aggs, IR_I32, NULL, 0, &arena, &layout);
		break;
	case ABORT_CASE_F80_ARGUMENT:
		types[1] = IR_F80;
		m68k_layout_call(2, types, aggs, IR_I32, NULL, 0, &arena, &layout);
		break;
	case ABORT_CASE_F128_ARGUMENT:
		types[1] = IR_F128;
		m68k_layout_call(2, types, aggs, IR_I32, NULL, 0, &arena, &layout);
		break;
	case ABORT_CASE_F80_RESULT:
		m68k_layout_call(2, types, aggs, IR_F80, NULL, 0, &arena, &layout);
		break;
	case ABORT_CASE_F128_RESULT:
		m68k_layout_call(2, types, aggs, IR_F128, NULL, 0, &arena, &layout);
		break;
	case ABORT_CASE_BLK_WITHOUT_LAYOUT:
		types[1] = IR_BLK;
		m68k_layout_call(2, types, aggs, IR_I32, NULL, 0, &arena, &layout);
		break;
	case ABORT_CASE_BLK_RESULT_WITHOUT_LAYOUT:
		m68k_layout_call(2, types, aggs, IR_BLK, NULL, 0, &arena, &layout);
		break;
	case ABORT_CASE_VA_F80:
		(void)m68k_va_arg_size(IR_F80, NULL);
		break;
	case ABORT_CASE_VA_VOID:
		(void)m68k_va_arg_size(IR_VOID, NULL);
		break;
	case ABORT_CASE_VA_BLK_WITHOUT_LAYOUT:
		(void)m68k_va_arg_size(IR_BLK, NULL);
		break;
	}
	zc_arena_free(&arena);
}

/* Runs one abort case in a child process and tells whether it was killed by an abort: 1 or 0. */
static int
call_aborts(
	enum abort_case which)
{
	int wait_status;
	pid_t child;
	pid_t waited;

	/* Flushes the output so that the child does not repeat it. */
	fflush(stdout);
	child = fork();
	if (child == 0) {
		/* The child makes the call with its error output thrown away, and ends normally if nothing aborts. */
		check_child_no_core();
		freopen("/dev/null", "w", stderr);
		make_abort_call(which);
		_exit(0);
	}

	/* Waits for the child and looks at how it ended. */
	waited = waitpid(child, &wait_status, 0);
	CHECK(waited == child);
	if (WIFSIGNALED(wait_status) && WTERMSIG(wait_status) == SIGABRT)
		return 1;

	/* It ended in some other way. */
	return 0;
}

/*
 * Checks the layout of an IR function's own parameters: the types come from its
 * parameter list and the features of the module decide where a floating point
 * result comes back.
 */
static void
test_layout_params(void)
{
	struct zc_arena arena;
	struct zc_diag diag;
	struct ir_module module;
	struct m68k_call_layout layout;
	struct ir_agg twelve;
	struct ir_func *func;
	uint32_t symbol;
	FILE *stream;
	/* int, char, double, a 12 byte struct: 4, 4, 8 and 12 byte slots one after the other end at 28; the char is at slot + 3. */
	static const struct place expected[4] = {
		{0, 4, 0}, {4, 4, 3}, {8, 8, 0}, {16, 12, 0}
	};

	make_agg(&twelve, 12, 2);
	zc_arena_init(&arena, 0);
	stream = tmpfile();
	CHECK(stream != NULL);
	zc_diag_init(&diag, "test_m68k_abi", stream);
	ir_module_init(&module, &zc_target_m68k, &diag);

	/* A double result of a hard-float module is in fp0. */
	symbol = ir_symbol_get(&module, "f", IR_SYM_FUNCTION);
	func = ir_func_new(&module, symbol, IR_F64, NULL, 0);
	ir_param_add(func, IR_I32, NULL);
	ir_param_add(func, IR_I8, NULL);
	ir_param_add(func, IR_F64, NULL);
	ir_param_add(func, IR_BLK, &twelve);
	module.features = 0;
	m68k_layout_params(&module, func, &arena, &layout);
	check_layout("params hard", &layout, 4, expected, 28);
	check_return("params hard result", &layout.ret, 0, 1, 0);

	/* The same function in a soft-float module returns the double in d0:d1. */
	module.features = ZC_FEAT_SOFT_FLOAT;
	m68k_layout_params(&module, func, &arena, &layout);
	check_layout("params soft", &layout, 4, expected, 28);
	check_return("params soft result", &layout.ret, 2, 0, 0);

	/* A float result is one register in a soft-float module. */
	symbol = ir_symbol_get(&module, "g", IR_SYM_FUNCTION);
	func = ir_func_new(&module, symbol, IR_F32, NULL, 0);
	m68k_layout_params(&module, func, &arena, &layout);
	check_layout("no params", &layout, 0, NULL, 0);
	check_return("float soft result", &layout.ret, 1, 0, 0);

	/* A function with no parameters and a struct result by buffer has no argument at all: the address is in a0. */
	symbol = ir_symbol_get(&module, "h", IR_SYM_FUNCTION);
	func = ir_func_new(&module, symbol, IR_BLK, &twelve, 0);
	m68k_layout_params(&module, func, &arena, &layout);
	check_layout("hidden only", &layout, 0, NULL, 0);
	check_return("hidden result", &layout.ret, 0, 0, 1);

	/* The parameters do not move for a buffer result. */
	symbol = ir_symbol_get(&module, "k", IR_SYM_FUNCTION);
	func = ir_func_new(&module, symbol, IR_BLK, &twelve, 0);
	ir_param_add(func, IR_I32, NULL);
	ir_param_add(func, IR_I8, NULL);
	ir_param_add(func, IR_F64, NULL);
	ir_param_add(func, IR_BLK, &twelve);
	m68k_layout_params(&module, func, &arena, &layout);
	check_layout("hidden params", &layout, 4, expected, 28);
	check_return("hidden params result", &layout.ret, 0, 0, 1);

	ir_module_free(&module);
	fclose(stream);
	zc_arena_free(&arena);
}

/* Checks that the types and layouts the convention cannot place stop the program, and a valid call does not. */
static void
test_internal_errors(void)
{
	/* A valid call is the control: it must end normally. */
	CHECK_I64(call_aborts(ABORT_CASE_VALID), 0);

	/* long double is binary64 here, so an extended float is a mistake of the caller. */
	CHECK_I64(call_aborts(ABORT_CASE_F80_ARGUMENT), 1);
	CHECK_I64(call_aborts(ABORT_CASE_F128_ARGUMENT), 1);
	CHECK_I64(call_aborts(ABORT_CASE_F80_RESULT), 1);
	CHECK_I64(call_aborts(ABORT_CASE_F128_RESULT), 1);
	CHECK_I64(call_aborts(ABORT_CASE_VA_F80), 1);

	/* A void argument and an aggregate with no layout are mistakes too. */
	CHECK_I64(call_aborts(ABORT_CASE_VOID_ARGUMENT), 1);
	CHECK_I64(call_aborts(ABORT_CASE_BLK_WITHOUT_LAYOUT), 1);
	CHECK_I64(call_aborts(ABORT_CASE_BLK_RESULT_WITHOUT_LAYOUT), 1);
	CHECK_I64(call_aborts(ABORT_CASE_VA_VOID), 1);
	CHECK_I64(call_aborts(ABORT_CASE_VA_BLK_WITHOUT_LAYOUT), 1);
}

/*
 * Runs every test of this program and reports the counts.
 */
int
main(void)
{
	int status;

	/* Runs the tests in the order they are written. */
	test_scalar_arguments();
	test_aggregate_arguments();
	test_stack_bytes();
	test_scalar_results();
	test_aggregate_results();
	test_variadic();
	test_layout_params();
	test_internal_errors();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_m68k_abi");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
