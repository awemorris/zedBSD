/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the AMD64 calling convention.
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
#include "x86_64/x64.h"

/*
 * Every expectation below is derived by hand from the psABI text: the
 * classification rules (merge rules a to f and the clean-up a to d) and the
 * passing rules.  The registers are rdi, rsi, rdx, rcx, r8, r9 and xmm0 to
 * xmm7 for arguments and rax, rdx and xmm0, xmm1 for results.
 */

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

/* Classifies an aggregate made of the given leaves and checks the classification. */
static void
classify_case(
	const char *name,
	uint64_t size,
	unsigned align,
	unsigned leaf_count,
	const struct ir_agg_leaf *leaves,
	unsigned count,
	enum x64_class first_class,
	enum x64_class second_class,
	int in_memory,
	int is_x87)
{
	struct ir_agg agg;
	struct x64_classification classification;
	unsigned long failures_before;

	/* Builds the layout of the aggregate as the front end hands it over. */
	agg.size = size;
	agg.align = align;
	agg.abi_align = align;
	agg.leaf_count = leaf_count;
	agg.leaves = leaves;
	agg.flags = 0;

	/* Classifies it and compares every field with the hand-derived answer. */
	failures_before = check_failures;
	x64_classify_agg(&agg, &classification);
	CHECK_U64(classification.eightbyte_count, count);
	CHECK_U64(classification.classes[0], first_class);
	CHECK_U64(classification.classes[1], second_class);
	CHECK_U64(classification.in_memory, in_memory);
	CHECK_U64(classification.is_x87, is_x87);
	note_case(name, failures_before);
}

/* Checks that an argument or result is one register part. */
static void
check_register(
	const char *name,
	const struct x64_arg_loc *loc,
	unsigned index,
	cg_reg reg,
	unsigned value_offset,
	unsigned size,
	int is_sse)
{
	unsigned long failures_before;

	/* Compares the part with the register and the byte range expected. */
	failures_before = check_failures;
	CHECK(index < loc->part_count);
	if (index < loc->part_count) {
		CHECK_U64(loc->parts[index].reg, reg);
		CHECK_U64(loc->parts[index].value_offset, value_offset);
		CHECK_U64(loc->parts[index].size, size);
		CHECK_U64(loc->parts[index].is_sse, is_sse);
	}
	note_case(name, failures_before);
}

/* Checks that an argument is wholly on the stack at an offset and takes size bytes there. */
static void
check_stack(
	const char *name,
	const struct x64_arg_loc *loc,
	uint64_t offset,
	uint64_t size)
{
	unsigned long failures_before;

	/* Compares the place with the one expected. */
	failures_before = check_failures;
	CHECK_U64(loc->on_stack, 1);
	CHECK_U64(loc->part_count, 0);
	CHECK_U64(loc->stack_offset, offset);
	CHECK_U64(loc->stack_size, size);
	note_case(name, failures_before);
}

/* Checks that a value comes back in no register, no hidden pointer and not in st(0). */
static void
check_no_result(
	const char *name,
	const struct x64_arg_loc *ret)
{
	unsigned long failures_before;

	/* A void result has nothing to say. */
	failures_before = check_failures;
	CHECK_U64(ret->part_count, 0);
	CHECK_U64(ret->by_hidden_pointer, 0);
	CHECK_U64(ret->in_x87, 0);
	note_case(name, failures_before);
}

/* Checks the totals of a layout. */
static void
check_totals(
	const char *name,
	const struct x64_call_layout *layout,
	unsigned gp_used,
	unsigned sse_used,
	uint64_t stack_bytes)
{
	unsigned long failures_before;

	/* Compares the register counts and the size of the argument area. */
	failures_before = check_failures;
	CHECK_U64(layout->gp_used, gp_used);
	CHECK_U64(layout->sse_used, sse_used);
	CHECK_U64(layout->stack_bytes, stack_bytes);
	note_case(name, failures_before);
}

/* Checks scalar classes. */
static void
test_scalar_classes(void)
{
	struct x64_classification classification;

	/* The four integer types are one INTEGER eightbyte each. */
	x64_classify_scalar(IR_I8, &classification);
	CHECK_U64(classification.eightbyte_count, 1);
	CHECK_U64(classification.classes[0], X64_CLASS_INTEGER);
	CHECK_U64(classification.classes[1], X64_CLASS_NO_CLASS);
	CHECK_U64(classification.in_memory, 0);
	CHECK_U64(classification.is_x87, 0);
	x64_classify_scalar(IR_I16, &classification);
	CHECK_U64(classification.eightbyte_count, 1);
	CHECK_U64(classification.classes[0], X64_CLASS_INTEGER);
	x64_classify_scalar(IR_I32, &classification);
	CHECK_U64(classification.eightbyte_count, 1);
	CHECK_U64(classification.classes[0], X64_CLASS_INTEGER);
	x64_classify_scalar(IR_I64, &classification);
	CHECK_U64(classification.eightbyte_count, 1);
	CHECK_U64(classification.classes[0], X64_CLASS_INTEGER);
	CHECK_U64(classification.in_memory, 0);
	CHECK_U64(classification.is_x87, 0);

	/* float and double are one SSE eightbyte. */
	x64_classify_scalar(IR_F32, &classification);
	CHECK_U64(classification.eightbyte_count, 1);
	CHECK_U64(classification.classes[0], X64_CLASS_SSE);
	CHECK_U64(classification.classes[1], X64_CLASS_NO_CLASS);
	CHECK_U64(classification.is_x87, 0);
	x64_classify_scalar(IR_F64, &classification);
	CHECK_U64(classification.eightbyte_count, 1);
	CHECK_U64(classification.classes[0], X64_CLASS_SSE);
	CHECK_U64(classification.in_memory, 0);

	/* long double is X87 for the mantissa and X87UP for the exponent. */
	x64_classify_scalar(IR_F80, &classification);
	CHECK_U64(classification.eightbyte_count, 2);
	CHECK_U64(classification.classes[0], X64_CLASS_X87);
	CHECK_U64(classification.classes[1], X64_CLASS_X87UP);
	CHECK_U64(classification.is_x87, 1);
	CHECK_U64(classification.in_memory, 0);

	/* void has no eightbyte, and the same call after a long double clears what it left. */
	x64_classify_scalar(IR_VOID, &classification);
	CHECK_U64(classification.eightbyte_count, 0);
	CHECK_U64(classification.classes[0], X64_CLASS_NO_CLASS);
	CHECK_U64(classification.classes[1], X64_CLASS_NO_CLASS);
	CHECK_U64(classification.is_x87, 0);
	CHECK_U64(classification.in_memory, 0);
}

/* Checks agg two ints. */
static void
test_agg_two_ints(void)
{
	static const struct ir_agg_leaf two_ints[] = {
		{0, IR_I32, 0}, {4, IR_I32, 0}
	};
	static const struct ir_agg_leaf one_char[] = {
		{0, IR_I8, 0}
	};
	static const struct ir_agg_leaf three_chars[] = {
		{0, IR_I8, 0}, {1, IR_I8, 0}, {2, IR_I8, 0}
	};
	static const struct ir_agg_leaf short_float[] = {
		{0, IR_I16, 0}, {4, IR_F32, 0}
	};
	static const struct ir_agg_leaf one_long[] = {
		{0, IR_I64, 0}
	};

	/* {int; int} fills one eightbyte with two INTEGER leaves (rule a), so one INTEGER eightbyte. */
	classify_case("{int;int}", 8, 4, 2, two_ints, 1, X64_CLASS_INTEGER, X64_CLASS_NO_CLASS, 0, 0);

	/* The smallest aggregates are one INTEGER eightbyte too. */
	classify_case("{char}", 1, 1, 1, one_char, 1, X64_CLASS_INTEGER, X64_CLASS_NO_CLASS, 0, 0);
	classify_case("{char;char;char}", 3, 1, 3, three_chars, 1, X64_CLASS_INTEGER, X64_CLASS_NO_CLASS, 0, 0);
	classify_case("{long}", 8, 8, 1, one_long, 1, X64_CLASS_INTEGER, X64_CLASS_NO_CLASS, 0, 0);

	/* A short and a float in one eightbyte: INTEGER wins over SSE (rule d). */
	classify_case("{short;float}", 8, 4, 2, short_float, 1, X64_CLASS_INTEGER, X64_CLASS_NO_CLASS, 0, 0);
}

/* Checks agg int float same eightbyte. */
static void
test_agg_int_float_same_eightbyte(void)
{
	static const struct ir_agg_leaf int_float[] = {
		{0, IR_I32, 0}, {4, IR_F32, 0}
	};
	static const struct ir_agg_leaf float_int[] = {
		{0, IR_F32, 0}, {4, IR_I32, 0}
	};
	static const struct ir_agg_leaf two_floats[] = {
		{0, IR_F32, 0}, {4, IR_F32, 0}
	};
	static const struct ir_agg_leaf one_float[] = {
		{0, IR_F32, 0}
	};
	static const struct ir_agg_leaf two_doubles[] = {
		{0, IR_F64, 0}, {8, IR_F64, 0}
	};
	static const struct ir_agg_leaf double_float[] = {
		{0, IR_F64, 0}, {8, IR_F32, 0}
	};

	/* INTEGER and SSE in the same eightbyte merge to INTEGER (rule d), in either order. */
	classify_case("{int;float}", 8, 4, 2, int_float, 1, X64_CLASS_INTEGER, X64_CLASS_NO_CLASS, 0, 0);
	classify_case("{float;int}", 8, 4, 2, float_int, 1, X64_CLASS_INTEGER, X64_CLASS_NO_CLASS, 0, 0);

	/* Two SSE leaves are SSE (rule a), and a lone float is SSE. */
	classify_case("{float;float}", 8, 4, 2, two_floats, 1, X64_CLASS_SSE, X64_CLASS_NO_CLASS, 0, 0);
	classify_case("{float}", 4, 4, 1, one_float, 1, X64_CLASS_SSE, X64_CLASS_NO_CLASS, 0, 0);

	/* Sixteen bytes of floating leaves are two SSE eightbytes. */
	classify_case("{double;double}", 16, 8, 2, two_doubles, 2, X64_CLASS_SSE, X64_CLASS_SSE, 0, 0);
	classify_case("{double;float}", 16, 8, 2, double_float, 2, X64_CLASS_SSE, X64_CLASS_SSE, 0, 0);
}

/* Checks agg double long. */
static void
test_agg_double_long(void)
{
	static const struct ir_agg_leaf double_long[] = {
		{0, IR_F64, 0}, {8, IR_I64, 0}
	};
	static const struct ir_agg_leaf long_double[] = {
		{0, IR_I64, 0}, {8, IR_F64, 0}
	};
	static const struct ir_agg_leaf char_double[] = {
		{0, IR_I8, 0}, {8, IR_F64, 0}
	};

	/* The two eightbytes are classified separately: SSE then INTEGER, INTEGER then SSE. */
	classify_case("{double;long}", 16, 8, 2, double_long, 2, X64_CLASS_SSE, X64_CLASS_INTEGER, 0, 0);
	classify_case("{long;double}", 16, 8, 2, long_double, 2, X64_CLASS_INTEGER, X64_CLASS_SSE, 0, 0);

	/* The padding after a char does not change the class of its eightbyte. */
	classify_case("{char;double}", 16, 8, 2, char_double, 2, X64_CLASS_INTEGER, X64_CLASS_SSE, 0, 0);
}

/* Checks agg three floats. */
static void
test_agg_three_floats(void)
{
	static const struct ir_agg_leaf three_floats[] = {
		{0, IR_F32, 0}, {4, IR_F32, 0}, {8, IR_F32, 0}
	};
	static const struct ir_agg_leaf three_ints[] = {
		{0, IR_I32, 0}, {4, IR_I32, 0}, {8, IR_I32, 0}
	};
	struct ir_agg agg;
	enum ir_type types[1];
	const struct ir_agg *aggs[1];
	struct zc_arena arena;
	struct x64_call_layout layout;

	/* Twelve bytes of floats are two SSE eightbytes: the third float is alone in the second. */
	classify_case("{float;float;float}", 12, 4, 3, three_floats, 2, X64_CLASS_SSE, X64_CLASS_SSE, 0, 0);
	classify_case("{int[3]}", 12, 4, 3, three_ints, 2, X64_CLASS_INTEGER, X64_CLASS_INTEGER, 0, 0);

	/* As an argument the two parts carry 8 and then 4 bytes, so the load of the second does not read past the value. */
	agg.size = 12;
	agg.align = 4;
	agg.abi_align = 4;
	agg.leaf_count = 3;
	agg.leaves = three_floats;
	agg.flags = 0;
	types[0] = IR_BLK;
	aggs[0] = &agg;
	zc_arena_init(&arena, 0);
	x64_layout_call(1, types, aggs, IR_VOID, NULL, &arena, &layout);
	CHECK_U64(layout.args[0].part_count, 2);
	check_register("float3 arg first", &layout.args[0], 0, X64_XMM0, 0, 8, 1);
	check_register("float3 arg second", &layout.args[0], 1, X64_XMM1, 8, 4, 1);
	check_totals("float3 arg", &layout, 0, 2, 0);

	/* As a result the same two parts come back in xmm0 and xmm1. */
	x64_layout_call(0, NULL, NULL, IR_BLK, &agg, &arena, &layout);
	CHECK_U64(layout.ret.part_count, 2);
	check_register("float3 ret first", &layout.ret, 0, X64_XMM0, 0, 8, 1);
	check_register("float3 ret second", &layout.ret, 1, X64_XMM1, 8, 4, 1);
	zc_arena_free(&arena);
}

/* Checks agg char array 20. */
static void
test_agg_char_array_20(void)
{
	struct ir_agg_leaf leaves[20];
	static const struct ir_agg_leaf two_longs_and_char[] = {
		{0, IR_I64, 0}, {8, IR_I64, 0}, {16, IR_I8, 0}
	};
	static const struct ir_agg_leaf long_double_int[] = {
		{0, IR_F80, 0}, {16, IR_I32, 0}
	};
	unsigned index;

	/* Twenty bytes are larger than two eightbytes, so the array is MEMORY with no eightbyte. */
	memset(leaves, 0, sizeof(leaves));
	for (index = 0; index < 20; index++) {
		leaves[index].offset = index;
		leaves[index].type = IR_I8;
	}
	classify_case("char[20]", 20, 1, 20, leaves, 0, X64_CLASS_MEMORY, X64_CLASS_MEMORY, 1, 0);

	/* An aggregate that carries no leaves because it is large is MEMORY at once. */
	classify_case("char[100]", 100, 1, 0, NULL, 0, X64_CLASS_MEMORY, X64_CLASS_MEMORY, 1, 0);

	/* Seventeen bytes are MEMORY, while sixteen are not. */
	classify_case("{long;long;char}", 17, 8, 3, two_longs_and_char, 0, X64_CLASS_MEMORY, X64_CLASS_MEMORY, 1, 0);

	/* A long double with anything after it is thirty-two bytes, so MEMORY and not an x87 value. */
	classify_case("{long double;int}", 32, 16, 2, long_double_int, 0, X64_CLASS_MEMORY, X64_CLASS_MEMORY, 1, 0);
}

/* Checks agg long double. */
static void
test_agg_long_double(void)
{
	static const struct ir_agg_leaf long_double[] = {
		{0, IR_F80, 0}
	};
	static const struct ir_agg_leaf two_long_doubles[] = {
		{0, IR_F80, 0}, {0, IR_F80, 0}
	};
	struct ir_agg agg;
	enum ir_type types[1];
	const struct ir_agg *aggs[1];
	struct zc_arena arena;
	struct x64_call_layout layout;

	/* {long double} is X87 and X87UP: the classes of a long double, not MEMORY. */
	classify_case("{long double}", 16, 16, 1, long_double, 2, X64_CLASS_X87, X64_CLASS_X87UP, 0, 1);

	/* A union of two long doubles merges equal classes (rule a) to the same pair. */
	classify_case("union{ld;ld}", 16, 16, 2, two_long_doubles, 2, X64_CLASS_X87, X64_CLASS_X87UP, 0, 1);

	/* As an argument the pair goes in memory (rule 5 of passing), 16 bytes aligned to 16. */
	agg.size = 16;
	agg.align = 16;
	agg.abi_align = 16;
	agg.leaf_count = 1;
	agg.leaves = long_double;
	agg.flags = 0;
	types[0] = IR_BLK;
	aggs[0] = &agg;
	zc_arena_init(&arena, 0);
	x64_layout_call(1, types, aggs, IR_VOID, NULL, &arena, &layout);
	check_stack("{ld} arg", &layout.args[0], 0, 16);
	check_totals("{ld} arg", &layout, 0, 0, 16);

	/* As a result it comes back in st(0), with no register part and no hidden pointer. */
	x64_layout_call(0, NULL, NULL, IR_BLK, &agg, &arena, &layout);
	CHECK_U64(layout.ret.in_x87, 1);
	CHECK_U64(layout.ret.part_count, 0);
	CHECK_U64(layout.ret.by_hidden_pointer, 0);
	check_totals("{ld} ret", &layout, 0, 0, 0);
	zc_arena_free(&arena);
}

/* Checks agg union double long. */
static void
test_agg_union_double_long(void)
{
	static const struct ir_agg_leaf double_long[] = {
		{0, IR_F64, 0}, {0, IR_I64, 0}
	};
	static const struct ir_agg_leaf double_ld[] = {
		{0, IR_F64, 0}, {0, IR_F80, 0}
	};
	static const struct ir_agg_leaf ld_long[] = {
		{0, IR_F80, 0}, {0, IR_I64, 0}
	};
	static const struct ir_agg_leaf ld_double[] = {
		{0, IR_F80, 0}, {0, IR_F64, 0}
	};
	static const struct ir_agg_leaf ld_long_double_struct[] = {
		{0, IR_F80, 0}, {0, IR_I64, 0}, {8, IR_F64, 0}
	};
	static const struct ir_agg_leaf ld_double_long_struct[] = {
		{0, IR_F80, 0}, {0, IR_F64, 0}, {8, IR_I64, 0}
	};
	static const struct ir_agg_leaf ld_double_long_longs[] = {
		{0, IR_F80, 0}, {0, IR_F64, 0}, {0, IR_I64, 0}, {8, IR_I64, 0}
	};
	static const struct ir_agg_leaf ld_two_longs[] = {
		{0, IR_F80, 0}, {0, IR_I64, 0}, {8, IR_I64, 0}
	};
	static const struct ir_agg_leaf ld_padding_long[] = {
		{0, IR_F80, 0}, {8, IR_I64, 0}
	};

	/* Overlapping leaves are merged into one eightbyte: INTEGER wins over SSE (rule d). */
	classify_case("union{double;long}", 8, 8, 2, double_long, 1, X64_CLASS_INTEGER, X64_CLASS_NO_CLASS, 0, 0);

	/*
	 * The first eightbyte is INTEGER (X87 with INTEGER is INTEGER) and the
	 * second is X87UP alone, which the clean-up (b) sends to memory.
	 */
	classify_case("union{ld;long}", 16, 16, 2, ld_long, 0, X64_CLASS_MEMORY, X64_CLASS_MEMORY, 1, 0);

	/* X87 with SSE in one eightbyte is MEMORY (rule e). */
	classify_case("union{ld;double}", 16, 16, 2, ld_double, 0, X64_CLASS_MEMORY, X64_CLASS_MEMORY, 1, 0);

	/* The same union with the double written first is MEMORY too. */
	classify_case("union{double;ld}", 16, 16, 2, double_ld, 0, X64_CLASS_MEMORY, X64_CLASS_MEMORY, 1, 0);

	/* The first eightbyte is INTEGER and X87UP with SSE in the second is MEMORY (rule e). */
	classify_case("union{ld;{long;double}}", 16, 16, 3, ld_long_double_struct, 0, X64_CLASS_MEMORY, X64_CLASS_MEMORY, 1, 0);

	/* The first eightbyte is MEMORY (rule e) while the second is INTEGER: the clean-up (a) puts the whole value in memory. */
	classify_case("union{ld;{double;long}}", 16, 16, 3, ld_double_long_struct, 0, X64_CLASS_MEMORY, X64_CLASS_MEMORY, 1, 0);

	/*
	 * X87 with SSE is MEMORY and a later INTEGER leaf in the same eightbyte
	 * does not undo that (rule c comes before rule d), so the whole value
	 * is in memory although the second eightbyte is INTEGER.
	 */
	classify_case("union{ld;double;{long;long}}", 16, 16, 4, ld_double_long_longs, 0, X64_CLASS_MEMORY, X64_CLASS_MEMORY, 1, 0);

	/* INTEGER wins over both x87 classes (rule d), so the value is two INTEGER eightbytes. */
	classify_case("union{ld;{long;long}}", 16, 16, 3, ld_two_longs, 2, X64_CLASS_INTEGER, X64_CLASS_INTEGER, 0, 0);

	/* The first eightbyte stays X87 and the second is INTEGER, with no X87UP after the X87 half, so the value is in memory. */
	classify_case("union{ld;{:64;long}}", 16, 16, 2, ld_padding_long, 0, X64_CLASS_MEMORY, X64_CLASS_MEMORY, 1, 0);
}

/* Checks agg packed misaligned. */
static void
test_agg_packed_misaligned(void)
{
	static const struct ir_agg_leaf packed_char_int[] = {
		{0, IR_I8, 0}, {1, IR_I32, 0}
	};
	static const struct ir_agg_leaf packed_char_short[] = {
		{0, IR_I8, 0}, {1, IR_I16, 0}
	};
	static const struct ir_agg_leaf packed_int_double[] = {
		{0, IR_I32, 0}, {4, IR_F64, 0}
	};
	static const struct ir_agg_leaf packed_short_int[] = {
		{0, IR_I16, 0}, {2, IR_I32, 0}
	};
	static const struct ir_agg_leaf packed_short_float[] = {
		{0, IR_I16, 0}, {2, IR_F32, 0}
	};
	static const struct ir_agg_leaf long_double_at_8[] = {
		{8, IR_F80, 0}
	};
	static const struct ir_agg_leaf aligned_char_int[] = {
		{0, IR_I8, 0}, {4, IR_I32, 0}
	};

	/* An int at offset 1 is an unaligned field, so the whole packed struct is MEMORY. */
	classify_case("packed{char;int}", 5, 1, 2, packed_char_int, 0, X64_CLASS_MEMORY, X64_CLASS_MEMORY, 1, 0);

	/* A short at offset 1 and a double at offset 4 are unaligned too. */
	classify_case("packed{char;short}", 3, 1, 2, packed_char_short, 0, X64_CLASS_MEMORY, X64_CLASS_MEMORY, 1, 0);
	classify_case("packed{int;double}", 12, 1, 2, packed_int_double, 0, X64_CLASS_MEMORY, X64_CLASS_MEMORY, 1, 0);

	/* An int or a float at offset 2 is unaligned, since it needs a multiple of 4. */
	classify_case("packed{short;int}", 6, 1, 2, packed_short_int, 0, X64_CLASS_MEMORY, X64_CLASS_MEMORY, 1, 0);
	classify_case("packed{short;float}", 6, 1, 2, packed_short_float, 0, X64_CLASS_MEMORY, X64_CLASS_MEMORY, 1, 0);

	/* A long double needs a multiple of 16, so offset 8 is unaligned. */
	classify_case("ld at 8", 16, 1, 1, long_double_at_8, 0, X64_CLASS_MEMORY, X64_CLASS_MEMORY, 1, 0);

	/* The same two members at their natural offsets are an ordinary INTEGER eightbyte. */
	classify_case("{char;int}", 8, 4, 2, aligned_char_int, 1, X64_CLASS_INTEGER, X64_CLASS_NO_CLASS, 0, 0);
}

/* Checks bit-fields: INTEGER in the eightbytes their bits touch, whatever the place of their unit. */
static void
test_agg_bitfield(void)
{
	static const struct ir_agg_leaf double_bits24[] = {
		{0, IR_F64, 0}, {8, IR_I32, 3}
	};
	static const struct ir_agg_leaf double_long_bits40[] = {
		{0, IR_F64, 0}, {8, IR_I64, 5}
	};
	static const struct ir_agg_leaf chars_bits16[] = {
		{0, IR_I8, 0}, {1, IR_I8, 0}, {2, IR_I8, 0}, {3, IR_I8, 0}, {4, IR_I8, 0}, {5, IR_I8, 0}, {6, IR_I8, 0}, {7, IR_I32, 2}
	};
	static const struct ir_agg_leaf floats_bits8[] = {
		{0, IR_F32, 0}, {4, IR_F32, 0}, {8, IR_I32, 1}
	};
	static const struct ir_agg_leaf float_bits24_double[] = {
		{0, IR_F32, 0}, {4, IR_I32, 3}, {7, IR_F64, 0}
	};

	/* packed {double d; unsigned x:24;}: x touches bytes 8-10 only, though its unit of 4 starts at byte 7, so the double stays SSE (xmm0 and rdi). */
	classify_case("packed{double;x:24}", 11, 1, 2, double_bits24, 2, X64_CLASS_SSE, X64_CLASS_INTEGER, 0, 0);

	/* packed {double d; unsigned long long x:40;}: the unit of 8 starts at byte 5, the bits at byte 8. */
	classify_case("packed{double;x:40}", 13, 1, 2, double_long_bits40, 2, X64_CLASS_SSE, X64_CLASS_INTEGER, 0, 0);

	/* packed {char c[7]; unsigned x:16;}: x crosses from the first eightbyte into the second, INTEGER in both. */
	classify_case("packed{char[7];x:16}", 9, 1, 8, chars_bits16, 2, X64_CLASS_INTEGER, X64_CLASS_INTEGER, 0, 0);

	/* packed {float a, b; unsigned x:8;}: the two floats are SSE and x alone is INTEGER. */
	classify_case("packed{float;float;x:8}", 9, 1, 3, floats_bits8, 2, X64_CLASS_SSE, X64_CLASS_INTEGER, 0, 0);

	/* packed {float f; unsigned x:24; double d;}: a bit-field is never misaligned, but the double at byte 7 is, so the struct is MEMORY. */
	classify_case("packed{float;x:24;double}", 15, 1, 3, float_bits24_double, 0, X64_CLASS_MEMORY, X64_CLASS_MEMORY, 1, 0);
}

/* Checks agg size 9 to 16. */
static void
test_agg_size_9_to_16(void)
{
	static const struct ir_agg_leaf long_char[] = {
		{0, IR_I64, 0}, {8, IR_I8, 0}
	};
	static const struct ir_agg_leaf aligned_char[] = {
		{0, IR_I8, 0}
	};
	static const struct ir_agg_leaf two_longs[] = {
		{0, IR_I64, 0}, {8, IR_I64, 0}
	};

	/* {long; char} is 16 bytes with the char alone in the second eightbyte. */
	classify_case("{long;char}", 16, 8, 2, long_char, 2, X64_CLASS_INTEGER, X64_CLASS_INTEGER, 0, 0);

	/* Nine bytes also need a second eightbyte. */
	classify_case("packed{long;char}", 9, 1, 2, long_char, 2, X64_CLASS_INTEGER, X64_CLASS_INTEGER, 0, 0);

	/* Sixteen bytes are not larger than two eightbytes. */
	classify_case("{long;long}", 16, 8, 2, two_longs, 2, X64_CLASS_INTEGER, X64_CLASS_INTEGER, 0, 0);

	/* An eightbyte holding no leaf stays NO_CLASS: a char aligned to 16 has padding in the second. */
	classify_case("{char} aligned 16", 16, 16, 1, aligned_char, 2, X64_CLASS_INTEGER, X64_CLASS_NO_CLASS, 0, 0);
}

/* Checks layout seven ints. */
static void
test_layout_seven_ints(void)
{
	enum ir_type types[7];
	struct zc_arena arena;
	struct x64_call_layout layout;
	unsigned index;

	/* Seven int arguments, the result void. */
	for (index = 0; index < 7; index++)
		types[index] = IR_I32;
	zc_arena_init(&arena, 0);
	x64_layout_call(7, types, NULL, IR_VOID, NULL, &arena, &layout);

	/* The first six take rdi, rsi, rdx, rcx, r8 and r9, four bytes each. */
	CHECK_U64(layout.arg_count, 7);
	check_register("int 0", &layout.args[0], 0, X64_RDI, 0, 4, 0);
	check_register("int 1", &layout.args[1], 0, X64_RSI, 0, 4, 0);
	check_register("int 2", &layout.args[2], 0, X64_RDX, 0, 4, 0);
	check_register("int 3", &layout.args[3], 0, X64_RCX, 0, 4, 0);
	check_register("int 4", &layout.args[4], 0, X64_R8, 0, 4, 0);
	check_register("int 5", &layout.args[5], 0, X64_R9, 0, 4, 0);
	for (index = 0; index < 6; index++) {
		CHECK_U64(layout.args[index].part_count, 1);
		CHECK_U64(layout.args[index].on_stack, 0);
	}

	/* The seventh goes on the stack at offset 0, eight bytes, and the area is rounded up to 16. */
	check_stack("int 6", &layout.args[6], 0, 8);
	check_totals("seven ints", &layout, 6, 0, 16);
	check_no_result("seven ints", &layout.ret);

	/* With no stack argument the area is empty. */
	x64_layout_call(6, types, NULL, IR_VOID, NULL, &arena, &layout);
	check_totals("six ints", &layout, 6, 0, 0);

	/* With no arguments at all there is nothing. */
	x64_layout_call(0, NULL, NULL, IR_VOID, NULL, &arena, &layout);
	CHECK_U64(layout.arg_count, 0);
	check_totals("no args", &layout, 0, 0, 0);
	zc_arena_free(&arena);
}

/* Checks layout nine doubles. */
static void
test_layout_nine_doubles(void)
{
	enum ir_type types[9];
	struct zc_arena arena;
	struct x64_call_layout layout;
	unsigned index;

	/* Nine double arguments. */
	for (index = 0; index < 9; index++)
		types[index] = IR_F64;
	zc_arena_init(&arena, 0);
	x64_layout_call(9, types, NULL, IR_VOID, NULL, &arena, &layout);

	/* The first eight take xmm0 to xmm7. */
	for (index = 0; index < 8; index++) {
		check_register("double", &layout.args[index], 0, X64_XMM0 + index, 0, 8, 1);
		CHECK_U64(layout.args[index].part_count, 1);
	}

	/* The ninth goes on the stack at offset 0. */
	check_stack("double 8", &layout.args[8], 0, 8);
	check_totals("nine doubles", &layout, 0, 8, 16);

	/* A float takes four bytes of an xmm register and eight on the stack. */
	types[0] = IR_F32;
	x64_layout_call(1, types, NULL, IR_VOID, NULL, &arena, &layout);
	check_register("float", &layout.args[0], 0, X64_XMM0, 0, 4, 1);
	zc_arena_free(&arena);
}

/* Checks layout struct all or nothing. */
static void
test_layout_struct_all_or_nothing(void)
{
	static const struct ir_agg_leaf two_longs[] = {
		{0, IR_I64, 0}, {8, IR_I64, 0}
	};
	static const struct ir_agg_leaf double_long[] = {
		{0, IR_F64, 0}, {8, IR_I64, 0}
	};
	struct ir_agg two_longs_agg;
	struct ir_agg double_long_agg;
	enum ir_type types[9];
	const struct ir_agg *aggs[9];
	struct zc_arena arena;
	struct x64_call_layout layout;
	unsigned index;

	/* Describes the two structs: 16 bytes, two INTEGER eightbytes and SSE then INTEGER. */
	two_longs_agg.size = 16;
	two_longs_agg.align = 8;
	two_longs_agg.abi_align = 8;
	two_longs_agg.leaf_count = 2;
	two_longs_agg.leaves = two_longs;
	two_longs_agg.flags = 0;
	double_long_agg.size = 16;
	double_long_agg.align = 8;
	double_long_agg.abi_align = 8;
	double_long_agg.leaf_count = 2;
	double_long_agg.leaves = double_long;
	double_long_agg.flags = 0;

	/* Five ints leave r9 alone, so {long; long} needs two registers and goes wholly on the stack, and the next int still gets r9. */
	for (index = 0; index < 9; index++)
		aggs[index] = NULL;
	for (index = 0; index < 5; index++)
		types[index] = IR_I32;
	types[5] = IR_BLK;
	aggs[5] = &two_longs_agg;
	types[6] = IR_I32;
	zc_arena_init(&arena, 0);
	x64_layout_call(7, types, aggs, IR_VOID, NULL, &arena, &layout);
	check_register("int 4", &layout.args[4], 0, X64_R8, 0, 4, 0);
	check_stack("struct", &layout.args[5], 0, 16);
	check_register("int after struct", &layout.args[6], 0, X64_R9, 0, 4, 0);
	check_totals("all or nothing", &layout, 6, 0, 16);

	/* The same struct with four ints before it fits in r8 and r9. */
	types[4] = IR_BLK;
	aggs[4] = &two_longs_agg;
	x64_layout_call(5, types, aggs, IR_VOID, NULL, &arena, &layout);
	check_register("struct first", &layout.args[4], 0, X64_R8, 0, 8, 0);
	check_register("struct second", &layout.args[4], 1, X64_R9, 8, 8, 0);
	CHECK_U64(layout.args[4].part_count, 2);
	check_totals("fits", &layout, 6, 0, 0);

	/* Eight doubles use every xmm register, so {double; long} goes on the stack even though rdi is free, and rdi stays free for the next int. */
	for (index = 0; index < 8; index++)
		types[index] = IR_F64;
	types[8] = IR_BLK;
	aggs[8] = &double_long_agg;
	x64_layout_call(9, types, aggs, IR_VOID, NULL, &arena, &layout);
	check_stack("mixed struct", &layout.args[8], 0, 16);
	check_totals("mixed struct", &layout, 0, 8, 16);
	types[8] = IR_I32;
	x64_layout_call(9, types, aggs, IR_VOID, NULL, &arena, &layout);
	check_register("int after full xmm", &layout.args[8], 0, X64_RDI, 0, 4, 0);

	/* With seven doubles used one xmm register and one general register remain, and the mixed struct takes xmm7 and rdi. */
	types[7] = IR_BLK;
	aggs[7] = &double_long_agg;
	x64_layout_call(8, types, aggs, IR_VOID, NULL, &arena, &layout);
	check_register("mixed first", &layout.args[7], 0, X64_XMM7, 0, 8, 1);
	check_register("mixed second", &layout.args[7], 1, X64_RDI, 8, 8, 0);
	check_totals("mixed in registers", &layout, 1, 8, 0);
	zc_arena_free(&arena);
}

/* Checks layout hidden return. */
static void
test_layout_hidden_return(void)
{
	struct ir_agg agg;
	enum ir_type types[7];
	struct zc_arena arena;
	struct x64_call_layout layout;
	unsigned index;

	/* A 24-byte struct is MEMORY: the caller passes its address in rdi as a hidden first argument. */
	agg.size = 24;
	agg.align = 8;
	agg.abi_align = 8;
	agg.leaf_count = 0;
	agg.leaves = NULL;
	agg.flags = 0;
	zc_arena_init(&arena, 0);
	types[0] = IR_I32;
	x64_layout_call(1, types, NULL, IR_BLK, &agg, &arena, &layout);

	/* There is no register part for the result, and the first int argument is pushed to rsi. */
	CHECK_U64(layout.ret.by_hidden_pointer, 1);
	CHECK_U64(layout.ret.part_count, 0);
	CHECK_U64(layout.ret.in_x87, 0);
	check_register("first int", &layout.args[0], 0, X64_RSI, 0, 4, 0);
	check_totals("hidden", &layout, 2, 0, 0);

	/* The hidden pointer took rdi, so six ints take rsi, rdx, rcx, r8 and r9 and the sixth is the first on the stack. */
	for (index = 0; index < 7; index++)
		types[index] = IR_I32;
	x64_layout_call(6, types, NULL, IR_BLK, &agg, &arena, &layout);
	check_register("int 3 of 6", &layout.args[3], 0, X64_R8, 0, 4, 0);
	check_register("int 4 of 6", &layout.args[4], 0, X64_R9, 0, 4, 0);
	check_stack("int 5 of 6", &layout.args[5], 0, 8);
	x64_layout_call(7, types, NULL, IR_BLK, &agg, &arena, &layout);
	check_register("int 4 of 7", &layout.args[4], 0, X64_R9, 0, 4, 0);
	check_stack("int 5 of 7", &layout.args[5], 0, 8);
	check_stack("int 6 of 7", &layout.args[6], 8, 8);
	check_totals("hidden and 7", &layout, 6, 0, 16);
	zc_arena_free(&arena);
}

/* Checks layout mixed return. */
static void
test_layout_mixed_return(void)
{
	static const struct ir_agg_leaf double_long[] = {
		{0, IR_F64, 0}, {8, IR_I64, 0}
	};
	static const struct ir_agg_leaf long_double[] = {
		{0, IR_I64, 0}, {8, IR_F64, 0}
	};
	static const struct ir_agg_leaf two_doubles[] = {
		{0, IR_F64, 0}, {8, IR_F64, 0}
	};
	static const struct ir_agg_leaf two_longs[] = {
		{0, IR_I64, 0}, {8, IR_I64, 0}
	};
	static const struct ir_agg_leaf long_char[] = {
		{0, IR_I64, 0}, {8, IR_I8, 0}
	};
	struct ir_agg agg;
	struct zc_arena arena;
	struct x64_call_layout layout;

	/* {double; long} comes back in xmm0 for the first eightbyte and rax for the second. */
	agg.size = 16;
	agg.align = 8;
	agg.abi_align = 8;
	agg.leaf_count = 2;
	agg.flags = 0;
	zc_arena_init(&arena, 0);
	agg.leaves = double_long;
	x64_layout_call(0, NULL, NULL, IR_BLK, &agg, &arena, &layout);
	CHECK_U64(layout.ret.part_count, 2);
	CHECK_U64(layout.ret.by_hidden_pointer, 0);
	CHECK_U64(layout.ret.in_x87, 0);
	check_register("{double;long} first", &layout.ret, 0, X64_XMM0, 0, 8, 1);
	check_register("{double;long} second", &layout.ret, 1, X64_RAX, 8, 8, 0);
	check_totals("{double;long}", &layout, 0, 0, 0);

	/* {long; double} is rax then xmm0: each sequence has its own counter. */
	agg.leaves = long_double;
	x64_layout_call(0, NULL, NULL, IR_BLK, &agg, &arena, &layout);
	CHECK_U64(layout.ret.part_count, 2);
	check_register("{long;double} first", &layout.ret, 0, X64_RAX, 0, 8, 0);
	check_register("{long;double} second", &layout.ret, 1, X64_XMM0, 8, 8, 1);

	/* Two SSE eightbytes are xmm0 and xmm1, two INTEGER eightbytes are rax and rdx. */
	agg.leaves = two_doubles;
	x64_layout_call(0, NULL, NULL, IR_BLK, &agg, &arena, &layout);
	check_register("{double;double} first", &layout.ret, 0, X64_XMM0, 0, 8, 1);
	check_register("{double;double} second", &layout.ret, 1, X64_XMM1, 8, 8, 1);
	agg.leaves = two_longs;
	x64_layout_call(0, NULL, NULL, IR_BLK, &agg, &arena, &layout);
	check_register("{long;long} first", &layout.ret, 0, X64_RAX, 0, 8, 0);
	check_register("{long;long} second", &layout.ret, 1, X64_RDX, 8, 8, 0);

	/* A nine-byte struct carries one byte in the second register. */
	agg.size = 9;
	agg.align = 1;
	agg.abi_align = 1;
	agg.leaves = long_char;
	x64_layout_call(0, NULL, NULL, IR_BLK, &agg, &arena, &layout);
	check_register("size 9 first", &layout.ret, 0, X64_RAX, 0, 8, 0);
	check_register("size 9 second", &layout.ret, 1, X64_RDX, 8, 1, 0);

	/* Scalars: int in rax with four bytes, float in xmm0, long double in st(0), void nowhere. */
	x64_layout_call(0, NULL, NULL, IR_I32, NULL, &arena, &layout);
	CHECK_U64(layout.ret.part_count, 1);
	check_register("int ret", &layout.ret, 0, X64_RAX, 0, 4, 0);
	x64_layout_call(0, NULL, NULL, IR_I8, NULL, &arena, &layout);
	check_register("char ret", &layout.ret, 0, X64_RAX, 0, 1, 0);
	x64_layout_call(0, NULL, NULL, IR_F32, NULL, &arena, &layout);
	check_register("float ret", &layout.ret, 0, X64_XMM0, 0, 4, 1);
	x64_layout_call(0, NULL, NULL, IR_F64, NULL, &arena, &layout);
	check_register("double ret", &layout.ret, 0, X64_XMM0, 0, 8, 1);
	x64_layout_call(0, NULL, NULL, IR_F80, NULL, &arena, &layout);
	CHECK_U64(layout.ret.in_x87, 1);
	CHECK_U64(layout.ret.part_count, 0);
	CHECK_U64(layout.ret.by_hidden_pointer, 0);
	x64_layout_call(0, NULL, NULL, IR_VOID, NULL, &arena, &layout);
	check_no_result("void ret", &layout.ret);
	zc_arena_free(&arena);
}

/* Checks layout long double arg alignment. */
static void
test_layout_long_double_arg_alignment(void)
{
	static const struct ir_agg_leaf long_double[] = {
		{0, IR_F80, 0}
	};
	struct ir_agg agg;
	enum ir_type types[9];
	const struct ir_agg *aggs[9];
	struct zc_arena arena;
	struct x64_call_layout layout;
	unsigned index;

	/* int, long double, int: the long double is on the stack at 0, sixteen bytes, and the ints use rdi and rsi. */
	for (index = 0; index < 9; index++)
		aggs[index] = NULL;
	types[0] = IR_I32;
	types[1] = IR_F80;
	types[2] = IR_I32;
	zc_arena_init(&arena, 0);
	x64_layout_call(3, types, aggs, IR_VOID, NULL, &arena, &layout);
	check_register("int 0", &layout.args[0], 0, X64_RDI, 0, 4, 0);
	check_stack("long double", &layout.args[1], 0, 16);
	check_register("int 2", &layout.args[2], 0, X64_RSI, 0, 4, 0);
	check_totals("int ld int", &layout, 2, 0, 16);

	/* After seven longs the stack cursor is 8, and the long double is aligned up to 16, which ends the area at 32. */
	for (index = 0; index < 7; index++)
		types[index] = IR_I64;
	types[7] = IR_F80;
	x64_layout_call(8, types, aggs, IR_VOID, NULL, &arena, &layout);
	check_stack("long 6", &layout.args[6], 0, 8);
	check_stack("long double after long", &layout.args[7], 16, 16);
	check_totals("seven longs and ld", &layout, 6, 0, 32);

	/* A struct holding a long double has alignment 16 and is placed the same way. */
	agg.size = 16;
	agg.align = 16;
	agg.abi_align = 16;
	agg.leaf_count = 1;
	agg.leaves = long_double;
	agg.flags = 0;
	types[7] = IR_BLK;
	aggs[7] = &agg;
	x64_layout_call(8, types, aggs, IR_VOID, NULL, &arena, &layout);
	check_stack("{ld} after long", &layout.args[7], 16, 16);
	check_totals("seven longs and {ld}", &layout, 6, 0, 32);

	/* A long double never takes a register, even with registers free. */
	types[0] = IR_F80;
	x64_layout_call(1, types, aggs, IR_VOID, NULL, &arena, &layout);
	check_stack("lone long double", &layout.args[0], 0, 16);
	check_totals("lone long double", &layout, 0, 0, 16);
	zc_arena_free(&arena);
}

/*
 * A struct whose typedef lowered its alignment to 1 is passed by the alignment
 * of its tag (abi_align 16), as the plain tag is: after six ints and a long on
 * the stack it starts at offset 16, not 8, as GCC 14 and Clang 19 place it.
 */
static void
test_layout_lowered_typedef(void)
{
	static const struct ir_agg_leaf two_longs[] = {
		{0, IR_I64, 0},
		{8, IR_I64, 0}
	};
	static const struct ir_agg lowered = { 16, 1, 2, two_longs, 0, 16 };
	enum ir_type types[8];
	const struct ir_agg *aggs[8];
	struct zc_arena arena;
	struct x64_call_layout layout;
	unsigned index;

	/* Six ints in registers, a long on the stack, then the struct, which has no registers left. */
	for (index = 0; index < 8; index++)
		aggs[index] = NULL;
	for (index = 0; index < 6; index++)
		types[index] = IR_I32;
	types[6] = IR_I64;
	types[7] = IR_BLK;
	aggs[7] = &lowered;
	zc_arena_init(&arena, 0);
	x64_layout_call(8, types, aggs, IR_VOID, NULL, &arena, &layout);
	check_stack("lowered typedef on the stack", &layout.args[7], 16, 16);
	check_totals("lowered typedef totals", &layout, 6, 0, 32);
	zc_arena_free(&arena);
}

/* Checks layout stack alignment. */
static void
test_layout_stack_alignment(void)
{
	static const struct ir_agg_leaf long_double[] = {
		{0, IR_F80, 0}
	};
	struct ir_agg ld_agg;
	struct ir_agg memory_agg;
	enum ir_type types[11];
	const struct ir_agg *aggs[11];
	struct zc_arena arena;
	struct x64_call_layout layout;
	unsigned index;

	/* Describes {long double} (align 16) and a 20-byte struct (MEMORY, align 1). */
	ld_agg.size = 16;
	ld_agg.align = 16;
	ld_agg.abi_align = 16;
	ld_agg.leaf_count = 1;
	ld_agg.leaves = long_double;
	ld_agg.flags = 0;
	memory_agg.size = 20;
	memory_agg.align = 1;
	memory_agg.abi_align = 1;
	memory_agg.leaf_count = 0;
	memory_agg.leaves = NULL;
	memory_agg.flags = 0;

	/* Six ints fill the registers, then long, long double, long, {long double} and the 20-byte struct go on the stack. */
	for (index = 0; index < 11; index++)
		aggs[index] = NULL;
	for (index = 0; index < 6; index++)
		types[index] = IR_I32;
	types[6] = IR_I64;
	types[7] = IR_F80;
	types[8] = IR_I64;
	types[9] = IR_BLK;
	aggs[9] = &ld_agg;
	types[10] = IR_BLK;
	aggs[10] = &memory_agg;
	zc_arena_init(&arena, 0);
	x64_layout_call(11, types, aggs, IR_VOID, NULL, &arena, &layout);

	/* long at 0 (8 bytes), long double at 16 (aligned), long at 32, {ld} at 48, the 20-byte struct at 64 takes 24, and the area is rounded from 88 to 96. */
	check_stack("long", &layout.args[6], 0, 8);
	check_stack("long double", &layout.args[7], 16, 16);
	check_stack("long again", &layout.args[8], 32, 8);
	check_stack("{ld}", &layout.args[9], 48, 16);
	check_stack("char[20]-like", &layout.args[10], 64, 24);
	check_totals("alignment", &layout, 6, 0, 96);

	/* Every offset is a multiple of 8, the 16-aligned ones a multiple of 16, and the area a multiple of 16. */
	for (index = 6; index < 11; index++)
		CHECK_U64(layout.args[index].stack_offset % 8, 0);
	CHECK_U64(layout.args[7].stack_offset % 16, 0);
	CHECK_U64(layout.args[9].stack_offset % 16, 0);
	CHECK_U64(layout.stack_bytes % 16, 0);

	/* One eight-byte stack argument rounds the area to 16 and two fill it exactly. */
	for (index = 0; index < 8; index++)
		types[index] = IR_I64;
	x64_layout_call(7, types, NULL, IR_VOID, NULL, &arena, &layout);
	check_totals("one stack arg", &layout, 6, 0, 16);
	x64_layout_call(8, types, NULL, IR_VOID, NULL, &arena, &layout);
	check_totals("two stack args", &layout, 6, 0, 16);
	zc_arena_free(&arena);
}

/* Checks layout counts. */
static void
test_layout_counts(void)
{
	static const struct ir_agg_leaf double_long[] = {
		{0, IR_F64, 0}, {8, IR_I64, 0}
	};
	static const struct ir_agg_leaf aligned_char[] = {
		{0, IR_I8, 0}
	};
	struct ir_agg mixed;
	struct ir_agg padded;
	struct ir_agg big;
	enum ir_type types[6];
	const struct ir_agg *aggs[6];
	struct zc_arena arena;
	struct x64_call_layout layout;
	unsigned index;

	/* Describes {double; long} and a char padded to 16 bytes whose second eightbyte holds nothing. */
	mixed.size = 16;
	mixed.align = 8;
	mixed.abi_align = 8;
	mixed.leaf_count = 2;
	mixed.leaves = double_long;
	mixed.flags = 0;
	padded.size = 16;
	padded.align = 16;
	padded.abi_align = 16;
	padded.leaf_count = 1;
	padded.leaves = aligned_char;
	padded.flags = 0;

	/* int, double, {double; long}, float, char: rdi; xmm0; xmm1 and rsi; xmm2; rdx. */
	for (index = 0; index < 6; index++)
		aggs[index] = NULL;
	types[0] = IR_I32;
	types[1] = IR_F64;
	types[2] = IR_BLK;
	aggs[2] = &mixed;
	types[3] = IR_F32;
	types[4] = IR_I8;
	zc_arena_init(&arena, 0);
	x64_layout_call(5, types, aggs, IR_VOID, NULL, &arena, &layout);
	check_register("int", &layout.args[0], 0, X64_RDI, 0, 4, 0);
	check_register("double", &layout.args[1], 0, X64_XMM0, 0, 8, 1);
	check_register("mixed first", &layout.args[2], 0, X64_XMM1, 0, 8, 1);
	check_register("mixed second", &layout.args[2], 1, X64_RSI, 8, 8, 0);
	check_register("float", &layout.args[3], 0, X64_XMM2, 0, 4, 1);
	check_register("char", &layout.args[4], 0, X64_RDX, 0, 1, 0);
	check_totals("counts", &layout, 3, 3, 0);

	/* A result in registers does not count: only the arguments do. */
	x64_layout_call(0, NULL, NULL, IR_F64, NULL, &arena, &layout);
	check_totals("result only", &layout, 0, 0, 0);

	/* A MEMORY result counts its hidden pointer as a used general register. */
	big.size = 24;
	big.align = 8;
	big.abi_align = 8;
	big.leaf_count = 0;
	big.leaves = NULL;
	big.flags = 0;
	x64_layout_call(0, NULL, NULL, IR_BLK, &big, &arena, &layout);
	check_totals("hidden counts", &layout, 1, 0, 0);

	/* An eightbyte with no leaf takes no register: the padded char is one general register with eight bytes. */
	types[0] = IR_BLK;
	aggs[0] = &padded;
	x64_layout_call(1, types, aggs, IR_VOID, NULL, &arena, &layout);
	CHECK_U64(layout.args[0].part_count, 1);
	check_register("padded", &layout.args[0], 0, X64_RDI, 0, 8, 0);
	check_totals("padded", &layout, 1, 0, 0);
	zc_arena_free(&arena);
}

/* Checks that the layout's masks of the slots that carry arguments in each kind of register are the ones expected. */
static void
check_masks(
	const char *name,
	const struct x64_call_layout *layout,
	unsigned gp_mask,
	unsigned sse_mask)
{
	unsigned long failures_before;

	/* Compares the two masks and the stack bytes are checked by the caller. */
	failures_before = check_failures;
	CHECK_U64(layout->gp_mask, gp_mask);
	CHECK_U64(layout->sse_mask, sse_mask);
	note_case(name, failures_before);
}

/*
 * The Microsoft x64 convention, expected from the Microsoft document "x64 calling convention": the first four
 * slots are rcx, rdx, r8, r9 (xmm0 to xmm3 for floating point, by position), every slot after is 8 bytes at 8 * slot
 * above rsp, and the caller always reserves 32 bytes of shadow space, so the area is the number of slots rounded up
 * to an even number and never below 32 bytes.
 */
static void
test_ms_integer_slots(void)
{
	static const cg_reg registers[4] = { X64_RCX, X64_RDX, X64_R8, X64_R9 };
	static const uint64_t area[9] = { 32, 32, 32, 32, 32, 48, 48, 64, 64 };
	static const unsigned masks[9] = { 0, 1, 3, 7, 15, 15, 15, 15, 15 };
	enum ir_type types[8];
	const struct ir_agg *aggs[8];
	struct zc_arena arena;
	struct x64_call_layout layout;
	unsigned count;
	unsigned index;
	unsigned long failures_before;

	/* Eight integers of mixed width: the width is the size of the part and not the slot. */
	types[0] = IR_I8;
	types[1] = IR_I16;
	types[2] = IR_I32;
	types[3] = IR_I64;
	types[4] = IR_I64;
	types[5] = IR_I32;
	types[6] = IR_I8;
	types[7] = IR_I64;
	for (index = 0; index < 8; index++)
		aggs[index] = NULL;

	zc_arena_init(&arena, 0);
	for (count = 0; count <= 8; count++) {
		failures_before = check_failures;
		x64_layout_call_ms(count, types, aggs, count, IR_VOID, NULL, &arena, &layout);
		CHECK_U64(layout.stack_bytes, area[count]);
		check_masks("integers", &layout, masks[count], 0);
		for (index = 0; index < count && index < 4; index++)
			check_register("integer slot", &layout.args[index], 0, registers[index], 0, ir_type_size(types[index]), 0);

		for (index = 4; index < count; index++)
			check_stack("integer stack", &layout.args[index], 8 * index, 8);

		if (check_failures != failures_before)
			printf("  in case %u integers\n", count);
	}

	zc_arena_free(&arena);
}

/* A floating argument takes the vector register of its position, and the slot is not used by the integer register. */
static void
test_ms_mixed_slots(void)
{
	enum ir_type types[6];
	const struct ir_agg *aggs[6];
	struct zc_arena arena;
	struct x64_call_layout layout;

	types[0] = IR_I64;
	types[1] = IR_F64;
	types[2] = IR_I32;
	types[3] = IR_F32;
	types[4] = IR_F64;
	types[5] = IR_I8;
	aggs[0] = aggs[1] = aggs[2] = aggs[3] = aggs[4] = aggs[5] = NULL;
	zc_arena_init(&arena, 0);
	x64_layout_call_ms(6, types, aggs, 6, IR_VOID, NULL, &arena, &layout);
	check_register("mixed 0", &layout.args[0], 0, X64_RCX, 0, 8, 0);
	check_register("mixed 1", &layout.args[1], 0, X64_XMM1, 0, 8, 1);
	check_register("mixed 2", &layout.args[2], 0, X64_R8, 0, 4, 0);
	check_register("mixed 3", &layout.args[3], 0, X64_XMM3, 0, 4, 1);
	check_stack("mixed 4", &layout.args[4], 32, 8);
	check_stack("mixed 5", &layout.args[5], 40, 8);
	CHECK_U64(layout.args[1].part_count, 1);
	check_masks("mixed", &layout, 5, 10);
	check_totals("mixed", &layout, 2, 2, 48);
	zc_arena_free(&arena);
}

/* An aggregate of 1, 2, 4 or 8 bytes is an integer of its size; any other size is passed by the address of a copy. */
static void
test_ms_aggregates(void)
{
	static const unsigned sizes[11] = { 1, 2, 3, 4, 5, 6, 7, 8, 12, 16, 24 };
	static const int by_reference[11] = { 0, 0, 1, 0, 1, 1, 1, 0, 1, 1, 1 };
	static const struct ir_agg_leaf one_double[] = { {0, IR_F64, 0} };
	static const struct ir_agg_leaf two_doubles[] = { {0, IR_F64, 0}, {8, IR_F64, 0} };
	static const struct ir_agg_leaf bytes[] = { {0, IR_I8, 0} };
	struct ir_agg agg[11];
	enum ir_type types[1];
	const struct ir_agg *aggs[1];
	struct zc_arena arena;
	struct x64_call_layout layout;
	unsigned index;
	unsigned long failures_before;

	zc_arena_init(&arena, 0);
	types[0] = IR_BLK;
	for (index = 0; index < 11; index++) {
		agg[index].size = sizes[index];
		agg[index].align = 1;
		agg[index].abi_align = 1;
		agg[index].leaf_count = 1;
		agg[index].leaves = bytes;
		agg[index].flags = 0;
		aggs[0] = &agg[index];
		failures_before = check_failures;
		x64_layout_call_ms(1, types, aggs, 1, IR_VOID, NULL, &arena, &layout);
		CHECK_U64(layout.args[0].by_reference, by_reference[index]);
		if (by_reference[index])
			check_register("by reference", &layout.args[0], 0, X64_RCX, 0, 8, 0);
		else
			check_register("by value", &layout.args[0], 0, X64_RCX, 0, sizes[index], 0);

		check_masks("aggregate", &layout, 1, 0);
		check_totals("aggregate", &layout, 1, 0, 32);
		if (check_failures != failures_before)
			printf("  in case aggregate of %u bytes\n", sizes[index]);
	}

	/* A structure of one double is still an integer: it travels in rcx and not in xmm0. */
	agg[0].size = 8;
	agg[0].align = 8;
	agg[0].abi_align = 8;
	agg[0].leaf_count = 1;
	agg[0].leaves = one_double;
	aggs[0] = &agg[0];
	x64_layout_call_ms(1, types, aggs, 1, IR_VOID, NULL, &arena, &layout);
	check_register("{double}", &layout.args[0], 0, X64_RCX, 0, 8, 0);
	check_masks("{double}", &layout, 1, 0);

	/* A complex double is 16 bytes, so it is passed by the address of a copy. */
	agg[1].size = 16;
	agg[1].align = 8;
	agg[1].abi_align = 8;
	agg[1].leaf_count = 2;
	agg[1].leaves = two_doubles;
	agg[1].flags = IR_AGG_COMPLEX;
	aggs[0] = &agg[1];
	x64_layout_call_ms(1, types, aggs, 1, IR_VOID, NULL, &arena, &layout);
	CHECK_U64(layout.args[0].by_reference, 1);
	check_register("complex double", &layout.args[0], 0, X64_RCX, 0, 8, 0);

	zc_arena_free(&arena);
}

/* Aggregates in the later slots: 8 bytes on the stack, the aggregate of 8 bytes by value and any other by address. */
static void
test_ms_aggregates_on_stack(void)
{
	static const struct ir_agg_leaf bytes[] = { {0, IR_I8, 0} };
	struct ir_agg small;
	struct ir_agg large;
	enum ir_type types[6];
	const struct ir_agg *aggs[6];
	struct zc_arena arena;
	struct x64_call_layout layout;

	small.size = 8;
	small.align = 8;
	small.abi_align = 8;
	small.leaf_count = 1;
	small.leaves = bytes;
	small.flags = 0;
	large = small;
	large.size = 20;
	types[0] = IR_I64;
	types[1] = IR_I64;
	types[2] = IR_I64;
	types[3] = IR_I64;
	types[4] = IR_BLK;
	types[5] = IR_BLK;
	aggs[0] = aggs[1] = aggs[2] = aggs[3] = NULL;
	aggs[4] = &small;
	aggs[5] = &large;
	zc_arena_init(&arena, 0);
	x64_layout_call_ms(6, types, aggs, 6, IR_VOID, NULL, &arena, &layout);
	check_stack("slot 4", &layout.args[4], 32, 8);
	CHECK_U64(layout.args[4].by_reference, 0);
	check_stack("slot 5", &layout.args[5], 40, 8);
	CHECK_U64(layout.args[5].by_reference, 1);
	check_totals("aggregates on the stack", &layout, 4, 0, 48);
	zc_arena_free(&arena);
}

/* The results: rax, xmm0, or a hidden pointer in rcx (slot 0) that shifts every argument by one slot. */
static void
test_ms_results(void)
{
	static const struct ir_agg_leaf one_double[] = { {0, IR_F64, 0} };
	static const struct ir_agg_leaf bytes[] = { {0, IR_I8, 0} };
	static const unsigned sizes[6] = { 1, 2, 4, 8, 16, 24 };
	static const int hidden[6] = { 0, 0, 0, 0, 1, 1 };
	enum ir_type types[4];
	const struct ir_agg *aggs[4];
	struct ir_agg ret;
	struct zc_arena arena;
	struct x64_call_layout layout;
	unsigned index;
	unsigned long failures_before;

	zc_arena_init(&arena, 0);
	aggs[0] = aggs[1] = aggs[2] = aggs[3] = NULL;
	types[0] = IR_I64;
	types[1] = IR_I64;
	types[2] = IR_I64;
	types[3] = IR_I64;
	ret.align = 8;
	ret.abi_align = 8;
	ret.leaf_count = 1;
	ret.leaves = bytes;
	ret.flags = 0;
	for (index = 0; index < 6; index++) {
		ret.size = sizes[index];
		failures_before = check_failures;
		x64_layout_call_ms(4, types, aggs, 4, IR_BLK, &ret, &arena, &layout);
		CHECK_U64(layout.ret.by_hidden_pointer, hidden[index]);
		if (hidden[index]) {
			/* Four integers and the pointer are five slots: the fourth integer is the fifth slot, on the stack at 32. */
			CHECK_U64(layout.ret.part_count, 0);
			check_register("after hidden 0", &layout.args[0], 0, X64_RDX, 0, 8, 0);
			check_register("after hidden 1", &layout.args[1], 0, X64_R8, 0, 8, 0);
			check_register("after hidden 2", &layout.args[2], 0, X64_R9, 0, 8, 0);
			check_stack("after hidden 3", &layout.args[3], 32, 8);
			check_masks("hidden", &layout, 15, 0);
			CHECK_U64(layout.stack_bytes, 48);
		} else {
			check_register("small result", &layout.ret, 0, X64_RAX, 0, sizes[index], 0);
			check_register("slot 0 after small result", &layout.args[0], 0, X64_RCX, 0, 8, 0);
			CHECK_U64(layout.stack_bytes, 32);
		}

		if (check_failures != failures_before)
			printf("  in case result of %u bytes\n", sizes[index]);
	}

	/* A structure of one double comes back in rax too. */
	ret.size = 8;
	ret.align = 8;
	ret.abi_align = 8;
	ret.leaves = one_double;
	x64_layout_call_ms(0, NULL, NULL, 0, IR_BLK, &ret, &arena, &layout);
	check_register("{double} result", &layout.ret, 0, X64_RAX, 0, 8, 0);

	/* The scalar results. */
	x64_layout_call_ms(0, NULL, NULL, 0, IR_F64, NULL, &arena, &layout);
	check_register("double result", &layout.ret, 0, X64_XMM0, 0, 8, 1);
	x64_layout_call_ms(0, NULL, NULL, 0, IR_F32, NULL, &arena, &layout);
	check_register("float result", &layout.ret, 0, X64_XMM0, 0, 4, 1);
	x64_layout_call_ms(0, NULL, NULL, 0, IR_I8, NULL, &arena, &layout);
	check_register("char result", &layout.ret, 0, X64_RAX, 0, 1, 0);
	x64_layout_call_ms(0, NULL, NULL, 0, IR_I64, NULL, &arena, &layout);
	check_register("long result", &layout.ret, 0, X64_RAX, 0, 8, 0);
	x64_layout_call_ms(0, NULL, NULL, 0, IR_VOID, NULL, &arena, &layout);
	check_no_result("void result", &layout.ret);
	check_totals("empty call", &layout, 0, 0, 32);
	zc_arena_free(&arena);
}

/* The floating arguments from fixed_count on are also in the integer register of their slot. */
static void
test_ms_variadic(void)
{
	enum ir_type types[6];
	const struct ir_agg *aggs[6];
	struct zc_arena arena;
	struct x64_call_layout layout;

	types[0] = IR_I64;
	types[1] = IR_F64;
	types[2] = IR_F64;
	types[3] = IR_I32;
	types[4] = IR_F64;
	types[5] = IR_F32;
	aggs[0] = aggs[1] = aggs[2] = aggs[3] = aggs[4] = aggs[5] = NULL;
	zc_arena_init(&arena, 0);

	/* A format and then doubles: slots 1 and 2 are both in xmm and in the integer register, slot 3 is an integer, slot 4 and 5 are on the stack once. */
	x64_layout_call_ms(6, types, aggs, 1, IR_VOID, NULL, &arena, &layout);
	CHECK_U64(layout.args[0].part_count, 1);
	CHECK_U64(layout.args[1].part_count, 2);
	check_register("variadic 1 xmm", &layout.args[1], 0, X64_XMM1, 0, 8, 1);
	check_register("variadic 1 integer", &layout.args[1], 1, X64_RDX, 0, 8, 0);
	CHECK_U64(layout.args[2].part_count, 2);
	check_register("variadic 2 xmm", &layout.args[2], 0, X64_XMM2, 0, 8, 1);
	check_register("variadic 2 integer", &layout.args[2], 1, X64_R8, 0, 8, 0);
	check_register("variadic 3", &layout.args[3], 0, X64_R9, 0, 4, 0);
	check_stack("variadic 4", &layout.args[4], 32, 8);
	check_stack("variadic 5", &layout.args[5], 40, 8);
	check_masks("variadic", &layout, 15, 6);
	CHECK_U64(layout.stack_bytes, 48);

	/* A call with no prototype repeats every floating argument. */
	x64_layout_call_ms(3, types, aggs, 0, IR_VOID, NULL, &arena, &layout);
	CHECK_U64(layout.args[0].part_count, 1);
	CHECK_U64(layout.args[1].part_count, 2);
	check_masks("unprototyped", &layout, 7, 6);

	/* The same arguments in a prototyped call are not repeated. */
	x64_layout_call_ms(3, types, aggs, 3, IR_VOID, NULL, &arena, &layout);
	CHECK_U64(layout.args[1].part_count, 1);
	check_masks("prototyped", &layout, 1, 6);

	/* A float in the variable part is repeated too, as the low half of the register. */
	types[0] = IR_F32;
	x64_layout_call_ms(1, types, aggs, 0, IR_VOID, NULL, &arena, &layout);
	CHECK_U64(layout.args[0].part_count, 2);
	check_register("variadic float xmm", &layout.args[0], 0, X64_XMM0, 0, 4, 1);
	check_register("variadic float integer", &layout.args[0], 1, X64_RCX, 0, 4, 0);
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
	test_scalar_classes();
	test_agg_two_ints();
	test_agg_int_float_same_eightbyte();
	test_agg_double_long();
	test_agg_three_floats();
	test_agg_char_array_20();
	test_agg_long_double();
	test_agg_union_double_long();
	test_agg_packed_misaligned();
	test_agg_bitfield();
	test_agg_size_9_to_16();
	test_layout_seven_ints();
	test_layout_nine_doubles();
	test_layout_struct_all_or_nothing();
	test_layout_hidden_return();
	test_layout_mixed_return();
	test_layout_long_double_arg_alignment();
	test_layout_stack_alignment();
	test_layout_lowered_typedef();
	test_layout_counts();
	test_ms_integer_slots();
	test_ms_mixed_slots();
	test_ms_aggregates();
	test_ms_aggregates_on_stack();
	test_ms_results();
	test_ms_variadic();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_x64_abi");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
