/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the AAPCS64 calling convention.
 *
 * Every expected value was worked out by hand from the stages of the
 * standard (initialization, pre-padding, and assignment to registers and
 * stack) and from its definitions of composite types and homogeneous
 * floating-point aggregates, not from the output of the code under test.
 * Each test says which stage decides the expectation.
 *
 * Values referenced: [AAPCS64] 2026Q3, "Parameter passing" (Stages A, B
 * and C), "Composite Types", "Homogeneous Aggregates", "Result return" and
 * the appendix on variable argument lists (the va_start initialization).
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
#include "arm64/a64.h"

/*
 * The leaves of the aggregates the tests classify, in offset order.  A union
 * lists the leaves of its members at the same offsets next to each other.
 */

/* struct { double a, b; } */
static const struct ir_agg_leaf leaves_two_doubles[] = { {0, IR_F64, 0}, {8, IR_F64, 0} };

/* struct { double a, b, c; } */
static const struct ir_agg_leaf leaves_three_doubles[] = { {0, IR_F64, 0}, {8, IR_F64, 0}, {16, IR_F64, 0} };

/* struct { double a, b, c, d; } */
static const struct ir_agg_leaf leaves_four_doubles[] = { {0, IR_F64, 0}, {8, IR_F64, 0}, {16, IR_F64, 0}, {24, IR_F64, 0} };

/* struct { float a, b, c, d; } */
static const struct ir_agg_leaf leaves_four_floats[] = { {0, IR_F32, 0}, {4, IR_F32, 0}, {8, IR_F32, 0}, {12, IR_F32, 0} };

/* struct { float a, b, c; } */
static const struct ir_agg_leaf leaves_three_floats[] = { {0, IR_F32, 0}, {4, IR_F32, 0}, {8, IR_F32, 0} };

/* struct { float a, b; } */
static const struct ir_agg_leaf leaves_two_floats[] = { {0, IR_F32, 0}, {4, IR_F32, 0} };

/* struct { float a; } */
static const struct ir_agg_leaf leaves_one_float[] = { {0, IR_F32, 0} };

/* struct { float a[5]; } */
static const struct ir_agg_leaf leaves_five_floats[] = { {0, IR_F32, 0}, {4, IR_F32, 0}, {8, IR_F32, 0}, {12, IR_F32, 0}, {16, IR_F32, 0} };

/* struct { double a; float b; } */
static const struct ir_agg_leaf leaves_double_float[] = { {0, IR_F64, 0}, {8, IR_F32, 0} };

/* A malformed layout whose leaves are not in offset order. */
static const struct ir_agg_leaf leaves_unordered_floats[] = { {0, IR_F32, 0}, {8, IR_F32, 0}, {4, IR_F32, 0} };

/* struct { float a; double b; } */
static const struct ir_agg_leaf leaves_float_double[] = { {0, IR_F32, 0}, {8, IR_F64, 0} };

/* struct { float a; <4 bytes of padding>; float b; }, the padding coming from an alignment attribute. */
static const struct ir_agg_leaf leaves_float_gap_float[] = { {0, IR_F32, 0}, {8, IR_F32, 0} };

/* struct { long double a, b; } */
static const struct ir_agg_leaf leaves_two_long_doubles[] = { {0, IR_F128, 0}, {16, IR_F128, 0} };

/* union { double a; double b; } */
static const struct ir_agg_leaf leaves_union_double_double[] = { {0, IR_F64, 0}, {0, IR_F64, 0} };

/* union { float a; double b; } */
static const struct ir_agg_leaf leaves_union_float_double[] = { {0, IR_F32, 0}, {0, IR_F64, 0} };

/* union { float a; float b[2]; } */
static const struct ir_agg_leaf leaves_union_float_pair[] = { {0, IR_F32, 0}, {0, IR_F32, 0}, {4, IR_F32, 0} };

/* struct { int a, b, c; } */
static const struct ir_agg_leaf leaves_three_ints[] = { {0, IR_I32, 0}, {4, IR_I32, 0}, {8, IR_I32, 0} };

/* struct { long a, b; } */
static const struct ir_agg_leaf leaves_two_longs[] = { {0, IR_I64, 0}, {8, IR_I64, 0} };

/* struct { long a; } */
static const struct ir_agg_leaf leaves_one_long[] = { {0, IR_I64, 0} };

/* struct { char a; } */
static const struct ir_agg_leaf leaves_one_char[] = { {0, IR_I8, 0} };

/* struct { char a[3]; } */
static const struct ir_agg_leaf leaves_three_chars[] = { {0, IR_I8, 0}, {1, IR_I8, 0}, {2, IR_I8, 0} };

/* struct { char a[17]; } */
static const struct ir_agg_leaf leaves_17_chars[] = { {0, IR_I8, 0}, {1, IR_I8, 0}, {2, IR_I8, 0}, {3, IR_I8, 0}, {4, IR_I8, 0}, {5, IR_I8, 0}, {6, IR_I8, 0}, {7, IR_I8, 0}, {8, IR_I8, 0}, {9, IR_I8, 0}, {10, IR_I8, 0}, {11, IR_I8, 0}, {12, IR_I8, 0}, {13, IR_I8, 0}, {14, IR_I8, 0}, {15, IR_I8, 0}, {16, IR_I8, 0} };

/* struct { char a[24]; } */
static const struct ir_agg_leaf leaves_24_chars[] = { {0, IR_I8, 0}, {1, IR_I8, 0}, {2, IR_I8, 0}, {3, IR_I8, 0}, {4, IR_I8, 0}, {5, IR_I8, 0}, {6, IR_I8, 0}, {7, IR_I8, 0}, {8, IR_I8, 0}, {9, IR_I8, 0}, {10, IR_I8, 0}, {11, IR_I8, 0}, {12, IR_I8, 0}, {13, IR_I8, 0}, {14, IR_I8, 0}, {15, IR_I8, 0}, {16, IR_I8, 0}, {17, IR_I8, 0}, {18, IR_I8, 0}, {19, IR_I8, 0}, {20, IR_I8, 0}, {21, IR_I8, 0}, {22, IR_I8, 0}, {23, IR_I8, 0} };

/*
 * The layouts of the aggregates the tests classify and pass: size,
 * alignment, leaf count, leaves, flags.
 */

static const struct ir_agg agg_two_doubles = { 16, 8, 2, leaves_two_doubles, 0, 8 };
static const struct ir_agg agg_four_doubles_aligned32 = { 32, 32, 4, leaves_four_doubles, 0, 32 };
static const struct ir_agg agg_three_doubles = { 24, 8, 3, leaves_three_doubles, 0, 8 };
static const struct ir_agg agg_four_doubles = { 32, 8, 4, leaves_four_doubles, 0, 8 };
static const struct ir_agg agg_four_floats = { 16, 4, 4, leaves_four_floats, 0, 4 };
static const struct ir_agg agg_three_floats = { 12, 4, 3, leaves_three_floats, 0, 4 };
static const struct ir_agg agg_two_floats = { 8, 4, 2, leaves_two_floats, 0, 4 };
static const struct ir_agg agg_two_floats_aligned16 = { 16, 16, 2, leaves_two_floats, 0, 16 };
static const struct ir_agg agg_one_float = { 4, 4, 1, leaves_one_float, 0, 4 };
static const struct ir_agg agg_five_floats = { 20, 4, 5, leaves_five_floats, 0, 4 };
static const struct ir_agg agg_float_double = { 16, 8, 2, leaves_float_double, 0, 8 };
static const struct ir_agg agg_double_float = { 16, 8, 2, leaves_double_float, 0, 8 };
static const struct ir_agg agg_unordered_floats = { 12, 4, 3, leaves_unordered_floats, 0, 4 };
static const struct ir_agg agg_float_gap_float = { 16, 8, 2, leaves_float_gap_float, 0, 8 };
static const struct ir_agg agg_two_long_doubles = { 32, 16, 2, leaves_two_long_doubles, 0, 16 };
static const struct ir_agg agg_union_double_double = { 8, 8, 2, leaves_union_double_double, IR_AGG_UNION, 8 };
static const struct ir_agg agg_union_float_double = { 8, 8, 2, leaves_union_float_double, IR_AGG_UNION, 8 };
static const struct ir_agg agg_union_float_pair = { 8, 4, 3, leaves_union_float_pair, IR_AGG_UNION, 4 };
static const struct ir_agg agg_complex_double = { 16, 8, 2, leaves_two_doubles, IR_AGG_COMPLEX, 8 };
static const struct ir_agg agg_three_ints = { 12, 4, 3, leaves_three_ints, 0, 4 };
static const struct ir_agg agg_two_longs = { 16, 8, 2, leaves_two_longs, 0, 8 };
static const struct ir_agg agg_two_longs_aligned16 = { 16, 16, 2, leaves_two_longs, 0, 16 };
static const struct ir_agg agg_one_long = { 8, 8, 1, leaves_one_long, 0, 8 };
static const struct ir_agg agg_one_char = { 1, 1, 1, leaves_one_char, 0, 1 };
static const struct ir_agg agg_three_chars = { 3, 1, 3, leaves_three_chars, 0, 1 };
static const struct ir_agg agg_17_chars = { 17, 1, 17, leaves_17_chars, 0, 1 };
static const struct ir_agg agg_24_chars = { 24, 1, 24, leaves_24_chars, 0, 1 };
static const struct ir_agg agg_100_bytes = { 100, 4, 0, NULL, 0, 4 };
static const struct ir_agg agg_empty = { 0, 1, 0, NULL, 0, 1 };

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

/* Checks that a signed value is the expected one, naming the line of the test that asked. */
static void
expect_i64(
	int line,
	const char *what,
	int64_t actual,
	int64_t expected)
{
	/* Counts the check and reports a difference with the line of the caller. */
	check_count++;
	if (actual != expected)
		check_fail_i64(__FILE__, line, what, actual, expected);
}

/* Checks the kind, the register count and the size of a classification. */
static void
expect_class(
	int line,
	const struct a64_classification *cls,
	enum a64_arg_kind kind,
	unsigned reg_count,
	uint64_t size)
{
	/* Compares the three fields every class has. */
	expect_u64(line, "kind", (uint64_t)cls->kind, (uint64_t)kind);
	expect_u64(line, "reg_count", cls->reg_count, reg_count);
	expect_u64(line, "size", cls->size, size);
}

/* Checks the member type and the member size of a floating-point or HFA classification. */
static void
expect_member(
	int line,
	const struct a64_classification *cls,
	enum ir_type member_type,
	unsigned member_size)
{
	/* Compares the two fields only these classes have. */
	expect_u64(line, "member_type", (uint64_t)cls->member_type, (uint64_t)member_type);
	expect_u64(line, "member_size", cls->member_size, member_size);
}

/* Checks that an argument travels in part_count registers and not on the stack. */
static void
expect_in_registers(
	int line,
	const struct a64_arg_loc *loc,
	unsigned part_count)
{
	/* A register argument has its parts and no stack place. */
	expect_u64(line, "part_count", loc->part_count, part_count);
	expect_u64(line, "on_stack", (uint64_t)loc->on_stack, 0);
}

/* Checks one register piece of an argument. */
static void
expect_part(
	int line,
	const struct a64_arg_loc *loc,
	unsigned index,
	cg_reg reg,
	uint64_t value_offset,
	unsigned size)
{
	/* Compares the register, the place inside the value and the bytes of the piece. */
	expect_u64(line, "part reg", loc->parts[index].reg, reg);
	expect_u64(line, "part value_offset", loc->parts[index].value_offset, value_offset);
	expect_u64(line, "part size", loc->parts[index].size, size);
}

/* Checks that an argument is wholly on the stack at the given offset with the given size. */
static void
expect_stack(
	int line,
	const struct a64_arg_loc *loc,
	uint64_t offset,
	uint64_t size)
{
	/* A stacked argument has no register piece. */
	expect_u64(line, "on_stack", (uint64_t)loc->on_stack, 1);
	expect_u64(line, "part_count", loc->part_count, 0);
	expect_u64(line, "stack_offset", loc->stack_offset, offset);
	expect_u64(line, "stack_size", loc->stack_size, size);
}

/* Checks the counters a layout ends with. */
static void
expect_counts(
	int line,
	const struct a64_call_layout *layout,
	unsigned gpr_used,
	unsigned fpr_used,
	uint64_t nsaa,
	uint64_t stack_bytes)
{
	/* Compares the four counters of the end of Stage C. */
	expect_u64(line, "gpr_used", layout->gpr_used, gpr_used);
	expect_u64(line, "fpr_used", layout->fpr_used, fpr_used);
	expect_u64(line, "nsaa", layout->nsaa, nsaa);
	expect_u64(line, "stack_bytes", layout->stack_bytes, stack_bytes);
}

/*
 * Checks what va_start of a variadic function with this layout of named
 * parameters stores: the offset of __stack from the entry stack pointer,
 * __gr_offs = 0 - ((8 - named_gr) * 8) and __vr_offs = 0 - ((8 - named_vr) * 16).
 */
static void
expect_va_start(
	int line,
	const struct a64_call_layout *layout,
	int64_t stack_offset,
	int64_t gr_offs,
	int64_t vr_offs)
{
	int64_t named_gr_bytes;
	int64_t named_vr_bytes;

	/* Applies the formulas of the standard to the register counts of the layout. */
	named_gr_bytes = (int64_t)(8 - layout->gpr_used) * 8;
	named_vr_bytes = (int64_t)(8 - layout->fpr_used) * 16;

	/* The stack pointer's offset is the end of the last named stacked argument. */
	expect_u64(line, "__stack offset", layout->nsaa, (uint64_t)stack_offset);
	expect_i64(line, "__gr_offs", 0 - named_gr_bytes, gr_offs);
	expect_i64(line, "__vr_offs", 0 - named_vr_bytes, vr_offs);
}

/* Checks a64 scalar kinds. */
static void
test_a64_scalar_kinds(void)
{
	struct a64_classification cls;

	/*
	 * Stage C: an integer is copied to the low bits of one x register, so
	 * each integer type is one general register of its own size and alignment.
	 */
	a64_classify(IR_I8, NULL, &cls);
	expect_class(__LINE__, &cls, A64_ARG_GPR, 1, 1);
	expect_u64(__LINE__, "I8 align", cls.align, 1);

	a64_classify(IR_I16, NULL, &cls);
	expect_class(__LINE__, &cls, A64_ARG_GPR, 1, 2);
	expect_u64(__LINE__, "I16 align", cls.align, 2);

	a64_classify(IR_I32, NULL, &cls);
	expect_class(__LINE__, &cls, A64_ARG_GPR, 1, 4);
	expect_u64(__LINE__, "I32 align", cls.align, 4);

	a64_classify(IR_I64, NULL, &cls);
	expect_class(__LINE__, &cls, A64_ARG_GPR, 1, 8);
	expect_u64(__LINE__, "I64 align", cls.align, 8);

	/* Stage C: single, double and quad precision floating-point go to one v register each. */
	a64_classify(IR_F32, NULL, &cls);
	expect_class(__LINE__, &cls, A64_ARG_FPR, 1, 4);
	expect_member(__LINE__, &cls, IR_F32, 4);
	expect_u64(__LINE__, "F32 align", cls.align, 4);

	a64_classify(IR_F64, NULL, &cls);
	expect_class(__LINE__, &cls, A64_ARG_FPR, 1, 8);
	expect_member(__LINE__, &cls, IR_F64, 8);
	expect_u64(__LINE__, "F64 align", cls.align, 8);

	a64_classify(IR_F128, NULL, &cls);
	expect_class(__LINE__, &cls, A64_ARG_FPR, 1, 16);
	expect_member(__LINE__, &cls, IR_F128, 16);
	expect_u64(__LINE__, "F128 align", cls.align, 16);

	/* A void value travels nowhere. */
	a64_classify(IR_VOID, NULL, &cls);
	expect_class(__LINE__, &cls, A64_ARG_NONE, 0, 0);
}

/* Checks a64 hfa two doubles. */
static void
test_a64_hfa_two_doubles(void)
{
	struct a64_classification cls;
	enum ir_type member_type;
	unsigned member_count;
	int is_hfa;

	/* A composite of two doubles has two members of one floating-point type: an HFA of 2. */
	is_hfa = a64_is_hfa(&agg_two_doubles, &member_type, &member_count);
	expect_u64(__LINE__, "is_hfa", (uint64_t)is_hfa, 1);
	expect_u64(__LINE__, "member_type", (uint64_t)member_type, (uint64_t)IR_F64);
	expect_u64(__LINE__, "member_count", member_count, 2);

	/* The classification takes one v register per member. */
	a64_classify(IR_BLK, &agg_two_doubles, &cls);
	expect_class(__LINE__, &cls, A64_ARG_HFA, 2, 16);
	expect_member(__LINE__, &cls, IR_F64, 8);
	expect_u64(__LINE__, "align", cls.align, 8);

	/* A C99 complex double is the same two members. */
	a64_classify(IR_BLK, &agg_complex_double, &cls);
	expect_class(__LINE__, &cls, A64_ARG_HFA, 2, 16);
	expect_member(__LINE__, &cls, IR_F64, 8);
}

/* Checks a64 hfa four floats. */
static void
test_a64_hfa_four_floats(void)
{
	struct a64_classification cls;

	/* Four floats are four members, the most an HFA has, and 16 bytes do not make them general registers. */
	a64_classify(IR_BLK, &agg_four_floats, &cls);
	expect_class(__LINE__, &cls, A64_ARG_HFA, 4, 16);
	expect_member(__LINE__, &cls, IR_F32, 4);
	expect_u64(__LINE__, "align", cls.align, 4);

	/* Two floats are an HFA of 2 although they fill only 8 bytes. */
	a64_classify(IR_BLK, &agg_two_floats, &cls);
	expect_class(__LINE__, &cls, A64_ARG_HFA, 2, 8);
	expect_member(__LINE__, &cls, IR_F32, 4);

	/* A composite of one float is an HFA of 1. */
	a64_classify(IR_BLK, &agg_one_float, &cls);
	expect_class(__LINE__, &cls, A64_ARG_HFA, 1, 4);
	expect_member(__LINE__, &cls, IR_F32, 4);
}

/* Checks a64 hfa five floats not. */
static void
test_a64_hfa_five_floats_not(void)
{
	struct a64_classification cls;
	enum ir_type member_type;
	unsigned member_count;
	int is_hfa;

	/* Five members are more than the four an HFA may have. */
	is_hfa = a64_is_hfa(&agg_five_floats, &member_type, &member_count);
	expect_u64(__LINE__, "is_hfa", (uint64_t)is_hfa, 0);

	/* Stage B: a composite of 20 bytes is larger than 16, so it is copied and passed by a pointer. */
	a64_classify(IR_BLK, &agg_five_floats, &cls);
	expect_class(__LINE__, &cls, A64_ARG_INDIRECT, 1, 20);
}

/* Checks a64 hfa mixed not. */
static void
test_a64_hfa_mixed_not(void)
{
	struct a64_classification cls;
	enum ir_type member_type;
	unsigned member_count;
	int is_hfa;

	/* A float and a double are not one base type. */
	is_hfa = a64_is_hfa(&agg_float_double, &member_type, &member_count);
	expect_u64(__LINE__, "is_hfa mixed", (uint64_t)is_hfa, 0);

	/* A composite of 16 bytes that is no HFA takes two double-words. */
	a64_classify(IR_BLK, &agg_float_double, &cls);
	expect_class(__LINE__, &cls, A64_ARG_GPR, 2, 16);
	expect_u64(__LINE__, "align", cls.align, 8);

	/* A double followed by a float at the offset the next double would have is still two types. */
	is_hfa = a64_is_hfa(&agg_double_float, &member_type, &member_count);
	expect_u64(__LINE__, "is_hfa double float", (uint64_t)is_hfa, 0);
	a64_classify(IR_BLK, &agg_double_float, &cls);
	expect_class(__LINE__, &cls, A64_ARG_GPR, 2, 16);

	/* Leaves out of offset order are not read as members side by side, although three floats fill 12 bytes. */
	is_hfa = a64_is_hfa(&agg_unordered_floats, &member_type, &member_count);
	expect_u64(__LINE__, "is_hfa unordered", (uint64_t)is_hfa, 0);

	/* Two floats 8 bytes apart leave a gap: 16 bytes are more than two floats, so no member hides there. */
	is_hfa = a64_is_hfa(&agg_float_gap_float, &member_type, &member_count);
	expect_u64(__LINE__, "is_hfa gap", (uint64_t)is_hfa, 0);
	a64_classify(IR_BLK, &agg_float_gap_float, &cls);
	expect_class(__LINE__, &cls, A64_ARG_GPR, 2, 16);

	/* Two floats in a 16-byte composite of alignment 16 are also larger than their members. */
	is_hfa = a64_is_hfa(&agg_two_floats_aligned16, &member_type, &member_count);
	expect_u64(__LINE__, "is_hfa over-aligned", (uint64_t)is_hfa, 0);
	a64_classify(IR_BLK, &agg_two_floats_aligned16, &cls);
	expect_class(__LINE__, &cls, A64_ARG_GPR, 2, 16);
	expect_u64(__LINE__, "over-aligned align", cls.align, 16);

	/* A composite that has no leaves at all (a large one) is no HFA. */
	is_hfa = a64_is_hfa(&agg_100_bytes, &member_type, &member_count);
	expect_u64(__LINE__, "is_hfa no leaves", (uint64_t)is_hfa, 0);
}

/* Checks a64 hfa long double pair. */
static void
test_a64_hfa_long_double_pair(void)
{
	struct a64_classification cls;

	/*
	 * Two quad-precision members of one type are an HFA of 2.  An HFA is
	 * used unmodified at Stage B, before the rule about composites over
	 * 16 bytes, so 32 bytes do not make it indirect.
	 */
	a64_classify(IR_BLK, &agg_two_long_doubles, &cls);
	expect_class(__LINE__, &cls, A64_ARG_HFA, 2, 32);
	expect_member(__LINE__, &cls, IR_F128, 16);
	expect_u64(__LINE__, "align", cls.align, 16);
}

/* Checks a64 union same type hfa. */
static void
test_a64_union_same_type_hfa(void)
{
	struct a64_classification cls;
	enum ir_type member_type;
	unsigned member_count;
	int is_hfa;

	/* The members of a union have one address, so a union of two doubles has one member. */
	is_hfa = a64_is_hfa(&agg_union_double_double, &member_type, &member_count);
	expect_u64(__LINE__, "is_hfa", (uint64_t)is_hfa, 1);
	expect_u64(__LINE__, "member_type", (uint64_t)member_type, (uint64_t)IR_F64);
	expect_u64(__LINE__, "member_count", member_count, 1);

	/* It is passed in d0, the low bits of v0. */
	a64_classify(IR_BLK, &agg_union_double_double, &cls);
	expect_class(__LINE__, &cls, A64_ARG_HFA, 1, 8);
	expect_member(__LINE__, &cls, IR_F64, 8);

	/* A union of a float and a pair of floats has members at addresses 0 and 4: an HFA of 2. */
	a64_classify(IR_BLK, &agg_union_float_pair, &cls);
	expect_class(__LINE__, &cls, A64_ARG_HFA, 2, 8);
	expect_member(__LINE__, &cls, IR_F32, 4);
}

/* Checks a64 union mixed not hfa. */
static void
test_a64_union_mixed_not_hfa(void)
{
	struct a64_classification cls;
	enum ir_type member_type;
	unsigned member_count;
	int is_hfa;

	/* A float and a double at one address are not one base type, whatever the address. */
	is_hfa = a64_is_hfa(&agg_union_float_double, &member_type, &member_count);
	expect_u64(__LINE__, "is_hfa", (uint64_t)is_hfa, 0);

	/* A composite of 8 bytes that is no HFA takes one double-word. */
	a64_classify(IR_BLK, &agg_union_float_double, &cls);
	expect_class(__LINE__, &cls, A64_ARG_GPR, 1, 8);
}

/* Checks a64 composite 12. */
static void
test_a64_composite_12(void)
{
	struct a64_classification cls;

	/* Stage B rounds 12 bytes up to 16, which is two double-words for Stage C. */
	a64_classify(IR_BLK, &agg_three_ints, &cls);
	expect_class(__LINE__, &cls, A64_ARG_GPR, 2, 12);
	expect_u64(__LINE__, "align", cls.align, 4);

	/* A composite of one byte rounds up to one double-word. */
	a64_classify(IR_BLK, &agg_one_char, &cls);
	expect_class(__LINE__, &cls, A64_ARG_GPR, 1, 1);

	/* A composite of eight bytes is one double-word exactly. */
	a64_classify(IR_BLK, &agg_one_long, &cls);
	expect_class(__LINE__, &cls, A64_ARG_GPR, 1, 8);

	/* A composite of 16 bytes is the largest that travels by value. */
	a64_classify(IR_BLK, &agg_two_longs, &cls);
	expect_class(__LINE__, &cls, A64_ARG_GPR, 2, 16);
}

/* Checks a64 composite 24 indirect. */
static void
test_a64_composite_24_indirect(void)
{
	struct a64_classification cls;

	/* Stage B: a composite of 24 bytes is copied by the caller and replaced by a pointer. */
	a64_classify(IR_BLK, &agg_24_chars, &cls);
	expect_class(__LINE__, &cls, A64_ARG_INDIRECT, 1, 24);

	/* One byte over the limit of 16 is already passed by a pointer. */
	a64_classify(IR_BLK, &agg_17_chars, &cls);
	expect_class(__LINE__, &cls, A64_ARG_INDIRECT, 1, 17);

	/* A composite larger than 64 bytes carries no leaves and is passed by a pointer too. */
	a64_classify(IR_BLK, &agg_100_bytes, &cls);
	expect_class(__LINE__, &cls, A64_ARG_INDIRECT, 1, 100);

	/* An empty composite occupies nothing. */
	a64_classify(IR_BLK, &agg_empty, &cls);
	expect_class(__LINE__, &cls, A64_ARG_NONE, 0, 0);
}

/* Checks a64 layout nine ints. */
static void
test_a64_layout_nine_ints(void)
{
	static const enum ir_type types[9] = {
		IR_I32, IR_I32, IR_I32, IR_I32, IR_I32, IR_I32, IR_I32, IR_I32, IR_I32
	};
	struct zc_arena arena;
	struct a64_call_layout layout;
	unsigned arg_number;

	/* Lays out nine ints and no result. */
	zc_arena_init(&arena, 0);
	a64_layout_call(9, types, NULL, IR_VOID, NULL, &arena, &layout);

	/* Stage C: the first eight take x0 to x7 in order, the low 4 bytes each. */
	expect_u64(__LINE__, "arg_count", layout.arg_count, 9);
	for (arg_number = 0;
	     arg_number < 8;
	     arg_number++) {
		expect_in_registers(__LINE__, &layout.args[arg_number], 1);
		expect_part(__LINE__, &layout.args[arg_number], 0, A64_X0 + arg_number, 0, 4);
	}

	/* The ninth finds NGRN at 8, becomes an 8-byte slot (the size is widened) at stack offset 0. */
	expect_stack(__LINE__, &layout.args[8], 0, 8);

	/* NGRN 8, NSRN 0, NSAA 8, and the outgoing area is rounded up to 16. */
	expect_counts(__LINE__, &layout, 8, 0, 8, 16);

	/* Nothing returns. */
	expect_u64(__LINE__, "ret kind", (uint64_t)layout.ret.cls.kind, (uint64_t)A64_ARG_NONE);
	expect_u64(__LINE__, "ret part_count", layout.ret.part_count, 0);
	expect_u64(__LINE__, "ret indirect", (uint64_t)layout.ret.indirect_result, 0);

	zc_arena_free(&arena);
}

/* Checks a64 va start after nine ints. */
static void
test_a64_va_start_after_nine_ints(void)
{
	static const enum ir_type nine_ints[9] = {
		IR_I32, IR_I32, IR_I32, IR_I32, IR_I32, IR_I32, IR_I32, IR_I32, IR_I32
	};
	static const enum ir_type eight_ints[8] = {
		IR_I32, IR_I32, IR_I32, IR_I32, IR_I32, IR_I32, IR_I32, IR_I32
	};
	static const enum ir_type mixed[4] = {
		IR_F64, IR_F64, IR_F64, IR_I32
	};
	static const enum ir_type ints_then_pair[10] = {
		IR_I32, IR_I32, IR_I32, IR_I32, IR_I32, IR_I32, IR_I32, IR_I32, IR_I32, IR_BLK
	};
	const struct ir_agg *aggs[10];
	struct zc_arena arena;
	struct a64_call_layout layout;

	zc_arena_init(&arena, 0);

	/*
	 * Nine named ints: the ninth is the only stacked named argument, 8
	 * bytes, so __stack is the entry stack pointer plus 8; all eight
	 * general registers are named, so __gr_offs is 0 and no v register is,
	 * so __vr_offs is -(8 * 16).
	 */
	a64_layout_call(9, nine_ints, NULL, IR_VOID, NULL, &arena, &layout);
	expect_va_start(__LINE__, &layout, 8, 0, -128);

	/* Eight named ints: no named argument is on the stack, so __stack is the entry stack pointer itself. */
	a64_layout_call(8, eight_ints, NULL, IR_VOID, NULL, &arena, &layout);
	expect_va_start(__LINE__, &layout, 0, 0, -128);

	/* Three named doubles and an int: named_gr 1 gives -56, named_vr 3 gives -80. */
	a64_layout_call(4, mixed, NULL, IR_VOID, NULL, &arena, &layout);
	expect_va_start(__LINE__, &layout, 0, -56, -80);

	/* Nine ints then a 16-byte composite: slots 0 to 8 and 8 to 24, so __stack is the entry stack pointer plus 24. */
	memset(aggs, 0, sizeof(aggs));
	aggs[9] = &agg_two_longs;
	a64_layout_call(10, ints_then_pair, aggs, IR_VOID, NULL, &arena, &layout);
	expect_va_start(__LINE__, &layout, 24, 0, -128);

	zc_arena_free(&arena);
}

/* Checks a64 layout nine doubles. */
static void
test_a64_layout_nine_doubles(void)
{
	static const enum ir_type types[9] = {
		IR_F64, IR_F64, IR_F64, IR_F64, IR_F64, IR_F64, IR_F64, IR_F64, IR_F64
	};
	struct zc_arena arena;
	struct a64_call_layout layout;
	unsigned arg_number;

	/* Lays out nine doubles. */
	zc_arena_init(&arena, 0);
	a64_layout_call(9, types, NULL, IR_VOID, NULL, &arena, &layout);

	/* Stage C: the first eight take v0 to v7, 8 bytes each. */
	for (arg_number = 0;
	     arg_number < 8;
	     arg_number++) {
		expect_in_registers(__LINE__, &layout.args[arg_number], 1);
		expect_part(__LINE__, &layout.args[arg_number], 0, A64_V0 + arg_number, 0, 8);
	}

	/* The ninth finds NSRN at 8 and is copied to the stack at offset 0. */
	expect_stack(__LINE__, &layout.args[8], 0, 8);

	/* NGRN 0, NSRN 8, NSAA 8, outgoing area 16. */
	expect_counts(__LINE__, &layout, 0, 8, 8, 16);

	zc_arena_free(&arena);
}

/* Checks a64 layout hfa no split. */
static void
test_a64_layout_hfa_no_split(void)
{
	static const enum ir_type types[9] = {
		IR_F64, IR_F64, IR_F64, IR_F64, IR_F64, IR_F64, IR_BLK, IR_F64, IR_F32
	};
	const struct ir_agg *aggs[9];
	struct zc_arena arena;
	struct a64_call_layout layout;
	unsigned arg_number;

	/* Lays out six doubles, an HFA of three doubles, a double and a float. */
	memset(aggs, 0, sizeof(aggs));
	aggs[6] = &agg_three_doubles;
	zc_arena_init(&arena, 0);
	a64_layout_call(9, types, aggs, IR_VOID, NULL, &arena, &layout);

	/* The six doubles take v0 to v5, so NSRN is 6. */
	for (arg_number = 0;
	     arg_number < 6;
	     arg_number++) {
		expect_in_registers(__LINE__, &layout.args[arg_number], 1);
		expect_part(__LINE__, &layout.args[arg_number], 0, A64_V0 + arg_number, 0, 8);
	}

	/*
	 * The HFA needs v6 to v8 but only v6 and v7 are left: it is not split,
	 * NSRN becomes 8 and its 24 bytes go to the stack at offset 0.
	 */
	expect_u64(__LINE__, "hfa kind", (uint64_t)layout.args[6].cls.kind, (uint64_t)A64_ARG_HFA);
	expect_stack(__LINE__, &layout.args[6], 0, 24);

	/* The double after it finds NSRN at 8, so it also goes to the stack, after the HFA. */
	expect_stack(__LINE__, &layout.args[7], 24, 8);

	/* A float on the stack takes a whole 8-byte slot. */
	expect_stack(__LINE__, &layout.args[8], 32, 8);

	/* NGRN 0, NSRN 8, NSAA 40, outgoing area 48. */
	expect_counts(__LINE__, &layout, 0, 8, 40, 48);

	zc_arena_free(&arena);
}

/* Checks a64 layout align16 even. */
static void
test_a64_layout_align16_even(void)
{
	static const enum ir_type after_int[3] = {
		IR_I32, IR_BLK, IR_I32
	};
	static const enum ir_type first[1] = {
		IR_BLK
	};
	static const enum ir_type seven_ints[9] = {
		IR_I64, IR_I64, IR_I64, IR_I64, IR_I64, IR_I64, IR_I64, IR_BLK, IR_I64
	};
	const struct ir_agg *aggs[9];
	struct zc_arena arena;
	struct a64_call_layout layout;

	zc_arena_init(&arena, 0);

	/*
	 * An int takes x0 and NGRN is 1.  The composite has alignment 16, so
	 * NGRN is rounded up to the even number 2 and it takes x2 and x3, the
	 * double-words at value offsets 0 and 8.  The next int takes x4.
	 */
	memset(aggs, 0, sizeof(aggs));
	aggs[1] = &agg_two_longs_aligned16;
	a64_layout_call(3, after_int, aggs, IR_VOID, NULL, &arena, &layout);
	expect_in_registers(__LINE__, &layout.args[0], 1);
	expect_part(__LINE__, &layout.args[0], 0, A64_X0, 0, 4);
	expect_in_registers(__LINE__, &layout.args[1], 2);
	expect_part(__LINE__, &layout.args[1], 0, A64_X2, 0, 8);
	expect_part(__LINE__, &layout.args[1], 1, A64_X3, 8, 8);
	expect_in_registers(__LINE__, &layout.args[2], 1);
	expect_part(__LINE__, &layout.args[2], 0, A64_X4, 0, 4);
	expect_counts(__LINE__, &layout, 5, 0, 0, 0);

	/* When NGRN is already even (0), nothing is skipped: x0 and x1. */
	memset(aggs, 0, sizeof(aggs));
	aggs[0] = &agg_two_longs_aligned16;
	a64_layout_call(1, first, aggs, IR_VOID, NULL, &arena, &layout);
	expect_in_registers(__LINE__, &layout.args[0], 2);
	expect_part(__LINE__, &layout.args[0], 0, A64_X0, 0, 8);
	expect_part(__LINE__, &layout.args[0], 1, A64_X1, 8, 8);
	expect_counts(__LINE__, &layout, 2, 0, 0, 0);

	/*
	 * Seven longs take x0 to x6.  NGRN 7 is rounded up to 8, so no register
	 * is left for the composite: it goes to the stack at offset 0 (its
	 * alignment 16 holds there), 16 bytes, and the next long takes the slot
	 * after it at offset 16.
	 */
	memset(aggs, 0, sizeof(aggs));
	aggs[7] = &agg_two_longs_aligned16;
	a64_layout_call(9, seven_ints, aggs, IR_VOID, NULL, &arena, &layout);
	expect_stack(__LINE__, &layout.args[7], 0, 16);
	expect_stack(__LINE__, &layout.args[8], 16, 8);
	expect_counts(__LINE__, &layout, 8, 0, 24, 32);

	zc_arena_free(&arena);
}

/*
 * A struct whose typedef lowered its alignment to 1 is placed by the alignment
 * of its tag (abi_align 16), as GCC 14 and Clang 19 place it: after an int it
 * takes x2 and x3, and on the stack it starts at a multiple of 16.
 */
static void
test_a64_layout_lowered_typedef(void)
{
	static const struct ir_agg lowered = { 16, 1, 2, leaves_two_longs, 0, 16 };
	static const enum ir_type after_int[2] = {
		IR_I32, IR_BLK
	};
	static const enum ir_type nine_ints[10] = {
		IR_I64, IR_I64, IR_I64, IR_I64, IR_I64, IR_I64, IR_I64, IR_I64, IR_I64, IR_BLK
	};
	const struct ir_agg *aggs[10];
	struct zc_arena arena;
	struct a64_call_layout layout;

	zc_arena_init(&arena, 0);
	memset(aggs, 0, sizeof(aggs));
	aggs[1] = &lowered;
	a64_layout_call(2, after_int, aggs, IR_VOID, NULL, &arena, &layout);
	expect_in_registers(__LINE__, &layout.args[1], 2);
	expect_part(__LINE__, &layout.args[1], 0, A64_X2, 0, 8);
	expect_part(__LINE__, &layout.args[1], 1, A64_X3, 8, 8);

	/* Eight ints take x0 to x7, the ninth is at offset 0, the struct at 16. */
	memset(aggs, 0, sizeof(aggs));
	aggs[9] = &lowered;
	a64_layout_call(10, nine_ints, aggs, IR_VOID, NULL, &arena, &layout);
	expect_stack(__LINE__, &layout.args[9], 16, 16);

	zc_arena_free(&arena);
}

/* Checks where long f(int, __int128) puts the __int128 and where a __int128 result comes back (AAPCS64 has one rule for named and variadic arguments). */
static void
test_a64_layout_int128(void)
{
	static const enum ir_type types[2] = {
		IR_I32, IR_BLK
	};
	const struct ir_agg *aggs[2];
	struct zc_arena arena;
	struct a64_call_layout layout;

	/*
	 * A __int128 is passed as a 16-byte composite of alignment 16 (two
	 * double-words): after the int in x0, NGRN is rounded up to 2 and it
	 * takes x2 and x3.  The long result is in x0.
	 */
	memset(aggs, 0, sizeof(aggs));
	aggs[1] = &agg_two_longs_aligned16;
	zc_arena_init(&arena, 0);
	a64_layout_call(2, types, aggs, IR_I64, NULL, &arena, &layout);
	expect_part(__LINE__, &layout.args[0], 0, A64_X0, 0, 4);
	expect_in_registers(__LINE__, &layout.args[1], 2);
	expect_part(__LINE__, &layout.args[1], 0, A64_X2, 0, 8);
	expect_part(__LINE__, &layout.args[1], 1, A64_X3, 8, 8);
	expect_part(__LINE__, &layout.ret, 0, A64_X0, 0, 8);

	/* A __int128 result comes back in x0 (the low half) and x1. */
	a64_layout_call(0, NULL, NULL, IR_BLK, &agg_two_longs_aligned16, &arena, &layout);
	expect_in_registers(__LINE__, &layout.ret, 2);
	expect_part(__LINE__, &layout.ret, 0, A64_X0, 0, 8);
	expect_part(__LINE__, &layout.ret, 1, A64_X1, 8, 8);

	zc_arena_free(&arena);
}

/* Checks a64 layout gpr no split. */
static void
test_a64_layout_gpr_no_split(void)
{
	static const enum ir_type types[9] = {
		IR_I64, IR_I64, IR_I64, IR_I64, IR_I64, IR_I64, IR_I64, IR_BLK, IR_I64
	};
	const struct ir_agg *aggs[9];
	struct zc_arena arena;
	struct a64_call_layout layout;

	/* Lays out seven longs, a 16-byte composite of alignment 8 and a long. */
	memset(aggs, 0, sizeof(aggs));
	aggs[7] = &agg_two_longs;
	zc_arena_init(&arena, 0);
	a64_layout_call(9, types, aggs, IR_VOID, NULL, &arena, &layout);

	/*
	 * The composite needs two double-words but only x7 is left: it is not
	 * split, NGRN becomes 8 and its 16 bytes go to the stack at offset 0.
	 */
	expect_stack(__LINE__, &layout.args[7], 0, 16);

	/* The last long finds NGRN at 8, although x7 is free, and goes to the stack after the composite. */
	expect_stack(__LINE__, &layout.args[8], 16, 8);
	expect_counts(__LINE__, &layout, 8, 0, 24, 32);

	zc_arena_free(&arena);
}

/* Checks a64 layout indirect result x8. */
static void
test_a64_layout_indirect_result_x8(void)
{
	static const enum ir_type types[2] = {
		IR_I32, IR_I32
	};
	struct zc_arena arena;
	struct a64_call_layout layout;

	/* A function that returns a 24-byte composite and takes two ints. */
	zc_arena_init(&arena, 0);
	a64_layout_call(2, types, NULL, IR_BLK, &agg_24_chars, &arena, &layout);

	/* The result is written to memory the caller reserved, whose address is passed in x8. */
	expect_u64(__LINE__, "ret kind", (uint64_t)layout.ret.cls.kind, (uint64_t)A64_ARG_INDIRECT);
	expect_u64(__LINE__, "indirect_result", (uint64_t)layout.ret.indirect_result, 1);
	expect_u64(__LINE__, "ret part_count", layout.ret.part_count, 0);

	/* x8 is not an argument register: the first int is still in x0 and the second in x1. */
	expect_part(__LINE__, &layout.args[0], 0, A64_X0, 0, 4);
	expect_part(__LINE__, &layout.args[1], 0, A64_X1, 0, 4);
	expect_counts(__LINE__, &layout, 2, 0, 0, 0);

	/* A composite of 100 bytes comes back the same way. */
	a64_layout_call(0, NULL, NULL, IR_BLK, &agg_100_bytes, &arena, &layout);
	expect_u64(__LINE__, "indirect_result 100", (uint64_t)layout.ret.indirect_result, 1);
	expect_counts(__LINE__, &layout, 0, 0, 0, 0);

	zc_arena_free(&arena);
}

/* Checks a64 layout return hfa. */
static void
test_a64_layout_return_hfa(void)
{
	struct zc_arena arena;
	struct a64_call_layout layout;

	zc_arena_init(&arena, 0);

	/* An HFA of three floats comes back as its argument would go: one member per register, v0 to v2. */
	a64_layout_call(0, NULL, NULL, IR_BLK, &agg_three_floats, &arena, &layout);
	expect_u64(__LINE__, "ret kind", (uint64_t)layout.ret.cls.kind, (uint64_t)A64_ARG_HFA);
	expect_u64(__LINE__, "indirect_result", (uint64_t)layout.ret.indirect_result, 0);
	expect_in_registers(__LINE__, &layout.ret, 3);
	expect_part(__LINE__, &layout.ret, 0, A64_V0, 0, 4);
	expect_part(__LINE__, &layout.ret, 1, A64_V1, 4, 4);
	expect_part(__LINE__, &layout.ret, 2, A64_V2, 8, 4);

	/* The result takes no argument register: the counters stay 0. */
	expect_counts(__LINE__, &layout, 0, 0, 0, 0);

	/* An HFA of four doubles comes back in v0 to v3. */
	a64_layout_call(0, NULL, NULL, IR_BLK, &agg_four_doubles, &arena, &layout);
	expect_in_registers(__LINE__, &layout.ret, 4);
	expect_part(__LINE__, &layout.ret, 0, A64_V0, 0, 8);
	expect_part(__LINE__, &layout.ret, 3, A64_V3, 24, 8);

	/* An HFA of two quad-precision floats comes back in q0 and q1. */
	a64_layout_call(0, NULL, NULL, IR_BLK, &agg_two_long_doubles, &arena, &layout);
	expect_in_registers(__LINE__, &layout.ret, 2);
	expect_part(__LINE__, &layout.ret, 0, A64_V0, 0, 16);
	expect_part(__LINE__, &layout.ret, 1, A64_V1, 16, 16);
	expect_u64(__LINE__, "long double pair indirect", (uint64_t)layout.ret.indirect_result, 0);

	/* A float, a double and a quad-precision float come back in v0, the low 4, 8 and 16 bytes. */
	a64_layout_call(0, NULL, NULL, IR_F32, NULL, &arena, &layout);
	expect_in_registers(__LINE__, &layout.ret, 1);
	expect_part(__LINE__, &layout.ret, 0, A64_V0, 0, 4);
	a64_layout_call(0, NULL, NULL, IR_F64, NULL, &arena, &layout);
	expect_part(__LINE__, &layout.ret, 0, A64_V0, 0, 8);
	a64_layout_call(0, NULL, NULL, IR_F128, NULL, &arena, &layout);
	expect_part(__LINE__, &layout.ret, 0, A64_V0, 0, 16);

	zc_arena_free(&arena);
}

/* Checks a64 layout return pair. */
static void
test_a64_layout_return_pair(void)
{
	struct zc_arena arena;
	struct a64_call_layout layout;

	zc_arena_init(&arena, 0);

	/* A composite of two longs comes back in x0 (the first double-word) and x1 (the second). */
	a64_layout_call(0, NULL, NULL, IR_BLK, &agg_two_longs, &arena, &layout);
	expect_in_registers(__LINE__, &layout.ret, 2);
	expect_part(__LINE__, &layout.ret, 0, A64_X0, 0, 8);
	expect_part(__LINE__, &layout.ret, 1, A64_X1, 8, 8);
	expect_u64(__LINE__, "indirect_result", (uint64_t)layout.ret.indirect_result, 0);
	expect_counts(__LINE__, &layout, 0, 0, 0, 0);

	/* A composite of 12 bytes comes back in x0 (8 bytes) and x1 (the last 4). */
	a64_layout_call(0, NULL, NULL, IR_BLK, &agg_three_ints, &arena, &layout);
	expect_in_registers(__LINE__, &layout.ret, 2);
	expect_part(__LINE__, &layout.ret, 0, A64_X0, 0, 8);
	expect_part(__LINE__, &layout.ret, 1, A64_X1, 8, 4);

	/* An int comes back in the low 4 bytes of x0 and a long in all of x0. */
	a64_layout_call(0, NULL, NULL, IR_I32, NULL, &arena, &layout);
	expect_in_registers(__LINE__, &layout.ret, 1);
	expect_part(__LINE__, &layout.ret, 0, A64_X0, 0, 4);
	a64_layout_call(0, NULL, NULL, IR_I64, NULL, &arena, &layout);
	expect_part(__LINE__, &layout.ret, 0, A64_X0, 0, 8);

	zc_arena_free(&arena);
}

/* Checks a64 layout indirect arg. */
static void
test_a64_layout_indirect_arg(void)
{
	static const enum ir_type types[2] = {
		IR_BLK, IR_I32
	};
	static const enum ir_type full[9] = {
		IR_I64, IR_I64, IR_I64, IR_I64, IR_I64, IR_I64, IR_I64, IR_I64, IR_BLK
	};
	const struct ir_agg *aggs[9];
	struct zc_arena arena;
	struct a64_call_layout layout;

	zc_arena_init(&arena, 0);

	/*
	 * Stage B replaces a 24-byte composite by a pointer to the caller's
	 * copy; Stage C passes that pointer in x0 like any 8-byte integer, so
	 * the following int takes x1.
	 */
	memset(aggs, 0, sizeof(aggs));
	aggs[0] = &agg_24_chars;
	a64_layout_call(2, types, aggs, IR_VOID, NULL, &arena, &layout);
	expect_u64(__LINE__, "kind", (uint64_t)layout.args[0].cls.kind, (uint64_t)A64_ARG_INDIRECT);
	expect_u64(__LINE__, "by_reference", (uint64_t)layout.args[0].by_reference, 1);
	expect_in_registers(__LINE__, &layout.args[0], 1);
	expect_part(__LINE__, &layout.args[0], 0, A64_X0, 0, 8);
	expect_part(__LINE__, &layout.args[1], 0, A64_X1, 0, 4);
	expect_u64(__LINE__, "int by_reference", (uint64_t)layout.args[1].by_reference, 0);
	expect_counts(__LINE__, &layout, 2, 0, 0, 0);

	/* With all eight registers taken, the pointer is an 8-byte slot on the stack. */
	memset(aggs, 0, sizeof(aggs));
	aggs[8] = &agg_24_chars;
	a64_layout_call(9, full, aggs, IR_VOID, NULL, &arena, &layout);
	expect_u64(__LINE__, "stacked by_reference", (uint64_t)layout.args[8].by_reference, 1);
	expect_stack(__LINE__, &layout.args[8], 0, 8);
	expect_counts(__LINE__, &layout, 8, 0, 8, 16);

	zc_arena_free(&arena);
}

/* Checks a64 layout stack alignment. */
static void
test_a64_layout_stack_alignment(void)
{
	static const enum ir_type types[25] = {
		IR_I64, IR_I64, IR_I64, IR_I64, IR_I64, IR_I64, IR_I64, IR_I64,
		IR_F64, IR_F64, IR_F64, IR_F64, IR_F64, IR_F64, IR_F64, IR_F64,
		IR_I8, IR_F128, IR_F32, IR_BLK, IR_I64, IR_BLK, IR_BLK, IR_BLK, IR_I8
	};
	const struct ir_agg *aggs[25];
	struct zc_arena arena;
	struct a64_call_layout layout;

	/*
	 * Eight longs and eight doubles use up x0 to x7 and v0 to v7, so every
	 * argument after them goes to the stack, the offset worked out by Stage C:
	 * a byte is widened to an 8-byte slot; the quad-precision float needs
	 * 16, so 8 is rounded up to 16; a float is an 8-byte slot; the composite of
	 * alignment 16 rounds 40 up to 48; a long; an HFA of three floats takes 12
	 * rounded up to 16 and keeps 8-byte alignment; a composite of three bytes
	 * takes 8; an HFA of two quad-precision floats needs alignment 16 and
	 * 32 bytes; a last byte.
	 */
	memset(aggs, 0, sizeof(aggs));
	aggs[19] = &agg_two_longs_aligned16;
	aggs[21] = &agg_three_floats;
	aggs[22] = &agg_three_chars;
	aggs[23] = &agg_two_long_doubles;
	zc_arena_init(&arena, 0);
	a64_layout_call(25, types, aggs, IR_VOID, NULL, &arena, &layout);

	/* The registers are all used. */
	expect_in_registers(__LINE__, &layout.args[7], 1);
	expect_part(__LINE__, &layout.args[7], 0, A64_X7, 0, 8);
	expect_in_registers(__LINE__, &layout.args[15], 1);
	expect_part(__LINE__, &layout.args[15], 0, A64_V7, 0, 8);

	/* The stacked arguments, offset and size. */
	expect_stack(__LINE__, &layout.args[16], 0, 8);
	expect_stack(__LINE__, &layout.args[17], 16, 16);
	expect_stack(__LINE__, &layout.args[18], 32, 8);
	expect_stack(__LINE__, &layout.args[19], 48, 16);
	expect_stack(__LINE__, &layout.args[20], 64, 8);
	expect_stack(__LINE__, &layout.args[21], 72, 16);
	expect_stack(__LINE__, &layout.args[22], 88, 8);
	expect_stack(__LINE__, &layout.args[23], 96, 32);
	expect_stack(__LINE__, &layout.args[24], 128, 8);

	/* The kinds the offsets rely on: an HFA, then a composite in general registers by value. */
	expect_u64(__LINE__, "arg 21 kind", (uint64_t)layout.args[21].cls.kind, (uint64_t)A64_ARG_HFA);
	expect_u64(__LINE__, "arg 22 kind", (uint64_t)layout.args[22].cls.kind, (uint64_t)A64_ARG_GPR);

	/* NSAA ends at 136 and the outgoing area is rounded up to 144, a multiple of 16. */
	expect_counts(__LINE__, &layout, 8, 8, 136, 144);

	zc_arena_free(&arena);
}

/* Checks a64 layout f128. */
static void
test_a64_layout_f128(void)
{
	static const enum ir_type three[3] = {
		IR_F128, IR_F128, IR_F128
	};
	static const enum ir_type nine[9] = {
		IR_F128, IR_F128, IR_F128, IR_F128, IR_F128, IR_F128, IR_F128, IR_F128, IR_F128
	};
	struct zc_arena arena;
	struct a64_call_layout layout;
	unsigned arg_number;

	zc_arena_init(&arena, 0);

	/* Stage C: a quad-precision float takes v[NSRN], the whole 16 bytes of q. */
	a64_layout_call(3, three, NULL, IR_VOID, NULL, &arena, &layout);
	expect_in_registers(__LINE__, &layout.args[0], 1);
	expect_part(__LINE__, &layout.args[0], 0, A64_V0, 0, 16);
	expect_part(__LINE__, &layout.args[1], 0, A64_V1, 0, 16);
	expect_part(__LINE__, &layout.args[2], 0, A64_V2, 0, 16);
	expect_counts(__LINE__, &layout, 0, 3, 0, 0);

	/* The ninth, with NSRN at 8, is a 16-byte slot at offset 0 aligned to 16. */
	a64_layout_call(9, nine, NULL, IR_VOID, NULL, &arena, &layout);
	for (arg_number = 0;
	     arg_number < 8;
	     arg_number++)
		expect_part(__LINE__, &layout.args[arg_number], 0, A64_V0 + arg_number, 0, 16);
	expect_stack(__LINE__, &layout.args[8], 0, 16);
	expect_counts(__LINE__, &layout, 0, 8, 16, 16);

	zc_arena_free(&arena);
}

/* Checks a64 layout variadic same. */
static void
test_a64_layout_variadic_same(void)
{
	static const enum ir_type types[4] = {
		IR_I32, IR_F64, IR_I64, IR_F64
	};
	struct zc_arena arena;
	struct a64_call_layout layout;

	/*
	 * A call of int f(int, ...) with a double, a long and a double after the
	 * named int.  The standard makes no difference between named and
	 * anonymous arguments in Stage C, so they alternate over x0, v0, x1, v1.
	 */
	zc_arena_init(&arena, 0);
	a64_layout_call(4, types, NULL, IR_I32, NULL, &arena, &layout);
	expect_part(__LINE__, &layout.args[0], 0, A64_X0, 0, 4);
	expect_part(__LINE__, &layout.args[1], 0, A64_V0, 0, 8);
	expect_part(__LINE__, &layout.args[2], 0, A64_X1, 0, 8);
	expect_part(__LINE__, &layout.args[3], 0, A64_V1, 0, 8);
	expect_counts(__LINE__, &layout, 2, 2, 0, 0);

	/* The int result comes back in x0. */
	expect_part(__LINE__, &layout.ret, 0, A64_X0, 0, 4);

	zc_arena_free(&arena);
}

/* Checks a64 layout align cap. */
static void
test_a64_layout_align_cap(void)
{
	static const enum ir_type types[10] = {
		IR_F64, IR_F64, IR_F64, IR_F64, IR_F64, IR_F64, IR_F64, IR_F64, IR_F64, IR_BLK
	};
	const struct ir_agg *aggs[10];
	struct zc_arena arena;
	struct a64_call_layout layout;

	/*
	 * Eight doubles fill v0 to v7 and a ninth takes the stack slot at 0.
	 * An HFA of four doubles that an alignment attribute aligns to 32 is
	 * copied with the alignment 16 the standard gives an alignment-adjusted
	 * composite (16 when the natural alignment is 16 or more), not 32: the
	 * offset 8 rounds up to 16, the 32 bytes follow, and NSAA is 48.
	 */
	memset(aggs, 0, sizeof(aggs));
	aggs[9] = &agg_four_doubles_aligned32;
	zc_arena_init(&arena, 0);
	a64_layout_call(10, types, aggs, IR_VOID, NULL, &arena, &layout);
	expect_stack(__LINE__, &layout.args[8], 0, 8);
	expect_u64(__LINE__, "hfa align", layout.args[9].cls.align, 32);
	expect_stack(__LINE__, &layout.args[9], 16, 32);
	expect_counts(__LINE__, &layout, 0, 8, 48, 48);

	zc_arena_free(&arena);
}

/* Checks a64 layout zero args. */
static void
test_a64_layout_zero_args(void)
{
	struct zc_arena arena;
	struct a64_call_layout layout;

	/* A call with no argument and no result uses nothing. */
	zc_arena_init(&arena, 0);
	a64_layout_call(0, NULL, NULL, IR_VOID, NULL, &arena, &layout);
	expect_u64(__LINE__, "arg_count", layout.arg_count, 0);
	expect_counts(__LINE__, &layout, 0, 0, 0, 0);
	expect_u64(__LINE__, "ret kind", (uint64_t)layout.ret.cls.kind, (uint64_t)A64_ARG_NONE);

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
	test_a64_scalar_kinds();
	test_a64_hfa_two_doubles();
	test_a64_hfa_four_floats();
	test_a64_hfa_five_floats_not();
	test_a64_hfa_mixed_not();
	test_a64_hfa_long_double_pair();
	test_a64_union_same_type_hfa();
	test_a64_union_mixed_not_hfa();
	test_a64_composite_12();
	test_a64_composite_24_indirect();
	test_a64_layout_nine_ints();
	test_a64_va_start_after_nine_ints();
	test_a64_layout_nine_doubles();
	test_a64_layout_hfa_no_split();
	test_a64_layout_align16_even();
	test_a64_layout_lowered_typedef();
	test_a64_layout_int128();
	test_a64_layout_gpr_no_split();
	test_a64_layout_indirect_result_x8();
	test_a64_layout_return_hfa();
	test_a64_layout_return_pair();
	test_a64_layout_indirect_arg();
	test_a64_layout_stack_alignment();
	test_a64_layout_f128();
	test_a64_layout_variadic_same();
	test_a64_layout_align_cap();
	test_a64_layout_zero_args();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_a64_abi");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
