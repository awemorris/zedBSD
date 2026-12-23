/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the 64-bit PowerPC ELF V2 calling convention.
 *
 * Every expected value was worked out by hand from the parameter mapping
 * rules of the ABI (the parameter list is a run of doublewords, the first
 * eight are the homes of r3..r10, a value in a floating point register skips
 * its doublewords), from its register selection algorithm and from the
 * worked figures, not from the output of the code under test.  Each case
 * says where its expectation comes from.
 *
 * A register piece is written {register, is_fpr, offset in the value, bytes}.
 * An argument that has a tail in the parameter save area also states its
 * offset and size there.
 *
 * Values referenced: [ELFV2] Revision 1.5, 2.2.3.3 "Optional Save Areas" (the
 * Parameter Save Area), 2.2.4 "Parameter Passing in Registers", 2.2.4.1
 * "Parameter Passing Register Selection Algorithm" and the examples of 2.2.4.2
 * (Figure 2.20 and its note, Figures 2.22 to 2.26), 2.2.5 "Variable Argument
 * Lists" and 2.2.6 "Return Values".  The algorithm bounds the floating point
 * registers by 15 - fr and fr > 14 where the register table and Figures 2.24
 * and 2.25 stop at f13; the figures are followed.
 */

#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <signal.h>
#include <unistd.h>
#include <sys/types.h>
#include <sys/resource.h>
#include <sys/wait.h>

#define CHECK_IMPLEMENTATION
#include "tests/check.h"
#include "lib/zc.h"
#include "lib/zc_target.h"
#include "ir/ir.h"
#include "cg/cg.h"
#include "as/as.h"
#include "ppc/ppc.h"

/* The most arguments a table case passes. */
#define MAX_ARGS	16

/* The leaves of the aggregates the cases pass, in offset order; a union lists the leaves of its alternatives at the same offsets. */

/* struct { double a, b; } */
static const struct ir_agg_leaf leaves_two_doubles[] = { {0, IR_F64, 0}, {8, IR_F64, 0} };

/* struct { float a, b; } */
static const struct ir_agg_leaf leaves_two_floats[] = { {0, IR_F32, 0}, {4, IR_F32, 0} };

/* struct { float a; } */
static const struct ir_agg_leaf leaves_one_float[] = { {0, IR_F32, 0} };

/* struct { float a, b, c; } */
static const struct ir_agg_leaf leaves_three_floats[] = { {0, IR_F32, 0}, {4, IR_F32, 0}, {8, IR_F32, 0} };

/* struct { float a[8]; } */
static const struct ir_agg_leaf leaves_eight_floats[] = {
	{0, IR_F32, 0}, {4, IR_F32, 0}, {8, IR_F32, 0}, {12, IR_F32, 0}, {16, IR_F32, 0}, {20, IR_F32, 0}, {24, IR_F32, 0}, {28, IR_F32, 0}
};

/* struct { float a[9]; } */
static const struct ir_agg_leaf leaves_nine_floats[] = {
	{0, IR_F32, 0}, {4, IR_F32, 0}, {8, IR_F32, 0}, {12, IR_F32, 0}, {16, IR_F32, 0}, {20, IR_F32, 0}, {24, IR_F32, 0}, {28, IR_F32, 0}, {32, IR_F32, 0}
};

/* struct { double a[4]; } */
static const struct ir_agg_leaf leaves_four_doubles[] = { {0, IR_F64, 0}, {8, IR_F64, 0}, {16, IR_F64, 0}, {24, IR_F64, 0} };

/* struct { double a[8]; } */
static const struct ir_agg_leaf leaves_eight_doubles[] = {
	{0, IR_F64, 0}, {8, IR_F64, 0}, {16, IR_F64, 0}, {24, IR_F64, 0}, {32, IR_F64, 0}, {40, IR_F64, 0}, {48, IR_F64, 0}, {56, IR_F64, 0}
};

/* struct { int a; double b; }, the sparm of Figure 2.20. */
static const struct ir_agg_leaf leaves_int_double[] = { {0, IR_I32, 0}, {8, IR_F64, 0} };

/* struct { float a; double b; } */
static const struct ir_agg_leaf leaves_float_double[] = { {0, IR_F32, 0}, {8, IR_F64, 0} };

/* struct { long a, b; } */
static const struct ir_agg_leaf leaves_two_longs[] = { {0, IR_I64, 0}, {8, IR_I64, 0} };

/* struct { long a, b, c; } */
static const struct ir_agg_leaf leaves_three_longs[] = { {0, IR_I64, 0}, {8, IR_I64, 0}, {16, IR_I64, 0} };

/* struct { char a[3]; } */
static const struct ir_agg_leaf leaves_three_chars[] = { {0, IR_I8, 0}, {1, IR_I8, 0}, {2, IR_I8, 0} };

/* union { double a; double b[2]; } */
static const struct ir_agg_leaf leaves_union_doubles[] = { {0, IR_F64, 0}, {0, IR_F64, 0}, {8, IR_F64, 0} };

/* union { float a; double b; } */
static const struct ir_agg_leaf leaves_union_float_double[] = { {0, IR_F32, 0}, {0, IR_F64, 0} };

/* union { float a; float b[3]; } */
static const struct ir_agg_leaf leaves_union_floats[] = { {0, IR_F32, 0}, {0, IR_F32, 0}, {4, IR_F32, 0}, {8, IR_F32, 0} };

/* struct { float a; <4 bytes of padding>; float b; } */
static const struct ir_agg_leaf leaves_float_gap_float[] = { {0, IR_F32, 0}, {8, IR_F32, 0} };

/* struct { long double a, b; } where long double is the extended type of another target. */
static const struct ir_agg_leaf leaves_two_extended[] = { {0, IR_F128, 0}, {16, IR_F128, 0} };

/* struct { float a; float b; } with b misplaced at offset 2. */
static const struct ir_agg_leaf leaves_misplaced_floats[] = { {0, IR_F32, 0}, {2, IR_F32, 0} };

/* A malformed struct of two floats that both claim offset 0. */
static const struct ir_agg_leaf leaves_overlapping_floats[] = { {0, IR_F32, 0}, {0, IR_F32, 0} };

/* A malformed layout with a float outside its size. */
static const struct ir_agg_leaf leaves_outside_floats[] = { {0, IR_F32, 0}, {8, IR_F32, 0} };

/* A malformed struct of 8 bytes with a third float at offset 8, one member too many. */
static const struct ir_agg_leaf leaves_one_float_too_many[] = { {0, IR_F32, 0}, {4, IR_F32, 0}, {8, IR_F32, 0} };

/* A malformed struct of 8 bytes where two floats claim offset 0 and a third is at 4: every place is covered but one twice. */
static const struct ir_agg_leaf leaves_overlap_covered[] = { {0, IR_F32, 0}, {0, IR_F32, 0}, {4, IR_F32, 0} };

/* A struct of 8 bytes with its only float at offset 4: the first member place has no scalar. */
static const struct ir_agg_leaf leaves_second_float_only[] = { {4, IR_F32, 0} };

/* Two integer leaves under the complex flag, which makes no sense. */
static const struct ir_agg_leaf leaves_two_ints[] = { {0, IR_I32, 0}, {4, IR_I32, 0} };

/* The layouts: size, alignment, leaf count, leaves, flags. */

static const struct ir_agg agg_two_doubles = { 16, 8, 2, leaves_two_doubles, 0, 8 };
static const struct ir_agg agg_two_doubles_aligned16 = { 16, 16, 2, leaves_two_doubles, 0, 16 };
static const struct ir_agg agg_two_floats = { 8, 4, 2, leaves_two_floats, 0, 4 };
static const struct ir_agg agg_one_float = { 4, 4, 1, leaves_one_float, 0, 4 };
static const struct ir_agg agg_one_float_padded16 = { 16, 16, 1, leaves_one_float, 0, 16 };
static const struct ir_agg agg_three_floats = { 12, 4, 3, leaves_three_floats, 0, 4 };
static const struct ir_agg agg_eight_floats = { 32, 4, 8, leaves_eight_floats, 0, 4 };
static const struct ir_agg agg_nine_floats = { 36, 4, 9, leaves_nine_floats, 0, 4 };
static const struct ir_agg agg_four_doubles = { 32, 8, 4, leaves_four_doubles, 0, 8 };
static const struct ir_agg agg_eight_doubles = { 64, 8, 8, leaves_eight_doubles, 0, 8 };
static const struct ir_agg agg_nine_doubles = { 72, 8, 0, NULL, 0, 8 };
static const struct ir_agg agg_int_double = { 16, 8, 2, leaves_int_double, 0, 8 };
static const struct ir_agg agg_float_double = { 16, 8, 2, leaves_float_double, 0, 8 };
static const struct ir_agg agg_two_longs = { 16, 8, 2, leaves_two_longs, 0, 8 };
static const struct ir_agg agg_two_longs_aligned16 = { 16, 16, 2, leaves_two_longs, 0, 16 };
static const struct ir_agg agg_three_longs = { 24, 8, 3, leaves_three_longs, 0, 8 };
static const struct ir_agg agg_three_chars = { 3, 1, 3, leaves_three_chars, 0, 1 };
static const struct ir_agg agg_twelve_bytes = { 12, 1, 0, NULL, 0, 1 };
static const struct ir_agg agg_seventeen_bytes = { 17, 1, 0, NULL, 0, 1 };
static const struct ir_agg agg_hundred_bytes = { 100, 4, 0, NULL, 0, 4 };
static const struct ir_agg agg_union_doubles = { 16, 8, 3, leaves_union_doubles, IR_AGG_UNION, 8 };
static const struct ir_agg agg_union_float_double = { 8, 8, 2, leaves_union_float_double, IR_AGG_UNION, 8 };
static const struct ir_agg agg_union_floats = { 12, 4, 4, leaves_union_floats, IR_AGG_UNION, 4 };
static const struct ir_agg agg_float_gap_float = { 12, 4, 2, leaves_float_gap_float, 0, 4 };
static const struct ir_agg agg_two_extended = { 32, 16, 2, leaves_two_extended, 0, 16 };
static const struct ir_agg agg_misplaced_floats = { 8, 4, 2, leaves_misplaced_floats, 0, 4 };
static const struct ir_agg agg_overlapping_floats = { 8, 4, 2, leaves_overlapping_floats, 0, 4 };
static const struct ir_agg agg_outside_floats = { 8, 4, 2, leaves_outside_floats, 0, 4 };
static const struct ir_agg agg_complex_float = { 8, 4, 2, leaves_two_floats, IR_AGG_COMPLEX, 4 };
static const struct ir_agg agg_complex_double = { 16, 8, 2, leaves_two_doubles, IR_AGG_COMPLEX, 8 };
static const struct ir_agg agg_complex_ints = { 8, 4, 2, leaves_two_ints, IR_AGG_COMPLEX, 4 };
static const struct ir_agg agg_empty = { 0, 1, 0, NULL, 0, 1 };
static const struct ir_agg agg_one_byte = { 1, 1, 0, NULL, 0, 1 };
static const struct ir_agg agg_nine_bytes = { 9, 1, 0, NULL, 0, 1 };
static const struct ir_agg agg_leaves_missing = { 8, 4, 2, NULL, 0, 4 };
static const struct ir_agg agg_size_zero_with_leaf = { 0, 4, 1, leaves_one_float, 0, 4 };
static const struct ir_agg agg_odd_size_float = { 6, 2, 1, leaves_one_float, 0, 2 };
static const struct ir_agg agg_one_float_too_many = { 8, 4, 3, leaves_one_float_too_many, 0, 4 };
static const struct ir_agg agg_overlap_covered = { 8, 4, 3, leaves_overlap_covered, 0, 4 };
static const struct ir_agg agg_second_float_only = { 8, 4, 1, leaves_second_float_only, 0, 4 };
static const struct ir_agg agg_complex_three = { 12, 4, 3, leaves_three_floats, IR_AGG_COMPLEX, 4 };
static const struct ir_agg agg_limit = { (uint64_t)1 << 40, 8, 0, NULL, 0, 8 };
static const struct ir_agg agg_huge = { (uint64_t)1 << 41, 8, 0, NULL, 0, 8 };

/* One register piece as the cases write it. */
struct want_part {
	unsigned reg;
	int is_fpr;
	uint64_t value_offset;
	unsigned size;
};

/*
 * Where one argument or the result is expected to travel: its register pieces,
 * the tail in the parameter save area, the hidden pointer flag and whether a
 * floating point value is also in its doubleword.
 */
struct want_loc {
	unsigned part_count;
	struct want_part parts[8];
	int in_psa;
	uint64_t psa_offset;
	uint64_t psa_size;
	int by_hidden_pointer;
	int also_in_gpr;
};

/*
 * One whole call: its arguments and result type, the prototype state, and
 * what the layout must say.
 */
struct layout_case {
	const char *name;
	unsigned count;
	enum ir_type types[MAX_ARGS];
	const struct ir_agg *aggs[MAX_ARGS];
	unsigned fixed_count;
	int unprototyped;
	enum ir_type ret_type;
	const struct ir_agg *ret_agg;
	struct want_loc args[MAX_ARGS];
	struct want_loc ret;
	unsigned gpr_used;
	unsigned fpr_used;
	uint64_t psa_bytes;
};

/*
 * The calls of the table.
 *
 * The comment above each case gives the doubleword each argument starts at
 * (d), where the algorithm of 2.2.4.1 sends it, and the size of the save
 * area: 8 times the larger of 8 and the doublewords the whole list covers.
 */
static const struct layout_case layout_cases[] = {
	/*
	 * Integers take a doubleword each: d0..d3 are r3..r6, the size of each
	 * piece is the size of the type.
	 */
	{
		"integers", 4,
		{IR_I32, IR_I64, IR_I8, IR_I16}, {NULL, NULL, NULL, NULL},
		4, 0, IR_VOID, NULL,
		{
			{1, {{3, 0, 0, 4}}, 0, 0, 0, 0, 0},
			{1, {{4, 0, 0, 8}}, 0, 0, 0, 0, 0},
			{1, {{5, 0, 0, 1}}, 0, 0, 0, 0, 0},
			{1, {{6, 0, 0, 2}}, 0, 0, 0, 0, 0}
		},
		{0, {{0, 0, 0, 0}}, 0, 0, 0, 0, 0},
		4, 0, 64
	},

	/*
	 * Nine integers: d0..d7 are r3..r10; the ninth is d8, in the save area
	 * at 8 * 8 = 64.  Nine doublewords make the area 72 bytes.
	 */
	{
		"nine integers", 9,
		{IR_I64, IR_I64, IR_I64, IR_I64, IR_I64, IR_I64, IR_I64, IR_I64, IR_I64}, {NULL},
		9, 0, IR_VOID, NULL,
		{
			{1, {{3, 0, 0, 8}}, 0, 0, 0, 0, 0},
			{1, {{4, 0, 0, 8}}, 0, 0, 0, 0, 0},
			{1, {{5, 0, 0, 8}}, 0, 0, 0, 0, 0},
			{1, {{6, 0, 0, 8}}, 0, 0, 0, 0, 0},
			{1, {{7, 0, 0, 8}}, 0, 0, 0, 0, 0},
			{1, {{8, 0, 0, 8}}, 0, 0, 0, 0, 0},
			{1, {{9, 0, 0, 8}}, 0, 0, 0, 0, 0},
			{1, {{10, 0, 0, 8}}, 0, 0, 0, 0, 0},
			{0, {{0, 0, 0, 0}}, 1, 64, 8, 0, 0}
		},
		{0, {{0, 0, 0, 0}}, 0, 0, 0, 0, 0},
		8, 0, 72
	},

	/*
	 * Figure 2.20 of the ABI, with the long double ld (passed as two
	 * separate doubles) written as a struct of two doubles: c d0 r3,
	 * ff d1 f1 (r4 skipped), d d2 r5, ld d3 and d4 f2 f3, s d5 and d6 r8 r9,
	 * gg d7 f4, t d8 and d9 in the save area at 64, e d10 at 80, hh d11 f5.
	 * The list covers 12 doublewords: 96 bytes.
	 */
	{
		"figure 2.20", 9,
		{IR_I32, IR_F64, IR_I32, IR_BLK, IR_BLK, IR_F64, IR_BLK, IR_I32, IR_F64},
		{NULL, NULL, NULL, &agg_two_doubles, &agg_int_double, NULL, &agg_int_double, NULL, NULL},
		9, 0, IR_VOID, NULL,
		{
			{1, {{3, 0, 0, 4}}, 0, 0, 0, 0, 0},
			{1, {{1, 1, 0, 8}}, 0, 0, 0, 0, 0},
			{1, {{5, 0, 0, 4}}, 0, 0, 0, 0, 0},
			{2, {{2, 1, 0, 8}, {3, 1, 8, 8}}, 0, 0, 0, 0, 0},
			{2, {{8, 0, 0, 8}, {9, 0, 8, 8}}, 0, 0, 0, 0, 0},
			{1, {{4, 1, 0, 8}}, 0, 0, 0, 0, 0},
			{0, {{0, 0, 0, 0}}, 1, 64, 16, 0, 0},
			{0, {{0, 0, 0, 0}}, 1, 80, 8, 0, 0},
			{1, {{5, 1, 0, 8}}, 0, 0, 0, 0, 0}
		},
		{0, {{0, 0, 0, 0}}, 0, 0, 0, 0, 0},
		8, 5, 96
	},

	/*
	 * Figure 2.22: a1 f1 (d0), a2 f2 f3 (d1 d2), a3 f4 f5 (d3 d4), a4 f6
	 * (d5), the integer 5 is d6: r9.  Seven doublewords: the minimum area.
	 */
	{
		"figure 2.22", 5,
		{IR_F64, IR_BLK, IR_BLK, IR_F64, IR_I32},
		{NULL, &agg_two_doubles, &agg_two_doubles, NULL, NULL},
		5, 0, IR_VOID, NULL,
		{
			{1, {{1, 1, 0, 8}}, 0, 0, 0, 0, 0},
			{2, {{2, 1, 0, 8}, {3, 1, 8, 8}}, 0, 0, 0, 0, 0},
			{2, {{4, 1, 0, 8}, {5, 1, 8, 8}}, 0, 0, 0, 0, 0},
			{1, {{6, 1, 0, 8}}, 0, 0, 0, 0, 0},
			{1, {{9, 0, 0, 4}}, 0, 0, 0, 0, 0}
		},
		{0, {{0, 0, 0, 0}}, 0, 0, 0, 0, 0},
		7, 6, 64
	},

	/*
	 * Figure 2.23: the arguments of figure 2.22 then two structs of two
	 * floats: a6 f7 f8 in d7 (one doubleword holds both floats), a7 f9 f10
	 * in d8.  Nine doublewords: 72 bytes.
	 */
	{
		"figure 2.23", 7,
		{IR_F64, IR_BLK, IR_BLK, IR_F64, IR_I32, IR_BLK, IR_BLK},
		{NULL, &agg_two_doubles, &agg_two_doubles, NULL, NULL, &agg_two_floats, &agg_two_floats},
		7, 0, IR_VOID, NULL,
		{
			{1, {{1, 1, 0, 8}}, 0, 0, 0, 0, 0},
			{2, {{2, 1, 0, 8}, {3, 1, 8, 8}}, 0, 0, 0, 0, 0},
			{2, {{4, 1, 0, 8}, {5, 1, 8, 8}}, 0, 0, 0, 0, 0},
			{1, {{6, 1, 0, 8}}, 0, 0, 0, 0, 0},
			{1, {{9, 0, 0, 4}}, 0, 0, 0, 0, 0},
			{2, {{7, 1, 0, 4}, {8, 1, 4, 4}}, 0, 0, 0, 0, 0},
			{2, {{9, 1, 0, 4}, {10, 1, 4, 4}}, 0, 0, 0, 0, 0}
		},
		{0, {{0, 0, 0, 0}}, 0, 0, 0, 0, 0},
		8, 10, 72
	},

	/*
	 * Figure 2.24: twelve floats take f1..f12 and d0..d11; the struct of
	 * three floats starts at d12 (offset 96): its first member is f13 and the
	 * doubleword that holds the first two members is stored whole, so the
	 * struct is in the save area at 96 for 16 bytes.  Fourteen doublewords:
	 * 112 bytes.
	 */
	{
		"figure 2.24", 13,
		{IR_F32, IR_F32, IR_F32, IR_F32, IR_F32, IR_F32, IR_F32, IR_F32, IR_F32, IR_F32, IR_F32, IR_F32, IR_BLK},
		{NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, &agg_three_floats},
		13, 0, IR_VOID, NULL,
		{
			{1, {{1, 1, 0, 4}}, 0, 0, 0, 0, 0},
			{1, {{2, 1, 0, 4}}, 0, 0, 0, 0, 0},
			{1, {{3, 1, 0, 4}}, 0, 0, 0, 0, 0},
			{1, {{4, 1, 0, 4}}, 0, 0, 0, 0, 0},
			{1, {{5, 1, 0, 4}}, 0, 0, 0, 0, 0},
			{1, {{6, 1, 0, 4}}, 0, 0, 0, 0, 0},
			{1, {{7, 1, 0, 4}}, 0, 0, 0, 0, 0},
			{1, {{8, 1, 0, 4}}, 0, 0, 0, 0, 0},
			{1, {{9, 1, 0, 4}}, 0, 0, 0, 0, 0},
			{1, {{10, 1, 0, 4}}, 0, 0, 0, 0, 0},
			{1, {{11, 1, 0, 4}}, 0, 0, 0, 0, 0},
			{1, {{12, 1, 0, 4}}, 0, 0, 0, 0, 0},
			{1, {{13, 1, 0, 4}}, 1, 96, 16, 0, 0}
		},
		{0, {{0, 0, 0, 0}}, 0, 0, 0, 0, 0},
		8, 13, 112
	},

	/*
	 * Figure 2.25: eight structs of two floats.  s1..s6 take f1..f12 and
	 * d0..d5.  s7 (d6) gets f13 for its first float and, since its second
	 * float has no register, travels whole in the doubleword: r9.  s8 (d7)
	 * has no register left and is r10.  Eight doublewords: 64 bytes.
	 */
	{
		"figure 2.25", 8,
		{IR_BLK, IR_BLK, IR_BLK, IR_BLK, IR_BLK, IR_BLK, IR_BLK, IR_BLK},
		{&agg_two_floats, &agg_two_floats, &agg_two_floats, &agg_two_floats, &agg_two_floats, &agg_two_floats, &agg_two_floats, &agg_two_floats},
		8, 0, IR_VOID, NULL,
		{
			{2, {{1, 1, 0, 4}, {2, 1, 4, 4}}, 0, 0, 0, 0, 0},
			{2, {{3, 1, 0, 4}, {4, 1, 4, 4}}, 0, 0, 0, 0, 0},
			{2, {{5, 1, 0, 4}, {6, 1, 4, 4}}, 0, 0, 0, 0, 0},
			{2, {{7, 1, 0, 4}, {8, 1, 4, 4}}, 0, 0, 0, 0, 0},
			{2, {{9, 1, 0, 4}, {10, 1, 4, 4}}, 0, 0, 0, 0, 0},
			{2, {{11, 1, 0, 4}, {12, 1, 4, 4}}, 0, 0, 0, 0, 0},
			{2, {{13, 1, 0, 4}, {9, 0, 0, 8}}, 0, 0, 0, 0, 0},
			{1, {{10, 0, 0, 8}}, 0, 0, 0, 0, 0}
		},
		{0, {{0, 0, 0, 0}}, 0, 0, 0, 0, 0},
		8, 13, 64
	},

	/*
	 * Figure 2.26: the eight structs of figure 2.25 and a ninth, which is d8:
	 * the save area at 64.  Nine doublewords: 72 bytes.
	 */
	{
		"figure 2.26", 9,
		{IR_BLK, IR_BLK, IR_BLK, IR_BLK, IR_BLK, IR_BLK, IR_BLK, IR_BLK, IR_BLK},
		{&agg_two_floats, &agg_two_floats, &agg_two_floats, &agg_two_floats, &agg_two_floats, &agg_two_floats, &agg_two_floats, &agg_two_floats, &agg_two_floats},
		9, 0, IR_VOID, NULL,
		{
			{2, {{1, 1, 0, 4}, {2, 1, 4, 4}}, 0, 0, 0, 0, 0},
			{2, {{3, 1, 0, 4}, {4, 1, 4, 4}}, 0, 0, 0, 0, 0},
			{2, {{5, 1, 0, 4}, {6, 1, 4, 4}}, 0, 0, 0, 0, 0},
			{2, {{7, 1, 0, 4}, {8, 1, 4, 4}}, 0, 0, 0, 0, 0},
			{2, {{9, 1, 0, 4}, {10, 1, 4, 4}}, 0, 0, 0, 0, 0},
			{2, {{11, 1, 0, 4}, {12, 1, 4, 4}}, 0, 0, 0, 0, 0},
			{2, {{13, 1, 0, 4}, {9, 0, 0, 8}}, 0, 0, 0, 0, 0},
			{1, {{10, 0, 0, 8}}, 0, 0, 0, 0, 0},
			{0, {{0, 0, 0, 0}}, 1, 64, 8, 0, 0}
		},
		{0, {{0, 0, 0, 0}}, 0, 0, 0, 0, 0},
		8, 13, 72
	},

	/*
	 * Homogeneous aggregates after an integer: the int is d0 (r3); four
	 * doubles are f1..f4 and d1..d4.  Five doublewords: the minimum area.
	 */
	{
		"four doubles", 2,
		{IR_I32, IR_BLK}, {NULL, &agg_four_doubles},
		2, 0, IR_VOID, NULL,
		{
			{1, {{3, 0, 0, 4}}, 0, 0, 0, 0, 0},
			{4, {{1, 1, 0, 8}, {2, 1, 8, 8}, {3, 1, 16, 8}, {4, 1, 24, 8}}, 0, 0, 0, 0, 0}
		},
		{0, {{0, 0, 0, 0}}, 0, 0, 0, 0, 0},
		5, 4, 64
	},

	/*
	 * Eight doubles are the most a homogeneous aggregate has: f1..f8 and d0..d7.
	 */
	{
		"eight doubles", 1,
		{IR_BLK}, {&agg_eight_doubles},
		1, 0, IR_VOID, NULL,
		{
			{8, {{1, 1, 0, 8}, {2, 1, 8, 8}, {3, 1, 16, 8}, {4, 1, 24, 8}, {5, 1, 32, 8}, {6, 1, 40, 8}, {7, 1, 48, 8}, {8, 1, 56, 8}}, 0, 0, 0, 0, 0}
		},
		{0, {{0, 0, 0, 0}}, 0, 0, 0, 0, 0},
		8, 8, 64
	},

	/*
	 * Eight floats are 32 bytes, four doublewords: f1..f8 and d0..d3.
	 */
	{
		"eight floats", 1,
		{IR_BLK}, {&agg_eight_floats},
		1, 0, IR_VOID, NULL,
		{
			{8, {{1, 1, 0, 4}, {2, 1, 4, 4}, {3, 1, 8, 4}, {4, 1, 12, 4}, {5, 1, 16, 4}, {6, 1, 20, 4}, {7, 1, 24, 4}, {8, 1, 28, 4}}, 0, 0, 0, 0, 0}
		},
		{0, {{0, 0, 0, 0}}, 0, 0, 0, 0, 0},
		4, 8, 64
	},

	/*
	 * Nine floats have more than eight members: not homogeneous.  They are
	 * 36 bytes, five doublewords r3..r7 with the last holding 4 bytes from
	 * its most significant end, and the next int is d5: r8.
	 */
	{
		"nine floats", 2,
		{IR_BLK, IR_I32}, {&agg_nine_floats, NULL},
		2, 0, IR_VOID, NULL,
		{
			{5, {{3, 0, 0, 8}, {4, 0, 8, 8}, {5, 0, 16, 8}, {6, 0, 24, 8}, {7, 0, 32, 4}}, 0, 0, 0, 0, 0},
			{1, {{8, 0, 0, 4}}, 0, 0, 0, 0, 0}
		},
		{0, {{0, 0, 0, 0}}, 0, 0, 0, 0, 0},
		6, 0, 64
	},

	/*
	 * Nine doubles (72 bytes, no leaves are recorded beyond 64 bytes) are in
	 * eight registers and one doubleword of the save area at 64: nine
	 * doublewords, 72 bytes.
	 */
	{
		"nine doubles", 1,
		{IR_BLK}, {&agg_nine_doubles},
		1, 0, IR_VOID, NULL,
		{
			{8, {{3, 0, 0, 8}, {4, 0, 8, 8}, {5, 0, 16, 8}, {6, 0, 24, 8}, {7, 0, 32, 8}, {8, 0, 40, 8}, {9, 0, 48, 8}, {10, 0, 56, 8}}, 1, 64, 8, 0, 0}
		},
		{0, {{0, 0, 0, 0}}, 0, 0, 0, 0, 0},
		8, 0, 72
	},

	/*
	 * A float and a double are not like members: the struct is two
	 * doublewords of general registers r3 r4.
	 */
	{
		"float and double", 1,
		{IR_BLK}, {&agg_float_double},
		1, 0, IR_VOID, NULL,
		{
			{2, {{3, 0, 0, 8}, {4, 0, 8, 8}}, 0, 0, 0, 0, 0}
		},
		{0, {{0, 0, 0, 0}}, 0, 0, 0, 0, 0},
		2, 0, 64
	},

	/*
	 * A union of a double and an array of two doubles is homogeneous with the
	 * members of its largest alternative: f1 f2.
	 */
	{
		"union of doubles", 1,
		{IR_BLK}, {&agg_union_doubles},
		1, 0, IR_VOID, NULL,
		{
			{2, {{1, 1, 0, 8}, {2, 1, 8, 8}}, 0, 0, 0, 0, 0}
		},
		{0, {{0, 0, 0, 0}}, 0, 0, 0, 0, 0},
		2, 2, 64
	},

	/*
	 * A union of a float and a double is not homogeneous: one doubleword, r3.
	 */
	{
		"union of float and double", 1,
		{IR_BLK}, {&agg_union_float_double},
		1, 0, IR_VOID, NULL,
		{
			{1, {{3, 0, 0, 8}}, 0, 0, 0, 0, 0}
		},
		{0, {{0, 0, 0, 0}}, 0, 0, 0, 0, 0},
		1, 0, 64
	},

	/*
	 * A union of a float and an array of three floats is three members:
	 * f1 f2 f3 and two doublewords.
	 */
	{
		"union of floats", 1,
		{IR_BLK}, {&agg_union_floats},
		1, 0, IR_VOID, NULL,
		{
			{3, {{1, 1, 0, 4}, {2, 1, 4, 4}, {3, 1, 8, 4}}, 0, 0, 0, 0, 0}
		},
		{0, {{0, 0, 0, 0}}, 0, 0, 0, 0, 0},
		2, 3, 64
	},

	/*
	 * Two floats with a gap between them are not homogeneous (padding is not
	 * allowed): 12 bytes in r3 and the first half of r4's doubleword.
	 */
	{
		"floats with a gap", 1,
		{IR_BLK}, {&agg_float_gap_float},
		1, 0, IR_VOID, NULL,
		{
			{2, {{3, 0, 0, 8}, {4, 0, 8, 4}}, 0, 0, 0, 0, 0}
		},
		{0, {{0, 0, 0, 0}}, 0, 0, 0, 0, 0},
		2, 0, 64
	},

	/*
	 * A struct of one float is one member: f1, and its doubleword d0 is
	 * skipped.
	 */
	{
		"one float struct", 2,
		{IR_BLK, IR_I32}, {&agg_one_float, NULL},
		2, 0, IR_VOID, NULL,
		{
			{1, {{1, 1, 0, 4}}, 0, 0, 0, 0, 0},
			{1, {{4, 0, 0, 4}}, 0, 0, 0, 0, 0}
		},
		{0, {{0, 0, 0, 0}}, 0, 0, 0, 0, 0},
		2, 1, 64
	},

	/*
	 * Not enough floating point registers for four doubles: after eleven
	 * doubles (f1..f11, d0..d10) the struct is d11..d14.  Its first two
	 * members are f12 and f13, so d11 and d12 are skipped, and the other two
	 * doublewords (d13, d14) are in the save area at 104.  Fifteen
	 * doublewords: 120 bytes.
	 */
	{
		"four doubles, two registers", 12,
		{IR_F64, IR_F64, IR_F64, IR_F64, IR_F64, IR_F64, IR_F64, IR_F64, IR_F64, IR_F64, IR_F64, IR_BLK},
		{NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, &agg_four_doubles},
		12, 0, IR_VOID, NULL,
		{
			{1, {{1, 1, 0, 8}}, 0, 0, 0, 0, 0},
			{1, {{2, 1, 0, 8}}, 0, 0, 0, 0, 0},
			{1, {{3, 1, 0, 8}}, 0, 0, 0, 0, 0},
			{1, {{4, 1, 0, 8}}, 0, 0, 0, 0, 0},
			{1, {{5, 1, 0, 8}}, 0, 0, 0, 0, 0},
			{1, {{6, 1, 0, 8}}, 0, 0, 0, 0, 0},
			{1, {{7, 1, 0, 8}}, 0, 0, 0, 0, 0},
			{1, {{8, 1, 0, 8}}, 0, 0, 0, 0, 0},
			{1, {{9, 1, 0, 8}}, 0, 0, 0, 0, 0},
			{1, {{10, 1, 0, 8}}, 0, 0, 0, 0, 0},
			{1, {{11, 1, 0, 8}}, 0, 0, 0, 0, 0},
			{2, {{12, 1, 0, 8}, {13, 1, 8, 8}}, 1, 104, 16, 0, 0}
		},
		{0, {{0, 0, 0, 0}}, 0, 0, 0, 0, 0},
		8, 13, 120
	},

	/*
	 * Three floats with two registers left: after eleven floats (f1..f11,
	 * d0..d10) the struct is d11 and d12.  Its first two members fill
	 * d11 wholly (f12 f13), so d11 is skipped, and the third member is in
	 * the doubleword d12, in the save area at 96.  Thirteen doublewords:
	 * 104 bytes.
	 */
	{
		"three floats, two registers", 12,
		{IR_F32, IR_F32, IR_F32, IR_F32, IR_F32, IR_F32, IR_F32, IR_F32, IR_F32, IR_F32, IR_F32, IR_BLK},
		{NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, &agg_three_floats},
		12, 0, IR_VOID, NULL,
		{
			{1, {{1, 1, 0, 4}}, 0, 0, 0, 0, 0},
			{1, {{2, 1, 0, 4}}, 0, 0, 0, 0, 0},
			{1, {{3, 1, 0, 4}}, 0, 0, 0, 0, 0},
			{1, {{4, 1, 0, 4}}, 0, 0, 0, 0, 0},
			{1, {{5, 1, 0, 4}}, 0, 0, 0, 0, 0},
			{1, {{6, 1, 0, 4}}, 0, 0, 0, 0, 0},
			{1, {{7, 1, 0, 4}}, 0, 0, 0, 0, 0},
			{1, {{8, 1, 0, 4}}, 0, 0, 0, 0, 0},
			{1, {{9, 1, 0, 4}}, 0, 0, 0, 0, 0},
			{1, {{10, 1, 0, 4}}, 0, 0, 0, 0, 0},
			{1, {{11, 1, 0, 4}}, 0, 0, 0, 0, 0},
			{2, {{12, 1, 0, 4}, {13, 1, 4, 4}}, 1, 96, 8, 0, 0}
		},
		{0, {{0, 0, 0, 0}}, 0, 0, 0, 0, 0},
		8, 13, 104
	},

	/*
	 * Floating point registers with no general register left: eight integers
	 * are d0..d7, a struct of three floats is f1 f2 f3 and d8 d9, which have
	 * no storage to skip beyond the list: nothing is in the save area.  Ten
	 * doublewords: 80 bytes.
	 */
	{
		"three floats after eight integers", 9,
		{IR_I64, IR_I64, IR_I64, IR_I64, IR_I64, IR_I64, IR_I64, IR_I64, IR_BLK},
		{NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, &agg_three_floats},
		9, 0, IR_VOID, NULL,
		{
			{1, {{3, 0, 0, 8}}, 0, 0, 0, 0, 0},
			{1, {{4, 0, 0, 8}}, 0, 0, 0, 0, 0},
			{1, {{5, 0, 0, 8}}, 0, 0, 0, 0, 0},
			{1, {{6, 0, 0, 8}}, 0, 0, 0, 0, 0},
			{1, {{7, 0, 0, 8}}, 0, 0, 0, 0, 0},
			{1, {{8, 0, 0, 8}}, 0, 0, 0, 0, 0},
			{1, {{9, 0, 0, 8}}, 0, 0, 0, 0, 0},
			{1, {{10, 0, 0, 8}}, 0, 0, 0, 0, 0},
			{3, {{1, 1, 0, 4}, {2, 1, 4, 4}, {3, 1, 8, 4}}, 0, 0, 0, 0, 0}
		},
		{0, {{0, 0, 0, 0}}, 0, 0, 0, 0, 0},
		8, 3, 80
	},

	/*
	 * Structs in general registers: an int (d0, r3) then 16 bytes of two
	 * longs: d1 d2, r4 r5.
	 */
	{
		"two longs", 2,
		{IR_I32, IR_BLK}, {NULL, &agg_two_longs},
		2, 0, IR_VOID, NULL,
		{
			{1, {{3, 0, 0, 4}}, 0, 0, 0, 0, 0},
			{2, {{4, 0, 0, 8}, {5, 0, 8, 8}}, 0, 0, 0, 0, 0}
		},
		{0, {{0, 0, 0, 0}}, 0, 0, 0, 0, 0},
		3, 0, 64
	},

	/*
	 * A struct of three bytes is smaller than a doubleword and takes one,
	 * the 3 bytes in its least significant end; the next int is d2: r5.
	 */
	{
		"three bytes", 3,
		{IR_I32, IR_BLK, IR_I32}, {NULL, &agg_three_chars, NULL},
		3, 0, IR_VOID, NULL,
		{
			{1, {{3, 0, 0, 4}}, 0, 0, 0, 0, 0},
			{1, {{4, 0, 0, 3}}, 0, 0, 0, 0, 0},
			{1, {{5, 0, 0, 4}}, 0, 0, 0, 0, 0}
		},
		{0, {{0, 0, 0, 0}}, 0, 0, 0, 0, 0},
		3, 0, 64
	},

	/*
	 * Twelve bytes are two doublewords, the second holding 4 bytes from its
	 * most significant end: r3 r4; the next int is d2: r5.
	 */
	{
		"twelve bytes", 2,
		{IR_BLK, IR_I32}, {&agg_twelve_bytes, NULL},
		2, 0, IR_VOID, NULL,
		{
			{2, {{3, 0, 0, 8}, {4, 0, 8, 4}}, 0, 0, 0, 0, 0},
			{1, {{5, 0, 0, 4}}, 0, 0, 0, 0, 0}
		},
		{0, {{0, 0, 0, 0}}, 0, 0, 0, 0, 0},
		3, 0, 64
	},

	/*
	 * A struct of 24 bytes after seven integers: d7 is r10 and the other two
	 * doublewords are in the save area at 64 for 16 bytes.  Ten
	 * doublewords: 80 bytes.
	 */
	{
		"struct split between r10 and the save area", 8,
		{IR_I64, IR_I64, IR_I64, IR_I64, IR_I64, IR_I64, IR_I64, IR_BLK},
		{NULL, NULL, NULL, NULL, NULL, NULL, NULL, &agg_three_longs},
		8, 0, IR_VOID, NULL,
		{
			{1, {{3, 0, 0, 8}}, 0, 0, 0, 0, 0},
			{1, {{4, 0, 0, 8}}, 0, 0, 0, 0, 0},
			{1, {{5, 0, 0, 8}}, 0, 0, 0, 0, 0},
			{1, {{6, 0, 0, 8}}, 0, 0, 0, 0, 0},
			{1, {{7, 0, 0, 8}}, 0, 0, 0, 0, 0},
			{1, {{8, 0, 0, 8}}, 0, 0, 0, 0, 0},
			{1, {{9, 0, 0, 8}}, 0, 0, 0, 0, 0},
			{1, {{10, 0, 0, 8}}, 1, 64, 16, 0, 0}
		},
		{0, {{0, 0, 0, 0}}, 0, 0, 0, 0, 0},
		8, 0, 80
	},

	/*
	 * 100 bytes are 13 doublewords (the last holds 4 bytes): d0..d7 are
	 * r3..r10 and five doublewords are in the save area at 64 for 40
	 * bytes.  The area is 104 bytes.
	 */
	{
		"hundred bytes", 1,
		{IR_BLK}, {&agg_hundred_bytes},
		1, 0, IR_VOID, NULL,
		{
			{8, {{3, 0, 0, 8}, {4, 0, 8, 8}, {5, 0, 16, 8}, {6, 0, 24, 8}, {7, 0, 32, 8}, {8, 0, 40, 8}, {9, 0, 48, 8}, {10, 0, 56, 8}}, 1, 64, 40, 0, 0}
		},
		{0, {{0, 0, 0, 0}}, 0, 0, 0, 0, 0},
		8, 0, 104
	},

	/*
	 * A struct aligned to 16 bytes starts at an even doubleword so that its
	 * place in the list is a multiple of 16: after an int (d0) the odd d1 is
	 * skipped and the struct is d2 d3: r5 r6.
	 */
	{
		"aligned struct after an int", 2,
		{IR_I32, IR_BLK}, {NULL, &agg_two_longs_aligned16},
		2, 0, IR_VOID, NULL,
		{
			{1, {{3, 0, 0, 4}}, 0, 0, 0, 0, 0},
			{2, {{5, 0, 0, 8}, {6, 0, 8, 8}}, 0, 0, 0, 0, 0}
		},
		{0, {{0, 0, 0, 0}}, 0, 0, 0, 0, 0},
		4, 0, 64
	},

	/*
	 * After two ints the aligned struct is already on an even doubleword
	 * (d2): nothing is skipped.
	 */
	{
		"aligned struct on an even doubleword", 3,
		{IR_I32, IR_I32, IR_BLK}, {NULL, NULL, &agg_two_longs_aligned16},
		3, 0, IR_VOID, NULL,
		{
			{1, {{3, 0, 0, 4}}, 0, 0, 0, 0, 0},
			{1, {{4, 0, 0, 4}}, 0, 0, 0, 0, 0},
			{2, {{5, 0, 0, 8}, {6, 0, 8, 8}}, 0, 0, 0, 0, 0}
		},
		{0, {{0, 0, 0, 0}}, 0, 0, 0, 0, 0},
		4, 0, 64
	},

	/*
	 * After seven integers the next doubleword d7 is odd and is skipped: the
	 * aligned struct is d8 d9, in the save area at 64 (a multiple of 16).
	 * Ten doublewords: 80 bytes.
	 */
	{
		"aligned struct in the save area", 8,
		{IR_I64, IR_I64, IR_I64, IR_I64, IR_I64, IR_I64, IR_I64, IR_BLK},
		{NULL, NULL, NULL, NULL, NULL, NULL, NULL, &agg_two_longs_aligned16},
		8, 0, IR_VOID, NULL,
		{
			{1, {{3, 0, 0, 8}}, 0, 0, 0, 0, 0},
			{1, {{4, 0, 0, 8}}, 0, 0, 0, 0, 0},
			{1, {{5, 0, 0, 8}}, 0, 0, 0, 0, 0},
			{1, {{6, 0, 0, 8}}, 0, 0, 0, 0, 0},
			{1, {{7, 0, 0, 8}}, 0, 0, 0, 0, 0},
			{1, {{8, 0, 0, 8}}, 0, 0, 0, 0, 0},
			{1, {{9, 0, 0, 8}}, 0, 0, 0, 0, 0},
			{0, {{0, 0, 0, 0}}, 1, 64, 16, 0, 0}
		},
		{0, {{0, 0, 0, 0}}, 0, 0, 0, 0, 0},
		8, 0, 80
	},

	/*
	 * A homogeneous aggregate aligned to 16 bytes is aligned like its
	 * members (8 bytes): no doubleword is skipped.  An int is d0 (r3), the
	 * struct is f1 f2 and d1 d2, the next int is d3: r6.
	 */
	{
		"aligned homogeneous struct", 3,
		{IR_I32, IR_BLK, IR_I32}, {NULL, &agg_two_doubles_aligned16, NULL},
		3, 0, IR_VOID, NULL,
		{
			{1, {{3, 0, 0, 4}}, 0, 0, 0, 0, 0},
			{2, {{1, 1, 0, 8}, {2, 1, 8, 8}}, 0, 0, 0, 0, 0},
			{1, {{6, 0, 0, 4}}, 0, 0, 0, 0, 0}
		},
		{0, {{0, 0, 0, 0}}, 0, 0, 0, 0, 0},
		4, 2, 64
	},

	/*
	 * A struct of one float aligned to 16 bytes has 16 bytes and one float:
	 * padding is not allowed in a homogeneous aggregate, so it is an
	 * ordinary aligned struct: after an int, d2 d3: r5 r6.
	 */
	{
		"padded float struct", 2,
		{IR_I32, IR_BLK}, {NULL, &agg_one_float_padded16},
		2, 0, IR_VOID, NULL,
		{
			{1, {{3, 0, 0, 4}}, 0, 0, 0, 0, 0},
			{2, {{5, 0, 0, 8}, {6, 0, 8, 8}}, 0, 0, 0, 0, 0}
		},
		{0, {{0, 0, 0, 0}}, 0, 0, 0, 0, 0},
		4, 0, 64
	},

	/*
	 * Structs with no member take no doubleword: the int after the empty
	 * struct is d1, r4.
	 */
	{
		"empty struct", 3,
		{IR_I32, IR_BLK, IR_I32}, {NULL, &agg_empty, NULL},
		3, 0, IR_VOID, NULL,
		{
			{1, {{3, 0, 0, 4}}, 0, 0, 0, 0, 0},
			{0, {{0, 0, 0, 0}}, 0, 0, 0, 0, 0},
			{1, {{4, 0, 0, 4}}, 0, 0, 0, 0, 0}
		},
		{0, {{0, 0, 0, 0}}, 0, 0, 0, 0, 0},
		2, 0, 64
	},

	/*
	 * A struct of two extended floating point values is not homogeneous on
	 * this target (long double is binary64, so the leaf types are not
	 * floating point types it has): 32 bytes in four doublewords r3..r6.
	 */
	{
		"extended leaves", 1,
		{IR_BLK}, {&agg_two_extended},
		1, 0, IR_VOID, NULL,
		{
			{4, {{3, 0, 0, 8}, {4, 0, 8, 8}, {5, 0, 16, 8}, {6, 0, 24, 8}}, 0, 0, 0, 0, 0}
		},
		{0, {{0, 0, 0, 0}}, 0, 0, 0, 0, 0},
		4, 0, 64
	},

	/*
	 * Floating point values with no register left: after seven structs of two
	 * floats (figure 2.25's s1..s7, which use f1..f13 and d0..d6) a float is
	 * d7: r10 (the least significant word), and the next float is d8: the
	 * save area at 64.  Nine doublewords: 72 bytes.
	 */
	{
		"floats after the registers ran out", 9,
		{IR_BLK, IR_BLK, IR_BLK, IR_BLK, IR_BLK, IR_BLK, IR_BLK, IR_F32, IR_F32},
		{&agg_two_floats, &agg_two_floats, &agg_two_floats, &agg_two_floats, &agg_two_floats, &agg_two_floats, &agg_two_floats, NULL, NULL},
		9, 0, IR_VOID, NULL,
		{
			{2, {{1, 1, 0, 4}, {2, 1, 4, 4}}, 0, 0, 0, 0, 0},
			{2, {{3, 1, 0, 4}, {4, 1, 4, 4}}, 0, 0, 0, 0, 0},
			{2, {{5, 1, 0, 4}, {6, 1, 4, 4}}, 0, 0, 0, 0, 0},
			{2, {{7, 1, 0, 4}, {8, 1, 4, 4}}, 0, 0, 0, 0, 0},
			{2, {{9, 1, 0, 4}, {10, 1, 4, 4}}, 0, 0, 0, 0, 0},
			{2, {{11, 1, 0, 4}, {12, 1, 4, 4}}, 0, 0, 0, 0, 0},
			{2, {{13, 1, 0, 4}, {9, 0, 0, 8}}, 0, 0, 0, 0, 0},
			{1, {{10, 0, 0, 4}}, 0, 0, 0, 0, 0},
			{0, {{0, 0, 0, 0}}, 1, 64, 8, 0, 0}
		},
		{0, {{0, 0, 0, 0}}, 0, 0, 0, 0, 0},
		8, 13, 72
	},

	/*
	 * A float, an int and a double: f1 (d0), r4 (d1), f2 (d2).
	 */
	{
		"float int double", 3,
		{IR_F32, IR_I32, IR_F64}, {NULL, NULL, NULL},
		3, 0, IR_VOID, NULL,
		{
			{1, {{1, 1, 0, 4}}, 0, 0, 0, 0, 0},
			{1, {{4, 0, 0, 4}}, 0, 0, 0, 0, 0},
			{1, {{2, 1, 0, 8}}, 0, 0, 0, 0, 0}
		},
		{0, {{0, 0, 0, 0}}, 0, 0, 0, 0, 0},
		3, 2, 64
	},

	/*
	 * A complex float is two separate floats: f1 f2 and d1 d2 after an int
	 * (d0); the next int is d3: r6.
	 */
	{
		"complex float", 3,
		{IR_I32, IR_BLK, IR_I32}, {NULL, &agg_complex_float, NULL},
		3, 0, IR_VOID, NULL,
		{
			{1, {{3, 0, 0, 4}}, 0, 0, 0, 0, 0},
			{2, {{1, 1, 0, 4}, {2, 1, 4, 4}}, 0, 0, 0, 0, 0},
			{1, {{6, 0, 0, 4}}, 0, 0, 0, 0, 0}
		},
		{0, {{0, 0, 0, 0}}, 0, 0, 0, 0, 0},
		4, 2, 64
	},

	/*
	 * A complex double is two doubles: f1 f2, d0 d1.
	 */
	{
		"complex double", 1,
		{IR_BLK}, {&agg_complex_double},
		1, 0, IR_VOID, NULL,
		{
			{2, {{1, 1, 0, 8}, {2, 1, 8, 8}}, 0, 0, 0, 0, 0}
		},
		{0, {{0, 0, 0, 0}}, 0, 0, 0, 0, 0},
		2, 2, 64
	},

	/*
	 * A complex double after twelve doubles: the real part is f13 (d12), the
	 * imaginary part has no register and is d13, in the save area at 104.
	 * Fourteen doublewords: 112 bytes.
	 */
	{
		"complex double, one register", 13,
		{IR_F64, IR_F64, IR_F64, IR_F64, IR_F64, IR_F64, IR_F64, IR_F64, IR_F64, IR_F64, IR_F64, IR_F64, IR_BLK},
		{NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, &agg_complex_double},
		13, 0, IR_VOID, NULL,
		{
			{1, {{1, 1, 0, 8}}, 0, 0, 0, 0, 0},
			{1, {{2, 1, 0, 8}}, 0, 0, 0, 0, 0},
			{1, {{3, 1, 0, 8}}, 0, 0, 0, 0, 0},
			{1, {{4, 1, 0, 8}}, 0, 0, 0, 0, 0},
			{1, {{5, 1, 0, 8}}, 0, 0, 0, 0, 0},
			{1, {{6, 1, 0, 8}}, 0, 0, 0, 0, 0},
			{1, {{7, 1, 0, 8}}, 0, 0, 0, 0, 0},
			{1, {{8, 1, 0, 8}}, 0, 0, 0, 0, 0},
			{1, {{9, 1, 0, 8}}, 0, 0, 0, 0, 0},
			{1, {{10, 1, 0, 8}}, 0, 0, 0, 0, 0},
			{1, {{11, 1, 0, 8}}, 0, 0, 0, 0, 0},
			{1, {{12, 1, 0, 8}}, 0, 0, 0, 0, 0},
			{1, {{13, 1, 0, 8}}, 1, 104, 8, 0, 0}
		},
		{0, {{0, 0, 0, 0}}, 0, 0, 0, 0, 0},
		8, 13, 112
	},

	/*
	 * Unnamed arguments of a variadic call (one named int): floating point
	 * values are in the list only, the floating point registers are not used.
	 * d1 d2 are r4 r5 for the doubles and d3 is r6 for the int.
	 */
	{
		"variadic doubles", 4,
		{IR_I32, IR_F64, IR_F64, IR_I32}, {NULL, NULL, NULL, NULL},
		1, 0, IR_VOID, NULL,
		{
			{1, {{3, 0, 0, 4}}, 0, 0, 0, 0, 0},
			{1, {{4, 0, 0, 8}}, 0, 0, 0, 0, 0},
			{1, {{5, 0, 0, 8}}, 0, 0, 0, 0, 0},
			{1, {{6, 0, 0, 4}}, 0, 0, 0, 0, 0}
		},
		{0, {{0, 0, 0, 0}}, 0, 0, 0, 0, 0},
		4, 0, 64
	},

	/*
	 * Unnamed aggregates, even homogeneous ones, are doublewords of the list:
	 * two doubles d1 d2 (r4 r5), two floats d3 (r6, both floats in the one
	 * doubleword), the next int d4 (r7).
	 */
	{
		"variadic aggregates", 4,
		{IR_I32, IR_BLK, IR_BLK, IR_I32}, {NULL, &agg_two_doubles, &agg_two_floats, NULL},
		1, 0, IR_VOID, NULL,
		{
			{1, {{3, 0, 0, 4}}, 0, 0, 0, 0, 0},
			{2, {{4, 0, 0, 8}, {5, 0, 8, 8}}, 0, 0, 0, 0, 0},
			{1, {{6, 0, 0, 8}}, 0, 0, 0, 0, 0},
			{1, {{7, 0, 0, 4}}, 0, 0, 0, 0, 0}
		},
		{0, {{0, 0, 0, 0}}, 0, 0, 0, 0, 0},
		5, 0, 64
	},

	/*
	 * A named float then an unnamed double: f1 (d0) and r4 (d1).
	 */
	{
		"named float then variadic double", 2,
		{IR_F32, IR_F64}, {NULL, NULL},
		1, 0, IR_VOID, NULL,
		{
			{1, {{1, 1, 0, 4}}, 0, 0, 0, 0, 0},
			{1, {{4, 0, 0, 8}}, 0, 0, 0, 0, 0}
		},
		{0, {{0, 0, 0, 0}}, 0, 0, 0, 0, 0},
		2, 1, 64
	},

	/*
	 * An unnamed complex float: two floats, each in a doubleword of its own
	 * and in no floating point register: d1 d2 are r4 r5 (the least
	 * significant word of each); the next int is d3: r6.
	 */
	{
		"variadic complex float", 3,
		{IR_I32, IR_BLK, IR_I32}, {NULL, &agg_complex_float, NULL},
		1, 0, IR_VOID, NULL,
		{
			{1, {{3, 0, 0, 4}}, 0, 0, 0, 0, 0},
			{2, {{4, 0, 0, 4}, {5, 0, 4, 4}}, 0, 0, 0, 0, 0},
			{1, {{6, 0, 0, 4}}, 0, 0, 0, 0, 0}
		},
		{0, {{0, 0, 0, 0}}, 0, 0, 0, 0, 0},
		4, 0, 64
	},

	/*
	 * Figure 2.20 with no prototype (the note under the figure), the long
	 * double ld written as two doubles: ff is f1 and also r4, ld is f2 f3
	 * and also r6 r7, gg is f4 and also r10, hh is f5 and also stored in the
	 * save area at 88 (d11).  The integers and structs are as in the
	 * prototyped case.
	 */
	{
		"figure 2.20, no prototype", 10,
		{IR_I32, IR_F64, IR_I32, IR_F64, IR_F64, IR_BLK, IR_F64, IR_BLK, IR_I32, IR_F64},
		{NULL, NULL, NULL, NULL, NULL, &agg_int_double, NULL, &agg_int_double, NULL, NULL},
		0, 1, IR_VOID, NULL,
		{
			{1, {{3, 0, 0, 4}}, 0, 0, 0, 0, 0},
			{2, {{1, 1, 0, 8}, {4, 0, 0, 8}}, 0, 0, 0, 0, 1},
			{1, {{5, 0, 0, 4}}, 0, 0, 0, 0, 0},
			{2, {{2, 1, 0, 8}, {6, 0, 0, 8}}, 0, 0, 0, 0, 1},
			{2, {{3, 1, 0, 8}, {7, 0, 0, 8}}, 0, 0, 0, 0, 1},
			{2, {{8, 0, 0, 8}, {9, 0, 8, 8}}, 0, 0, 0, 0, 0},
			{2, {{4, 1, 0, 8}, {10, 0, 0, 8}}, 0, 0, 0, 0, 1},
			{0, {{0, 0, 0, 0}}, 1, 64, 16, 0, 0},
			{0, {{0, 0, 0, 0}}, 1, 80, 8, 0, 0},
			{1, {{5, 1, 0, 8}}, 1, 88, 8, 0, 1}
		},
		{0, {{0, 0, 0, 0}}, 0, 0, 0, 0, 0},
		8, 5, 96
	},

	/*
	 * The hidden pointer of an aggregate result is d0 (r3): the int is d1
	 * (r4), the double is f1 and d2.  Three doublewords: the minimum area.
	 */
	{
		"hidden pointer shifts the arguments", 2,
		{IR_I32, IR_F64}, {NULL, NULL},
		2, 0, IR_BLK, &agg_three_longs,
		{
			{1, {{4, 0, 0, 4}}, 0, 0, 0, 0, 0},
			{1, {{1, 1, 0, 8}}, 0, 0, 0, 0, 0}
		},
		{1, {{3, 0, 0, 8}}, 0, 0, 0, 1, 0},
		3, 1, 64
	},

	/*
	 * An aggregate argument after the hidden pointer: d1 d2 are r4 r5.
	 */
	{
		"hidden pointer and a struct", 1,
		{IR_BLK}, {&agg_two_longs},
		1, 0, IR_BLK, &agg_seventeen_bytes,
		{
			{2, {{4, 0, 0, 8}, {5, 0, 8, 8}}, 0, 0, 0, 0, 0}
		},
		{1, {{3, 0, 0, 8}}, 0, 0, 0, 1, 0},
		3, 0, 64
	},

	/*
	 * With the hidden pointer, eight integers are d1..d8: r4..r10 for the
	 * first seven and the save area at 64 for the eighth.  Nine doublewords:
	 * 72 bytes.
	 */
	{
		"hidden pointer and eight integers", 8,
		{IR_I64, IR_I64, IR_I64, IR_I64, IR_I64, IR_I64, IR_I64, IR_I64}, {NULL},
		8, 0, IR_BLK, &agg_three_longs,
		{
			{1, {{4, 0, 0, 8}}, 0, 0, 0, 0, 0},
			{1, {{5, 0, 0, 8}}, 0, 0, 0, 0, 0},
			{1, {{6, 0, 0, 8}}, 0, 0, 0, 0, 0},
			{1, {{7, 0, 0, 8}}, 0, 0, 0, 0, 0},
			{1, {{8, 0, 0, 8}}, 0, 0, 0, 0, 0},
			{1, {{9, 0, 0, 8}}, 0, 0, 0, 0, 0},
			{1, {{10, 0, 0, 8}}, 0, 0, 0, 0, 0},
			{0, {{0, 0, 0, 0}}, 1, 64, 8, 0, 0}
		},
		{1, {{3, 0, 0, 8}}, 0, 0, 0, 1, 0},
		8, 0, 72
	},

	/*
	 * A call with no argument reserves no save area, whatever it returns;
	 * the hidden pointer still takes r3.
	 */
	{
		"no arguments, hidden pointer", 0,
		{IR_VOID}, {NULL},
		0, 0, IR_BLK, &agg_three_longs,
		{{0, {{0, 0, 0, 0}}, 0, 0, 0, 0, 0}},
		{1, {{3, 0, 0, 8}}, 0, 0, 0, 1, 0},
		1, 0, 0
	},

	/*
	 * Sizes that are one over a multiple of eight take a doubleword more than
	 * the multiple: one byte is d0 (r3, the byte in the least significant
	 * end) and nine bytes are d1 d2 (r4 and r5, the last holding one byte
	 * from its most significant end).
	 */
	{
		"one byte and nine bytes", 2,
		{IR_BLK, IR_BLK}, {&agg_one_byte, &agg_nine_bytes},
		2, 0, IR_VOID, NULL,
		{
			{1, {{3, 0, 0, 1}}, 0, 0, 0, 0, 0},
			{2, {{4, 0, 0, 8}, {5, 0, 8, 1}}, 0, 0, 0, 0, 0}
		},
		{0, {{0, 0, 0, 0}}, 0, 0, 0, 0, 0},
		3, 0, 64
	},

	/*
	 * A complex double after thirteen doubles has no register for either
	 * part: d13 d14 are the save area at 104 for 16 bytes.  Fifteen
	 * doublewords: 120 bytes.
	 */
	{
		"complex double, no register", 14,
		{IR_F64, IR_F64, IR_F64, IR_F64, IR_F64, IR_F64, IR_F64, IR_F64, IR_F64, IR_F64, IR_F64, IR_F64, IR_F64, IR_BLK},
		{NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, &agg_complex_double},
		14, 0, IR_VOID, NULL,
		{
			{1, {{1, 1, 0, 8}}, 0, 0, 0, 0, 0},
			{1, {{2, 1, 0, 8}}, 0, 0, 0, 0, 0},
			{1, {{3, 1, 0, 8}}, 0, 0, 0, 0, 0},
			{1, {{4, 1, 0, 8}}, 0, 0, 0, 0, 0},
			{1, {{5, 1, 0, 8}}, 0, 0, 0, 0, 0},
			{1, {{6, 1, 0, 8}}, 0, 0, 0, 0, 0},
			{1, {{7, 1, 0, 8}}, 0, 0, 0, 0, 0},
			{1, {{8, 1, 0, 8}}, 0, 0, 0, 0, 0},
			{1, {{9, 1, 0, 8}}, 0, 0, 0, 0, 0},
			{1, {{10, 1, 0, 8}}, 0, 0, 0, 0, 0},
			{1, {{11, 1, 0, 8}}, 0, 0, 0, 0, 0},
			{1, {{12, 1, 0, 8}}, 0, 0, 0, 0, 0},
			{1, {{13, 1, 0, 8}}, 0, 0, 0, 0, 0},
			{0, {{0, 0, 0, 0}}, 1, 104, 16, 0, 0}
		},
		{0, {{0, 0, 0, 0}}, 0, 0, 0, 0, 0},
		8, 13, 120
	},

	/*
	 * Result types, with no argument.  Integers and pointers: r3, the size of
	 * the type (the value is extended to 64 bits).
	 */
	{
		"result void", 0, {IR_VOID}, {NULL}, 0, 0, IR_VOID, NULL,
		{{0, {{0, 0, 0, 0}}, 0, 0, 0, 0, 0}},
		{0, {{0, 0, 0, 0}}, 0, 0, 0, 0, 0},
		0, 0, 0
	},
	{
		"result char", 0, {IR_VOID}, {NULL}, 0, 0, IR_I8, NULL,
		{{0, {{0, 0, 0, 0}}, 0, 0, 0, 0, 0}},
		{1, {{3, 0, 0, 1}}, 0, 0, 0, 0, 0},
		0, 0, 0
	},
	{
		"result short", 0, {IR_VOID}, {NULL}, 0, 0, IR_I16, NULL,
		{{0, {{0, 0, 0, 0}}, 0, 0, 0, 0, 0}},
		{1, {{3, 0, 0, 2}}, 0, 0, 0, 0, 0},
		0, 0, 0
	},
	{
		"result int", 0, {IR_VOID}, {NULL}, 0, 0, IR_I32, NULL,
		{{0, {{0, 0, 0, 0}}, 0, 0, 0, 0, 0}},
		{1, {{3, 0, 0, 4}}, 0, 0, 0, 0, 0},
		0, 0, 0
	},
	{
		"result long", 0, {IR_VOID}, {NULL}, 0, 0, IR_I64, NULL,
		{{0, {{0, 0, 0, 0}}, 0, 0, 0, 0, 0}},
		{1, {{3, 0, 0, 8}}, 0, 0, 0, 0, 0},
		0, 0, 0
	},

	/*
	 * A float or a double comes back in f1.
	 */
	{
		"result float", 0, {IR_VOID}, {NULL}, 0, 0, IR_F32, NULL,
		{{0, {{0, 0, 0, 0}}, 0, 0, 0, 0, 0}},
		{1, {{1, 1, 0, 4}}, 0, 0, 0, 0, 0},
		0, 0, 0
	},
	{
		"result double", 0, {IR_VOID}, {NULL}, 0, 0, IR_F64, NULL,
		{{0, {{0, 0, 0, 0}}, 0, 0, 0, 0, 0}},
		{1, {{1, 1, 0, 8}}, 0, 0, 0, 0, 0},
		0, 0, 0
	},

	/*
	 * A homogeneous aggregate of up to eight members comes back in f1..f8,
	 * one member each.
	 */
	{
		"result two doubles", 0, {IR_VOID}, {NULL}, 0, 0, IR_BLK, &agg_two_doubles,
		{{0, {{0, 0, 0, 0}}, 0, 0, 0, 0, 0}},
		{2, {{1, 1, 0, 8}, {2, 1, 8, 8}}, 0, 0, 0, 0, 0},
		0, 0, 0
	},
	{
		"result three floats", 0, {IR_VOID}, {NULL}, 0, 0, IR_BLK, &agg_three_floats,
		{{0, {{0, 0, 0, 0}}, 0, 0, 0, 0, 0}},
		{3, {{1, 1, 0, 4}, {2, 1, 4, 4}, {3, 1, 8, 4}}, 0, 0, 0, 0, 0},
		0, 0, 0
	},
	{
		"result eight doubles", 0, {IR_VOID}, {NULL}, 0, 0, IR_BLK, &agg_eight_doubles,
		{{0, {{0, 0, 0, 0}}, 0, 0, 0, 0, 0}},
		{8, {{1, 1, 0, 8}, {2, 1, 8, 8}, {3, 1, 16, 8}, {4, 1, 24, 8}, {5, 1, 32, 8}, {6, 1, 40, 8}, {7, 1, 48, 8}, {8, 1, 56, 8}}, 0, 0, 0, 0, 0},
		0, 0, 0
	},
	{
		"result eight floats", 0, {IR_VOID}, {NULL}, 0, 0, IR_BLK, &agg_eight_floats,
		{{0, {{0, 0, 0, 0}}, 0, 0, 0, 0, 0}},
		{8, {{1, 1, 0, 4}, {2, 1, 4, 4}, {3, 1, 8, 4}, {4, 1, 12, 4}, {5, 1, 16, 4}, {6, 1, 20, 4}, {7, 1, 24, 4}, {8, 1, 28, 4}}, 0, 0, 0, 0, 0},
		0, 0, 0
	},
	{
		"result one float struct", 0, {IR_VOID}, {NULL}, 0, 0, IR_BLK, &agg_one_float,
		{{0, {{0, 0, 0, 0}}, 0, 0, 0, 0, 0}},
		{1, {{1, 1, 0, 4}}, 0, 0, 0, 0, 0},
		0, 0, 0
	},
	{
		"result union of floats", 0, {IR_VOID}, {NULL}, 0, 0, IR_BLK, &agg_union_floats,
		{{0, {{0, 0, 0, 0}}, 0, 0, 0, 0, 0}},
		{3, {{1, 1, 0, 4}, {2, 1, 4, 4}, {3, 1, 8, 4}}, 0, 0, 0, 0, 0},
		0, 0, 0
	},

	/*
	 * Nine floats are more than eight registers (and more than two
	 * doublewords): a hidden pointer.
	 */
	{
		"result nine floats", 0, {IR_VOID}, {NULL}, 0, 0, IR_BLK, &agg_nine_floats,
		{{0, {{0, 0, 0, 0}}, 0, 0, 0, 0, 0}},
		{1, {{3, 0, 0, 8}}, 0, 0, 0, 1, 0},
		1, 0, 0
	},

	/*
	 * Other aggregates of up to two doublewords come back in r3 and r4: 16
	 * bytes of longs, a float and a double (not homogeneous), a union of a
	 * float and a double (one doubleword), 12 bytes (the second doubleword
	 * holds 4) and three bytes (one doubleword holding 3).
	 */
	{
		"result two longs", 0, {IR_VOID}, {NULL}, 0, 0, IR_BLK, &agg_two_longs,
		{{0, {{0, 0, 0, 0}}, 0, 0, 0, 0, 0}},
		{2, {{3, 0, 0, 8}, {4, 0, 8, 8}}, 0, 0, 0, 0, 0},
		0, 0, 0
	},
	{
		"result float and double", 0, {IR_VOID}, {NULL}, 0, 0, IR_BLK, &agg_float_double,
		{{0, {{0, 0, 0, 0}}, 0, 0, 0, 0, 0}},
		{2, {{3, 0, 0, 8}, {4, 0, 8, 8}}, 0, 0, 0, 0, 0},
		0, 0, 0
	},
	{
		"result union of float and double", 0, {IR_VOID}, {NULL}, 0, 0, IR_BLK, &agg_union_float_double,
		{{0, {{0, 0, 0, 0}}, 0, 0, 0, 0, 0}},
		{1, {{3, 0, 0, 8}}, 0, 0, 0, 0, 0},
		0, 0, 0
	},
	{
		"result twelve bytes", 0, {IR_VOID}, {NULL}, 0, 0, IR_BLK, &agg_twelve_bytes,
		{{0, {{0, 0, 0, 0}}, 0, 0, 0, 0, 0}},
		{2, {{3, 0, 0, 8}, {4, 0, 8, 4}}, 0, 0, 0, 0, 0},
		0, 0, 0
	},
	{
		"result three bytes", 0, {IR_VOID}, {NULL}, 0, 0, IR_BLK, &agg_three_chars,
		{{0, {{0, 0, 0, 0}}, 0, 0, 0, 0, 0}},
		{1, {{3, 0, 0, 3}}, 0, 0, 0, 0, 0},
		0, 0, 0
	},
	{
		"result padded float struct", 0, {IR_VOID}, {NULL}, 0, 0, IR_BLK, &agg_one_float_padded16,
		{{0, {{0, 0, 0, 0}}, 0, 0, 0, 0, 0}},
		{2, {{3, 0, 0, 8}, {4, 0, 8, 8}}, 0, 0, 0, 0, 0},
		0, 0, 0
	},

	/*
	 * An empty aggregate comes back in no register.
	 */
	{
		"result empty struct", 0, {IR_VOID}, {NULL}, 0, 0, IR_BLK, &agg_empty,
		{{0, {{0, 0, 0, 0}}, 0, 0, 0, 0, 0}},
		{0, {{0, 0, 0, 0}}, 0, 0, 0, 0, 0},
		0, 0, 0
	},

	/*
	 * Larger aggregates (24 and 17 bytes) are written to a buffer whose
	 * address is the hidden first argument, r3.
	 */
	{
		"result 24 bytes", 0, {IR_VOID}, {NULL}, 0, 0, IR_BLK, &agg_three_longs,
		{{0, {{0, 0, 0, 0}}, 0, 0, 0, 0, 0}},
		{1, {{3, 0, 0, 8}}, 0, 0, 0, 1, 0},
		1, 0, 0
	},
	{
		"result 17 bytes", 0, {IR_VOID}, {NULL}, 0, 0, IR_BLK, &agg_seventeen_bytes,
		{{0, {{0, 0, 0, 0}}, 0, 0, 0, 0, 0}},
		{1, {{3, 0, 0, 8}}, 0, 0, 0, 1, 0},
		1, 0, 0
	},

	/*
	 * A complex value comes back as its two parts in f1 f2.
	 */
	{
		"result complex float", 0, {IR_VOID}, {NULL}, 0, 0, IR_BLK, &agg_complex_float,
		{{0, {{0, 0, 0, 0}}, 0, 0, 0, 0, 0}},
		{2, {{1, 1, 0, 4}, {2, 1, 4, 4}}, 0, 0, 0, 0, 0},
		0, 0, 0
	},
	{
		"result complex double", 0, {IR_VOID}, {NULL}, 0, 0, IR_BLK, &agg_complex_double,
		{{0, {{0, 0, 0, 0}}, 0, 0, 0, 0, 0}},
		{2, {{1, 1, 0, 8}, {2, 1, 8, 8}}, 0, 0, 0, 0, 0},
		0, 0, 0
	}
};

/* One aggregate and what the homogeneous test must say about it. */
struct hfa_case {
	const char *name;
	const struct ir_agg *agg;
	int expected;
	enum ir_type member_type;
	unsigned member_count;
};

/*
 * Homogeneous floating-point aggregates by 2.2.4: members of one floating point
 * type, one to eight of them, covering the whole size; a union counts the
 * members of its largest alternative; padding or another type is not
 * homogeneous.
 */
static const struct hfa_case hfa_cases[] = {
	{"two doubles", &agg_two_doubles, 1, IR_F64, 2},
	{"two floats", &agg_two_floats, 1, IR_F32, 2},
	{"one float", &agg_one_float, 1, IR_F32, 1},
	{"three floats", &agg_three_floats, 1, IR_F32, 3},
	{"eight floats", &agg_eight_floats, 1, IR_F32, 8},
	{"nine floats", &agg_nine_floats, 0, IR_VOID, 0},
	{"four doubles", &agg_four_doubles, 1, IR_F64, 4},
	{"eight doubles", &agg_eight_doubles, 1, IR_F64, 8},
	{"nine doubles without leaves", &agg_nine_doubles, 0, IR_VOID, 0},
	{"int and double", &agg_int_double, 0, IR_VOID, 0},
	{"float and double", &agg_float_double, 0, IR_VOID, 0},
	{"longs", &agg_two_longs, 0, IR_VOID, 0},
	{"chars", &agg_three_chars, 0, IR_VOID, 0},
	{"no leaves", &agg_twelve_bytes, 0, IR_VOID, 0},
	{"union of doubles", &agg_union_doubles, 1, IR_F64, 2},
	{"union of float and double", &agg_union_float_double, 0, IR_VOID, 0},
	{"union of floats", &agg_union_floats, 1, IR_F32, 3},
	{"floats with a gap", &agg_float_gap_float, 0, IR_VOID, 0},
	{"padded float", &agg_one_float_padded16, 0, IR_VOID, 0},
	{"extended leaves", &agg_two_extended, 0, IR_VOID, 0},
	{"misplaced float", &agg_misplaced_floats, 0, IR_VOID, 0},
	{"overlapping floats in a struct", &agg_overlapping_floats, 0, IR_VOID, 0},
	{"float outside the size", &agg_outside_floats, 0, IR_VOID, 0},
	{"complex float", &agg_complex_float, 1, IR_F32, 2},
	{"complex double", &agg_complex_double, 1, IR_F64, 2},
	{"empty", &agg_empty, 0, IR_VOID, 0},
	{"leaf count with no leaves", &agg_leaves_missing, 0, IR_VOID, 0},
	{"zero size with a leaf", &agg_size_zero_with_leaf, 0, IR_VOID, 0},
	{"size that is not a whole number of members", &agg_odd_size_float, 0, IR_VOID, 0},
	{"a float past the last member", &agg_one_float_too_many, 0, IR_VOID, 0},
	{"a place covered twice in a struct", &agg_overlap_covered, 0, IR_VOID, 0},
	{"first member place empty", &agg_second_float_only, 0, IR_VOID, 0}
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

/* Checks where one argument or the result travels against what the case expects. */
static void
check_loc(
	const struct p64_arg_loc *loc,
	const struct want_loc *want)
{
	unsigned part_number;

	/* The register pieces, in order. */
	CHECK_U64(loc->part_count, want->part_count);
	for (part_number = 0;
	     part_number < want->part_count && part_number < loc->part_count;
	     part_number++) {
		CHECK_U64(loc->parts[part_number].reg, want->parts[part_number].reg);
		CHECK_I64(loc->parts[part_number].is_fpr, want->parts[part_number].is_fpr);
		CHECK_U64(loc->parts[part_number].value_offset, want->parts[part_number].value_offset);
		CHECK_U64(loc->parts[part_number].size, want->parts[part_number].size);
	}

	/* The tail in the parameter save area, the hidden pointer and the floating point copy. */
	CHECK_I64(loc->in_psa, want->in_psa);
	CHECK_U64(loc->psa_offset, want->psa_offset);
	CHECK_U64(loc->psa_size, want->psa_size);
	CHECK_I64(loc->by_hidden_pointer, want->by_hidden_pointer);
	CHECK_I64(loc->also_in_gpr, want->also_in_gpr);
}

/* Runs one table case and compares every argument, the result and the totals. */
static void
run_layout_case(
	const struct layout_case *test_case)
{
	struct zc_arena arena;
	struct p64_call_layout layout;
	unsigned long failures_before;
	unsigned arg_number;

	/* Lays the call out. */
	failures_before = check_failures;
	zc_arena_init(&arena, 0);
	p64_layout_call(test_case->count, test_case->types, test_case->aggs, test_case->fixed_count, test_case->unprototyped,
			test_case->ret_type, test_case->ret_agg, &arena, &layout);

	/* Compares every argument, then the result. */
	CHECK_U64(layout.arg_count, test_case->count);
	for (arg_number = 0;
	     arg_number < test_case->count;
	     arg_number++)
		check_loc(&layout.args[arg_number], &test_case->args[arg_number]);
	check_loc(&layout.ret, &test_case->ret);

	/* The totals the whole list ends with. */
	CHECK_U64(layout.gpr_used, test_case->gpr_used);
	CHECK_U64(layout.fpr_used, test_case->fpr_used);
	CHECK_U64(layout.psa_bytes, test_case->psa_bytes);
	zc_arena_free(&arena);
	note_case(test_case->name, failures_before);
}

/* Runs every case of the table. */
static void
test_layout_cases(void)
{
	unsigned case_number;

	/* One case after another. */
	for (case_number = 0;
	     case_number < sizeof(layout_cases) / sizeof(layout_cases[0]);
	     case_number++)
		run_layout_case(&layout_cases[case_number]);
}

/* Checks the homogeneous aggregate test against the table, with and without the optional outputs. */
static void
test_hfa(void)
{
	unsigned case_number;
	unsigned long failures_before;
	enum ir_type member_type;
	unsigned member_count;
	int is_homogeneous;

	/* Every aggregate of the table. */
	for (case_number = 0;
	     case_number < sizeof(hfa_cases) / sizeof(hfa_cases[0]);
	     case_number++) {
		failures_before = check_failures;
		member_type = IR_VOID;
		member_count = 0;
		is_homogeneous = p64_hfa(hfa_cases[case_number].agg, &member_type, &member_count);
		CHECK_I64(is_homogeneous, hfa_cases[case_number].expected);
		CHECK_U64(member_type, hfa_cases[case_number].member_type);
		CHECK_U64(member_count, hfa_cases[case_number].member_count);

		/* The outputs are optional. */
		is_homogeneous = p64_hfa(hfa_cases[case_number].agg, NULL, NULL);
		CHECK_I64(is_homogeneous, hfa_cases[case_number].expected);
		note_case(hfa_cases[case_number].name, failures_before);
	}

	/* No layout at all is not homogeneous. */
	CHECK_I64(p64_hfa(NULL, &member_type, &member_count), 0);
}

/*
 * Fourteen named floats: f1..f13 take the first thirteen (the registers are
 * f1..f13, not f14) and the fourteenth, d13, is in the save area at 8 * 13 =
 * 104 for one doubleword.  The list is 14 doublewords: 112 bytes.
 */
static void
test_floats_run_out(void)
{
	struct zc_arena arena;
	struct p64_call_layout layout;
	enum ir_type types[14];
	unsigned arg_number;

	/* Fourteen floats. */
	for (arg_number = 0;
	     arg_number < 14;
	     arg_number++)
		types[arg_number] = IR_F32;
	zc_arena_init(&arena, 0);
	p64_layout_call(14, types, NULL, 14, 0, IR_VOID, NULL, &arena, &layout);

	/* The first thirteen are f1..f13, one register piece each, nothing in the save area. */
	for (arg_number = 0;
	     arg_number < 13;
	     arg_number++) {
		CHECK_U64(layout.args[arg_number].part_count, 1);
		CHECK_U64(layout.args[arg_number].parts[0].reg, arg_number + 1);
		CHECK_I64(layout.args[arg_number].parts[0].is_fpr, 1);
		CHECK_U64(layout.args[arg_number].parts[0].size, 4);
		CHECK_I64(layout.args[arg_number].in_psa, 0);
	}

	/* The fourteenth is in the save area. */
	CHECK_U64(layout.args[13].part_count, 0);
	CHECK_I64(layout.args[13].in_psa, 1);
	CHECK_U64(layout.args[13].psa_offset, 104);
	CHECK_U64(layout.args[13].psa_size, 8);
	CHECK_U64(layout.gpr_used, 8);
	CHECK_U64(layout.fpr_used, 13);
	CHECK_U64(layout.psa_bytes, 112);
	zc_arena_free(&arena);
}

/*
 * Fourteen doubles with no prototype: each of the first thirteen is in
 * f(i+1) and also in its doubleword: r(3+i) for i < 8 and the save area at
 * 8 * i for i = 8..12.  The fourteenth has no floating point register and is
 * in its doubleword d13 only.  The list is 14 doublewords: 112 bytes.
 */
static void
test_unprototyped_doubles(void)
{
	struct zc_arena arena;
	struct p64_call_layout layout;
	enum ir_type types[14];
	unsigned arg_number;

	/* Fourteen doubles passed with no prototype. */
	for (arg_number = 0;
	     arg_number < 14;
	     arg_number++)
		types[arg_number] = IR_F64;
	zc_arena_init(&arena, 0);
	p64_layout_call(14, types, NULL, 0, 1, IR_VOID, NULL, &arena, &layout);

	/* Each of the first thirteen has a floating point piece and its doubleword. */
	for (arg_number = 0;
	     arg_number < 13;
	     arg_number++) {
		CHECK_I64(layout.args[arg_number].also_in_gpr, 1);
		CHECK_I64(layout.args[arg_number].parts[0].is_fpr, 1);
		CHECK_U64(layout.args[arg_number].parts[0].reg, arg_number + 1);
		if (arg_number < 8) {
			CHECK_U64(layout.args[arg_number].part_count, 2);
			CHECK_I64(layout.args[arg_number].parts[1].is_fpr, 0);
			CHECK_U64(layout.args[arg_number].parts[1].reg, arg_number + 3);
			CHECK_U64(layout.args[arg_number].parts[1].size, 8);
			CHECK_I64(layout.args[arg_number].in_psa, 0);
		} else {
			CHECK_U64(layout.args[arg_number].part_count, 1);
			CHECK_I64(layout.args[arg_number].in_psa, 1);
			CHECK_U64(layout.args[arg_number].psa_offset, arg_number * 8);
			CHECK_U64(layout.args[arg_number].psa_size, 8);
		}
	}

	/* The fourteenth is only in the save area. */
	CHECK_U64(layout.args[13].part_count, 0);
	CHECK_I64(layout.args[13].also_in_gpr, 0);
	CHECK_I64(layout.args[13].in_psa, 1);
	CHECK_U64(layout.args[13].psa_offset, 104);
	CHECK_U64(layout.args[13].psa_size, 8);
	CHECK_U64(layout.gpr_used, 8);
	CHECK_U64(layout.fpr_used, 13);
	CHECK_U64(layout.psa_bytes, 112);
	zc_arena_free(&arena);
}

/*
 * A struct of two longs that a typedef lowered to alignment 1 keeps the 16 of
 * its tag for the calling convention: after an int it skips r4 and takes r5
 * and r6, and past the eight registers it skips the odd doubleword 9 and lies
 * at offset 80 of the save area.
 */
static void
test_lowered_typedef(void)
{
	static const struct ir_agg lowered = { 16, 1, 2, leaves_two_longs, 0, 16 };
	struct zc_arena arena;
	struct p64_call_layout layout;
	enum ir_type types[10];
	const struct ir_agg *aggs[10];
	unsigned arg_number;

	/* An int and the struct. */
	for (arg_number = 0;
	     arg_number < 10;
	     arg_number++) {
		types[arg_number] = IR_I64;
		aggs[arg_number] = NULL;
	}

	types[1] = IR_BLK;
	aggs[1] = &lowered;
	zc_arena_init(&arena, 0);
	p64_layout_call(2, types, aggs, 2, 0, IR_VOID, NULL, &arena, &layout);
	CHECK_U64(layout.args[1].part_count, 2);
	CHECK_U64(layout.args[1].parts[0].reg, 5);
	CHECK_U64(layout.args[1].parts[0].value_offset, 0);
	CHECK_U64(layout.args[1].parts[1].reg, 6);
	CHECK_U64(layout.args[1].parts[1].value_offset, 8);
	CHECK_U64(layout.gpr_used, 4);

	/* Eight longs, an int in doubleword 8 and the struct in doublewords 10 and 11. */
	types[1] = IR_I64;
	aggs[1] = NULL;
	types[9] = IR_BLK;
	aggs[9] = &lowered;
	p64_layout_call(10, types, aggs, 10, 0, IR_VOID, NULL, &arena, &layout);
	CHECK_U64(layout.args[9].part_count, 0);
	CHECK_I64(layout.args[9].in_psa, 1);
	CHECK_U64(layout.args[9].psa_offset, 80);
	CHECK_U64(layout.args[9].psa_size, 16);
	CHECK_U64(layout.psa_bytes, 96);
	zc_arena_free(&arena);
}

/* Checks that a call with no arguments has no argument array and no save area. */
static void
test_zero_arguments(void)
{
	struct zc_arena arena;
	struct p64_call_layout layout;

	/* Lays out a call with nothing. */
	zc_arena_init(&arena, 0);
	p64_layout_call(0, NULL, NULL, 0, 0, IR_VOID, NULL, &arena, &layout);
	CHECK_U64(layout.arg_count, 0);
	CHECK(layout.args == NULL);
	CHECK_U64(layout.gpr_used, 0);
	CHECK_U64(layout.fpr_used, 0);
	CHECK_U64(layout.psa_bytes, 0);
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
	ABORT_CASE_COMPLEX_OF_INTS,
	ABORT_CASE_COMPLEX_OF_THREE,
	ABORT_CASE_HUGE_ARGUMENT,
	ABORT_CASE_HUGE_RESULT,
	ABORT_CASE_LIMIT_ARGUMENT,
	ABORT_CASE_LIMIT_RESULT
};

/* Makes the call of one abort case. */
static void
make_abort_call(
	enum abort_case which)
{
	struct zc_arena arena;
	struct p64_call_layout layout;
	enum ir_type types[2];
	const struct ir_agg *aggs[2];
	enum ir_type ret_type;
	const struct ir_agg *ret_agg;

	/* Every case passes an int then the type under test. */
	types[0] = IR_I32;
	types[1] = IR_I32;
	aggs[0] = NULL;
	aggs[1] = NULL;
	ret_type = IR_I32;
	ret_agg = NULL;

	/* Sets the one thing that is wrong. */
	switch (which) {
	case ABORT_CASE_VALID:
		break;
	case ABORT_CASE_VOID_ARGUMENT:
		types[1] = IR_VOID;
		break;
	case ABORT_CASE_F80_ARGUMENT:
		types[1] = IR_F80;
		break;
	case ABORT_CASE_F128_ARGUMENT:
		types[1] = IR_F128;
		break;
	case ABORT_CASE_F80_RESULT:
		ret_type = IR_F80;
		break;
	case ABORT_CASE_F128_RESULT:
		ret_type = IR_F128;
		break;
	case ABORT_CASE_BLK_WITHOUT_LAYOUT:
		types[1] = IR_BLK;
		break;
	case ABORT_CASE_BLK_RESULT_WITHOUT_LAYOUT:
		ret_type = IR_BLK;
		break;
	case ABORT_CASE_COMPLEX_OF_INTS:
		types[1] = IR_BLK;
		aggs[1] = &agg_complex_ints;
		break;
	case ABORT_CASE_COMPLEX_OF_THREE:
		types[1] = IR_BLK;
		aggs[1] = &agg_complex_three;
		break;
	case ABORT_CASE_HUGE_ARGUMENT:
		types[1] = IR_BLK;
		aggs[1] = &agg_huge;
		break;
	case ABORT_CASE_LIMIT_ARGUMENT:
		types[1] = IR_BLK;
		aggs[1] = &agg_limit;
		break;
	case ABORT_CASE_LIMIT_RESULT:
		ret_type = IR_BLK;
		ret_agg = &agg_limit;
		break;
	case ABORT_CASE_HUGE_RESULT:
		ret_type = IR_BLK;
		ret_agg = &agg_huge;
		break;
	}

	/* Lays the call out. */
	zc_arena_init(&arena, 0);
	p64_layout_call(2, types, aggs, 2, 0, ret_type, ret_agg, &arena, &layout);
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
	struct rlimit no_core;

	/* Flushes the output so that the child does not repeat it. */
	fflush(stdout);
	child = fork();
	if (child == 0) {
		/*
		 * The child leaves no core file for the abort it is expected to make.
		 * The limit is 1 byte, not 0: a core pattern that pipes the dump to a
		 * helper dumps anyway at 0 and takes tens of seconds.
		 */
		no_core.rlim_cur = 1;
		no_core.rlim_max = 1;
		setrlimit(RLIMIT_CORE, &no_core);

		/* The child makes the call with its error output thrown away, and ends normally if nothing aborts. */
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

	/* A void argument, an aggregate with no layout, a complex value that is not floating point and one too large to count are mistakes too. */
	CHECK_I64(call_aborts(ABORT_CASE_VOID_ARGUMENT), 1);
	CHECK_I64(call_aborts(ABORT_CASE_BLK_WITHOUT_LAYOUT), 1);
	CHECK_I64(call_aborts(ABORT_CASE_BLK_RESULT_WITHOUT_LAYOUT), 1);
	CHECK_I64(call_aborts(ABORT_CASE_COMPLEX_OF_INTS), 1);
	CHECK_I64(call_aborts(ABORT_CASE_COMPLEX_OF_THREE), 1);
	CHECK_I64(call_aborts(ABORT_CASE_HUGE_ARGUMENT), 1);
	CHECK_I64(call_aborts(ABORT_CASE_HUGE_RESULT), 1);

	/* The largest aggregate counted is exactly 2^40 bytes, which is still accepted. */
	CHECK_I64(call_aborts(ABORT_CASE_LIMIT_ARGUMENT), 0);
	CHECK_I64(call_aborts(ABORT_CASE_LIMIT_RESULT), 0);
}

/*
 * Runs every test of this program and reports the counts.
 */
int
main(void)
{
	int status;

	/* Runs the tests in the order they are written. */
	test_layout_cases();
	test_hfa();
	test_floats_run_out();
	test_unprototyped_doubles();
	test_lowered_typedef();
	test_zero_arguments();
	test_internal_errors();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_p64_abi");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
