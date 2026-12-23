/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the Intel386 calling convention.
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
#include "ir/ir.h"
#include "cg/cg.h"
#include "as/as.h"
#include "i386/i386.h"

/*
 * Every expectation below is derived by hand from the psABI text: parameters
 * are on the stack in order from the lowest address, each padded to a
 * multiple of 4 bytes, the end of the area is a multiple of 16, an aggregate
 * result takes a hidden first argument that the callee pops, and a
 * floating-point result is in st(0).  Only the expected offsets, sizes and
 * totals are written down, never the output of the code.
 */

/* The most arguments any case below passes. */
#define MAX_ARGS	16

/* One expected argument place: the offset from the first word and the bytes reserved. */
struct place {
	uint64_t offset;
	uint64_t size;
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

/* Makes an aggregate layout of a size with no leaves, which the convention does not look at. */
static void
make_agg(
	struct ir_agg *agg,
	uint64_t size,
	unsigned align)
{
	/* The size is all this target reads. */
	agg->size = size;
	agg->align = align;
	agg->leaf_count = 0;
	agg->leaves = NULL;
	agg->flags = 0;
}

/* Checks the places of the arguments, the size of the argument area and the pop of the hidden pointer. */
static void
check_layout(
	const char *name,
	const struct i386_call_layout *layout,
	unsigned count,
	const struct place *places,
	uint64_t stack_bytes,
	int callee_pops)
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
		CHECK_U64(layout->args[index].reg_count, 0);
		CHECK_U64(layout->args[index].in_x87, 0);
		CHECK_U64(layout->args[index].by_hidden_pointer, 0);
	}

	/* The totals follow. */
	CHECK_U64(layout->stack_bytes, stack_bytes);
	CHECK_I64(layout->callee_pops, callee_pops);
	note_case(name, failures_before);
}

/* Checks where a value comes back. */
static void
check_return(
	const char *name,
	const struct i386_arg_loc *ret,
	unsigned reg_count,
	int in_x87,
	int by_hidden_pointer)
{
	unsigned long failures_before;

	/* Compares the three ways a value can come back. */
	failures_before = check_failures;
	CHECK_U64(ret->reg_count, reg_count);
	CHECK_I64(ret->in_x87, in_x87);
	CHECK_I64(ret->by_hidden_pointer, by_hidden_pointer);
	note_case(name, failures_before);
}

/* Checks the result and the places of a plain list of scalar arguments. */
static void
test_scalar_arguments(void)
{
	struct zc_arena arena;
	struct i386_call_layout layout;
	enum ir_type types[MAX_ARGS];
	/* int, char, short, long long, double, float: 4, 4, 4, 8, 8, 4 bytes one after the other, 32 in all. */
	static const struct place expected[6] = {
		{0, 4}, {4, 4}, {8, 4}, {12, 8}, {20, 8}, {28, 4}
	};

	/* A char and a short take a whole word: the caller widens them. */
	types[0] = IR_I32;
	types[1] = IR_I8;
	types[2] = IR_I16;
	types[3] = IR_I64;
	types[4] = IR_F64;
	types[5] = IR_F32;
	zc_arena_init(&arena, 0);
	i386_layout_call(6, types, NULL, IR_VOID, NULL, 0, &arena, &layout);
	check_layout("scalars", &layout, 6, expected, 32, 0);
	check_return("void result", &layout.ret, 0, 0, 0);

	/* Software floating point changes where a result comes back, not where an argument goes. */
	i386_layout_call(6, types, NULL, IR_VOID, NULL, 1, &arena, &layout);
	check_layout("scalars soft", &layout, 6, expected, 32, 0);
	zc_arena_free(&arena);
}

/* Checks aggregates passed by value: their size is rounded up to a whole number of words. */
static void
test_aggregate_arguments(void)
{
	struct zc_arena arena;
	struct i386_call_layout layout;
	struct ir_agg three;
	struct ir_agg five;
	struct ir_agg twelve;
	enum ir_type types[MAX_ARGS];
	const struct ir_agg *aggs[MAX_ARGS];
	/* int, then 3, 5 and 12 bytes rounded up to 4, 8 and 12: the end is 4 + 4 + 8 + 12 = 28, so 32. */
	static const struct place expected[4] = {
		{0, 4}, {4, 4}, {8, 8}, {16, 12}
	};
	/* char, then a 12 byte struct, then a double: 4, 12 and 8 bytes end at 24, so 32. */
	static const struct place expected_mixed[3] = {
		{0, 4}, {4, 12}, {16, 8}
	};

	make_agg(&three, 3, 1);
	make_agg(&five, 5, 1);
	make_agg(&twelve, 12, 4);
	memset((void *)aggs, 0, sizeof(aggs));

	/* A scalar then three structs. */
	types[0] = IR_I32;
	types[1] = IR_BLK;
	types[2] = IR_BLK;
	types[3] = IR_BLK;
	aggs[1] = &three;
	aggs[2] = &five;
	aggs[3] = &twelve;
	zc_arena_init(&arena, 0);
	i386_layout_call(4, types, aggs, IR_VOID, NULL, 0, &arena, &layout);
	check_layout("structs", &layout, 4, expected, 32, 0);

	/* A struct between scalars: the next argument starts right after the rounded size. */
	types[0] = IR_I8;
	types[1] = IR_BLK;
	types[2] = IR_F64;
	aggs[0] = NULL;
	aggs[1] = &twelve;
	aggs[2] = NULL;
	i386_layout_call(3, types, aggs, IR_VOID, NULL, 0, &arena, &layout);
	check_layout("struct between scalars", &layout, 3, expected_mixed, 32, 0);
	zc_arena_free(&arena);
}

/* Checks the boundaries at which the argument area grows by 16 bytes. */
static void
test_stack_bytes(void)
{
	struct zc_arena arena;
	struct i386_call_layout layout;
	enum ir_type types[MAX_ARGS];
	unsigned index;
	/* The number of int arguments and the argument area they need: 0 -> 0, 1..4 words -> 16, 5..8 -> 32, 9 -> 48. */
	static const unsigned counts[7] = {0, 1, 4, 5, 8, 9, 12};
	static const uint64_t area[7] = {0, 16, 16, 32, 32, 48, 48};

	/* Fills the type list once; every case takes its first n entries. */
	for (index = 0;
	     index < MAX_ARGS;
	     index++)
		types[index] = IR_I32;

	/* Runs the cases. */
	zc_arena_init(&arena, 0);
	for (index = 0;
	     index < 7;
	     index++) {
		i386_layout_call(counts[index], types, NULL, IR_VOID, NULL, 0, &arena, &layout);
		CHECK_U64(layout.stack_bytes, area[index]);
		CHECK_U64(layout.arg_count, counts[index]);
		if (counts[index] == 0)
			CHECK(layout.args == NULL);
		else
			CHECK(layout.args != NULL);
	}
	zc_arena_free(&arena);
}

/* Checks where each type of result comes back, in the hard and the soft float form. */
static void
test_results(void)
{
	struct zc_arena arena;
	struct i386_call_layout layout;
	struct ir_agg agg;

	make_agg(&agg, 8, 4);
	zc_arena_init(&arena, 0);

	/* Integers narrower than a word, a word and a pointer are in eax. */
	i386_layout_call(0, NULL, NULL, IR_I8, NULL, 0, &arena, &layout);
	check_return("i8", &layout.ret, 1, 0, 0);
	i386_layout_call(0, NULL, NULL, IR_I16, NULL, 0, &arena, &layout);
	check_return("i16", &layout.ret, 1, 0, 0);
	i386_layout_call(0, NULL, NULL, IR_I32, NULL, 0, &arena, &layout);
	check_return("i32", &layout.ret, 1, 0, 0);

	/* A long long is in edx:eax. */
	i386_layout_call(0, NULL, NULL, IR_I64, NULL, 0, &arena, &layout);
	check_return("i64", &layout.ret, 2, 0, 0);
	i386_layout_call(0, NULL, NULL, IR_I64, NULL, 1, &arena, &layout);
	check_return("i64 soft", &layout.ret, 2, 0, 0);

	/* A float and a double are in st(0) with the x87 code. */
	i386_layout_call(0, NULL, NULL, IR_F32, NULL, 0, &arena, &layout);
	check_return("f32 hard", &layout.ret, 0, 1, 0);
	i386_layout_call(0, NULL, NULL, IR_F64, NULL, 0, &arena, &layout);
	check_return("f64 hard", &layout.ret, 0, 1, 0);

	/* A float is in eax and a double in edx:eax with software floating point. */
	i386_layout_call(0, NULL, NULL, IR_F32, NULL, 1, &arena, &layout);
	check_return("f32 soft", &layout.ret, 1, 0, 0);
	i386_layout_call(0, NULL, NULL, IR_F64, NULL, 1, &arena, &layout);
	check_return("f64 soft", &layout.ret, 2, 0, 0);

	/* An aggregate is returned in memory either way, and nothing else changes. */
	i386_layout_call(0, NULL, NULL, IR_BLK, &agg, 0, &arena, &layout);
	check_return("blk hard", &layout.ret, 0, 0, 1);
	i386_layout_call(0, NULL, NULL, IR_BLK, &agg, 1, &arena, &layout);
	check_return("blk soft", &layout.ret, 0, 0, 1);

	/* A void result and a scalar result leave the hidden pointer and the pop out. */
	i386_layout_call(0, NULL, NULL, IR_I32, NULL, 0, &arena, &layout);
	CHECK_I64(layout.callee_pops, 0);
	zc_arena_free(&arena);
}

/* Checks the hidden pointer of an aggregate result: at offset 0, popped by the callee, the arguments after it. */
static void
test_hidden_pointer(void)
{
	struct zc_arena arena;
	struct i386_call_layout layout;
	struct ir_agg result;
	struct ir_agg arg;
	enum ir_type types[MAX_ARGS];
	const struct ir_agg *aggs[MAX_ARGS];
	/* The pointer is word 0, so int and double start at 4 and 8: the end is 16. */
	static const struct place int_double[2] = {
		{4, 4}, {8, 8}
	};
	/* int, int, double after the pointer: 4, 8, 12 and the end is 20, so 32. */
	static const struct place int_int_double[3] = {
		{4, 4}, {8, 4}, {12, 8}
	};
	/* Three ints after the pointer end at 16: still 16 bytes. */
	static const struct place three_ints[3] = {
		{4, 4}, {8, 4}, {12, 4}
	};
	/* A 6 byte struct after the pointer takes 8 bytes: 4 + 8 = 12, so 16. */
	static const struct place one_struct[1] = {
		{4, 8}
	};

	make_agg(&result, 12, 4);
	make_agg(&arg, 6, 2);
	memset((void *)aggs, 0, sizeof(aggs));
	zc_arena_init(&arena, 0);

	/* The pointer alone fills 4 bytes, which grow to 16, and the callee pops it. */
	i386_layout_call(0, NULL, NULL, IR_BLK, &result, 0, &arena, &layout);
	check_layout("pointer only", &layout, 0, NULL, 16, 4);
	CHECK_U64(layout.ret.stack_offset, 0);
	CHECK_U64(layout.ret.stack_size, 4);

	/* The named arguments start at 4. */
	types[0] = IR_I32;
	types[1] = IR_F64;
	i386_layout_call(2, types, NULL, IR_BLK, &result, 0, &arena, &layout);
	check_layout("pointer int double", &layout, 2, int_double, 16, 4);
	check_return("pointer int double result", &layout.ret, 0, 0, 1);

	/* A result in memory with software floating point has the same places. */
	i386_layout_call(2, types, NULL, IR_BLK, &result, 1, &arena, &layout);
	check_layout("pointer int double soft", &layout, 2, int_double, 16, 4);

	/* The pointer pushes the end of the area past 16 here. */
	types[0] = IR_I32;
	types[1] = IR_I32;
	types[2] = IR_F64;
	i386_layout_call(3, types, NULL, IR_BLK, &result, 0, &arena, &layout);
	check_layout("pointer int int double", &layout, 3, int_int_double, 32, 4);

	/* Three ints and the pointer fill exactly 16 bytes; a fourth would need 32. */
	types[0] = IR_I32;
	types[1] = IR_I32;
	types[2] = IR_I32;
	i386_layout_call(3, types, NULL, IR_BLK, &result, 0, &arena, &layout);
	check_layout("pointer three ints", &layout, 3, three_ints, 16, 4);
	types[3] = IR_I32;
	i386_layout_call(4, types, NULL, IR_BLK, &result, 0, &arena, &layout);
	CHECK_U64(layout.stack_bytes, 32);

	/* An aggregate argument after an aggregate result. */
	types[0] = IR_BLK;
	aggs[0] = &arg;
	i386_layout_call(1, types, aggs, IR_BLK, &result, 0, &arena, &layout);
	check_layout("pointer struct", &layout, 1, one_struct, 16, 4);
	zc_arena_free(&arena);
}

/* Makes the layout of a _Complex value of a size: the flag is what tells it from a struct of the same size. */
static void
make_complex(
	struct ir_agg *agg,
	uint64_t size,
	unsigned align)
{
	/* A complex value has no leaves here, which this target does not read. */
	make_agg(agg, size, align);
	agg->flags = IR_AGG_COMPLEX;
}

/*
 * Checks the result of a _Complex float: [I386ABI] Table 2.4 returns it in
 * edx:eax with no hidden pointer, so nothing is popped and the arguments start
 * at offset 0.  A _Complex double, and a struct of 8 bytes that is not
 * complex, still come back in memory.
 */
static void
test_complex_float_return_layout(void)
{
	struct zc_arena arena;
	struct i386_call_layout layout;
	struct ir_agg complex_float;
	struct ir_agg complex_double;
	struct ir_agg plain8;
	enum ir_type types[MAX_ARGS];
	const struct ir_agg *aggs[MAX_ARGS];
	/* A _Complex float is 8 bytes and an int 4: offsets 0 and 8, the end is 12, so 16. */
	static const struct place complex_int[2] = {
		{0, 8}, {8, 4}
	};
	/* After the hidden pointer of a _Complex double result they are at 4 and 12, the end is 16. */
	static const struct place hidden_complex_int[2] = {
		{4, 8}, {12, 4}
	};

	make_complex(&complex_float, 8, 4);
	make_complex(&complex_double, 16, 8);
	make_agg(&plain8, 8, 4);
	memset((void *)aggs, 0, sizeof(aggs));
	zc_arena_init(&arena, 0);

	/* A _Complex float is in two registers, in either floating-point mode, and nothing is popped. */
	i386_layout_call(0, NULL, NULL, IR_BLK, &complex_float, 0, &arena, &layout);
	check_return("complex float hard", &layout.ret, 2, 0, 0);
	check_layout("complex float hard", &layout, 0, NULL, 0, 0);
	i386_layout_call(0, NULL, NULL, IR_BLK, &complex_float, 1, &arena, &layout);
	check_return("complex float soft", &layout.ret, 2, 0, 0);
	check_layout("complex float soft", &layout, 0, NULL, 0, 0);

	/* A _Complex double has a hidden pointer the callee pops. */
	i386_layout_call(0, NULL, NULL, IR_BLK, &complex_double, 0, &arena, &layout);
	check_return("complex double hard", &layout.ret, 0, 0, 1);
	check_layout("complex double hard", &layout, 0, NULL, 16, 4);
	i386_layout_call(0, NULL, NULL, IR_BLK, &complex_double, 1, &arena, &layout);
	check_return("complex double soft", &layout.ret, 0, 0, 1);
	CHECK_I64(layout.callee_pops, 4);

	/* A struct of 8 bytes that is not complex is in memory too. */
	i386_layout_call(0, NULL, NULL, IR_BLK, &plain8, 0, &arena, &layout);
	check_return("struct of 8 bytes", &layout.ret, 0, 0, 1);
	CHECK_I64(layout.callee_pops, 4);

	/* A _Complex float and an int as arguments: the complex value is a plain 8 byte stack argument. */
	types[0] = IR_BLK;
	types[1] = IR_I32;
	aggs[0] = &complex_float;
	i386_layout_call(2, types, aggs, IR_I32, NULL, 0, &arena, &layout);
	check_layout("complex float and int", &layout, 2, complex_int, 16, 0);
	i386_layout_call(2, types, aggs, IR_I32, NULL, 1, &arena, &layout);
	check_layout("complex float and int soft", &layout, 2, complex_int, 16, 0);

	/* The same arguments with a _Complex float result keep the offsets: no hidden pointer moves them. */
	i386_layout_call(2, types, aggs, IR_BLK, &complex_float, 0, &arena, &layout);
	check_layout("complex float and int, complex float result", &layout, 2, complex_int, 16, 0);
	check_return("complex float and int, complex float result", &layout.ret, 2, 0, 0);

	/* With a _Complex double result the hidden pointer moves them by 4, to 4 and 12, and the end is 16. */
	i386_layout_call(2, types, aggs, IR_BLK, &complex_double, 0, &arena, &layout);
	check_layout("complex float and int, complex double result", &layout, 2, hidden_complex_int, 16, 4);

	/* The variable arguments after a _Complex float result start where the named ones end: ebp + 8 + 12. */
	i386_layout_call(2, types, aggs, IR_BLK, &complex_float, 0, &arena, &layout);
	CHECK_U64(i386_va_start_offset(&layout), 20);
	zc_arena_free(&arena);
}

/* Checks where the variable part of an argument list starts and how much each variadic argument takes. */
static void
test_variadic(void)
{
	struct zc_arena arena;
	struct i386_call_layout layout;
	struct ir_agg result;
	struct ir_agg five;
	struct ir_agg twelve;
	struct ir_agg sixteen;
	struct ir_agg one;
	enum ir_type types[MAX_ARGS];
	const struct ir_agg *aggs[MAX_ARGS];

	make_agg(&result, 12, 4);
	make_agg(&five, 5, 1);
	make_agg(&twelve, 12, 4);
	make_agg(&sixteen, 16, 4);
	make_agg(&one, 1, 1);
	memset((void *)aggs, 0, sizeof(aggs));
	zc_arena_init(&arena, 0);

	/* Nothing named: the arguments start at ebp + 8 (saved ebp and return address). */
	i386_layout_call(0, NULL, NULL, IR_VOID, NULL, 0, &arena, &layout);
	CHECK_U64(i386_va_start_offset(&layout), 8);

	/* Nothing named but a hidden pointer: after it, at ebp + 12. */
	i386_layout_call(0, NULL, NULL, IR_BLK, &result, 0, &arena, &layout);
	CHECK_U64(i386_va_start_offset(&layout), 12);

	/* One char takes a word: ebp + 12. */
	types[0] = IR_I8;
	i386_layout_call(1, types, NULL, IR_VOID, NULL, 0, &arena, &layout);
	CHECK_U64(i386_va_start_offset(&layout), 12);

	/* An int and a long long end at 12: ebp + 20. */
	types[0] = IR_I32;
	types[1] = IR_I64;
	i386_layout_call(2, types, NULL, IR_VOID, NULL, 0, &arena, &layout);
	CHECK_U64(i386_va_start_offset(&layout), 20);

	/* A hidden pointer and an int end at 8: ebp + 16. */
	types[0] = IR_I32;
	i386_layout_call(1, types, NULL, IR_BLK, &result, 0, &arena, &layout);
	CHECK_U64(i386_va_start_offset(&layout), 16);

	/* A 5 byte struct takes 8: ebp + 16. */
	types[0] = IR_BLK;
	aggs[0] = &five;
	i386_layout_call(1, types, aggs, IR_VOID, NULL, 0, &arena, &layout);
	CHECK_U64(i386_va_start_offset(&layout), 16);

	/* A variadic argument takes whole words, an aggregate its own size rounded up. */
	CHECK_U64(i386_va_arg_size(IR_I8, NULL), 4);
	CHECK_U64(i386_va_arg_size(IR_I16, NULL), 4);
	CHECK_U64(i386_va_arg_size(IR_I32, NULL), 4);
	CHECK_U64(i386_va_arg_size(IR_I64, NULL), 8);
	CHECK_U64(i386_va_arg_size(IR_F32, NULL), 4);
	CHECK_U64(i386_va_arg_size(IR_F64, NULL), 8);
	CHECK_U64(i386_va_arg_size(IR_BLK, &one), 4);
	CHECK_U64(i386_va_arg_size(IR_BLK, &five), 8);
	CHECK_U64(i386_va_arg_size(IR_BLK, &twelve), 12);
	CHECK_U64(i386_va_arg_size(IR_BLK, &sixteen), 16);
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
	ABORT_CASE_VA_VOID
};

/* Makes the call of one abort case. */
static void
make_abort_call(
	enum abort_case which)
{
	struct zc_arena arena;
	struct i386_call_layout layout;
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
		i386_layout_call(2, types, aggs, IR_I32, NULL, 0, &arena, &layout);
		break;
	case ABORT_CASE_VOID_ARGUMENT:
		types[1] = IR_VOID;
		i386_layout_call(2, types, aggs, IR_I32, NULL, 0, &arena, &layout);
		break;
	case ABORT_CASE_F80_ARGUMENT:
		types[1] = IR_F80;
		i386_layout_call(2, types, aggs, IR_I32, NULL, 0, &arena, &layout);
		break;
	case ABORT_CASE_F128_ARGUMENT:
		types[1] = IR_F128;
		i386_layout_call(2, types, aggs, IR_I32, NULL, 0, &arena, &layout);
		break;
	case ABORT_CASE_F80_RESULT:
		i386_layout_call(2, types, aggs, IR_F80, NULL, 0, &arena, &layout);
		break;
	case ABORT_CASE_F128_RESULT:
		i386_layout_call(2, types, aggs, IR_F128, NULL, 0, &arena, &layout);
		break;
	case ABORT_CASE_BLK_WITHOUT_LAYOUT:
		types[1] = IR_BLK;
		i386_layout_call(2, types, aggs, IR_I32, NULL, 0, &arena, &layout);
		break;
	case ABORT_CASE_BLK_RESULT_WITHOUT_LAYOUT:
		i386_layout_call(2, types, aggs, IR_BLK, NULL, 0, &arena, &layout);
		break;
	case ABORT_CASE_VA_F80:
		(void)i386_va_arg_size(IR_F80, NULL);
		break;
	case ABORT_CASE_VA_VOID:
		(void)i386_va_arg_size(IR_VOID, NULL);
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
 * Checks the layout of an IR function's own parameters: the types come from the parameter list, and the
 * features of the module decide where a floating-point result comes back.
 */
static void
test_layout_params(void)
{
	struct zc_arena arena;
	struct zc_diag diag;
	struct ir_module module;
	struct i386_call_layout layout;
	struct ir_agg twelve;
	struct ir_func *func;
	uint32_t symbol;
	FILE *stream;
	/* int, char, double, a 12 byte struct: 4, 4, 8 and 12 bytes one after the other end at 28, so 32. */
	static const struct place expected[4] = {
		{0, 4}, {4, 4}, {8, 8}, {16, 12}
	};
	/* A struct result takes the first word, so the same arguments start at 4 and end at 4 + 28 = 32. */
	static const struct place expected_hidden[4] = {
		{4, 4}, {8, 4}, {12, 8}, {20, 12}
	};

	make_agg(&twelve, 12, 4);
	zc_arena_init(&arena, 0);
	stream = tmpfile();
	CHECK(stream != NULL);
	zc_diag_init(&diag, "test_i386_abi", stream);
	ir_module_init(&module, &zc_target_i386, &diag);

	/* A double result of a hard-float module is in st(0). */
	symbol = ir_symbol_get(&module, "f", IR_SYM_FUNCTION);
	func = ir_func_new(&module, symbol, IR_F64, NULL, 0);
	ir_param_add(func, IR_I32, NULL);
	ir_param_add(func, IR_I8, NULL);
	ir_param_add(func, IR_F64, NULL);
	ir_param_add(func, IR_BLK, &twelve);
	module.features = 0;
	i386_layout_params(&module, func, &arena, &layout);
	check_layout("params hard", &layout, 4, expected, 32, 0);
	check_return("params hard result", &layout.ret, 0, 1, 0);

	/* The same function in a soft-float module returns the double in edx:eax. */
	module.features = ZC_FEAT_SOFT_FLOAT;
	i386_layout_params(&module, func, &arena, &layout);
	check_layout("params soft", &layout, 4, expected, 32, 0);
	check_return("params soft result", &layout.ret, 2, 0, 0);

	/* A float result is one register in a soft-float module. */
	symbol = ir_symbol_get(&module, "g", IR_SYM_FUNCTION);
	func = ir_func_new(&module, symbol, IR_F32, NULL, 0);
	i386_layout_params(&module, func, &arena, &layout);
	check_layout("no params", &layout, 0, NULL, 0, 0);
	check_return("float soft result", &layout.ret, 1, 0, 0);

	/* A function with no parameters and a struct result has only the hidden pointer. */
	symbol = ir_symbol_get(&module, "h", IR_SYM_FUNCTION);
	func = ir_func_new(&module, symbol, IR_BLK, &twelve, 0);
	i386_layout_params(&module, func, &arena, &layout);
	check_layout("hidden only", &layout, 0, NULL, 16, 4);
	check_return("hidden result", &layout.ret, 0, 0, 1);

	/* The parameters come after the hidden pointer. */
	symbol = ir_symbol_get(&module, "k", IR_SYM_FUNCTION);
	func = ir_func_new(&module, symbol, IR_BLK, &twelve, 0);
	ir_param_add(func, IR_I32, NULL);
	ir_param_add(func, IR_I8, NULL);
	ir_param_add(func, IR_F64, NULL);
	ir_param_add(func, IR_BLK, &twelve);
	i386_layout_params(&module, func, &arena, &layout);
	check_layout("hidden params", &layout, 4, expected_hidden, 32, 4);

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
}

/* One expected argument of a regparm layout: the registers it takes (first and count) or the stack place it has. */
struct reg_place {
	unsigned reg_index;
	unsigned reg_count;
	uint64_t offset;
	uint64_t size;
};

/* Checks the places of the arguments of a regparm layout and its totals. */
static void
check_regparm_layout(
	const char *name,
	const struct i386_call_layout *layout,
	unsigned count,
	const struct reg_place *places,
	unsigned regs_used,
	int hidden_in_register,
	uint64_t stack_bytes,
	int callee_pops)
{
	unsigned long failures_before;
	unsigned index;

	failures_before = check_failures;
	CHECK_U64(layout->arg_count, count);
	for (index = 0;
	     index < count;
	     index++) {
		CHECK_U64(layout->args[index].reg_count, places[index].reg_count);
		if (places[index].reg_count != 0) {
			CHECK_U64(layout->args[index].reg_index, places[index].reg_index);
			CHECK_U64(layout->args[index].stack_size, 0);
		} else {
			CHECK_U64(layout->args[index].stack_offset, places[index].offset);
			CHECK_U64(layout->args[index].stack_size, places[index].size);
		}
	}

	CHECK_U64(layout->regs_used, regs_used);
	CHECK_I64(layout->hidden_in_register, hidden_in_register);
	CHECK_U64(layout->stack_bytes, stack_bytes);
	CHECK_I64(layout->callee_pops, callee_pops);
	note_case(name, failures_before);
}

/*
 * Checks regparm(n): the first arguments that are not floating point go to
 * eax, edx and ecx in that order, a long long takes two, a floating-point
 * argument stays on the stack and takes no register, the first argument that
 * does not fit sends itself and all later ones to the stack, the hidden
 * pointer of a result in memory takes the first register and is not popped.
 */
static void
test_regparm_layout(void)
{
	struct zc_arena arena;
	struct i386_call_layout layout;
	struct i386_call_layout plain;
	struct ir_agg result;
	struct ir_agg twelve;
	struct ir_agg four;
	enum ir_type types[MAX_ARGS];
	const struct ir_agg *aggs[MAX_ARGS];
	/* (long long, int, int) by 3: eax:edx, ecx, then the third int is the first on the stack. */
	static const struct reg_place ll_int_int[3] = {
		{0, 2, 0, 0}, {2, 1, 0, 0}, {0, 0, 0, 4}
	};
	/* (double, int, int, int) by 3: the double is on the stack at 0 and the ints take all three registers. */
	static const struct reg_place double_ints[4] = {
		{0, 0, 0, 8}, {0, 1, 0, 0}, {1, 1, 0, 0}, {2, 1, 0, 0}
	};
	/* (int, 12 byte struct, int) by 3: the struct needs 3 words but 2 are free, so it and the last int go to the stack. */
	static const struct reg_place int_struct_int[3] = {
		{0, 1, 0, 0}, {0, 0, 0, 12}, {0, 0, 12, 4}
	};
	/* (int, int, long long) by 3: the long long needs 2 words but 1 is free. */
	static const struct reg_place int_int_ll[3] = {
		{0, 1, 0, 0}, {1, 1, 0, 0}, {0, 0, 0, 8}
	};
	/* (int, 4 byte struct) by 2: a struct of one word is placed in a register too (the instruction selector refuses it). */
	static const struct reg_place int_four[2] = {
		{0, 1, 0, 0}, {1, 1, 0, 0}
	};
	/* With a hidden pointer in eax, (int, int) by 2: the first int is in edx, the second is the first on the stack at 0. */
	static const struct reg_place hidden_two[2] = {
		{1, 1, 0, 0}, {0, 0, 0, 4}
	};
	/* With a hidden pointer in eax, (float, int) by 1: nothing else is left and the float goes to 0, the int to 4. */
	static const struct reg_place hidden_float[2] = {
		{0, 0, 0, 4}, {0, 0, 4, 4}
	};
	/* With no register left for the hidden pointer (by 0), it stays at 0 and the argument is at 4. */
	static const struct reg_place stack_only[1] = {
		{0, 0, 4, 4}
	};

	make_agg(&result, 12, 4);
	make_agg(&twelve, 12, 4);
	make_agg(&four, 4, 4);
	memset((void *)aggs, 0, sizeof(aggs));
	zc_arena_init(&arena, 0);

	/* A long long takes two registers. */
	types[0] = IR_I64;
	types[1] = IR_I32;
	types[2] = IR_I32;
	i386_layout_call(3, types, NULL, IR_VOID, NULL, 0, &arena, &layout);
	i386_layout_regparm(&layout, types, NULL, 3);
	check_regparm_layout("long long int int", &layout, 3, ll_int_int, 3, 0, 16, 0);

	/* A double stays on the stack and uses no register. */
	types[0] = IR_F64;
	types[1] = IR_I32;
	types[2] = IR_I32;
	types[3] = IR_I32;
	i386_layout_call(4, types, NULL, IR_VOID, NULL, 0, &arena, &layout);
	i386_layout_regparm(&layout, types, NULL, 3);
	check_regparm_layout("double ints", &layout, 4, double_ints, 3, 0, 16, 0);

	/* A float, too, with soft floating point. */
	types[0] = IR_F32;
	i386_layout_call(4, types, NULL, IR_VOID, NULL, 1, &arena, &layout);
	i386_layout_regparm(&layout, types, NULL, 3);
	CHECK_U64(layout.args[0].reg_count, 0);
	CHECK_U64(layout.args[0].stack_size, 4);
	CHECK_U64(layout.regs_used, 3);

	/* An argument that does not fit sends the later ones to the stack too. */
	types[0] = IR_I32;
	types[1] = IR_BLK;
	types[2] = IR_I32;
	aggs[1] = &twelve;
	i386_layout_call(3, types, aggs, IR_VOID, NULL, 0, &arena, &layout);
	i386_layout_regparm(&layout, types, aggs, 3);
	check_regparm_layout("int struct int", &layout, 3, int_struct_int, 1, 0, 16, 0);

	types[0] = IR_I32;
	types[1] = IR_I32;
	types[2] = IR_I64;
	aggs[1] = NULL;
	i386_layout_call(3, types, NULL, IR_VOID, NULL, 0, &arena, &layout);
	i386_layout_regparm(&layout, types, NULL, 3);
	check_regparm_layout("int int long long", &layout, 3, int_int_ll, 2, 0, 16, 0);

	/* An aggregate of one word takes a register in the layout. */
	types[0] = IR_I32;
	types[1] = IR_BLK;
	aggs[1] = &four;
	i386_layout_call(2, types, aggs, IR_VOID, NULL, 0, &arena, &layout);
	i386_layout_regparm(&layout, types, aggs, 2);
	check_regparm_layout("int small struct", &layout, 2, int_four, 2, 0, 0, 0);
	aggs[1] = NULL;

	/* A result in memory: the hidden pointer is in eax, nothing is popped, and the stack starts at 0. */
	types[0] = IR_I32;
	types[1] = IR_I32;
	i386_layout_call(2, types, NULL, IR_BLK, &result, 0, &arena, &layout);
	i386_layout_regparm(&layout, types, NULL, 2);
	check_regparm_layout("hidden int int", &layout, 2, hidden_two, 2, 1, 16, 0);
	check_return("hidden int int result", &layout.ret, 0, 0, 1);

	types[0] = IR_F32;
	types[1] = IR_I32;
	i386_layout_call(2, types, NULL, IR_BLK, &result, 0, &arena, &layout);
	i386_layout_regparm(&layout, types, NULL, 1);
	check_regparm_layout("hidden float int", &layout, 2, hidden_float, 1, 1, 16, 0);

	/* With no register to give, the layout is the plain one: the hidden pointer is on the stack and the callee pops it. */
	types[0] = IR_I32;
	i386_layout_call(1, types, NULL, IR_BLK, &result, 0, &arena, &layout);
	i386_layout_call(1, types, NULL, IR_BLK, &result, 0, &arena, &plain);
	i386_layout_regparm(&layout, types, NULL, 0);
	check_regparm_layout("hidden by 0", &layout, 1, stack_only, 0, 0, plain.stack_bytes, 4);
	CHECK_U64(layout.stack_bytes, 16);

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
	test_scalar_arguments();
	test_aggregate_arguments();
	test_stack_bytes();
	test_results();
	test_hidden_pointer();
	test_complex_float_return_layout();
	test_variadic();
	test_layout_params();
	test_regparm_layout();
	test_internal_errors();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_i386_abi");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
