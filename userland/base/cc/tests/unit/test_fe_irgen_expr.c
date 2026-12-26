/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of IR generation for expressions, run in the interpreter.
 *
 * Each case is a whole program whose main returns the value to check.  The
 * program is parsed, its IR is generated and verified, and the IR is run in
 * the interpreter; the exit status is compared with the value worked out by
 * hand from the rules of C90 (the clause is named beside the case).  Cases
 * run on x86_64, arm64 and riscv64, with the answers that differ by the
 * signedness of plain char given for the targets where it is unsigned.
 */

#include <stdio.h>
#include <stdint.h>
#include <string.h>

#define CHECK_IMPLEMENTATION
#include "tests/check.h"
#include "lib/zc.h"
#include "lib/zc_target.h"
#include "cpp/pp.h"
#include "ir/ir.h"
#include "fe/fe.h"
#include "tests/unit/fe_testlib.h"

/*
 * One program and what running it must give.
 *
 * status is the exit status of main (the low eight bits of its value) on a
 * target where plain char is signed; unsigned_status is the status where it is
 * unsigned, or -1 when it is the same.  output is the text the program prints,
 * or NULL when it prints nothing.
 */
struct run_case {
	const char *source;
	int status;
	int unsigned_status;
	const char *output;
};

/*
 * The accesses a function makes to volatile objects.
 */
struct volatile_case {
	const char *name;	/* the function */
	unsigned long loads;	/* volatile loads */
	unsigned long copies;	/* volatile copies */
	unsigned long total;	/* all copies */
};

/* The targets every case runs on, the three LP64 little endian ones first. */
static const char *const target_names[] = {"x86_64", "arm64", "riscv64", "i386", "ppc32", "ppc64", "m68k"};

/* How many of target_names the cases that need a 64-bit long or a little endian byte order run on. */
#define LP64_TARGET_COUNT 3

/*
 * One program with the status it must give on each target of target_names
 * (the order of that list; -1 for a target that does not run it).
 */
struct target_case {
	const char *source;
	int status[7];
};

static void run_cases(const struct run_case *cases, unsigned count);
static void run_target_cases(const struct target_case *cases, unsigned count);
static void run_cases_on(const struct run_case *cases, unsigned count, unsigned target_count);
static const struct fe_symbol *find_function(struct fe_test_unit *unit, const char *name);
static unsigned long count_accesses(const struct ir_func *func, enum ir_op op, unsigned flag);
static unsigned long count_copies_from(const struct ir_func *func, ir_vreg source);
static const struct ir_call *nth_call(const struct ir_func *func, unsigned long number);
static const struct ir_inst *first_inst(const struct ir_func *func, enum ir_op op);
static const struct ir_inst *first_typed_inst(const struct ir_func *func, enum ir_op op, enum ir_type type);
static unsigned long count_of_type(const struct ir_func *func, enum ir_type type);
static int defining_op(const struct ir_func *func, const struct ir_operand *operand);
static void test_irgen_va_list_abi(void);
static void test_irgen_packed_bitfield_volatile(void);
static void test_irgen_bitfield_room_volatile(void);
static void test_irgen_volatile_discarded(void);
static void test_irgen_volatile_chosen(void);
static void test_irgen_unnamed_member_volatile(void);
static void check_volatile_reads(const char *source, const struct volatile_case *cases, size_t count);
static void check_volatile_range(const struct ir_func *func, enum ir_op op, int64_t low, int64_t high, unsigned long expected);

/*
 * Runs every case on every target and checks the exit status and the output.
 */
static void
run_cases(
	const struct run_case *cases,
	unsigned count)
{
	/* Every target of the list runs the case. */
	run_cases_on(cases, count, sizeof(target_names) / sizeof(target_names[0]));
}

/*
 * Runs every case on the first target_count targets.
 */
static void
run_cases_on(
	const struct run_case *cases,
	unsigned count,
	unsigned target_count)
{
	struct zc_buf output;
	unsigned index;
	unsigned target;
	int status;
	int expected;
	int result;

	/* Each program is compiled and run for each target. */
	for (index = 0;
	     index < count;
	     index++) {
		for (target = 0;
		     target < target_count;
		     target++) {
			zc_buf_init(&output);
			status = -1;
			result = fe_test_run(target_names[target], cases[index].source, &status, &output);

			/* A program that did not compile or did not exit normally is a failure; say which. */
			if (result != 0)
				printf("case %u on %s did not run: %s\n", index, target_names[target], cases[index].source);

			CHECK_I64(result, 0);

			/* The status is the one for the signedness of plain char of the target. */
			expected = cases[index].status;
			if (zc_target_find(target_names[target])->char_is_signed == 0 && cases[index].unsigned_status >= 0)
				expected = cases[index].unsigned_status;

			if (result == 0 && status != expected)
				printf("case %u on %s: %s\n", index, target_names[target], cases[index].source);

			CHECK_I64(status, expected);

			/* The text printed must be exactly what is expected. */
			if (cases[index].output != NULL) {
				zc_buf_putc(&output, 0);
				CHECK_STR((const char *)output.data, cases[index].output);
			} else {
				CHECK_U64(output.length, 0);
			}

			zc_buf_free(&output);
		}
	}
}

/*
 * Counts the instructions of op in a function that carry the flag (any when flag is 0).
 */
static unsigned long
count_accesses(
	const struct ir_func *func,
	enum ir_op op,
	unsigned flag)
{
	const struct ir_block *block;
	const struct ir_inst *inst;
	unsigned long count;
	uint32_t block_number;
	uint32_t index;

	/* Walks every instruction of every block. */
	count = 0;
	for (block_number = 0;
	     block_number < ir_block_count(func);
	     block_number++) {
		block = ir_block_at(func, block_number);
		for (index = 0;
		     index < ir_inst_count(block);
		     index++) {
			inst = ir_inst_at(block, index);
			if (inst->op != op)
				continue;

			if (flag == 0 || (inst->flags & flag) != 0)
				count++;
		}
	}

	/* Succeeded: how many matched. */
	return count;
}

/*
 * Counts the copies of a function that read from the address in a register.
 */
static unsigned long
count_copies_from(
	const struct ir_func *func,
	ir_vreg source)
{
	const struct ir_block *block;
	const struct ir_inst *inst;
	unsigned long count;
	uint32_t block_number;
	uint32_t index;

	/* Walks every instruction of every block. */
	count = 0;
	for (block_number = 0;
	     block_number < ir_block_count(func);
	     block_number++) {
		block = ir_block_at(func, block_number);
		for (index = 0;
		     index < ir_inst_count(block);
		     index++) {
			inst = ir_inst_at(block, index);
			if (inst->op != IR_MEMCPY || inst->a[1].kind != IR_OPD_VREG)
				continue;

			if (inst->a[1].u.vreg == source)
				count++;
		}
	}

	/* Succeeded: how many read from there. */
	return count;
}

/*
 * Returns the first instruction of op in a function in the order of its blocks, or NULL.
 */
static const struct ir_inst *
first_inst(
	const struct ir_func *func,
	enum ir_op op)
{
	const struct ir_block *block;
	const struct ir_inst *inst;
	uint32_t block_number;
	uint32_t index;

	/* Walks every instruction of every block until one matches. */
	for (block_number = 0;
	     block_number < ir_block_count(func);
	     block_number++) {
		block = ir_block_at(func, block_number);
		for (index = 0;
		     index < ir_inst_count(block);
		     index++) {
			inst = ir_inst_at(block, index);
			if (inst->op == op)
				return inst;
		}
	}

	/* There is none. */
	return NULL;
}

/* Returns the first instruction of a function with the operation and the type, or NULL when there is none. */
static const struct ir_inst *
first_typed_inst(
	const struct ir_func *func,
	enum ir_op op,
	enum ir_type type)
{
	const struct ir_block *block;
	const struct ir_inst *inst;
	uint32_t block_number;
	uint32_t index;

	/* Walks every instruction of every block until one matches. */
	for (block_number = 0;
	     block_number < ir_block_count(func);
	     block_number++) {
		block = ir_block_at(func, block_number);
		for (index = 0;
		     index < ir_inst_count(block);
		     index++) {
			inst = ir_inst_at(block, index);
			if (inst->op == op && inst->type == type)
				return inst;
		}
	}

	/* There is none. */
	return NULL;
}

/*
 * Returns the description of the number-th call of a function in the order of its blocks, or NULL.
 */
static const struct ir_call *
nth_call(
	const struct ir_func *func,
	unsigned long number)
{
	const struct ir_block *block;
	const struct ir_inst *inst;
	uint32_t block_number;
	uint32_t index;

	/* Walks every instruction of every block, counting the calls. */
	for (block_number = 0;
	     block_number < ir_block_count(func);
	     block_number++) {
		block = ir_block_at(func, block_number);
		for (index = 0;
		     index < ir_inst_count(block);
		     index++) {
			inst = ir_inst_at(block, index);
			if (inst->op != IR_CALL)
				continue;

			if (number == 0)
				return inst->call;

			number--;
		}
	}

	/* There are fewer calls than that. */
	return NULL;
}

/*
 * Returns the symbol of a function the unit defines, or NULL.
 */
static const struct fe_symbol *
find_function(
	struct fe_test_unit *unit,
	const char *name)
{
	struct fe_symbol *symbol;

	/* The visible declaration of the name. */
	symbol = fe_scope_lookup(&unit->ctx, name);

	/* Succeeded: the symbol, which carries the body. */
	return symbol;
}

/*
 * Checks arithmetic, shifts and bitwise operators (C90 6.3.3 to 6.3.12), with the values worked out by hand.
 */
static void
test_irgen_arith(void)
{
	static const struct run_case cases[] = {
		/* 6.3.5: division truncates toward zero (G.3.3: the implementation's choice, made here). */
		{"int main(void) { return 7 / 2; }", 3, -1, NULL},
		{"int main(void) { return -7 / 2; }", 253, -1, NULL},
		{"int main(void) { return -7 % 2; }", 255, -1, NULL},
		{"int main(void) { return 7 % -2; }", 1, -1, NULL},
		{"int main(void) { return 17 % 5 * 2; }", 4, -1, NULL},
		/* 6.3.7: >> of a signed negative value shifts the sign in; of an unsigned value shifts zeros in. */
		{"int main(void) { return (int)((unsigned)-1 >> 28); }", 15, -1, NULL},
		{"int main(void) { return -16 >> 2; }", 252, -1, NULL},
		{"int main(void) { int a = -16; return (a >> 2) == -4; }", 1, -1, NULL},
		{"int main(void) { unsigned a = 0xfffffff0u; return (int)(a >> 28); }", 15, -1, NULL},
		{"int main(void) { int s = 3; return 5 << s; }", 40, -1, NULL},
		/* 6.3.6, 6.3.5: precedence and association. */
		{"int main(void) { return 1 + 2 * 3 - 4; }", 3, -1, NULL},
		{"int main(void) { return 10 - 3 - 2; }", 5, -1, NULL},
		{"int main(void) { return 2 * (3 + 4); }", 14, -1, NULL},
		/* 6.2.1.5: an unsigned operand makes the operation unsigned. */
		{"int main(void) { unsigned a = 4000000000u; return (int)(a / 1000000000u); }", 4, -1, NULL},
		{"int main(void) { return (int)((unsigned)-1 % 10u); }", 5, -1, NULL},
		{"int main(void) { return -1 < 0u; }", 0, -1, NULL},
		{"int main(void) { return -1 < 0; }", 1, -1, NULL},
		{"int main(void) { int a = -1; return (a < 0) + (a <= 0) * 2 + (a > 0) * 4 + (a >= 0) * 8; }", 3, -1, NULL},
		{"int main(void) { unsigned a = 0xffffffffu; return (a < 0) + (a <= 0) * 2 + (a > 0) * 4 + (a >= 0) * 8; }", 12, -1, NULL},
		{"int main(void) { double a = -1.5; return (a < 0) + (a <= 0) * 2 + (a > 0) * 4 + (a >= 0) * 8 + (a == -1.5) * 16 + (a != -1.5) * 32; }", 19, -1, NULL},
		/* 6.3.10 to 6.3.12: bitwise operators. */
		{"int main(void) { int a = 5, b = 3; return (a & b) | (a ^ b) << 2; }", 25, -1, NULL},
		{"int main(void) { return ~5 & 0xff; }", 250, -1, NULL},
		/* 6.3.3.3: the unary operators. */
		{"int main(void) { int a = 5; return -a + 10; }", 5, -1, NULL},
		{"int main(void) { return !0 + !5; }", 1, -1, NULL},
		{"int main(void) { int a = 7; return +a; }", 7, -1, NULL},
		/* The operations on long. */
		{"int main(void) { int d = 3; return 100 / d; }", 33, -1, NULL}
	};
	static const struct run_case lp64_cases[] = {
		{"int main(void) { unsigned long x = 1ul << 40; return (int)(x >> 38); }", 4, -1, NULL},
		{"int main(void) { long a = 100000L; return (int)(a * a / 1000000000L); }", 10, -1, NULL}
	};

	run_cases(cases, sizeof(cases) / sizeof(cases[0]));
	run_cases_on(lp64_cases, sizeof(lp64_cases) / sizeof(lp64_cases[0]), LP64_TARGET_COUNT);
}

/*
 * Checks the conversions between arithmetic types and to _Bool (C90 6.2.1).
 */
static void
test_irgen_conversions(void)
{
	static const struct run_case cases[] = {
		/* 6.2.1.2: a value that does not fit a signed type is implementation defined (G.3.3: it is truncated); plain char is signed on x86_64 only. */
		{"int main(void) { return (char)200; }", 200, -1, NULL},
		{"int main(void) { return (char)200 < 0; }", 1, 0, NULL},
		{"int main(void) { signed char sc = (signed char)200; return sc == -56; }", 1, -1, NULL},
		{"int main(void) { return (int)(unsigned char)-1; }", 255, -1, NULL},
		{"int main(void) { char c = -1; unsigned int u = c; return u == 0xffffffffu; }", 1, 0, NULL},
		/* 6.2.1.1: the integral promotions. */
		{"int main(void) { unsigned char u = 255; return (u + 1) == 256; }", 1, -1, NULL},
		{"int main(void) { short s = -1; unsigned short us = s; return us == 65535; }", 1, -1, NULL},
		{"int main(void) { int i = 70000; short s = (short)i; return s == 4464; }", 1, -1, NULL},
		{"int main(void) { long l = -1; return (unsigned)l == 0xffffffffu; }", 1, -1, NULL},
		/* 6.2.1.3: a floating value is truncated toward zero, an integer is rounded to the nearest. */
		{"int main(void) { double d = -2.7; return (int)d == -2; }", 1, -1, NULL},
		{"int main(void) { float f = 3.9f; return (int)f; }", 3, -1, NULL},
		{"int main(void) { return (int)(float)16777217 == 16777216; }", 1, -1, NULL},
		{"int main(void) { unsigned u = (unsigned)3000000000.0; return u == 3000000000u; }", 1, -1, NULL},
		{"int main(void) { unsigned char c = (unsigned char)200.5; return c; }", 200, -1, NULL},
		{"int main(void) { signed char c = (signed char)-3.5; return c == -3; }", 1, -1, NULL},
		{"int main(void) { double d = 3; return (int)(d * 2); }", 6, -1, NULL},
		/* The extension _Bool converts by testing against zero, as C99 6.3.1.2 does. */
		{"int main(void) { _Bool b = 256; return b; }", 1, -1, NULL},
		{"int main(void) { _Bool f = 0.5; return f; }", 1, -1, NULL},
		{"int main(void) { int *p = 0; _Bool q = p; return q; }", 0, -1, NULL}
	};
	static const struct run_case lp64_cases[] = {
		{"int main(void) { unsigned long ul = (unsigned long)-1; return (int)(ul >> 63); }", 1, -1, NULL},
		{"int main(void) { double d = 1e10; long l = (long)d; return l == 10000000000L; }", 1, -1, NULL},
		{"int main(void) { unsigned long u = (unsigned long)1.8e19; return u > 9000000000000000000UL; }", 1, -1, NULL},
		{"int main(void) { unsigned long u = 18000000000000000000UL; double d = (double)u; return d > 1.7e19 && d < 1.9e19; }", 1, -1, NULL}
	};

	run_cases(cases, sizeof(cases) / sizeof(cases[0]));
	run_cases_on(lp64_cases, sizeof(lp64_cases) / sizeof(lp64_cases[0]), LP64_TARGET_COUNT);
}

/*
 * Checks pointer arithmetic, subscripts and comparisons (C90 6.3.6, 6.3.2.1, 6.3.8).
 */
static void
test_irgen_pointers(void)
{
	static const struct run_case cases[] = {
		/* 6.3.6: p + i moves by whole elements and p - q counts them. */
		{"int main(void) { int a[4] = {1,2,3,4}; int *p = a + 3; return *p - *(p - 2) + (int)(p - a); }", 5, -1, NULL},
		{"int main(void) { char s[] = \"abc\"; return s[1]; }", 98, -1, NULL},
		{"int main(void) { int a[3]; int *p = a; p[0] = 1; p[1] = 2; *(p + 2) = 3; return a[0] + a[1] + a[2]; }", 6, -1, NULL},
		/* 6.3.2.1: a[i] is *(a + i), so i[a] means the same. */
		{"int main(void) { int a[3] = {7,8,9}; return 2[a]; }", 9, -1, NULL},
		{"int main(void) { int a[4] = {1,2,3,4}; long i = 3; unsigned j = 2; return a[i] * 10 + a[j]; }", 43, -1, NULL},
		{"int main(void) { int a[3] = {1,2,3}; int *p = a + 2; int i = -1; return p[i]; }", 2, -1, NULL},
		{"int main(void) { int a[3] = {1,2,3}; int *p = a; long k = -1; return (p + 2)[k] * 10 + *(2 + p + k); }", 22, -1, NULL},
		/* The size of the pointed-to type scales the difference. */
		{"struct S { int x; int y; }; int main(void) { struct S s[3]; return (int)(&s[2] - &s[0]); }", 2, -1, NULL},
		{"int main(void) { int a[5] = {0}; int *p = &a[4]; int *q = &a[1]; return (int)(p - q); }", 3, -1, NULL},
		/* 6.3.8, 6.3.9: pointers compare as addresses. */
		{"int main(void) { int a[2]; return &a[1] > &a[0]; }", 1, -1, NULL},
		{"int main(void) { int a[2]; return &a[1] <= &a[0]; }", 0, -1, NULL},
		{"int main(void) { int *p = 0; return p == 0; }", 1, -1, NULL},
		{"int main(void) { int x; int *p = &x; return p != 0; }", 1, -1, NULL},
		/* 6.3.3.2: & and * . */
		{"int main(void) { int x = 5; int *p = &x; *p = 9; return x; }", 9, -1, NULL},
		{"int main(void) { int x = 5; int *p = &x; int **pp = &p; **pp = 7; return x; }", 7, -1, NULL},
		/* 6.3.2.4, 6.3.16.2: ++ and += on a pointer step by elements. */
		{"int main(void) { int a[3] = {1,2,3}; int *p = a; p++; ++p; return *p; }", 3, -1, NULL},
		{"int main(void) { int a[3] = {5,6,7}; int *p = a + 2; p -= 2; return *p; }", 5, -1, NULL},
		{"int main(void) { short a[3] = {5,6,7}; short *p = a; p += 2; return *p; }", 7, -1, NULL},
		{"int main(void) { char *s = \"hello\"; return s[1]; }", 101, -1, NULL}
	};

	run_cases(cases, sizeof(cases) / sizeof(cases[0]));
}

/*
 * Checks && , || , ! , ?: and the comma (C90 6.3.13 to 6.3.15, 6.3.17).
 */
static void
test_irgen_logical(void)
{
	static const struct run_case cases[] = {
		/* 6.3.13, 6.3.14: the right operand is evaluated only when the left one does not decide. */
		{"int main(void) { int i = 0; (void)(0 && i++); return i; }", 0, -1, NULL},
		{"int main(void) { int i = 0; (void)(1 || i++); return i; }", 0, -1, NULL},
		{"int main(void) { int i = 0; (void)(1 && i++); return i; }", 1, -1, NULL},
		{"int main(void) { int i = 0; (void)(0 || i++); return i; }", 1, -1, NULL},
		{"int main(void) { return (2 && 3) + (0 || 5); }", 2, -1, NULL},
		{"int main(void) { int i = 0; int r = (i++ == 0) && (i++ == 1); return r * 10 + i; }", 12, -1, NULL},
		{"int main(void) { int x = 5; return x > 3 && x < 10; }", 1, -1, NULL},
		{"int main(void) { return 0 || 0; }", 0, -1, NULL},
		{"int main(void) { int x = 0; int y = 1; return (x && 1) * 10 + (y || 0); }", 1, -1, NULL},
		{"int main(void) { int x = 0; int y = 1; return (y && 7) * 10 + (x || 9); }", 11, -1, NULL},
		{"int main(void) { int x = 0; return !x; }", 1, -1, NULL},
		{"int main(void) { return !!7; }", 1, -1, NULL},
		/* The operands may be any scalar. */
		{"int main(void) { double d = 0.5; return d && 1; }", 1, -1, NULL},
		{"int main(void) { double z = 0.0; return z || z; }", 0, -1, NULL},
		{"int main(void) { int *p = 0; return p || 1; }", 1, -1, NULL},
		/* 6.3.15: ?: evaluates one result. */
		{"int main(void) { int i = 0; return i ? 10 : 20; }", 20, -1, NULL},
		{"int main(void) { return 1 ? 3 : 4; }", 3, -1, NULL},
		{"int main(void) { int a = 3, b = 4; return a > b ? a : b; }", 4, -1, NULL},
		{"int main(void) { int i = 0; int j = 1 ? 7 : i++; return j * 10 + i; }", 70, -1, NULL},
		{"int main(void) { int a = 1, b = 2; int *p = 1 ? &a : &b; return *p; }", 1, -1, NULL},
		{"int main(void) { double d = 1 ? 1.5 : 2; return (int)(d * 2); }", 3, -1, NULL},
		{"struct P { int a; }; int main(void) { struct P x, y, z; x.a = 1; y.a = 2; z = 0 ? x : y; return z.a; }", 2, -1, NULL},
		{"struct P { char c; int a[5]; }; struct P pick(int n, volatile struct P *p, volatile struct P *q) { return n ? *p : (n, *q); }\nint main(void) { volatile struct P x, y; struct P z; x.a[4] = 1; y.a[4] = 2; z = pick(1, &x, &y); return z.a[4] * 100 + pick(0, &x, &y).a[4] * 10 + (z.a[4] ? y : x).a[4]; }", 122, -1, NULL},
		/* 6.3.17: the comma evaluates left to right and gives the right value. */
		{"int main(void) { int a; int b = (a = 3, a + 4); return b; }", 7, -1, NULL}
	};

	run_cases(cases, sizeof(cases) / sizeof(cases[0]));
}

/*
 * Checks simple and compound assignment and ++ and -- (C90 6.3.16, 6.3.2.4, 6.3.3.1).
 */
static void
test_irgen_assign(void)
{
	static const struct run_case cases[] = {
		/* 6.3.16: an assignment has the value of its left operand after the store. */
		{"int main(void) { int a, b; a = b = 7; return a + b; }", 14, -1, NULL},
		/* 6.3.16.2: E1 op= E2 is E1 = E1 op E2 with E1 evaluated once; the chain was worked out by hand: 7, 14, 13, 4, 1, 4, 2, 2, 3, 0. */
		{"int main(void) { int x = 3; x += 4; x *= 2; x -= 1; x /= 3; x %= 3; x <<= 2; x >>= 1; x &= 6; x |= 1; x ^= 3; return x; }", 0, -1, NULL},
		{"int main(void) { char c = 100; c += 100; return c; }", 200, -1, NULL},
		{"int main(void) { char c = 100; c += 100; return c < 0; }", 1, 0, NULL},
		{"int main(void) { int x = 10; x -= 3; x *= 2; return x; }", 14, -1, NULL},
		{"int main(void) { unsigned u = 5; u -= 6; return u == 4294967295u; }", 1, -1, NULL},
		{"int main(void) { double d = 1.5; d += 2; return (int)(d * 2); }", 7, -1, NULL},
		{"int main(void) { int x = 1; x <<= 4; x |= 3; x ^= 1; return x; }", 18, -1, NULL},
		{"int main(void) { int x = 7; x %= 4; return x; }", 3, -1, NULL},
		{"int main(void) { float f = 1.0f; f += 0.5f; return (int)(f * 4); }", 6, -1, NULL},
		{"int main(void) { short s = 32767; s += 1; return s < 0; }", 1, -1, NULL},
		{"int main(void) { int a[3]; int i = 0; a[i++] = 5; a[i++] = 6; return a[0] * 10 + a[1] + i; }", 58, -1, NULL},
		{"int main(void) { int a[2] = {1, 2}; int i = 0; a[i] += 5; return a[0] * 10 + i; }", 60, -1, NULL},
		/* 6.3.2.4, 6.3.3.1: the post form gives the old value and the pre form the new one. */
		{"int main(void) { int i = 5; return i++ + 10; }", 15, -1, NULL},
		{"int main(void) { int i = 5; ++i; return i; }", 6, -1, NULL},
		{"int main(void) { int i = 5; return --i; }", 4, -1, NULL},
		{"int main(void) { int i = 5; i--; return i; }", 4, -1, NULL},
		{"int main(void) { char c = 127; c++; return c < 0; }", 1, 0, NULL},
		{"int main(void) { double d = 1.5; d++; return (int)(d * 2); }", 5, -1, NULL},
		{"int main(void) { _Bool b = 0; b++; return b; }", 1, -1, NULL}
	};
	static const struct run_case lp64_cases[] = {
		{"int main(void) { long x = 1; x <<= 40; return (int)(x >> 40); }", 1, -1, NULL}
	};

	run_cases(cases, sizeof(cases) / sizeof(cases[0]));
	run_cases_on(lp64_cases, sizeof(lp64_cases) / sizeof(lp64_cases[0]), LP64_TARGET_COUNT);
}

/*
 * Checks reading and writing bit-fields (C90 6.5.2.1; the layout is the psABI's).
 */
static void
test_irgen_bitfields(void)
{
	static const struct run_case cases[] = {
		/* 9 does not fit three bits and is stored as 1; 15 in four signed bits reads as -1: 100 + (-1). */
		{"int main(void) { struct { unsigned a:3; int b:4; } s; s.a = 9; s.b = 15; return s.a * 100 + s.b; }", 99, -1, NULL},
		{"int main(void) { struct { unsigned a:3; int b:4; } s; s.b = 7; return s.b; }", 7, -1, NULL},
		{"int main(void) { struct { unsigned a:3; int b:4; } s; s.b = 0; s.a = 15; return s.b * 10 + s.a; }", 7, -1, NULL},
		/* The value of the assignment is the value the field holds: 12 in three bits is 4. */
		{"int main(void) { struct { unsigned a:3; int b:4; } s; return (s.a = 12); }", 4, -1, NULL},
		{"int main(void) { struct { int x:3; } s; s.x = 5; return s.x == -3; }", 1, -1, NULL},
		{"int main(void) { struct { int x:3; } s; s.x = -1; return s.x; }", 255, -1, NULL},
		/* A write must leave the neighbors alone. */
		{"int main(void) { struct { unsigned a:3; unsigned b:5; unsigned c:8; } s; s.a = 7; s.b = 31; s.c = 255; return (s.a + s.b + s.c) == 293; }", 1, -1, NULL},
		{"int main(void) { struct { unsigned a:3; unsigned b:5; unsigned c:8; } s; s.a = 7; s.b = 31; s.c = 255; s.a = 0; return s.b == 31 && s.c == 255 && s.a == 0; }", 1, -1, NULL},
		{"int main(void) { struct { int a:4; int b; } s; s.a = 3; s.b = 100; return s.a + s.b; }", 103, -1, NULL},
		/* The compound assignment and ++ read, change and write the field once. */
		{"int main(void) { struct { unsigned a:3; } s; s.a = 3; s.a += 6; return s.a; }", 1, -1, NULL},
		{"int main(void) { struct { unsigned a:3; } s; int old; s.a = 7; old = s.a++; return old * 10 + s.a; }", 70, -1, NULL},
		{"int main(void) { struct { unsigned a:3; } s; s.a = 7; return ++s.a; }", 0, -1, NULL},
		/* Through a pointer. */
		{"struct B { unsigned a:3; unsigned b:5; }; int main(void) { struct B s; struct B *p = &s; p->a = 5; p->b = 17; return p->a + p->b; }", 22, -1, NULL},
		/* A field as wide as its unit, and two fields that fill one. */
		{"int main(void) { struct { unsigned a:32; } s; s.a = 0xdeadbeef; return s.a == 0xdeadbeef; }", 1, -1, NULL},
		{"int main(void) { struct { unsigned a:20; unsigned b:12; } s; s.a = 0x12345; s.b = 0xabc; return s.a == 0x12345 && s.b == 0xabc; }", 1, -1, NULL},
		{"int main(void) { struct { int a:32; } s; s.a = -5; return s.a == -5; }", 1, -1, NULL}
	};

	run_cases(cases, sizeof(cases) / sizeof(cases[0]));
}

/*
 * Checks structures and unions as values: members, copies, arguments and results (C90 6.3.2.3, 6.3.16.1).
 */
static void
test_irgen_structs(void)
{
	static const struct run_case cases[] = {
		{"struct P { int a; int b; }; int main(void) { struct P p, q; p.a = 1; p.b = 2; q = p; return q.a * 10 + q.b; }", 12, -1, NULL},
		/* A structure result is read through the temporary it was returned in. */
		{"struct P { int a; int b; }; struct P mk(void) { struct P r; r.a = 3; r.b = 4; return r; } int main(void) { return mk().b; }", 4, -1, NULL},
		/* A structure argument is a copy: the callee's change is not seen (103 would be 202 without the copy). */
		{"struct P { int a; int b; }; int sum(struct P v) { v.a = 100; return v.a + v.b; } int main(void) { struct P p; p.a = 1; p.b = 2; return sum(p) + p.a; }", 103, -1, NULL},
		{"struct In { int x; int y; }; struct Out { int a; struct In in; }; int main(void) { struct Out o; o.in.y = 5; o.a = 1; return o.a + o.in.y; }", 6, -1, NULL},
		{"struct A { int a[3]; }; int main(void) { struct A s; s.a[2] = 4; return s.a[2]; }", 4, -1, NULL},
		{"struct P { int a, b; }; int main(void) { struct P p; struct P *q = &p; q->a = 3; q->b = 4; return p.a * 10 + p.b; }", 34, -1, NULL},
		{"struct P { int a, b; }; int main(void) { struct P p, r; struct P *q = &p; r.a = 8; r.b = 9; *q = r; return p.a + p.b; }", 17, -1, NULL},
		{"struct P { int a, b; }; int main(void) { struct P x, y; y.a = 1; y.b = 2; return (x = y).b; }", 2, -1, NULL},
		{"struct P { int a, b; }; int main(void) { struct P a[2]; a[1].b = 6; a[0] = a[1]; return a[0].b; }", 6, -1, NULL},
		/* A structure larger than the registers a call can use. */
		{"struct Big { int v[20]; }; int main(void) { struct Big a, b; a.v[0] = 3; a.v[19] = 4; b = a; return b.v[0] * 10 + b.v[19]; }", 34, -1, NULL},
		{"struct Big { int v[20]; }; struct Big mk(void) { struct Big r; r.v[0] = 5; r.v[19] = 6; return r; } int pick(struct Big b) { return b.v[0] * 10 + b.v[19]; } int main(void) { return pick(mk()); }", 56, -1, NULL},
		/* Mixed members: char, then a double that is aligned past it. */
	};
	static const struct run_case lp64_cases[] = {
		{"union U { int i; char c; }; int main(void) { union U u; u.i = 0x41424344; return u.c == 0x44; }", 1, -1, NULL},
		{"struct M { char c; double d; int i; }; int main(void) { struct M m; m.c = 1; m.d = 2.5; m.i = 3; return m.c + (int)m.d + m.i; }", 6, -1, NULL},
		{"struct M { char c; double d; int i; }; int main(void) { return (int)sizeof(struct M); }", 24, -1, NULL}
	};

	run_cases(cases, sizeof(cases) / sizeof(cases[0]));
	run_cases_on(lp64_cases, sizeof(lp64_cases) / sizeof(lp64_cases[0]), LP64_TARGET_COUNT);
}

/* Returns the alignment of the first copy of an aggregate in a function the unit defines, or 0 when it has none. */
static unsigned
first_copy_align(
	struct fe_test_unit *unit,
	const char *name)
{
	const struct fe_symbol *symbol;
	const struct ir_func *func;
	const struct ir_inst *copy;
	int status;

	/* Generates the function and looks for its first copy. */
	symbol = find_function(unit, name);
	CHECK(symbol != NULL);
	if (symbol == NULL)
		return 0;

	status = fe_irgen_function(&unit->ctx, (struct fe_symbol *)symbol, symbol->function);
	CHECK_I64(status, 0);
	if (status != 0)
		return 0;

	func = ir_symbol_at(&unit->module, symbol->ir_symbol - 1)->func;
	copy = first_inst(func, IR_MEMCPY);
	if (copy == NULL)
		return 0;

	/* Succeeded: the alignment the copy may assume. */
	return copy->align;
}

/*
 * Checks copies of a structure that is a member of a packed structure, or is
 * reached through a type of lower alignment: the copy assumes the lower
 * alignment, and a returned one is first copied to a temporary of the
 * alignment of the return type.
 */
static void
test_irgen_low_align_copies(void)
{
	static const char copy_source[] =
		"struct S { int a, b, c; };"
		" struct __attribute__((packed)) P { char c; struct S s; };"
		" void g(struct S); struct S h(void);"
		" void argument(struct P *p) { g(p->s); }"
		" void store(struct P *p, struct S s) { p->s = s; }"
		" void store_result(struct P *p) { p->s = h(); }"
		" void load(struct P *p, struct S *q) { *q = p->s; }"
		" void initialize(struct P *p) { struct S x = p->s; g(x); }"
		" void choose(int c, struct P *p, struct S *q) { g(c ? *q : p->s); }"
		" void plain(struct S *p, struct S *q) { *q = *p; }";
	static const char element_source[] =
		"struct S { int a, b, c; }; void g(struct S);"
		" struct __attribute__((packed)) Q { char c; struct S t[2]; double d[2]; };"
		" void element(struct Q *p, struct S *q) { *q = p->t[1]; }"
		" void subscript(struct Q *p, int i) { g(p->t[i]); }"
		" struct S give(struct Q *p) { return p->t[1]; }"
		" double number(struct Q *p, int i) { return p->d[i]; }";
	static const char return_source[] =
		"struct S { int a, b, c; };"
		" struct __attribute__((packed)) P { char c; struct S s; };"
		" typedef struct S S1 __attribute__((aligned(1)));"
		" struct S member(struct P *p) { return p->s; }"
		" struct S through(void *q) { return *(S1 *)q; }"
		" struct S natural(struct S *q) { return *q; }";
	static const struct run_case cases[] = {
		{"struct S { int a, b, c; }; struct __attribute__((packed)) P { char c; struct S s; };"
		 " struct S get(struct P *p) { return p->s; } int sum(struct S s) { return s.a + s.b + s.c; }"
		 " int main(void) { struct P p; struct S t; t.a = 1; t.b = 2; t.c = 3; p.s = t; t = get(&p); return sum(p.s) * 10 + t.c; }", 63, -1, NULL}
	};
	struct fe_test_unit unit;
	const struct fe_symbol *symbol;
	const struct ir_func *func;
	const struct ir_inst *copy;
	const struct ir_inst *ret;
	unsigned align;
	int status;

	status = fe_test_open(&unit, "riscv64", copy_source, 0);
	CHECK_I64(status, 0);
	if (status != 0)
		return;

	status = fe_test_parse(&unit);
	CHECK_I64(status, 0);
	if (status == 0) {
		/* The packed member is at offset 1, so every copy of it is a byte at a time. */
		align = first_copy_align(&unit, "argument");
		CHECK_U64(align, 1);
		align = first_copy_align(&unit, "store");
		CHECK_U64(align, 1);
		align = first_copy_align(&unit, "store_result");
		CHECK_U64(align, 1);
		align = first_copy_align(&unit, "load");
		CHECK_U64(align, 1);
		align = first_copy_align(&unit, "initialize");
		CHECK_U64(align, 1);
		align = first_copy_align(&unit, "choose");
		CHECK_U64(align, 1);

		/* Objects of the type's own alignment are copied in words. */
		align = first_copy_align(&unit, "plain");
		CHECK_U64(align, 4);
	}

	fe_test_close(&unit);
	status = fe_test_open(&unit, "riscv64", element_source, 0);
	CHECK_I64(status, 0);
	if (status != 0)
		return;

	status = fe_test_parse(&unit);
	CHECK_I64(status, 0);
	if (status == 0) {
		/* An element of an array in a packed structure is no more aligned than the array. */
		align = first_copy_align(&unit, "element");
		CHECK_U64(align, 1);
		align = first_copy_align(&unit, "subscript");
		CHECK_U64(align, 1);
		align = first_copy_align(&unit, "give");
		CHECK_U64(align, 1);
		symbol = find_function(&unit, "number");
		status = fe_irgen_function(&unit.ctx, (struct fe_symbol *)symbol, symbol->function);
		CHECK_I64(status, 0);
		func = ir_symbol_at(&unit.module, symbol->ir_symbol - 1)->func;
		copy = first_typed_inst(func, IR_LOAD, IR_F64);
		CHECK(copy != NULL);
		if (copy != NULL)
			CHECK_U64(copy->align, 1);
	}

	fe_test_close(&unit);
	status = fe_test_open(&unit, "riscv64", return_source, 0);
	CHECK_I64(status, 0);
	if (status != 0)
		return;

	status = fe_test_parse(&unit);
	CHECK_I64(status, 0);
	if (status == 0) {
		/* A returned member is copied to a temporary first, and the temporary is returned. */
		align = first_copy_align(&unit, "member");
		CHECK_U64(align, 1);
		symbol = find_function(&unit, "member");
		func = ir_symbol_at(&unit.module, symbol->ir_symbol - 1)->func;
		copy = first_inst(func, IR_MEMCPY);
		ret = first_inst(func, IR_RET);
		CHECK(copy != NULL && ret != NULL);
		if (copy != NULL && ret != NULL) {
			CHECK_U64(ret->a[0].kind, IR_OPD_VREG);
			CHECK_U64(ret->a[0].u.vreg, copy->a[0].u.vreg);
		}

		align = first_copy_align(&unit, "through");
		CHECK_U64(align, 1);

		/* An object of the alignment of the return type is returned where it is. */
		align = first_copy_align(&unit, "natural");
		CHECK_U64(align, 0);
	}

	fe_test_close(&unit);

	/* The values survive the copies. */
	run_cases(cases, sizeof(cases) / sizeof(cases[0]));
}

/* Returns the alignment of the slot of the first parameter of a function of a module, or 0 when it has none. */
static unsigned
first_param_slot_align(
	const struct ir_module *module,
	const char *name)
{
	const struct ir_func *func;
	const struct ir_param *param;
	uint32_t number;

	/* Finds the function and its first parameter. */
	number = ir_symbol_find(module, name);
	CHECK(number != IR_NONE);
	if (number == IR_NONE)
		return 0;

	func = ir_symbol_at(module, number)->func;
	CHECK(func != NULL);
	if (func == NULL || func->params.count == 0)
		return 0;

	param = ir_param_at(func, 0);
	CHECK_U64(param->type, IR_BLK);
	if (param->type != IR_BLK)
		return 0;

	/* Succeeded: the alignment of the slot the parameter arrives in. */
	return ir_slot_at(func, param->slot)->align;
}

/*
 * Checks a structure parameter whose typedef raises the alignment: it is
 * passed as the plain tag, so its layout keeps the alignment of the tag, but
 * the slot it arrives in, the object, has the alignment of the typedef; the
 * printed IR reads back with that slot.
 */
static void
test_irgen_raised_parameter_slot(void)
{
	static const char source[] =
		"struct S { int a, b, c; };"
		" typedef struct S S16 __attribute__((aligned(16)));"
		" int f0(S16 s) { return s.a; }";
	static const struct run_case cases[] = {
		{"struct S { int a, b, c; }; typedef struct S S16 __attribute__((aligned(16)));"
		 " int f(char c, S16 s) { return (int)((unsigned long)&s % 16) * 100 + s.c + c; }"
		 " int main(void) { S16 x; x.a = 3; x.b = 4; x.c = 5; return f(1, x); }", 6, -1, NULL}
	};
	struct fe_test_unit unit;
	struct ir_module again;
	struct zc_diag diag;
	struct zc_buf first;
	struct zc_buf second;
	const struct ir_func *func;
	unsigned align;
	uint32_t number;
	int status;

	status = fe_test_open(&unit, "riscv64", source, 0);
	CHECK_I64(status, 0);
	if (status != 0)
		return;

	status = fe_test_compile(&unit);
	CHECK_I64(status, 0);
	if (status != 0) {
		fe_test_close(&unit);
		return;
	}

	/* The layout has the alignment of the tag, the slot that of the typedef. */
	align = first_param_slot_align(&unit.module, "f0");
	CHECK_U64(align, 16);
	number = ir_symbol_find(&unit.module, "f0");
	if (number != IR_NONE) {
		func = ir_symbol_at(&unit.module, number)->func;
		if (func != NULL && func->params.count != 0)
			CHECK_U64(ir_param_at(func, 0)->agg->align, 4);
	}

	/* Prints the module, reads that text into a new module, which verifies, and prints it again. */
	zc_buf_init(&first);
	ir_print(&unit.module, &first);
	zc_buf_putc(&first, 0);
	first.length--;
	zc_diag_init(&diag, "ir", NULL);
	ir_module_init(&again, &zc_target_riscv64, &diag);
	status = ir_parse((const char *)first.data, first.length, "again.ir", &again);
	CHECK_I64(status, 0);
	if (status == 0) {
		status = ir_verify(&again, &diag);
		CHECK_I64(status, 0);
		align = first_param_slot_align(&again, "f0");
		CHECK_U64(align, 16);
		zc_buf_init(&second);
		ir_print(&again, &second);
		zc_buf_putc(&second, 0);
		second.length--;
		CHECK_STR((const char *)second.data, (const char *)first.data);
		zc_buf_free(&second);
	}

	zc_buf_free(&first);
	ir_module_free(&again);
	fe_test_close(&unit);

	/* The object of the parameter is aligned to 16 when the program runs. */
	run_cases_on(cases, sizeof(cases) / sizeof(cases[0]), LP64_TARGET_COUNT);
}

/* Returns the largest alignment of a slot of a function of a module, or 0 when it has none. */
static unsigned
largest_slot_align(
	const struct ir_module *module,
	const char *name)
{
	const struct ir_func *func;
	unsigned align;
	uint32_t number;
	size_t index;

	/* Finds the function. */
	number = ir_symbol_find(module, name);
	CHECK(number != IR_NONE);
	if (number == IR_NONE)
		return 0;

	func = ir_symbol_at(module, number)->func;
	CHECK(func != NULL);
	if (func == NULL)
		return 0;

	/* Takes the largest alignment of all its slots. */
	align = 0;
	for (index = 0;
	     index < func->slots.count;
	     index++) {
		if (ir_slot_at(func, (uint32_t)index)->align > align)
			align = ir_slot_at(func, (uint32_t)index)->align;
	}

	/* Succeeded: the largest alignment. */
	return align;
}

/*
 * Checks the slots of a parameter and of a returned value of a type aligned
 * above 16: x86_64 gives them the alignment of the type, as its back end
 * rounds their addresses up, and the other targets the 16 the stack keeps.
 */
static void
test_irgen_overaligned_slots(void)
{
	static const char source[] =
		"struct S { int x __attribute__((aligned(64))); int y[3]; };"
		" struct S r(void);"
		" int f0(struct S s) { return s.x; }"
		" int c0(void) { return r().x; }";
	static const struct {
		const char *target;
		unsigned align;
	} cases[] = {
		{"x86_64", 64},
		{"arm64", 16},
		{"riscv64", 16}
	};
	struct fe_test_unit unit;
	unsigned align;
	size_t index;
	int status;

	for (index = 0;
	     index < sizeof(cases) / sizeof(cases[0]);
	     index++) {
		status = fe_test_open(&unit, cases[index].target, source, 0);
		CHECK_I64(status, 0);
		if (status != 0)
			continue;

		status = fe_test_compile(&unit);
		CHECK_I64(status, 0);
		if (status != 0) {
			fe_test_close(&unit);
			continue;
		}

		/* The parameter arrives in a slot of the alignment the target can give. */
		align = first_param_slot_align(&unit.module, "f0");
		if (align != cases[index].align)
			printf("  %s: the parameter slot is aligned to %u\n", cases[index].target, align);
		CHECK_U64(align, cases[index].align);

		/* So does the slot the returned value is kept in. */
		align = largest_slot_align(&unit.module, "c0");
		if (align != cases[index].align)
			printf("  %s: the returned value slot is aligned to %u\n", cases[index].target, align);
		CHECK_U64(align, cases[index].align);

		fe_test_close(&unit);
	}
}

/*
 * Checks calls with and without prototypes (C90 6.3.2.2).
 */
static void
test_irgen_calls(void)
{
	static const struct run_case cases[] = {
		{"int add(int a, int b) { return a + b; } int main(void) { return add(3, 4); }", 7, -1, NULL},
		{"int add(int a, int b) { return a + b; } int main(void) { return add(add(1, 2), add(3, 4)); }", 10, -1, NULL},
		{"int fact(int n) { return n <= 1 ? 1 : n * fact(n - 1); } int main(void) { return fact(5); }", 120, -1, NULL},
		/* With a prototype the arguments are converted to the parameter types. */
		{"int f(double d) { return d == 1.5; } int main(void) { return f(3) + f(1.5f); }", 1, -1, NULL},
		{"int f(char c) { return c; } int main(void) { return f(65); }", 65, -1, NULL},
		{"int f(unsigned char c) { return c; } int main(void) { return f(300); }", 44, -1, NULL},
		{"int f(float x) { return x == 1.5f; } int main(void) { return f(1.5); }", 1, -1, NULL},
		{"double h(double x) { return x * 2; } int main(void) { return (int)h(1.25); }", 2, -1, NULL},
		{"void set(int *p) { *p = 9; } int main(void) { int x = 0; set(&x); return x; }", 9, -1, NULL},
		{"int s8(int a, int b, int c, int d, int e, int f, int g, int h) { return a + b + c + d + e + f + g + h; } int main(void) { return s8(1, 2, 3, 4, 5, 6, 7, 8); }", 36, -1, NULL},
		{"double mix(int a, double b, int c, double d) { return a + b + c + d; } int main(void) { return (int)mix(1, 2.5, 3, 4.5); }", 11, -1, NULL},
		/* Without a prototype float becomes double and the arguments are passed by the default promotions (6.3.2.2). */
		{"int g(); int main(void) { return g(1.5f); } int g(x) double x; { return x == 1.5; }", 1, -1, NULL},
		{"int g(); int main(void) { return g(2, 3); } int g(a, b) short a; int b; { return a * 10 + b; }", 23, -1, NULL},
		/* Calls through pointers. */
		{"int sq(int x) { return x * x; } int main(void) { int (*fp)(int) = sq; return fp(5); }", 25, -1, NULL},
		{"int sq(int x) { return x * x; } int main(void) { int (*fp)(int) = &sq; return (*fp)(6); }", 36, -1, NULL},
		{"int sq(int x) { return x * x; } struct S { int (*f)(int); }; int main(void) { struct S s; s.f = sq; return s.f(3); }", 9, -1, NULL},
		{"int a1(int x) { return x + 1; } int a2(int x) { return x + 2; } int main(void) { int (*t[2])(int); t[0] = a1; t[1] = a2; return t[0](10) + t[1](20); }", 33, -1, NULL},
		/* The builtins that are generated as code: byte swaps by shifts, alloca and expect. */
		{"int main(void) { return __builtin_bswap16(0x1234) == 0x3412; }", 1, -1, NULL},
		{"int main(void) { return __builtin_bswap32(0x01020304u) == 0x04030201u; }", 1, -1, NULL},
		{"int main(void) { unsigned x = 0xaabbccddu; return (int)(__builtin_bswap32(x) >> 24); }", 221, -1, NULL},
		{"int main(void) { char *p = (char *)__builtin_alloca(8); p[0] = 3; p[7] = 4; return p[0] * 10 + p[7]; }", 34, -1, NULL},
		{"int main(void) { return (int)__builtin_expect(5, 1); }", 5, -1, NULL},
		/* The 64-bit swap works on a 64-bit type whatever the width of long: it reads the upper half. */
		{"int main(void) { return __builtin_bswap64(0x0102030405060708ULL) == 0x0807060504030201ULL; }", 1, -1, NULL},
		{"int main(void) { return (int)(__builtin_bswap64(0x0102030405060708ULL) >> 56); }", 8, -1, NULL},
		{"int main(void) { return (int)(__builtin_bswap64(0x0100000000000000ULL) & 0xffULL); }", 1, -1, NULL},
		{"int main(void) { return sizeof(__builtin_bswap64(1)) == 8; }", 1, -1, NULL}
	};
	static const struct run_case lp64_cases[] = {
		{"long g(void) { return 1L << 40; } int main(void) { return (int)(g() >> 38); }", 4, -1, NULL},
		{"int main(void) { return __builtin_bswap64(0x0102030405060708UL) == 0x0807060504030201UL; }", 1, -1, NULL}
	};

	run_cases(cases, sizeof(cases) / sizeof(cases[0]));
	run_cases_on(lp64_cases, sizeof(lp64_cases) / sizeof(lp64_cases[0]), LP64_TARGET_COUNT);
}

/*
 * Returns the operation of the instruction that defines a vreg operand, or -1 when no instruction does.
 */
static int
defining_op(
	const struct ir_func *func,
	const struct ir_operand *operand)
{
	const struct ir_block *block;
	const struct ir_inst *inst;
	uint32_t block_number;
	uint32_t index;

	/* Only a vreg has a definition. */
	if (operand->kind != IR_OPD_VREG)
		return -1;

	/* Walks every instruction of every block until one defines the vreg. */
	for (block_number = 0;
	     block_number < ir_block_count(func);
	     block_number++) {
		block = ir_block_at(func, block_number);
		for (index = 0;
		     index < ir_inst_count(block);
		     index++) {
			inst = ir_inst_at(block, index);
			if (inst->result == operand->u.vreg)
				return (int)inst->op;
		}
	}

	/* A parameter, or a vreg no instruction defines. */
	return -1;
}

/*
 * Checks how a va_list is handed to a function and read in it: a pointer
 * (i386, ppc64, m68k, riscv64) is passed by its value and read through the
 * address of the parameter's object; an array (x86_64, ppc32) is passed as
 * the address of its element, which is the list the callee reads.
 */
static void
test_irgen_va_list_abi(void)
{
	static const char source[] =
	    "int vf(const char *f, __builtin_va_list ap);\n"
	    "int f(const char *s, ...) { __builtin_va_list ap; int r; __builtin_va_start(ap, s); r = vf(s, ap); __builtin_va_end(ap); return r; }\n"
	    "int take(__builtin_va_list ap) { return __builtin_va_arg(ap, int); }\n";
	static const char *const names[] = {"x86_64", "riscv64", "i386", "ppc32", "ppc64", "m68k"};
	static const int by_value[] = {0, 1, 1, 0, 1, 1};
	struct fe_test_unit unit;
	const struct fe_symbol *symbol;
	const struct ir_func *func;
	const struct ir_call *call;
	const struct ir_inst *fetch;
	unsigned index;
	int status;

	/* Each target, with the form of its va_list. */
	for (index = 0;
	     index < sizeof(names) / sizeof(names[0]);
	     index++) {
		status = fe_test_open(&unit, names[index], source, 0);
		CHECK_I64(status, 0);
		if (status != 0)
			continue;

		status = fe_test_parse(&unit);
		CHECK_I64(status, 0);
		if (status != 0) {
			fe_test_close(&unit);
			continue;
		}

		/* The caller: the second argument is the loaded pointer, or the address of the array's element. */
		symbol = find_function(&unit, "f");
		status = fe_irgen_function(&unit.ctx, (struct fe_symbol *)symbol, symbol->function);
		CHECK_I64(status, 0);
		func = ir_symbol_at(&unit.module, symbol->ir_symbol - 1)->func;
		call = nth_call(func, 0);
		CHECK(call != NULL);
		if (call != NULL) {
			CHECK_U64(call->arg_count, 2);
			CHECK_U64(call->args[1].type, ir_pointer_type(&unit.module));
			if (by_value[index] != 0)
				CHECK_I64(defining_op(func, &call->args[1].value), (int)IR_LOAD);
			else
				CHECK_I64(defining_op(func, &call->args[1].value), (int)IR_SLOTADDR);
		}

		/* The callee: va_arg walks the parameter's own object (its slot), or the array whose address the parameter holds (loaded from its slot). */
		symbol = find_function(&unit, "take");
		status = fe_irgen_function(&unit.ctx, (struct fe_symbol *)symbol, symbol->function);
		CHECK_I64(status, 0);
		func = ir_symbol_at(&unit.module, symbol->ir_symbol - 1)->func;
		fetch = first_inst(func, IR_VAARG);
		CHECK(fetch != NULL);
		if (fetch != NULL) {
			if (by_value[index] != 0)
				CHECK_I64(defining_op(func, &fetch->a[0]), (int)IR_SLOTADDR);
			else
				CHECK_I64(defining_op(func, &fetch->a[0]), (int)IR_LOAD);
		}

		CHECK_U64(fe_test_error_count(&unit), 0);
		fe_test_close(&unit);
	}
}

/*
 * Checks variable argument lists and a call of the interpreter's printf (C90 7.8).
 */
static void
test_irgen_varargs(void)
{
	static const struct run_case cases[] = {
		{"#include <stdarg.h>\nint sum(int n, ...) { va_list ap; int t = 0; va_start(ap, n); t += va_arg(ap, int); t += va_arg(ap, int); t += va_arg(ap, int); va_end(ap); return t; } int main(void) { return sum(3, 1, 2, 3); }", 6, -1, NULL},
		{"#include <stdarg.h>\ndouble avg(int n, ...) { va_list ap; double d; va_start(ap, n); d = va_arg(ap, double); d += va_arg(ap, double); va_end(ap); return d; } int main(void) { return (int)avg(2, 1.5, 2.5); }", 4, -1, NULL},
		{"#include <stdarg.h>\nint twice(int n, ...) { va_list ap, bp; int a, b; va_start(ap, n); va_copy(bp, ap); a = va_arg(ap, int); b = va_arg(bp, int); va_end(ap); va_end(bp); return a * 10 + b; } int main(void) { return twice(0, 4); }", 44, -1, NULL},
		{"#include <stdarg.h>\nint first(va_list ap) { return va_arg(ap, int); } int f(int n, ...) { va_list ap; int r; va_start(ap, n); r = first(ap); va_end(ap); return r; } int main(void) { return f(1, 42); }", 42, -1, NULL},
		{"#include <stdarg.h>\nlong lsum(int n, ...) { va_list ap; long t = 0; va_start(ap, n); t += va_arg(ap, long); t += va_arg(ap, long); va_end(ap); return t; } int main(void) { return (int)(lsum(2, 3000000000L, 5L) - 3000000000L); }", 5, -1, NULL},
		{"int printf(const char *, ...);\nint main(void) { printf(\"%d %s\\n\", 3, \"ab\"); return 0; }", 0, -1, "3 ab\n"},
		{"int printf(const char *, ...);\nint main(void) { printf(\"%ld|%li|%5ld|%05ld|%.3ld|%lu|%lx\\n\", (long)-2, (long)-7, (long)-2, (long)-2, (long)-2, (unsigned long)4000000000UL, (unsigned long)0xfffffffeUL); return 0; }", 0, -1, "-2|-7|   -2|-0002|-002|4000000000|fffffffe\n"}
	};

	run_cases(cases, sizeof(cases) / sizeof(cases[0]));
}

/*
 * Checks floating arithmetic and comparisons in the three formats (C90 6.3, 6.1.3.1; IEEE 754 is the target's format).
 */
static void
test_irgen_floats(void)
{
	static const struct run_case cases[] = {
		/* binary64: 0.1 + 0.2 is 0x3fd3333333333334 and 0.3 is 0x3fd3333333333333, worked out by hand. */
		{"int main(void) { double a = 0.1, b = 0.2; return a + b == 0.3; }", 0, -1, NULL},
		/* binary32: 1/3 is 0x3eaaaaab, three times it is 1.0000000298 and rounds to exactly 1.0. */
		{"int main(void) { float f = 1.0f / 3.0f; return f * 3.0f == 1.0f; }", 1, -1, NULL},
		{"int main(void) { return (int)(2.5 * 2); }", 5, -1, NULL},
		{"int main(void) { double a = 5.5, b = 2.0; return (int)(a - b) * 10 + (int)(a * b) + (int)(a / b); }", 43, -1, NULL},
		{"int main(void) { float a = 5.5f, b = 2.0f; return (int)(a - b) * 10 + (int)(a * b) + (int)(a / b); }", 43, -1, NULL},
		{"int main(void) { return 1.5 + 1.5 == 3.0; }", 1, -1, NULL},
		{"int main(void) { double d = 2.5; return (int)-d; }", 254, -1, NULL},
		{"int main(void) { double a = 7.0, b = 2.0; return (int)(a / b * 10); }", 35, -1, NULL},
		/* Overflow gives infinity and 0/0 a NaN, which is unordered with everything and unequal to itself. */
		{"int main(void) { double d = 1e300 * 1e300; return d > 1e308; }", 1, -1, NULL},
		{"int main(void) { double z = 0.0; double n = z / z; return n != n; }", 1, -1, NULL},
		{"int main(void) { double z = 0.0; double n = z / z; return n == n; }", 0, -1, NULL},
		{"int main(void) { double z = 0.0; double n = z / z; return n < 1.0 || n > 1.0 || n <= 1.0 || n >= 1.0; }", 0, -1, NULL},
		/* float is not double: 0.1f is a different number from 0.1. */
		{"int main(void) { float f = 0.1f; double d = f; return d == 0.1; }", 0, -1, NULL},
		{"int main(void) { double d = 0.1f; return (float)d == 0.1f; }", 1, -1, NULL},
		{"int main(void) { int i = 7; float f = i; return (int)(f / 2 * 10); }", 35, -1, NULL},
		{"int main(void) { unsigned u = 4000000000u; double d = u; return d > 3e9; }", 1, -1, NULL},
		{"int main(void) { long l = -5; double d = l; return (int)d; }", 251, -1, NULL},
		{"int main(void) { long double x = 1.5L; return (int)(x * 2); }", 3, -1, NULL},
		{"int main(void) { double d = 1.25; long double x = d; x += 0.25L; d = x; return (int)(d * 4); }", 6, -1, NULL}
	};

	run_cases(cases, sizeof(cases) / sizeof(cases[0]));
}

/*
 * Checks the initialization of automatic objects (C90 6.5.7) and the slots they live in.
 */
static void
test_irgen_locals_init(void)
{
	static const struct run_case cases[] = {
		{"int main(void) { int a[5] = { 1 }; return a[0] + a[4]; }", 1, -1, NULL},
		{"int main(void) { struct { int x; char c[3]; } s = { 7, \"ab\" }; return s.x + s.c[1] + s.c[2]; }", 105, -1, NULL},
		{"int main(void) { char *p = \"xyz\"; return p[2]; }", 122, -1, NULL},
		{"int main(void) { int x = 3, y = x + 1; return x * y; }", 12, -1, NULL},
		{"int main(void) { char c = 'a'; return c; }", 97, -1, NULL},
		{"int main(void) { int a[3] = {1,2,3}; return a[0] + a[1] + a[2]; }", 6, -1, NULL},
		{"struct P { int a; int b; }; int main(void) { struct P p = {1, 2}; return p.a * 10 + p.b; }", 12, -1, NULL},
		{"struct P { int a; int b; }; struct Q { struct P q; int z; }; int main(void) { struct Q s = {{1, 2}, 3}; return s.q.a * 100 + s.q.b * 10 + s.z; }", 123, -1, NULL},
		{"struct P { int a; int b; }; int main(void) { struct P p = {5}; return p.a + p.b; }", 5, -1, NULL},
		{"int main(void) { int m[2][2] = {{1, 2}, {3, 4}}; return m[1][0] * 10 + m[0][1]; }", 32, -1, NULL},
		{"int main(void) { char b[8] = \"ab\"; return b[1] + b[5]; }", 98, -1, NULL},
		{"int main(void) { struct { unsigned a:3; unsigned b:5; } s = {5, 17}; return s.a + s.b; }", 22, -1, NULL},
		{"struct P { int a; int b; }; int main(void) { struct P q = {3, 4}; struct P r = q; return r.b; }", 4, -1, NULL},
		{"int f(void) { return 9; } int main(void) { int x = f(); return x; }", 9, -1, NULL},
		{"int main(void) { float f = 1.5f; return (int)(f * 2); }", 3, -1, NULL},
		{"int main(void) { unsigned char u = 200; return u; }", 200, -1, NULL},
		{"int main(void) { int a[] = {1, 2, 3}; return (int)sizeof(a) / (int)sizeof(a[0]); }", 3, -1, NULL},
		{"int main(void) { static int n = 5; n++; return n; }", 6, -1, NULL},
		{"int main(void) { int n = 4; { int m = n + 1; n = m * 2; } return n; }", 10, -1, NULL}
	};
	static const struct run_case lp64_cases[] = {
		{"union U { int i; char c; }; int main(void) { union U u = {65}; return u.c; }", 65, -1, NULL}
	};
	static const char slot_source[] =
	    "int setjmp(void *b) { return 0; }\n"
	    "int twice(void) { int x = 1; int y = 2; setjmp(0); return x + y; }\n"
	    "int plain(void) { int x = 1; int y = 2; return x + y; }\n"
	    "int taken(void) { int x = 1; int *p = &x; return *p + x; }\n"
	    "int vol(void) { volatile int v; v = 1; v; return v; }\n"
	    "int volderef(volatile int *p) { *p = 2; return *p + 0; }\n"
	    "int notvol(void) { int v; v = 1; v; return v; }\n"
	    "int zinit(void) { int a[5] = {1}; return a[0] + a[4]; }\n";
	static const char abi_source[] =
	    "int g1(signed char a, unsigned char b, unsigned c) { return a + b + c; }\n"
	    "signed char r1(void) { return -1; }\n"
	    "unsigned short r2(void) { return 7; }\n"
	    "int v(int n, ...);\n"
	    "int old();\n"
	    "struct P { int a, b; };\n"
	    "int sum(struct P v);\n"
	    "int usesum(void) { struct P p; p.a = 1; return sum(p); }\n"
	    "int caller(void) { int x = g1(-1, 255, 5u); x += r1(); x += r2(); x += v(1, 2, 3); x += old(4); return x; }\n";
	struct fe_test_unit unit;
	const struct fe_symbol *symbol;
	const struct ir_func *func;
	const struct ir_call *call;
	const struct ir_inst *copy;
	unsigned long index;
	unsigned long all_taken;
	unsigned long none_taken;
	int status;

	run_cases(cases, sizeof(cases) / sizeof(cases[0]));
	run_cases_on(lp64_cases, sizeof(lp64_cases) / sizeof(lp64_cases[0]), LP64_TARGET_COUNT);

	/* 7.6.2.1: after setjmp returns again, locals must be in memory, so every slot of the function that calls it is address taken; an ordinary function keeps promotable slots. */
	status = fe_test_open(&unit, "x86_64", slot_source, 0);
	CHECK_I64(status, 0);
	if (status != 0)
		return;

	status = fe_test_parse(&unit);
	CHECK_I64(status, 0);
	if (status == 0) {
		symbol = find_function(&unit, "twice");
		CHECK(symbol != NULL);
		status = fe_irgen_function(&unit.ctx, (struct fe_symbol *)symbol, symbol->function);
		CHECK_I64(status, 0);
		func = ir_symbol_at(&unit.module, symbol->ir_symbol - 1)->func;
		CHECK(func != NULL);
		all_taken = 0;
		for (index = 0;
		     index < func->slots.count;
		     index++)
			all_taken += ir_slot_at(func, (uint32_t)index)->address_taken;

		CHECK_U64(func->slots.count, 2);
		CHECK_U64(all_taken, 2);

		symbol = find_function(&unit, "plain");
		status = fe_irgen_function(&unit.ctx, (struct fe_symbol *)symbol, symbol->function);
		CHECK_I64(status, 0);
		func = ir_symbol_at(&unit.module, symbol->ir_symbol - 1)->func;
		none_taken = 0;
		for (index = 0;
		     index < func->slots.count;
		     index++)
			none_taken += ir_slot_at(func, (uint32_t)index)->address_taken;

		CHECK_U64(func->slots.count, 2);
		CHECK_U64(none_taken, 0);

		/* An object whose address is taken stays in memory while the others of the function may be promoted. */
		symbol = find_function(&unit, "taken");
		status = fe_irgen_function(&unit.ctx, (struct fe_symbol *)symbol, symbol->function);
		CHECK_I64(status, 0);
		func = ir_symbol_at(&unit.module, symbol->ir_symbol - 1)->func;
		none_taken = 0;
		for (index = 0;
		     index < func->slots.count;
		     index++)
			none_taken += ir_slot_at(func, (uint32_t)index)->address_taken;

		CHECK_U64(func->slots.count, 2);
		CHECK_U64(none_taken, 1);

		/* 6.5.3: every access to a volatile object is kept: the store, the read of the expression statement and the read of the return. */
		symbol = find_function(&unit, "vol");
		status = fe_irgen_function(&unit.ctx, (struct fe_symbol *)symbol, symbol->function);
		CHECK_I64(status, 0);
		func = ir_symbol_at(&unit.module, symbol->ir_symbol - 1)->func;
		CHECK_U64(count_accesses(func, IR_LOAD, IR_FLAG_VOLATILE), 2);
		CHECK_U64(count_accesses(func, IR_STORE, IR_FLAG_VOLATILE), 1);
		CHECK_U64(ir_slot_at(func, 0)->address_taken, 1);

		symbol = find_function(&unit, "volderef");
		status = fe_irgen_function(&unit.ctx, (struct fe_symbol *)symbol, symbol->function);
		CHECK_I64(status, 0);
		func = ir_symbol_at(&unit.module, symbol->ir_symbol - 1)->func;
		CHECK_U64(count_accesses(func, IR_LOAD, IR_FLAG_VOLATILE), 1);
		CHECK_U64(count_accesses(func, IR_STORE, IR_FLAG_VOLATILE), 1);

		/* An object that is not volatile is read by the expression statement only if it is a use of the value: no access is marked, and the lone name is not loaded. */
		symbol = find_function(&unit, "notvol");
		status = fe_irgen_function(&unit.ctx, (struct fe_symbol *)symbol, symbol->function);
		CHECK_I64(status, 0);
		func = ir_symbol_at(&unit.module, symbol->ir_symbol - 1)->func;
		CHECK_U64(count_accesses(func, IR_LOAD, IR_FLAG_VOLATILE), 0);
		CHECK_U64(count_accesses(func, IR_LOAD, 0), 1);

		/* 6.5.7: the parts of an aggregate that the initializer does not name are zero, so the object is cleared first. */
		symbol = find_function(&unit, "zinit");
		status = fe_irgen_function(&unit.ctx, (struct fe_symbol *)symbol, symbol->function);
		CHECK_I64(status, 0);
		func = ir_symbol_at(&unit.module, symbol->ir_symbol - 1)->func;
		CHECK_U64(count_accesses(func, IR_MEMSET, 0), 1);
	}


	/* The description of a call carries what the back end needs: how narrow values are widened, what is variable and what a prototype did not promise. */
	fe_test_close(&unit);
	status = fe_test_open(&unit, "x86_64", abi_source, 0);
	CHECK_I64(status, 0);
	if (status != 0)
		return;

	status = fe_test_parse(&unit);
	CHECK_I64(status, 0);
	if (status == 0) {
		symbol = find_function(&unit, "g1");
		status = fe_irgen_function(&unit.ctx, (struct fe_symbol *)symbol, symbol->function);
		CHECK_I64(status, 0);
		func = ir_symbol_at(&unit.module, symbol->ir_symbol - 1)->func;
		CHECK_U64(ir_param_at(func, 0)->ext, IR_EXT_SIGN);
		CHECK_U64(ir_param_at(func, 1)->ext, IR_EXT_ZERO);
		CHECK_U64(ir_param_at(func, 2)->ext, IR_EXT_ZERO);
		CHECK_U64(func->ret_ext, IR_EXT_SIGN);

		symbol = find_function(&unit, "r1");
		status = fe_irgen_function(&unit.ctx, (struct fe_symbol *)symbol, symbol->function);
		CHECK_I64(status, 0);
		func = ir_symbol_at(&unit.module, symbol->ir_symbol - 1)->func;
		CHECK_U64(func->ret_ext, IR_EXT_SIGN);

		symbol = find_function(&unit, "r2");
		status = fe_irgen_function(&unit.ctx, (struct fe_symbol *)symbol, symbol->function);
		CHECK_I64(status, 0);
		func = ir_symbol_at(&unit.module, symbol->ir_symbol - 1)->func;
		CHECK_U64(func->ret_ext, IR_EXT_ZERO);

		/* 6.3.2.2: an aggregate is passed by value, so the call gets a private copy: one copy, and the argument is not the object itself. */
		symbol = find_function(&unit, "usesum");
		status = fe_irgen_function(&unit.ctx, (struct fe_symbol *)symbol, symbol->function);
		CHECK_I64(status, 0);
		func = ir_symbol_at(&unit.module, symbol->ir_symbol - 1)->func;
		CHECK_U64(count_accesses(func, IR_MEMCPY, 0), 1);
		call = nth_call(func, 0);
		CHECK(call != NULL);
		if (call != NULL) {
			CHECK_U64(call->args[0].type, IR_BLK);
			CHECK(call->args[0].agg != NULL);
			copy = first_inst(func, IR_MEMCPY);
			CHECK(copy != NULL);
			if (copy != NULL) {
				CHECK_U64(call->args[0].value.kind, IR_OPD_VREG);
				CHECK_U64(call->args[0].value.u.vreg, copy->a[0].u.vreg);
			}
		}

		symbol = find_function(&unit, "caller");
		status = fe_irgen_function(&unit.ctx, (struct fe_symbol *)symbol, symbol->function);
		CHECK_I64(status, 0);
		func = ir_symbol_at(&unit.module, symbol->ir_symbol - 1)->func;
		call = nth_call(func, 0);
		CHECK(call != NULL);
		if (call != NULL) {
			CHECK_U64(call->arg_count, 3);
			CHECK_U64(call->args[0].ext, IR_EXT_SIGN);
			CHECK_U64(call->args[1].ext, IR_EXT_ZERO);
			CHECK_U64(call->args[2].ext, IR_EXT_ZERO);
			CHECK_U64(call->unprototyped, 0);
			CHECK_U64(call->variadic, 0);
			CHECK_U64(call->fixed_count, 3);
			CHECK_U64(call->ret_ext, IR_EXT_SIGN);
		}

		call = nth_call(func, 1);
		CHECK(call != NULL);
		if (call != NULL)
			CHECK_U64(call->ret_ext, IR_EXT_SIGN);

		call = nth_call(func, 2);
		CHECK(call != NULL);
		if (call != NULL)
			CHECK_U64(call->ret_ext, IR_EXT_ZERO);

		call = nth_call(func, 3);
		CHECK(call != NULL);
		if (call != NULL) {
			CHECK_U64(call->arg_count, 3);
			CHECK_U64(call->fixed_count, 1);
			CHECK_U64(call->variadic, 1);
			CHECK_U64(call->unprototyped, 0);
		}

		call = nth_call(func, 4);
		CHECK(call != NULL);
		if (call != NULL) {
			CHECK_U64(call->arg_count, 1);
			CHECK_U64(call->fixed_count, 1);
			CHECK_U64(call->variadic, 0);
			CHECK_U64(call->unprototyped, 1);
		}
	}

	fe_test_close(&unit);
}

/*
 * Runs each case on the targets its status list names.
 */
static void
run_target_cases(
	const struct target_case *cases,
	unsigned count)
{
	struct zc_buf output;
	unsigned index;
	unsigned target;
	int status;
	int result;

	/* A target with -1 does not run the program. */
	for (index = 0; index < count; index++) {
		for (target = 0; target < sizeof(target_names) / sizeof(target_names[0]); target++) {
			if (cases[index].status[target] < 0)
				continue;

			zc_buf_init(&output);
			status = -1;
			result = fe_test_run(target_names[target], cases[index].source, &status, &output);
			if (result != 0 || status != cases[index].status[target])
				printf("target case %u on %s gave %d (run %d), expected %d: %s\n", index, target_names[target], status, result, cases[index].status[target], cases[index].source);

			CHECK_I64(result, 0);
			CHECK_I64(status, cases[index].status[target]);
			zc_buf_free(&output);
		}
	}
}

/*
 * Counts the instructions of a function whose type is the given one.
 */
static unsigned long
count_of_type(
	const struct ir_func *func,
	enum ir_type type)
{
	const struct ir_block *block;
	const struct ir_inst *inst;
	unsigned long count;
	uint32_t block_number;
	uint32_t index;

	/* Walks every instruction of every block. */
	count = 0;
	for (block_number = 0;
	     block_number < ir_block_count(func);
	     block_number++) {
		block = ir_block_at(func, block_number);
		for (index = 0;
		     index < ir_inst_count(block);
		     index++) {
			inst = ir_inst_at(block, index);
			if (inst->type == type)
				count++;
		}
	}

	/* Succeeded: how many instructions have the type. */
	return count;
}

/*
 * Checks that the IR type of an address is the integer of the target's pointer: I32 on i386, ppc32 and m68k, I64 on the others.
 */
static void
test_irgen_pointer_type(void)
{
	static const char source[] =
		"static int g;\n"
		"int *f(int i) { int a[4]; return i ? a + i : &g; }\n"
		"int d(int *p, int *q) { return (int)(p - q); }\n"
		"int *u(int *p, int i) { return p - i; }\n"
		"enum { M = -1 };\nint *n(int *p) { return p + M; }\n";
	static const enum ir_type expected[] = {IR_I64, IR_I64, IR_I64, IR_I32, IR_I32, IR_I64, IR_I32};
	struct fe_test_unit unit;
	const struct fe_symbol *symbol;
	const struct ir_func *func;
	const struct ir_inst *inst;
	unsigned target;
	int status;

	for (target = 0; target < sizeof(target_names) / sizeof(target_names[0]); target++) {
		status = fe_test_open(&unit, target_names[target], source, 0);
		CHECK_I64(status, 0);
		if (status != 0)
			continue;

		status = fe_test_parse(&unit);
		CHECK_I64(status, 0);
		if (status != 0) {
			fe_test_close(&unit);
			continue;
		}

		/* The slot address, the global address, the sum with the scaled index and the result are all of the pointer's width. */
		symbol = find_function(&unit, "f");
		status = fe_irgen_function(&unit.ctx, (struct fe_symbol *)symbol, symbol->function);
		CHECK_I64(status, 0);
		func = ir_symbol_at(&unit.module, symbol->ir_symbol - 1)->func;
		CHECK_U64(func->ret_type, expected[target]);
		inst = first_inst(func, IR_SLOTADDR);
		CHECK(inst != NULL);
		if (inst != NULL)
			CHECK_U64(inst->type, expected[target]);

		inst = first_inst(func, IR_GLOBALADDR);
		CHECK(inst != NULL);
		if (inst != NULL)
			CHECK_U64(inst->type, expected[target]);

		inst = first_inst(func, IR_ADD);
		CHECK(inst != NULL);
		if (inst != NULL)
			CHECK_U64(inst->type, expected[target]);

		/* The index is an int: it is widened to the pointer's width on a 64-bit target and not converted on a 32-bit one. */
		inst = first_inst(func, IR_SEXT);
		if (expected[target] == IR_I64)
			CHECK(inst != NULL);
		else
			CHECK(inst == NULL);

		/* No instruction of a 32-bit target has a 64-bit type. */
		if (expected[target] == IR_I32)
			CHECK_U64(count_of_type(func, IR_I64), 0);

		/* A pointer difference is a subtraction and a division in the pointer's width, then cut to int on a 64-bit target. */
		symbol = find_function(&unit, "d");
		status = fe_irgen_function(&unit.ctx, (struct fe_symbol *)symbol, symbol->function);
		CHECK_I64(status, 0);
		func = ir_symbol_at(&unit.module, symbol->ir_symbol - 1)->func;
		inst = first_inst(func, IR_SUB);
		CHECK(inst != NULL);
		if (inst != NULL)
			CHECK_U64(inst->type, expected[target]);

		inst = first_inst(func, IR_SDIV);
		CHECK(inst != NULL);
		if (inst != NULL)
			CHECK_U64(inst->type, expected[target]);

		if (expected[target] == IR_I32)
			CHECK_U64(count_accesses(func, IR_TRUNC, 0), 0);
		else
			CHECK_U64(count_accesses(func, IR_TRUNC, 0), 1);

		/* p - i subtracts a scaled index. */
		symbol = find_function(&unit, "u");
		status = fe_irgen_function(&unit.ctx, (struct fe_symbol *)symbol, symbol->function);
		CHECK_I64(status, 0);
		func = ir_symbol_at(&unit.module, symbol->ir_symbol - 1)->func;
		inst = first_inst(func, IR_SUB);
		CHECK(inst != NULL);
		if (inst != NULL)
			CHECK_U64(inst->type, expected[target]);

		/* p + M with M = -1 adds the offset -4 as an immediate of the pointer's width: 0xfffffffc on a 32-bit target, 2^64 - 4 on a 64-bit one. */
		symbol = find_function(&unit, "n");
		status = fe_irgen_function(&unit.ctx, (struct fe_symbol *)symbol, symbol->function);
		CHECK_I64(status, 0);
		func = ir_symbol_at(&unit.module, symbol->ir_symbol - 1)->func;
		inst = first_inst(func, IR_ADD);
		CHECK(inst != NULL);
		if (inst != NULL) {
			CHECK_U64(inst->a[1].kind, IR_OPD_IMM);
			if (expected[target] == IR_I32)
				CHECK_U64(inst->a[1].u.imm, 0xfffffffcUL);
			else
				CHECK_U64(inst->a[1].u.imm, ~(uint64_t)3);
		}

		fe_test_close(&unit);
	}
}

/*
 * Checks what the target decides: the width of size_t and of pointers, the byte order of data in memory and the layout of bit-fields.
 *
 * The status of each program is worked out by hand from the target's rules
 * (the order of target_names: x86_64, arm64, riscv64, i386, ppc32, ppc64,
 * m68k).  Bytes of a value: a little endian target keeps the least
 * significant first, a big endian one the most significant first.  A
 * bit-field of a big endian target takes bits from the most significant end
 * of its unit.
 */
static void
test_irgen_target_rules(void)
{
	static const struct target_case cases[] = {
		/* size_t and ptrdiff_t have the size of a pointer: 8 * 16 + 8 on LP64, 4 * 16 + 4 on ILP32. */
		{"int main(void) { return (int)sizeof(sizeof(int)) * 16 + (int)sizeof((char *)0 - (char *)0); }", {136, 136, 136, 68, 68, 136, 68}},
		{"int main(void) { return (int)sizeof(long) * 16 + (int)sizeof(void *); }", {136, 136, 136, 68, 68, 136, 68}},
		/* A pointer difference is a signed count: q - p is -5 (95 with 100 added) with the elements of 4 bytes. */
		{"int main(void) { int a[10]; int *p = &a[7]; int *q = &a[2]; return (int)(p - q) * 10 + (int)(q - p) + 100 - 50; }", {95, 95, 95, 95, 95, 95, 95}},
		/* A negative index scales and sign-extends: p[-3] is a[1], p[i - 1] with i = -3 is a[0]. */
		{"int main(void) { short a[6] = {1,2,3,4,5,6}; short *p = &a[4]; int i = -3; return p[i] * 10 + *(p + i - 1); }", {21, 21, 21, 21, 21, 21, 21}},
		/* A pointer converted to size_t and back keeps its distance. */
		{"int main(void) { char buf[8]; char *p = buf + 5; return (int)((__SIZE_TYPE__)p - (__SIZE_TYPE__)buf); }", {5, 5, 5, 5, 5, 5, 5}},
		{"int main(void) { char buf[8]; char *p = buf + 5; return (int)((long long)(__SIZE_TYPE__)p - (long long)(__SIZE_TYPE__)buf); }", {5, 5, 5, 5, 5, 5, 5}},
		/* The addresses held in static data: a pointer and an array of pointers to strings. */
		{"int g = 7; int *gp = &g; int main(void) { return *gp; }", {7, 7, 7, 7, 7, 7, 7}},
		{"const char *names[] = {\"ab\", \"cd\"}; int main(void) { return names[1][1]; }", {100, 100, 100, 100, 100, 100, 100}},
		/* The bytes of 0x01020304: byte 0 times 10 plus byte 3. */
		{"union U { unsigned i; unsigned char c[4]; }; int main(void) { union U u; u.i = 0x01020304; return u.c[0] * 10 + u.c[3]; }", {41, 41, 41, 41, 14, 14, 14}},
		/* The bytes of 0x0a0b (byte 0). */
		{"int main(void) { unsigned short h = 0x0a0b; unsigned char *p = (unsigned char *)&h; return p[0]; }", {11, 11, 11, 11, 10, 10, 10}},
		/* The bytes of 0x0102030405060708: byte 0 times 10 plus byte 7. */
		{"int main(void) { unsigned long long q = 0x0102030405060708ULL; unsigned char *p = (unsigned char *)&q; return p[0] * 10 + p[7]; }", {81, 81, 81, 81, 18, 18, 18}},
		/* 1.0f is 0x3f800000: byte 3 is 0x3f in little endian order, byte 0 in big endian order; 2.5 is 0x4004000000000000. */
		{"int main(void) { float f = 1.0f; unsigned char *p = (unsigned char *)&f; if (p[0] == 0 && p[3] == 0x3f) return 1; if (p[0] == 0x3f && p[3] == 0) return 2; return 0; }", {1, 1, 1, 1, 2, 2, 2}},
		{"int main(void) { double d = 2.5; unsigned char *p = (unsigned char *)&d; if (p[7] == 0x40 && p[6] == 4) return 1; if (p[0] == 0x40 && p[1] == 4) return 2; return 0; }", {1, 1, 1, 1, 2, 2, 2}},
		/* A static float and a static wide character are written in the byte order too. */
		{"static float f = 1.0f; int main(void) { unsigned char *p = (unsigned char *)&f; if (p[3] == 0x3f && p[0] == 0) return 1; if (p[0] == 0x3f && p[3] == 0) return 2; return 0; }", {1, 1, 1, 1, 2, 2, 2}},
		{"static __WCHAR_TYPE__ w[] = L\"A\"; int main(void) { unsigned char *p = (unsigned char *)w; if (p[0] == 0x41 && p[3] == 0) return 1; if (p[3] == 0x41 && p[0] == 0) return 2; return 0; }", {1, 1, 1, 1, 2, 2, 2}},
		/* {char; double; int}: the double is aligned to 8 on LP64 and ppc32, 4 on i386, 2 on m68k: 24, 24, 24, 16, 24, 24, 14. */
		{"struct M { char c; double d; int i; }; int main(void) { return (int)sizeof(struct M); }", {24, 24, 24, 16, 24, 24, 14}},
		/* {char; long long}: 16 with the long long aligned to 8, 12 on i386 (4), 10 on m68k (2). */
		{"struct M { char c; long long v; }; int main(void) { return (int)sizeof(struct M); }", {16, 16, 16, 12, 16, 16, 10}},
		/* packed, aligned(4): {char c; int i;} puts i at 1 and is 8 bytes (5 rounded up to 4). */
		{"struct P { char c; int i; } __attribute__((packed, aligned(4))); int main(void) { struct P p; return (int)sizeof(struct P) * 10 + (int)((char *)&p.i - (char *)&p); }", {81, 81, 81, 81, 81, 81, 81}},
		/* The kernel interface struct stat is packed to 4 only where long is 32 bits: its size and the offset of st_atim. */
		{"#include <sys/stat.h>\nint main(void) { return (int)sizeof(struct stat); }", {112, 112, 112, 80, 92, 112, 80}},
		{"#include <sys/stat.h>\n#include <stddef.h>\nint main(void) { return (int)offsetof(struct stat, st_atim); }", {48, 48, 48, 36, 36, 48, 36}}
	};

	run_target_cases(cases, sizeof(cases) / sizeof(cases[0]));
}

/*
 * Checks bit-field bytes and neighbors on every target, with the layout of each worked out by hand.
 *
 * {unsigned a:3, b:5, c:9} holding 5, 17, 300: a little endian unit is
 * 5 + 17 * 8 + 300 * 256 = 0x12c8d, so the bytes are 8d 2c 01 00 (byte 0 is
 * 141, byte 1 is 44).  A big endian unit is 5 << 29 | 17 << 24 | 300 << 15 =
 * 0xb1960000, so the bytes are b1 96 00 00 (177 and 150).  m68k takes the
 * same bits as bytes b1 96 00 (the fields are read and written in the
 * smallest unit that covers each).
 */
static void
test_irgen_bitfield_bytes(void)
{
	static const struct target_case cases[] = {
		{"struct S { unsigned a:3; unsigned b:5; unsigned c:9; }; int main(void) { struct S s; unsigned char *p = (unsigned char *)&s; p[0] = p[1] = p[2] = p[3] = 0; s.a = 5; s.b = 17; s.c = 300; return p[0]; }", {141, 141, 141, 141, 177, 177, 177}},
		{"struct S { unsigned a:3; unsigned b:5; unsigned c:9; }; int main(void) { struct S s; unsigned char *p = (unsigned char *)&s; p[0] = p[1] = p[2] = p[3] = 0; s.a = 5; s.b = 17; s.c = 300; return p[1]; }", {44, 44, 44, 44, 150, 150, 150}},
		{"struct S { unsigned a:3; unsigned b:5; unsigned c:9; }; int main(void) { struct S s; unsigned char *p = (unsigned char *)&s; p[0] = p[1] = p[2] = p[3] = 0; s.a = 5; s.b = 17; s.c = 300; return s.a == 5 && s.b == 17 && s.c == 300 && sizeof(struct S) == 4; }", {1, 1, 1, 1, 1, 1, 1}},
		/* A static and an automatic initializer give the same bytes as the assignments. */
		{"struct S { unsigned a:3; unsigned b:5; unsigned c:9; }; static struct S g = {5, 17, 300}; int main(void) { unsigned char *p = (unsigned char *)&g; return p[0]; }", {141, 141, 141, 141, 177, 177, 177}},
		{"struct S { unsigned a:3; unsigned b:5; unsigned c:9; }; static struct S g = {5, 17, 300}; int main(void) { unsigned char *p = (unsigned char *)&g; return p[1]; }", {44, 44, 44, 44, 150, 150, 150}},
		{"struct S { unsigned a:3; unsigned b:5; unsigned c:9; }; int main(void) { struct S s = {5, 17, 300}; unsigned char *p = (unsigned char *)&s; return p[1]; }", {44, 44, 44, 44, 150, 150, 150}},
		/* {unsigned a:17; unsigned b:17} holding 0x1ffff and 0x15555: m68k makes a 6-byte struct whose bytes are ff ff d5 55 40 00; the others start b in a second unit (8 bytes): little endian ff ff 01 00 55 55 01 00, big endian ff ff 80 00 aa aa 80 00. */
		{"struct S { unsigned a:17; unsigned b:17; }; int main(void) { return (int)sizeof(struct S); }", {8, 8, 8, 8, 8, 8, 6}},
		{"struct S { unsigned a:17; unsigned b:17; }; int main(void) { struct S s; unsigned char *p = (unsigned char *)&s; unsigned i; for (i = 0; i < sizeof s; i++) p[i] = 0; s.a = 0x1ffff; s.b = 0x15555; return p[2]; }", {1, 1, 1, 1, 128, 128, 213}},
		{"struct S { unsigned a:17; unsigned b:17; }; int main(void) { struct S s; unsigned char *p = (unsigned char *)&s; unsigned i; for (i = 0; i < sizeof s; i++) p[i] = 0; s.a = 0x1ffff; s.b = 0x15555; return p[4]; }", {85, 85, 85, 85, 170, 170, 64}},
		{"struct S { unsigned a:17; unsigned b:17; }; int main(void) { struct S s; unsigned char *p = (unsigned char *)&s; unsigned i; for (i = 0; i < sizeof s; i++) p[i] = 0; s.a = 0x1ffff; s.b = 0x15555; return s.a == 0x1ffff && s.b == 0x15555; }", {1, 1, 1, 1, 1, 1, 1}},
		/* {unsigned char x[3]; unsigned a:9; unsigned char y}: the neighbors stay and the bytes of a are ff and 01 (little endian), ff and 80 (big endian) at byte 4 and 5; m68k puts a at bytes 3 and 4 and the struct is 6 bytes, the others 8. */
		{"struct S { unsigned char x[3]; unsigned a:9; unsigned char y; }; int main(void) { return (int)sizeof(struct S); }", {8, 8, 8, 8, 8, 8, 6}},
		{"struct S { unsigned char x[3]; unsigned a:9; unsigned char y; };\nint main(void) { struct S s; unsigned char *p = (unsigned char *)&s; unsigned i; for (i = 0; i < sizeof s; i++) p[i] = 0; s.x[2] = 0x55; s.y = 0xaa; s.a = 0x1ff; return s.x[2] == 0x55 && s.y == 0xaa && s.a == 0x1ff && p[2] == 0x55 ? 1 : 0; }", {1, 1, 1, 1, 1, 1, 1}},
		{"struct S { unsigned char x[3]; unsigned a:9; unsigned char y; };\nint main(void) { struct S s; unsigned char *p = (unsigned char *)&s; unsigned i; for (i = 0; i < sizeof s; i++) p[i] = 0; s.a = 0x1ff;\n#ifdef __m68k__\nreturn p[3] == 0xff ? p[4] : 0;\n#else\nreturn p[4] == 0xff ? p[5] : 0;\n#endif\n}", {1, 1, 1, 1, 128, 128, 128}},
		/* A bit-field in a union: {unsigned a:17; char c} holds a in the first bits: little endian bytes ff ff 01, big endian ff ff 80 (m68k: ff ff 80 in a 4-byte unit). */
		{"union U { unsigned a:17; char c; }; int main(void) { union U u; unsigned char *p = (unsigned char *)&u; p[0] = p[1] = p[2] = 0; u.a = 0x1ffff; return p[2]; }", {1, 1, 1, 1, 128, 128, 128}},
		/* A signed bit-field reads back with its sign, on every target. */
		{"struct S { int a:3; int b:13; }; int main(void) { struct S s; s.a = -2; s.b = -100; return s.a == -2 && s.b == -100; }", {1, 1, 1, 1, 1, 1, 1}},
		{"struct S { char c; int x:17; char d; }; int main(void) { struct S s; s.c = 1; s.d = 2; s.x = -65536; return s.c == 1 && s.d == 2 && s.x == -65536; }", {1, 1, 1, 1, 1, 1, 1}}
	};

	run_target_cases(cases, sizeof(cases) / sizeof(cases[0]));
}

/*
 * Checks the bit-fields of packed structs and unions on every target.
 *
 * A packed bit-field takes the next bit.  {unsigned a:3, b:7, c:22} holding
 * 5, 100 and 3000000 is 5 | 100 << 3 | 3000000 << 10 = 0xb71b0325 in a little
 * endian unit (bytes 25 03 1b b7) and 5 << 29 | 100 << 22 | 3000000 =
 * 0xb92dc6c0 in a big endian one (bytes b9 2d c6 c0), the bytes GCC and
 * clang give.  {int a:30, b:30} puts b in bytes 3 to 7, which only a unit of
 * 8 bytes covers, wider than the type of b; holding 7 and -5 its bytes are
 * 07 00 00 c0 fe ff ff 0f (little endian) and 00 00 00 1f ff ff ff b0.  A zero-width bit-field moves b
 * to the next multiple of the alignment of int (4, 2 on m68k) and gives that
 * alignment to the struct only on arm64.
 */
static void
test_irgen_packed_bitfields(void)
{
	static const struct target_case cases[] = {
		{"struct __attribute__((packed)) S { unsigned a:3; unsigned b:7; unsigned c:22; }; int main(void) { struct S s; unsigned char *p = (unsigned char *)&s; p[0] = p[1] = p[2] = p[3] = 0; s.a = 5; s.b = 100; s.c = 3000000; return p[1]; }", {3, 3, 3, 3, 45, 45, 45}},
		{"struct __attribute__((packed)) S { unsigned a:3; unsigned b:7; unsigned c:22; }; int main(void) { struct S s; unsigned char *p = (unsigned char *)&s; p[0] = p[1] = p[2] = p[3] = 0; s.a = 5; s.b = 100; s.c = 3000000; return p[3]; }", {183, 183, 183, 183, 192, 192, 192}},
		{"struct __attribute__((packed)) S { unsigned a:3; unsigned b:7; unsigned c:22; }; int main(void) { struct S s; s.a = 5; s.b = 100; s.c = 3000000; return s.a == 5 && s.b == 100 && s.c == 3000000 && sizeof(struct S) == 4 && __alignof__(struct S) == 1; }", {1, 1, 1, 1, 1, 1, 1}},
		/* A static and an automatic initializer give the same bytes. */
		{"struct __attribute__((packed)) S { unsigned a:3; unsigned b:7; unsigned c:22; }; static struct S g = {5, 100, 3000000}; int main(void) { unsigned char *p = (unsigned char *)&g; return p[0]; }", {37, 37, 37, 37, 185, 185, 185}},
		{"struct __attribute__((packed)) S { unsigned a:3; unsigned b:7; unsigned c:22; }; int main(void) { struct S s = {5, 100, 3000000}; unsigned char *p = (unsigned char *)&s; return p[2]; }", {27, 27, 27, 27, 198, 198, 198}},
		/* {char c; unsigned a:7, b:2; char d}: b crosses into byte 2 and the neighbors stay. */
		{"struct __attribute__((packed)) S { char c; unsigned a:7; unsigned b:2; char d; }; int main(void) { struct S s; s.c = 0x55; s.d = 0x2a; s.a = 0x7f; s.b = 2; s.a = 0x41; return s.c == 0x55 && s.d == 0x2a && s.a == 0x41 && s.b == 2 && sizeof(struct S) == 4; }", {1, 1, 1, 1, 1, 1, 1}},
		/* {int a:30, b:30}: 8 bytes; b keeps its sign through a unit wider than int. */
		{"struct __attribute__((packed)) E { int a:30; int b:30; }; int main(void) { struct E e; e.a = 7; e.b = -5; return e.a == 7 && e.b == -5 && (e.b = 300000000) == 300000000 && e.a == 7 && sizeof(struct E) == 8; }", {1, 1, 1, 1, 1, 1, 1}},
		{"struct __attribute__((packed)) E { int a:30; int b:30; }; static struct E g = {7, -5}; int main(void) { unsigned char *p = (unsigned char *)&g; return (p[3] >> 4) * 16 + (p[7] & 15); }", {207, 207, 207, 207, 16, 16, 16}},
		/* A zero-width bit-field: 5 bytes, 8 on arm64, 3 on m68k. */
		{"struct __attribute__((packed)) Z { unsigned a:3; int :0; unsigned b:3; }; int main(void) { return (int)sizeof(struct Z) * 10 + (int)__alignof__(struct Z); }", {51, 84, 51, 51, 51, 51, 31}},
		/* A packed union {unsigned a:3; unsigned short b:9}: 2 bytes, alignment 1. */
		{"union __attribute__((packed)) U { unsigned a:3; unsigned short b:9; }; int main(void) { union U u; u.b = 0x1ff; return (int)sizeof(union U) * 10 + (int)__alignof__(union U) + (u.a == 7) * 100; }", {121, 121, 121, 121, 121, 121, 121}},
		/* A field whose unit does not lie within the struct.  {unsigned a:4, b:32} is 5 bytes, b is bits 4 to 35 and its unit of 8 reaches 3 bytes beyond; holding a = 10 and b = 0x12345678 the bytes are 8a 67 45 23 01 (little endian) and a1 23 45 67 80 (big endian). */
		{"struct __attribute__((packed)) D { unsigned a:4; unsigned b:32; }; int main(void) { struct D s; unsigned char *p = (unsigned char *)&s; unsigned i; for (i = 0; i < 5; i++) p[i] = 0; s.a = 10; s.b = 0x12345678; return p[0]; }", {138, 138, 138, 138, 161, 161, 161}},
		{"struct __attribute__((packed)) D { unsigned a:4; unsigned b:32; }; int main(void) { struct D s; unsigned char *p = (unsigned char *)&s; unsigned i; for (i = 0; i < 5; i++) p[i] = 0; s.a = 10; s.b = 0x12345678; return p[4]; }", {1, 1, 1, 1, 128, 128, 128}},
		{"struct __attribute__((packed)) D { unsigned a:4; unsigned b:32; }; int main(void) { struct D s; s.a = 10; s.b = 0x12345678; s.b = 0xffffffff; s.a = 5; return s.a == 5 && s.b == 0xffffffffu && (s.b = 7) == 7 && s.a == 5 && sizeof(struct D) == 5; }", {1, 1, 1, 1, 1, 1, 1}},
		/* The static and the automatic initializer give the same bytes. */
		{"struct __attribute__((packed)) D { unsigned a:4; unsigned b:32; }; static struct D g = {10, 0x12345678}; int main(void) { unsigned char *p = (unsigned char *)&g; return p[4]; }", {1, 1, 1, 1, 128, 128, 128}},
		{"struct __attribute__((packed)) D { unsigned a:4; unsigned b:32; }; int main(void) { struct D s = {10, 0x12345678}; unsigned char *p = (unsigned char *)&s; return p[0]; }", {138, 138, 138, 138, 161, 161, 161}},
		/* {unsigned char a:7; unsigned short b:10; unsigned char c:7} is 3 bytes and b touches all of them, so its unit of 4 reaches beyond; the next element must not change.  With b = 0x3ff the bytes of the second element are 80 ff 01 (little endian) and 01 ff 80 (big endian). */
		{"struct __attribute__((packed)) T { unsigned char a:7; unsigned short b:10; unsigned char c:7; }; int main(void) { struct T t[3]; unsigned char *p = (unsigned char *)t; unsigned i; for (i = 0; i < 9; i++) p[i] = 0; t[1].b = 0x3ff; return p[3]; }", {128, 128, 128, 128, 1, 1, 1}},
		{"struct __attribute__((packed)) T { unsigned char a:7; unsigned short b:10; unsigned char c:7; }; int main(void) { struct T t[3]; unsigned char *p = (unsigned char *)t; unsigned i; for (i = 0; i < 9; i++) p[i] = 0; t[1].b = 0x3ff; return p[5]; }", {1, 1, 1, 1, 128, 128, 128}},
		{"struct __attribute__((packed)) T { unsigned char a:7; unsigned short b:10; unsigned char c:7; }; int main(void) { struct T t[3]; unsigned char *p = (unsigned char *)t; unsigned i, n = 0; for (i = 0; i < 9; i++) p[i] = 0; t[1].b = 0x3ff; for (i = 0; i < 9; i++) if (i < 3 || i > 5) n += p[i]; return n == 0 && t[1].b == 0x3ff && t[1].a == 0 && t[1].c == 0 && t[0].b == 0 && t[2].b == 0 && sizeof(t) == 9; }", {1, 1, 1, 1, 1, 1, 1}},
		/* The fields around b and the neighbors stay through writes in every order, with ++ and a compound assignment. */
		{"struct __attribute__((packed)) T { unsigned char a:7; unsigned short b:10; unsigned char c:7; }; int main(void) { struct T t[3]; unsigned char *p = (unsigned char *)t; unsigned i; for (i = 0; i < 9; i++) p[i] = 0xff; t[1].a = 0; t[1].b = 0x3fe; t[1].b++; t[1].c = 0; t[1].a |= 0x41; t[1].b -= 0x100; t[1].c += 5; return t[1].a == 0x41 && t[1].b == 0x2ff && t[1].c == 5 && t[0].b == 0x3ff && t[2].b == 0x3ff && t[0].a == 0x7f && t[2].c == 0x7f && p[2] == 0xff && p[6] == 0xff; }", {1, 1, 1, 1, 1, 1, 1}},
		/* The initializers: a = 1, b = 0x3ff, c = 2 are 81 ff 05 (little endian) and 03 ff 82 (big endian). */
		{"struct __attribute__((packed)) T { unsigned char a:7; unsigned short b:10; unsigned char c:7; }; static struct T g[2] = {{1, 0x3ff, 2}, {3, 0x155, 4}}; int main(void) { unsigned char *p = (unsigned char *)g; return p[2] * (g[1].b == 0x155 && g[1].a == 3 && g[1].c == 4 && g[0].b == 0x3ff); }", {5, 5, 5, 5, 130, 130, 130}},
		{"struct __attribute__((packed)) T { unsigned char a:7; unsigned short b:10; unsigned char c:7; }; int main(void) { struct T t = {1, 0x3ff, 2}; unsigned char *p = (unsigned char *)&t; return p[1] == 0xff ? p[0] : 0; }", {129, 129, 129, 129, 3, 3, 3}},
		{"struct __attribute__((packed)) T { unsigned char a:7; unsigned short b:10; unsigned char c:7; }; int main(void) { struct T t = {1, 0x3ff, 2}; unsigned char *p = (unsigned char *)&t; return p[2]; }", {5, 5, 5, 5, 130, 130, 130}},
		/* A packed union {unsigned a:20} is 3 bytes; 0xabcde is de bc 0a (little endian) or ab cd e0 (big endian), and the next element stays. */
		{"union __attribute__((packed)) U { unsigned a:20; }; int main(void) { union U u[2]; unsigned char *p = (unsigned char *)u; unsigned i; for (i = 0; i < 6; i++) p[i] = 0; u[0].a = 0xabcde; return u[0].a == 0xabcde ? p[2] + (p[3] | p[4] | p[5]) * 100 : 0; }", {10, 10, 10, 10, 224, 224, 224}},
		{"union __attribute__((packed)) U { unsigned a:20; }; int main(void) { union U u[2]; u[0].a = 0xabcde; u[1].a = 0x12345; return u[0].a == 0xabcde && u[1].a == 0x12345 && sizeof(union U) == 3; }", {1, 1, 1, 1, 1, 1, 1}},
		/* A bit-field of 40 bits declared packed, between two chars, is bytes 1 to 5 of 7: 0x1234567890 is 90 78 56 34 12 (little endian) and 12 34 56 78 90 (big endian); the chars stay and a signed field keeps its sign. */
		{"struct M { char c; long long b:40 __attribute__((packed)); char e; }; int main(void) { struct M s; unsigned char *p = (unsigned char *)&s; s.c = 0x11; s.e = 0x22; s.b = 0x1234567890LL; return p[1]; }", {144, 144, 144, 144, 18, 18, 18}},
		{"struct M { char c; long long b:40 __attribute__((packed)); char e; }; int main(void) { struct M s; unsigned char *p = (unsigned char *)&s; s.c = 0x11; s.e = 0x22; s.b = 0x1234567890LL; return p[5]; }", {18, 18, 18, 18, 144, 144, 144}},
		{"struct M { char c; long long b:40 __attribute__((packed)); char e; }; int main(void) { struct M s; s.c = 0x11; s.e = 0x22; s.b = -2; return s.b == -2 && s.c == 0x11 && s.e == 0x22 && (s.b = 0x1234567890LL) == 0x1234567890LL && s.c == 0x11 && s.e == 0x22 && sizeof(struct M) == 7; }", {1, 1, 1, 1, 1, 1, 1}},
		/* {char c; unsigned x:24;} is 4 bytes with x in bytes 1 to 3: 0x123456 is 56 34 12 (little endian) and 12 34 56 (big endian); c stays. */
		{"struct S { char c; unsigned x:24; }; int main(void) { struct S s; unsigned char *p = (unsigned char *)&s; p[0] = 0x11; p[1] = p[2] = p[3] = 0xff; s.x = 0x123456; return p[1]; }", {86, 86, 86, 86, 18, 18, 18}},
		{"struct S { char c; unsigned x:24; }; int main(void) { struct S s; unsigned char *p = (unsigned char *)&s; p[0] = 0x11; p[1] = p[2] = p[3] = 0xff; s.x = 0x123456; return p[3]; }", {18, 18, 18, 18, 86, 86, 86}},
		{"struct S { char c; unsigned x:24; }; int main(void) { struct S s; s.c = 0x11; s.x = 0xabcdef; return s.c == 0x11 && s.x == 0xabcdef && (s.x = 0x123456) == 0x123456 && s.c == 0x11 && sizeof(struct S) == 4; }", {1, 1, 1, 1, 1, 1, 1}},
		/* {char c; unsigned x:8; char d;}: c and d stay through writes of x and the other way round. */
		{"struct S { char c; unsigned x:8; char d; }; int main(void) { struct S s; s.c = 1; s.d = 2; s.x = 0xff; s.c += 2; s.d += 3; return s.c == 3 && s.d == 5 && s.x == 0xff && (s.x = 0x5a) == 0x5a && s.c == 3 && s.d == 5 && sizeof(struct S) == 4; }", {1, 1, 1, 1, 1, 1, 1}},
		/* The same with the struct packed, and with a member after x: {char c; unsigned x:24; char d} is 5 bytes. */
		{"struct __attribute__((packed)) S { char c; unsigned x:24; char d; }; int main(void) { struct S s; s.c = 1; s.d = 2; s.x = 0xabcdef; s.c += 2; s.d += 3; return s.c == 3 && s.d == 5 && s.x == 0xabcdef && (s.x = 0x123456) == 0x123456 && s.c == 3 && s.d == 5 && sizeof(struct S) == 5; }", {1, 1, 1, 1, 1, 1, 1}},
		{"struct S { unsigned x:24; char d; }; int main(void) { struct S s; s.d = 2; s.x = 0xabcdef; return s.d == 2 && s.x == 0xabcdef && (s.x = 0x123456) == 0x123456 && s.d == 2 && sizeof(struct S) == 4; }", {1, 1, 1, 1, 1, 1, 1}},
		/* A zero width separates a and b: they are the bytes 0 and 1 (a is the low nibble of byte 0 on a little endian target and the high one on a big endian target). */
		{"struct Z { unsigned short a:4; unsigned char :0; unsigned short b:4; }; int main(void) { struct Z z; unsigned char *p = (unsigned char *)&z; p[0] = p[1] = 0; z.a = 0xf; z.b = 5; return p[0] == 0xf || p[0] == 0xf0 ? p[1] : 0; }", {5, 5, 5, 5, 80, 80, 80}},
		{"struct Z { unsigned short a:4; unsigned char :0; unsigned short b:4; }; int main(void) { struct Z z; z.a = 0xa; z.b = 5; z.a = 3; return z.a == 3 && z.b == 5 && sizeof(struct Z) == 2; }", {1, 1, 1, 1, 1, 1, 1}},
		/* {unsigned long long a:40} that is not packed: 6 bytes on m68k, where the unit of 8 at offset 0 would reach the next element, so a is written as bytes 0 to 4 of its room (0x123456789a is 9a 78 56 34 12 little endian, 12 34 56 78 9a big endian); 8 bytes elsewhere.  The next element, a char after a, a union and both initializers stay right. */
		{"struct N { unsigned long long a:40; }; int main(void) { struct N n[2]; unsigned char *p = (unsigned char *)n; unsigned i, k = 0; for (i = 0; i < sizeof n; i++) p[i] = 0xee; n[0].a = 0x123456789aULL; for (i = sizeof n[0]; i < sizeof n; i++) k += p[i] != 0xee; return k == 0 && n[0].a == 0x123456789aULL ? p[0] : 0; }", {154, 154, 154, 154, 18, 18, 18}},
		{"struct N { unsigned long long a:40; }; int main(void) { struct N n[2]; unsigned char *p = (unsigned char *)n; unsigned i; for (i = 0; i < sizeof n; i++) p[i] = 0xee; n[1].a = 0x1234567890ULL; n[1].a += 0x10; n[1].a ^= 0xffffffffffULL; for (i = 0; i < sizeof n[0]; i++) if (p[i] != 0xee) return 0; return n[1].a == (0x12345678a0ULL ^ 0xffffffffffULL) && n[0].a == 0xeeeeeeeeeeULL && (int)sizeof(struct N) * 10 + (int)__alignof__(struct N) == (int)sizeof n[0] * 10 + (int)__alignof__(struct N); }", {1, 1, 1, 1, 1, 1, 1}},
		{"struct N { unsigned long long a:40; char d; }; int main(void) { struct N s; s.d = 7; s.a = 0x1234567890ULL; s.d += 1; s.a ^= 0xffffffffffULL; return s.d == 8 && s.a == (0x1234567890ULL ^ 0xffffffffffULL) && (s.a = 5) == 5 && s.d == 8; }", {1, 1, 1, 1, 1, 1, 1}},
		{"union U { unsigned long long a:40; }; int main(void) { union U u[2]; unsigned char *p = (unsigned char *)u; unsigned i, k = 0; for (i = 0; i < sizeof u; i++) p[i] = 0xee; u[0].a = 0x123456789aULL; for (i = sizeof u[0]; i < sizeof u; i++) k += p[i] != 0xee; return k == 0 && u[0].a == 0x123456789aULL ? p[4] : 0; }", {18, 18, 18, 18, 154, 154, 154}},
		{"struct N { unsigned long long a:40; }; static struct N g[2] = {{0x123456789aULL}, {0x0102030405ULL}}; int main(void) { unsigned char *p = (unsigned char *)g; return g[0].a == 0x123456789aULL && g[1].a == 0x0102030405ULL ? p[0] : 0; }", {154, 154, 154, 154, 18, 18, 18}},
		{"struct N { unsigned long long a:40; }; int main(void) { struct N n[2] = {{0x123456789aULL}, {0x0102030405ULL}}; unsigned char *p = (unsigned char *)n; return n[0].a == 0x123456789aULL && n[1].a == 0x0102030405ULL ? p[4] : 0; }", {18, 18, 18, 18, 154, 154, 154}},
		/* {char c; unsigned x:16} puts x in bytes 1 and 2, a unit of 2 that is not aligned (riscv64 reads and writes it a byte at a time); 0x1234 is 34 12 (little endian) and 12 34 (big endian), and c stays. */
		{"struct S { char c; unsigned x:16; }; int main(void) { struct S s[2]; unsigned char *p = (unsigned char *)s; unsigned i; for (i = 0; i < sizeof s; i++) p[i] = 0xff; s[1].c = 0x11; s[1].x = 0x1234; return p[4] == 0x11 && s[1].x == 0x1234 && s[0].x == 0xffff ? p[5] : 0; }", {52, 52, 52, 52, 18, 18, 18}},
		{"struct S { char c; unsigned x:16; }; int main(void) { struct S s[2]; s[1].c = 0x11; s[1].x = 0xfedc; s[1].x += 0x11; s[1].c ^= 0x33; return s[1].c == 0x22 && s[1].x == 0xfeed && (s[1].x = 0x8001) == 0x8001 && s[1].c == 0x22 && sizeof(struct S) == 4; }", {1, 1, 1, 1, 1, 1, 1}}
	};

	run_target_cases(cases, sizeof(cases) / sizeof(cases[0]));
	test_irgen_packed_bitfield_volatile();
	test_irgen_bitfield_room_volatile();
	test_irgen_volatile_discarded();
	test_irgen_volatile_chosen();
	test_irgen_unnamed_member_volatile();
}

/*
 * Checks that a volatile object whose value is thrown away is read all the
 * same: a scalar, a member and a bit-field by one load, a structure and a
 * union by one copy, whether the value is dropped by a cast to void, by an
 * expression statement or by a comma.  An object that is not volatile is not
 * read, and an lvalue of an incomplete structure has no size to read.
 */
static void
test_irgen_volatile_discarded(void)
{
	static const char source[] =
	    "typedef volatile struct { int x[4]; } S; typedef volatile union { int a; char b; } U; typedef volatile int V;\n"
	    "typedef struct { V m; } M; typedef volatile struct { unsigned a:3; } B; struct I;\n"
	    "void a(V *p) { (void)*p; } void b(V *p) { *p; } int c(V *p) { return (void)*p, 3; } void d(M *p) { (void)p->m; } void e(B *p) { (void)p->a; }\n"
	    "void f(S *p) { (void)*p; } void g(S *p) { *p; } void h(U *p) { (void)*p; }\n"
	    "void i(int *p) { (void)*p; } void j(M *p) { (void)*p; } void k(volatile struct I *p) { (void)*p; }\n";
	static const struct volatile_case cases[] = {
		{ "a", 1, 0, 0 },
		{ "b", 1, 0, 0 },
		{ "c", 1, 0, 0 },
		{ "d", 1, 0, 0 },
		{ "e", 1, 0, 0 },
		{ "f", 0, 1, 1 },
		{ "g", 0, 1, 1 },
		{ "h", 0, 1, 1 },
		{ "i", 0, 0, 0 },
		{ "j", 0, 0, 0 },
		{ "k", 0, 0, 0 }
	};

	/* No copy but the ones of the volatile objects is made. */
	check_volatile_reads(source, cases, ZC_COUNTOF(cases));
}

/*
 * Checks that a volatile structure that ?: or a comma chose is read by one
 * copy, whether the value is thrown away or used.  Each result of ?: is read
 * by itself, and a structure that is not volatile is not copied.
 */
static void
test_irgen_volatile_chosen(void)
{
	static const char source[] =
	    "typedef struct { int x[4]; } N; typedef volatile N S;\n"
	    "void a(int n, S *p, S *q) { (void)(n ? *p : *q); } void b(int n, S *p) { n, *p; } void c(int n, S *p, N *q) { n ? *p : *q; }\n"
	    "void d(int n, N *p, N *q) { (void)(n ? *p : *q); n, *p; } int e(int n, S *p, S *q) { return (n ? *p : *q).x[1]; }\n"
	    "void f(int n, N *o, S *p, S *q) { *o = n ? *p : *q; } void g(int n, S *p, S *q) { n ? (n + 1 ? *p : *q) : (n, *q); }\n"
	    "void h(int n, N *o, S *p) { *o = (n, *p); }\n";
	static const char plain_source[] =
	    "typedef struct { int x[4]; } N; typedef volatile N S; typedef volatile double _Complex C;\n"
	    "void a(C *p) { (void)*p; } void b(C *p) { *p; } void c(int n, C *p, C *q) { (void)(n ? *p : *q); } void d(int n, C *p) { (void)(n, *p); }\n"
	    "void e(double _Complex *p) { (void)*p; } void f(int n, double _Complex *p, double _Complex *q) { (void)(n ? *p : *q); }\n"
	    "void g(N *o, S *p) { *o = *p; } void h(S *o, N *p) { *o = *p; } void i(S *p) { N o = *p; (void)o; } void j(N *o, N *p) { *o = *p; }\n";
	static const struct volatile_case cases[] = {
		{ "a", 0, 2, 2 },
		{ "b", 0, 1, 1 },
		{ "c", 0, 1, 1 },
		{ "d", 0, 0, 0 },
		{ "e", 0, 2, 2 },
		{ "f", 0, 2, 3 },
		{ "g", 0, 3, 3 },
		{ "h", 0, 1, 2 }
	};
	static const struct volatile_case plain_cases[] = {
		{ "a", 0, 1, 1 },
		{ "b", 0, 1, 1 },
		{ "c", 0, 2, 2 },
		{ "d", 0, 1, 1 },
		{ "e", 0, 0, 0 },
		{ "f", 0, 0, 0 },
		{ "g", 0, 1, 1 },
		{ "h", 0, 1, 1 },
		{ "i", 0, 1, 1 },
		{ "j", 0, 0, 1 }
	};

	/* The assignment copies the value once more, out of the temporary. */
	check_volatile_reads(source, cases, ZC_COUNTOF(cases));

	/* A complex number is read the same way, and the copy of an assignment or an initialization is marked when either side is volatile. */
	check_volatile_reads(plain_source, plain_cases, ZC_COUNTOF(plain_cases));
}

/*
 * Checks that a member of a volatile unnamed struct or union is read as
 * volatile: the members of such a member have its qualifiers, as those of a
 * volatile object do.
 */
static void
test_irgen_unnamed_member_volatile(void)
{
	static const char source[] =
	    "struct S { struct { int a; } volatile; union { volatile struct { int c; }; long l; }; int b; };\n"
	    "struct S y;\n"
	    "int twice(void) { y.a; y.a; return y.b; }\n"
	    "int through(struct S *p) { return p->a + p->c; }\n"
	    "int plain(struct S *p) { return p->b; }\n";
	static const struct volatile_case cases[] = {
		{ "twice", 2, 0, 0 },
		{ "through", 2, 0, 0 },
		{ "plain", 0, 0, 0 }
	};

	check_volatile_reads(source, cases, ZC_COUNTOF(cases));
}

/* Generates the functions the cases name and checks how many volatile loads and copies each of them makes. */
static void
check_volatile_reads(
	const char *source,
	const struct volatile_case *cases,
	size_t count)
{
	struct fe_test_unit unit;
	const struct fe_symbol *symbol;
	const struct ir_func *func;
	const struct ir_inst *copy;
	size_t index;
	int status;

	status = fe_test_open(&unit, "x86_64", source, 0);
	CHECK_I64(status, 0);
	if (status != 0)
		return;

	/* The unit is C17, which has the complex types, so the keyword table is built again after the options change. */
	unit.options.standard = FE_STD_C17;
	unit.pp_options.standard = PP_STD_C17;
	fe_lexer_init(&unit.ctx.lexer, unit.pp, &unit.ctx.arena, unit.target, &unit.options, &unit.diag);

	status = fe_test_parse(&unit);
	CHECK_I64(status, 0);
	for (index = 0;
	     status == 0 && index < count;
	     index++) {
		symbol = find_function(&unit, cases[index].name);
		CHECK(symbol != NULL);
		if (symbol == NULL)
			break;

		status = fe_irgen_function(&unit.ctx, (struct fe_symbol *)symbol, symbol->function);
		CHECK_I64(status, 0);
		if (status != 0)
			break;

		/* Every volatile access carries the mark. */
		func = ir_symbol_at(&unit.module, symbol->ir_symbol - 1)->func;
		CHECK_U64(count_accesses(func, IR_LOAD, IR_FLAG_VOLATILE), cases[index].loads);
		CHECK_U64(count_accesses(func, IR_MEMCPY, IR_FLAG_VOLATILE), cases[index].copies);
		CHECK_U64(count_accesses(func, IR_MEMCPY, 0), cases[index].total);

		/* The first copy reads a volatile object, which no other copy reads again. */
		copy = first_inst(func, IR_MEMCPY);
		if (copy != NULL) {
			CHECK(copy->a[1].kind == IR_OPD_VREG);
			CHECK_U64(count_copies_from(func, copy->a[1].u.vreg), 1);
		}
	}

	fe_test_close(&unit);
}

/*
 * Checks that every piece of a packed bit-field whose unit reaches beyond
 * the object is accessed as volatile when the object is.  The field b of
 * {unsigned a:4, b:32} lies in 5 bytes, loaded and stored as 4 and 1 on
 * x86_64; the field a of the union {unsigned a:20} lies in 3 bytes, 2 and 1.
 * Writing b loads the pieces and stores them; reading a loads them.  Each
 * function also stores its parameter to the parameter's slot and loads it
 * once, which is not volatile.  The same accesses through an object that is
 * not volatile carry no mark.
 */
static void
test_irgen_packed_bitfield_volatile(void)
{
	static const char source[] =
	    "struct __attribute__((packed)) D { unsigned a:4; unsigned b:32; };\n"
	    "union __attribute__((packed)) U { unsigned a:20; };\n"
	    "void vwrite(volatile struct D *p) { p->b = 0x12345678; }\n"
	    "unsigned vread(volatile union U *u) { return u->a; }\n"
	    "void plainwrite(struct D *p) { p->b = 0x12345678; }\n";
	static const struct {
		const char *name;
		unsigned long loads;
		unsigned long stores;
		unsigned long volatile_loads;
		unsigned long volatile_stores;
	} expected[] = {
		{"vwrite", 3, 3, 2, 2},
		{"vread", 3, 1, 2, 0},
		{"plainwrite", 3, 3, 0, 0}
	};
	struct fe_test_unit unit;
	const struct fe_symbol *symbol;
	const struct ir_func *func;
	unsigned index;
	int status;

	status = fe_test_open(&unit, "x86_64", source, 0);
	CHECK_I64(status, 0);
	if (status != 0)
		return;

	status = fe_test_parse(&unit);
	CHECK_I64(status, 0);
	for (index = 0;
	     status == 0 && index < sizeof(expected) / sizeof(expected[0]);
	     index++) {
		symbol = find_function(&unit, expected[index].name);
		CHECK(symbol != NULL);
		if (symbol == NULL)
			break;

		status = fe_irgen_function(&unit.ctx, (struct fe_symbol *)symbol, symbol->function);
		CHECK_I64(status, 0);
		if (status != 0)
			break;

		func = ir_symbol_at(&unit.module, symbol->ir_symbol - 1)->func;
		CHECK_U64(count_accesses(func, IR_LOAD, 0), expected[index].loads);
		CHECK_U64(count_accesses(func, IR_STORE, 0), expected[index].stores);
		CHECK_U64(count_accesses(func, IR_LOAD, IR_FLAG_VOLATILE), expected[index].volatile_loads);
		CHECK_U64(count_accesses(func, IR_STORE, IR_FLAG_VOLATILE), expected[index].volatile_stores);
	}

	fe_test_close(&unit);
}

/*
 * Checks that the accesses of op with the volatile mark in a function lie
 * in the bytes [low, high) of the object, and that there are expected of them.
 */
static void
check_volatile_range(
	const struct ir_func *func,
	enum ir_op op,
	int64_t low,
	int64_t high,
	unsigned long expected)
{
	const struct ir_block *block;
	const struct ir_inst *inst;
	unsigned long count;
	uint32_t block_number;
	uint32_t index;

	/* Walks every instruction of every block. */
	count = 0;
	for (block_number = 0;
	     block_number < ir_block_count(func);
	     block_number++) {
		block = ir_block_at(func, block_number);
		for (index = 0;
		     index < ir_inst_count(block);
		     index++) {
			inst = ir_inst_at(block, index);
			if (inst->op != op || (inst->flags & IR_FLAG_VOLATILE) == 0)
				continue;

			count++;
			CHECK(inst->offset >= low);
			CHECK(inst->offset + (int64_t)ir_type_size(inst->type) <= high);
		}
	}

	CHECK_U64(count, expected);
}

/*
 * Checks that a volatile bit-field is read and written only in the bytes that
 * are its own memory location: the bit-fields next to it and the padding may
 * be accessed, a member that is not a bit-field and a bit-field across a
 * zero width may not.  The unit of {char c; unsigned x:24;} reaches c, so x
 * is read and written in pieces of 2 and 1 bytes at bytes 1 to 3; the
 * bit-field of {char c; unsigned x:8; char d;} is the one byte 1; the bit-fields
 * a and b of {unsigned short a:4; unsigned char :0; unsigned short b:4;} are
 * bytes 0 and 1.
 */
static void
test_irgen_bitfield_room_volatile(void)
{
	static const char source[] =
	    "struct A { char c; unsigned x:24; };\n"
	    "struct B { char c; unsigned x:8; char d; };\n"
	    "struct Z { unsigned short a:4; unsigned char :0; unsigned short b:4; };\n"
	    "void wa(volatile struct A *p, unsigned v) { p->x = v; }\n"
	    "unsigned ra(volatile struct A *p) { return p->x; }\n"
	    "void wb(volatile struct B *p, unsigned v) { p->x = v; }\n"
	    "void wza(volatile struct Z *p, unsigned v) { p->a = v; }\n"
	    "void wzb(volatile struct Z *p, unsigned v) { p->b = v; }\n";
	static const struct {
		const char *name;
		int64_t low;
		int64_t high;
		unsigned long loads;
		unsigned long stores;
	} expected[] = {
		{"wa", 1, 4, 2, 2},
		{"ra", 1, 4, 2, 0},
		{"wb", 1, 2, 1, 1},
		{"wza", 0, 1, 1, 1},
		{"wzb", 1, 2, 1, 1}
	};
	struct fe_test_unit unit;
	const struct fe_symbol *symbol;
	const struct ir_func *func;
	unsigned index;
	int status;

	status = fe_test_open(&unit, "x86_64", source, 0);
	CHECK_I64(status, 0);
	if (status != 0)
		return;

	status = fe_test_parse(&unit);
	CHECK_I64(status, 0);
	for (index = 0;
	     status == 0 && index < sizeof(expected) / sizeof(expected[0]);
	     index++) {
		symbol = find_function(&unit, expected[index].name);
		CHECK(symbol != NULL);
		if (symbol == NULL)
			break;

		status = fe_irgen_function(&unit.ctx, (struct fe_symbol *)symbol, symbol->function);
		CHECK_I64(status, 0);
		if (status != 0)
			break;

		func = ir_symbol_at(&unit.module, symbol->ir_symbol - 1)->func;
		check_volatile_range(func, IR_LOAD, expected[index].low, expected[index].high, expected[index].loads);
		check_volatile_range(func, IR_STORE, expected[index].low, expected[index].high, expected[index].stores);
	}

	fe_test_close(&unit);
}

/*
 * Checks bit-fields of types other than int: layout, reading and writing, the
 * sign of an enum, and the promotion, on every target.
 *
 * Values referenced: [C17] 6.7.2.1p5, the layout rules of each target's psABI
 * (the declared type's storage unit, the window of the type's alignment on
 * i386 and m68k) and, for the promotion, the rule of clang's
 * isPromotableBitField (a field narrower than int is int, as wide as int is
 * int or unsigned int by its sign, wider is its declared type).  The values
 * are what clang 23 returns from main for the LP64 and the 32-bit big endian
 * targets and i386; those of m68k follow the window rule and are worked out
 * by hand.  An exit status is taken modulo 256, so none is above 255.
 */
static void
test_irgen_bitfield_types(void)
{
#define CLR "unsigned char *p = (unsigned char *)&s; unsigned i; for (i = 0; i < sizeof s; i++) p[i] = 0;"
	static const struct target_case cases[] = {
		/* c1 tcp size */
		{"struct S { unsigned char o; unsigned char snd:4, rcv:4; unsigned int rto; }; int main(void) { return (int)sizeof(struct S) * 10 + (int)__builtin_offsetof(struct S, rto); }", {84, 84, 84, 84, 84, 84, 62}},
		/* c2 tcp byte */
		{"struct S { unsigned char o; unsigned char snd:4, rcv:4; unsigned int rto; }; int main(void) { struct S s; " CLR " s.snd = 0xa; s.rcv = 5; return p[1]; }", {90, 90, 90, 90, 165, 165, 165}},
		/* c3 tcp read */
		{"struct S { unsigned char o; unsigned char snd:4, rcv:4; unsigned int rto; }; int main(void) { struct S s; " CLR " p[1] = 0x5a; return s.snd * 16 + s.rcv; }", {165, 165, 165, 165, 90, 90, 90}},
		/* c4 short after char */
		{"struct S { char c; short n:9; char d; }; int main(void) { struct S s; s.c = 1; s.d = 2; s.n = -3; return (int)sizeof(struct S) * 10 + (s.n == -3 && s.c == 1 && s.d == 2); }", {61, 61, 61, 61, 61, 61, 61}},
		/* c5 ull:20 size */
		{"struct S { char m[6]; unsigned long long x:20; }; int main(void) { struct S s; " CLR " s.x = 0xabcde; return (int)sizeof(struct S) * 10 + (s.x == 0xabcde); }", {161, 161, 161, 121, 161, 161, 101}},
		/* c6 ull:20 align */
		{"struct S { char m[6]; unsigned long long x:20; }; struct A { char c; struct S s; }; int main(void) { return (int)__builtin_offsetof(struct A, s); }", {8, 8, 8, 4, 8, 8, 2}},
		/* c7 ull:20 byte6 */
		{"struct S { char m[6]; unsigned long long x:20; }; int main(void) { struct S s; " CLR " s.x = 0xabcde; return p[6]; }", {0, 0, 0, 222, 0, 0, 171}},
		/* c8 ull:20 byte8 */
		{"struct S { char m[6]; unsigned long long x:20; }; int main(void) { struct S s; " CLR " s.x = 0xabcde; return p[8]; }", {222, 222, 222, 10, 171, 171, 224}},
		/* c9 int+ull:60 */
		{"struct S { int a; unsigned long long x:60; }; int main(void) { struct S s; s.a = 7; s.x = 0x123456789abcdefULL; return (int)sizeof(struct S) * 10 + (s.x == 0x123456789abcdefULL && s.a == 7); }", {161, 161, 161, 121, 161, 161, 121}},
		/* c10 ll :0 */
		{"struct S { char c; long long :0; char d; }; int main(void) { return (int)sizeof(struct S) * 10 + (int)__builtin_offsetof(struct S, d); }", {98, 168, 98, 54, 98, 98, 32}},
		/* c11 short :4 */
		{"struct S { char c; short :4; char d; }; int main(void) { return (int)sizeof(struct S) * 10 + (int)__builtin_offsetof(struct S, d); }", {32, 42, 32, 32, 32, 32, 32}},
		/* c12 enum unsigned */
		{"enum EU { EU0, EU3 = 3 }; struct S { enum EU e:2; }; int main(void) { struct S s; s.e = EU3; return (s.e == EU3) * 10 + (s.e > 0); }", {11, 11, 11, 11, 11, 11, 11}},
		/* c13 enum signed */
		{"enum ES { ESn = -1, ES1 = 1 }; struct S { enum ES e:2; }; int main(void) { struct S s; s.e = ESn; return (s.e == ESn) * 10 + (s.e < 0); }", {11, 11, 11, 11, 11, 11, 11}},
		/* c14 promo sizes */
		{"struct S { unsigned long a:4; unsigned long b:32; unsigned long long d:33; unsigned char h:8; } s; int main(void) { return (sizeof(s.a + 0) == 4) * 100 + (sizeof(s.b + 0) == 4) * 10 + (sizeof(s.d + 0) == 8) + (sizeof(s.h + 0) == 4) * 0; }", {111, 111, 111, 111, 111, 111, 111}},
		/* c15 promo signs */
		{"struct S { unsigned long a:4; unsigned long b:32; unsigned long long c:31; } s; int main(void) { s.a = 15; s.b = 0xffffffffUL; s.c = 1; return ((s.a - 16) < 0) * 100 + (s.b + 1 == 0) * 10 + ((s.c - 2) < 0); }", {111, 111, 111, 111, 111, 111, 111}},
		/* c16 union ull:3 */
		{"union U { unsigned long long x:3; char c; }; int main(void) { union U u; u.c = 0; u.x = 5; return (int)sizeof(union U) * 10 + (u.x == 5); }", {81, 81, 81, 41, 81, 81, 21}},
		/* c17 plain char */
		{"struct S { signed char a:3; char b:5; }; int main(void) { struct S s; s.a = -3; s.b = 31; return (s.a == -3) * 10 + (s.b == 31); }", {10, 11, 11, 10, 11, 11, 10}},
		/* c18 bool+cshort */
		{"struct S { _Bool f:1; const unsigned short h:9; int g:3; }; int main(void) { struct S s = { 1, 300, -2 }; return (int)sizeof(struct S) * 10 + (s.f == 1 && s.h == 300 && s.g == -2); }", {41, 41, 41, 41, 41, 41, 21}},
		/* c19 long:L-1 */
		{"struct S { char c; long x:(int)(sizeof(long) * 8 - 1); }; int main(void) { struct S s; s.c = 3; s.x = -5; return (int)sizeof(struct S) * 10 + (s.x == -5 && s.c == 3); }", {161, 161, 161, 81, 81, 161, 61}},
		/* c20 arm64 union :N */
		{"union U { char c; int :4; }; struct A { char c; union U u; }; int main(void) { return (int)sizeof(union U) * 10 + (int)__builtin_offsetof(struct A, u); }", {11, 44, 11, 11, 11, 11, 11}}
	};

	run_target_cases(cases, sizeof(cases) / sizeof(cases[0]));
#undef CLR
}

/*
 * Runs every test of this program and reports the counts.
 */
int
main(void)
{
	int status;

	/* Runs the tests in the order they are written. */
	test_irgen_arith();
	test_irgen_conversions();
	test_irgen_pointers();
	test_irgen_logical();
	test_irgen_assign();
	test_irgen_bitfields();
	test_irgen_structs();
	test_irgen_low_align_copies();
	test_irgen_raised_parameter_slot();
	test_irgen_overaligned_slots();
	test_irgen_calls();
	test_irgen_varargs();
	test_irgen_va_list_abi();
	test_irgen_floats();
	test_irgen_locals_init();
	test_irgen_pointer_type();
	test_irgen_target_rules();
	test_irgen_bitfield_bytes();
	test_irgen_bitfield_types();
	test_irgen_packed_bitfields();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_fe_irgen_expr");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
