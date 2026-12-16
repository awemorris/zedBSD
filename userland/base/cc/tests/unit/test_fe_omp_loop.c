/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the canonical loop check, the iteration count and the loop
 * variable's value ([OMP52] 4.4.1, printed pages 85 to 90; 4.4.2, printed
 * page 91).
 *
 * Each source is opened with fe_test_open (FE_TEST_NO_CODEGEN unless
 * stated) and openmp is set in both pp_options and options before the first
 * token is read; a C99 or later case sets the standard and initializes the
 * lexer again. The count expression from fe_omp_loop_count and the value
 * expression from fe_omp_loop_value are evaluated with fe_const_eval and
 * compared with hand computations on i386, ppc32 (ILP32) and x86_64 (LP64).
 * Each loop that ends is also run as a plain program with fe_test_run
 * (printing the count and the last value with %lu and %ld), and must agree.
 *
 * Cases to write, each with its expected values derived from the
 * specification or by hand (never from the compiler's output):
 * 1. i = 0; i < 10; i++: 10 iterations, value after the last 10.
 * 2. i <= 10: 11, 11.
 * 3. i < 10; i += 3: 4 ((10 - 1) / 3 + 1), 12.
 * 4. i <= 9; i += 3: 4 (9 / 3 + 1), 12.
 * 5. i = 10; i > 0; i -= 3: 4, -2.
 * 6. i = 10; i > 0; i += -3: 4, -2.
 * 7. i = 10; i != 0; i--: 10, 0.
 * 8. i = 0; i != 10; ++i: 10, 10.
 * 9. unsigned u = 10; u > 0; u -= 2: 5, 0.
 * 10. u = 0xFFFFFFF0u; u != 0x10u; u++: 32 (distance 0x20 in UW), 0x10.
 * 11. i = 5; i < 5 and i = 5; i > 5: 0, 5.
 * 12. long i = -1; i < (unsigned)3u: ILP32 0 (C is unsigned long), LP64 4
 *     (C is long); values -1 and 3.
 * 13. long i = 0; i < (unsigned)5u: 5, 5.
 * 14. int i = 0; i < 5ul: 5 (W unsigned int), 5.
 * 15. int i = -2; i < 3ul: 0 (C unsigned long), -2.
 * 16. int i from INT_MIN to INT_MAX: 4294967295; not run.
 * 17. signed char c = 0; c < 100; c += 7: 15, 105.
 * 18. unsigned char uc = 250; uc != 4; uc++: 10 (distance in UW), 4.
 * 18b. signed char c = 100; c > -50; c -= 7: 22, -54.
 * 18c. signed char c = 100; c > 0; c += -7: 15, -5.
 * 18d. unsigned short us = 65530; us != 4; us++: 10, 4.
 * 19. long long ll = 0; ll < 10; ll += 4: 3, 12.
 * 20. i = i + 2 and i = 2 + i: 5, 10.
 * 21. i = 10; i > 0; i = i - 5: 2, 0.
 * 22. 10 > i and 10 >= i: 10 and 11.
 * 23. The types of 12: ILP32 C, W and UW unsigned long; LP64 C long, W
 *     long, UW unsigned long.
 * 24. The types of 14: C unsigned long, W and UW unsigned int on all
 *     targets.
 * 25. A step of 0 at run time: the divisor becomes 1, count 10, no division
 *     by zero.
 * E1. for followed by while: "must be followed by a for loop".
 * E2. No init or an init that is not an assignment: "the init of a
 *     canonical loop".
 * E3. An explicit cast on the loop variable in the test: "the test of a
 *     canonical loop".
 * E4. No increment, *=, var * 2, another variable: "the increment of a
 *     canonical loop".
 * E5. An increment away from the bound or 0: "toward the bound".
 * E6. != with a step of 2: "with '!='".
 * E7. double, pointer to an incomplete type, _Bool and enum loop variables:
 *     their errors.
 * E8. Pointer bound of another type: "must point to the same type".
 * E9. parallel for followed by a block: "must be followed by a for loop".
 * Also: an unsigned short loop whose step times the iteration number
 * overflows int (the product is taken in unsigned int); loops with the
 * variable on the right in the test (ub < var, ub <= var); a pointer
 * variable (the fields of the loop and the types of the trees); a mistake
 * that is reported already is not reported again; the accepted increments
 * with a step that is not a constant.
 */

#include <stdio.h>
#include <stdint.h>
#include <string.h>

#define CHECK_IMPLEMENTATION
#include "tests/check.h"
#include "lib/zc.h"
#include "lib/zc_num.h"
#include "lib/zc_target.h"
#include "cpp/pp.h"
#include "ir/ir.h"
#include "fe/fe.h"
#include "fe/fe_omp.h"
#include "tests/unit/fe_testlib.h"

/* The targets every row runs on: two with 32-bit long and one with 64-bit long. */
static const char *const target_names[] = { "i386", "ppc32", "x86_64" };

/* How many targets there are, and which of them have a 64-bit long. */
#define TARGET_COUNT	3U
#define TARGET_LP64	2U

/*
 * The value of the loop variable at one logical iteration, on the targets
 * with a 32-bit long and on the one with a 64-bit long.
 */
struct value_point {
	uint64_t index;
	int64_t value32;
	int64_t value64;
};

/* A point that has the same value on every target. */
#define P(index, value) { (index), (value), (value) }

/*
 * One loop: the declaration of the variable and the header of the for
 * statement, the count and the points expected, and the fields of the
 * description of the loop.  A row that is run as a plain program has its
 * own declaration and header when the header declares the variable.
 */
struct loop_row {
	const char *name;
	const char *declaration;	/* in f, before the pragma */
	const char *header;
	const char *run_declaration;	/* in main of the plain program; NULL: the same as declaration */
	const char *run_header;		/* NULL: the same as header */
	int run;			/* 1: also run the loop as a plain program */
	const char *variable;		/* printed by the plain program */
	int variable_unsigned;
	uint64_t count32;
	uint64_t count64;
	unsigned point_count;
	struct value_point points[5];
	int increasing;
	int negated;
	int has_constant;
	int64_t step_constant;
	int on_left;
};

/*
 * Expected from [OMP52] 4.4.2 (printed page 91): the iteration count is the
 * number of times the sequential loop runs, and the value of the variable
 * at iteration k is lb + k * step; every number below is computed by hand
 * from lb, ub and the step of the header.
 */
static const struct loop_row rows[] = {
	{ "1", "int i;", "i = 0; i < 10; i++", NULL, NULL, 1, "i", 0, 10, 10, 4,
	  { P(0, 0), P(1, 1), P(9, 9), P(10, 10) }, 1, 0, 1, 1, 1 },
	{ "2", "int i;", "i = 0; i <= 10; i++", NULL, NULL, 1, "i", 0, 11, 11, 4,
	  { P(0, 0), P(1, 1), P(10, 10), P(11, 11) }, 1, 0, 1, 1, 1 },
	{ "3", "int i;", "i = 0; i < 10; i += 3", NULL, NULL, 1, "i", 0, 4, 4, 4,
	  { P(0, 0), P(1, 3), P(3, 9), P(4, 12) }, 1, 0, 1, 3, 1 },
	{ "4", "int i;", "i = 0; i <= 9; i += 3", NULL, NULL, 1, "i", 0, 4, 4, 4,
	  { P(0, 0), P(1, 3), P(3, 9), P(4, 12) }, 1, 0, 1, 3, 1 },
	{ "5", "int i;", "i = 10; i > 0; i -= 3", NULL, NULL, 1, "i", 0, 4, 4, 4,
	  { P(0, 10), P(1, 7), P(3, 1), P(4, -2) }, 0, 1, 1, 3, 1 },
	{ "6", "int i;", "i = 10; i > 0; i += -3", NULL, NULL, 1, "i", 0, 4, 4, 4,
	  { P(0, 10), P(1, 7), P(3, 1), P(4, -2) }, 0, 0, 1, -3, 1 },
	{ "7", "int i;", "i = 10; i != 0; i--", NULL, NULL, 1, "i", 0, 10, 10, 4,
	  { P(0, 10), P(1, 9), P(9, 1), P(10, 0) }, 0, 1, 1, 1, 1 },
	{ "8", "int i;", "i = 0; i != 10; ++i", NULL, NULL, 1, "i", 0, 10, 10, 4,
	  { P(0, 0), P(1, 1), P(9, 9), P(10, 10) }, 1, 0, 1, 1, 1 },
	{ "9", "unsigned u;", "u = 10; u > 0; u -= 2", NULL, NULL, 1, "u", 1, 5, 5, 4,
	  { P(0, 10), P(1, 8), P(4, 2), P(5, 0) }, 0, 1, 1, 2, 1 },
	{ "10", "unsigned u;", "u = 0xFFFFFFF0u; u != 0x10u; u++", NULL, NULL, 1, "u", 1, 32, 32, 5,
	  { P(0, 0xFFFFFFF0U), P(1, 0xFFFFFFF1U), P(15, 0xFFFFFFFFU), P(16, 0), P(32, 0x10) }, 1, 0, 1, 1, 1 },
	{ "11a", "int i;", "i = 5; i < 5; i++", NULL, NULL, 1, "i", 0, 0, 0, 1,
	  { P(0, 5) }, 1, 0, 1, 1, 1 },
	{ "11b", "int i;", "i = 5; i > 5; i--", NULL, NULL, 1, "i", 0, 0, 0, 1,
	  { P(0, 5) }, 0, 1, 1, 1, 1 },
	{ "12", "", "long i = -1; i < (unsigned)3u; i++", "long i;", "i = -1; i < (unsigned)3u; i++", 1, "i", 0, 0, 4, 4,
	  { P(0, -1), P(1, 0), P(3, 2), P(4, 3) }, 1, 0, 1, 1, 1 },
	{ "13", "", "long i = 0; i < (unsigned)5u; i++", "long i;", "i = 0; i < (unsigned)5u; i++", 1, "i", 0, 5, 5, 4,
	  { P(0, 0), P(1, 1), P(4, 4), P(5, 5) }, 1, 0, 1, 1, 1 },
	{ "14", "", "int i = 0; i < 5ul; i++", "int i;", "i = 0; i < 5ul; i++", 1, "i", 0, 5, 5, 4,
	  { P(0, 0), P(1, 1), P(4, 4), P(5, 5) }, 1, 0, 1, 1, 1 },
	{ "15", "", "int i = -2; i < 3ul; i++", "int i;", "i = -2; i < 3ul; i++", 1, "i", 0, 0, 0, 2,
	  { P(0, -2), P(1, -1) }, 1, 0, 1, 1, 1 },
	{ "16", "", "int i = -2147483647 - 1; i < 2147483647; i++", NULL, NULL, 0, "i", 0, 4294967295U, 4294967295U, 4,
	  { P(0, -2147483647 - 1), P(1, -2147483647), P(4294967294U, 2147483646), P(4294967295U, 2147483647) }, 1, 0, 1, 1, 1 },
	/* The count 2^32 does not fit the width of int, so +1 must be done in unsigned long long. */
	{ "16b", "", "int i = -2147483647 - 1; i <= 2147483647; i++", NULL, NULL, 0, "i", 0, 4294967296U, 4294967296U, 4,
	  { P(0, -2147483647 - 1), P(1, -2147483647), P(4294967295U, 2147483647), P(4294967296U, -2147483647 - 1) }, 1, 0, 1, 1, 1 },
	{ "17", "signed char c;", "c = 0; c < 100; c += 7", NULL, NULL, 1, "c", 0, 15, 15, 4,
	  { P(0, 0), P(1, 7), P(14, 98), P(15, 105) }, 1, 0, 1, 7, 1 },
	{ "18", "unsigned char uc;", "uc = 250; uc != 4; uc++", NULL, NULL, 1, "uc", 1, 10, 10, 4,
	  { P(0, 250), P(1, 251), P(9, 3), P(10, 4) }, 1, 0, 1, 1, 1 },
	{ "18b", "signed char c;", "c = 100; c > -50; c -= 7", NULL, NULL, 1, "c", 0, 22, 22, 4,
	  { P(0, 100), P(1, 93), P(21, -47), P(22, -54) }, 0, 1, 1, 7, 1 },
	{ "18c", "signed char c;", "c = 100; c > 0; c += -7", NULL, NULL, 1, "c", 0, 15, 15, 4,
	  { P(0, 100), P(1, 93), P(14, 2), P(15, -5) }, 0, 0, 1, -7, 1 },
	{ "18d", "unsigned short us;", "us = 65530; us != 4; us++", NULL, NULL, 1, "us", 1, 10, 10, 4,
	  { P(0, 65530), P(1, 65531), P(9, 3), P(10, 4) }, 1, 0, 1, 1, 1 },
	/* 30000 + 5536 = 35536, which is -30000 as a short; the distance is 5536 modulo 65536. */
	{ "short", "short sh;", "sh = 30000; sh != -30000; sh++", NULL, NULL, 1, "sh", 0, 5536, 5536, 4,
	  { P(0, 30000), P(1, 30001), P(5535, -30001), P(5536, -30000) }, 1, 0, 1, 1, 1 },
	/* 30000 down by 25000 is 5000, then -20000, which is not above -20000. */
	{ "short down", "short sh;", "sh = 30000; sh > -20000; sh -= 25000", NULL, NULL, 1, "sh", 0, 2, 2, 3,
	  { P(0, 30000), P(1, 5000), P(2, -20000) }, 0, 1, 1, 25000, 1 },
	/* Plain char: 100 + 160 = 260, which is 4 once the char wraps, on a signed and on an unsigned char; the distance 160 does not fit a signed char. */
	{ "char", "char ch;", "ch = 100; ch != 4; ch++", NULL, NULL, 1, "ch", 0, 160, 160, 3,
	  { P(0, 100), P(1, 101), P(160, 4) }, 1, 0, 1, 1, 1 },
	{ "19", "long long ll;", "ll = 0; ll < 10; ll += 4", NULL, NULL, 1, "ll", 0, 3, 3, 4,
	  { P(0, 0), P(1, 4), P(2, 8), P(3, 12) }, 1, 0, 1, 4, 1 },
	{ "20a", "int i;", "i = 0; i < 10; i = i + 2", NULL, NULL, 1, "i", 0, 5, 5, 4,
	  { P(0, 0), P(1, 2), P(4, 8), P(5, 10) }, 1, 0, 1, 2, 1 },
	{ "20b", "int i;", "i = 0; i < 10; i = 2 + i", NULL, NULL, 1, "i", 0, 5, 5, 4,
	  { P(0, 0), P(1, 2), P(4, 8), P(5, 10) }, 1, 0, 1, 2, 1 },
	{ "21", "int i;", "i = 10; i > 0; i = i - 5", NULL, NULL, 1, "i", 0, 2, 2, 3,
	  { P(0, 10), P(1, 5), P(2, 0) }, 0, 1, 1, 5, 1 },
	{ "22a", "int i;", "i = 0; 10 > i; i++", NULL, NULL, 1, "i", 0, 10, 10, 4,
	  { P(0, 0), P(1, 1), P(9, 9), P(10, 10) }, 1, 0, 1, 1, 0 },
	{ "22b", "int i;", "i = 0; 10 >= i; i++", NULL, NULL, 1, "i", 0, 11, 11, 4,
	  { P(0, 0), P(1, 1), P(10, 10), P(11, 11) }, 1, 0, 1, 1, 0 },
	{ "22c", "unsigned u;", "u = 10; 0 < u; u--", NULL, NULL, 1, "u", 1, 10, 10, 4,
	  { P(0, 10), P(1, 9), P(9, 1), P(10, 0) }, 0, 1, 1, 1, 0 },
	{ "22d", "int i;", "i = 10; 1 <= i; i--", NULL, NULL, 1, "i", 0, 10, 10, 3,
	  { P(0, 10), P(9, 1), P(10, 0) }, 0, 1, 1, 1, 0 },
	/* The product 46341 * 46341 overflows int, and 2147488281 mod 65536 is 4633. */
	{ "overflow", "unsigned short us;", "us = 0; us < 65535; us += 46341", NULL, NULL, 0, "us", 1, 2, 2, 4,
	  { P(0, 0), P(1, 46341), P(2, 27146), P(46341, 4633) }, 1, 0, 1, 46341, 1 }
};

/* The head of f for every source below. */
#define PRELUDE "void g(void);\nvoid f(void)\n{\n"

/* The text of the source under construction: far larger than every case. */
static char source_text[4096];

static void build_source(const char *declarations, const char *pragma, const char *header);
static int open_unit(struct fe_test_unit *unit, const char *target, const char *source);
static struct fe_omp *find_omp(const struct fe_test_unit *unit);
static struct fe_expr *index_expr(struct fe_test_unit *unit, uint64_t index);
static void check_row_on(const struct loop_row *row, unsigned target);
static void check_row_run(const struct loop_row *row, unsigned target, uint64_t count, int64_t final_value);
static void print_diagnostics(struct fe_test_unit *unit);
static void check_error(const char *source, const char *text, long errors);
static void check_types(void);
static void check_pointers(void);
static void check_step_zero(void);
static void check_pointer_types(void);
static void check_errors(void);

/*
 * Writes "PRELUDE declarations pragma for (header) ;" and the end of f into
 * source_text.
 */
static void
build_source(
	const char *declarations,
	const char *pragma,
	const char *header)
{
	size_t length;

	/* The text must fit the buffer. */
	length = strlen(PRELUDE) + strlen(declarations) + strlen(pragma) + strlen(header) + 64;
	CHECK(length < sizeof(source_text));
	if (length >= sizeof(source_text)) {
		source_text[0] = 0;
		return;
	}

	strcpy(source_text, PRELUDE);
	strcat(source_text, declarations);
	strcat(source_text, "\n");
	strcat(source_text, pragma);
	strcat(source_text, "\nfor (");
	strcat(source_text, header);
	strcat(source_text, ") ;\n}\n");
}

/*
 * Opens source as C99 with openmp on in both option structures before the
 * first token, and with no code generation.  Returns 0, or -1.
 */
static int
open_unit(
	struct fe_test_unit *unit,
	const char *target,
	const char *source)
{
	int status;

	/* The unit opens first. */
	status = fe_test_open(unit, target, source, FE_TEST_NO_CODEGEN);
	CHECK_I64(status, 0);
	if (status != 0)
		return -1;

	/* The standard and openmp are set before any token is read, and the lexer is made again. */
	unit->options.standard = FE_STD_C99;
	unit->pp_options.standard = PP_STD_C99;
	unit->pp_options.openmp = 1;
	unit->options.openmp = 1;
	fe_lexer_init(&unit->ctx.lexer, unit->pp, &unit->ctx.arena, unit->target, &unit->options, &unit->diag);

	/* Succeeded: the unit is ready. */
	return 0;
}

/*
 * Returns the first OpenMP construct among the items of the body of f, or
 * NULL.
 */
static struct fe_omp *
find_omp(
	const struct fe_test_unit *unit)
{
	const struct fe_stmt *body;
	unsigned index;

	/* The body of f is a block of declarations and statements. */
	body = fe_test_function_body((struct fe_test_unit *)(void *)unit, "f");
	CHECK(body != NULL);
	if (body == NULL)
		return NULL;

	/* The first item that is a construct. */
	for (index = 0; index < body->item_count; index++) {
		if (body->items[index]->kind == FE_S_OMP)
			return body->items[index]->omp;
	}

	/* None. */
	return NULL;
}

/*
 * Makes the typed constant index of type unsigned long long.
 */
static struct fe_expr *
index_expr(
	struct fe_test_unit *unit,
	uint64_t index)
{
	struct fe_expr *node;

	/* An integer node with the suffix of an unsigned long long. */
	node = fe_expr_new(&unit->ctx, FE_E_INT, NULL);
	node->int_value = index;
	node->int_type = FE_ICT_ULLONG;
	node = fe_sema_expr(&unit->ctx, node);

	/* The typed constant. */
	return node;
}

/*
 * Checks one row on one target: the fields of the loop, the count and the
 * value at every point, and the plain program.
 */
static void
check_row_on(
	const struct loop_row *row,
	unsigned target)
{
	struct fe_test_unit unit;
	struct fe_omp *omp;
	const struct fe_omp_loop *loop;
	struct fe_expr *expr;
	struct fe_const constant;
	uint64_t count;
	int64_t value;
	int64_t expected;
	int64_t final_value;
	unsigned width;
	unsigned point;
	int status;
	int is_signed;

	/* The loop under an omp for. */
	build_source(row->declaration, "#pragma omp for", row->header);
	status = open_unit(&unit, target_names[target], source_text);
	if (status != 0)
		return;

	fe_test_parse(&unit);
	CHECK_U64(fe_test_error_count(&unit), 0);
	omp = find_omp(&unit);
	CHECK(omp != NULL);
	if (omp == NULL || omp->loop == NULL) {
		printf("row %s on %s: no loop\n", row->name, target_names[target]);
		CHECK(omp != NULL && omp->loop != NULL);
		fe_test_close(&unit);
		return;
	}

	loop = omp->loop;

	/* The description of the loop. */
	CHECK_I64(loop->increasing, row->increasing);
	CHECK_I64(loop->step_negated, row->negated);
	CHECK_I64(loop->step_is_constant, row->has_constant);
	CHECK_I64(loop->var_on_left, row->on_left);
	CHECK_I64(loop->is_pointer, 0);
	if (row->has_constant != 0)
		CHECK_I64(loop->step_constant, row->step_constant);

	/* The count, in the type unsigned long long. */
	count = row->count32;
	if (target == TARGET_LP64)
		count = row->count64;

	expr = fe_omp_loop_count(&unit.ctx, loop, loop->lb, loop->ub, loop->step);
	CHECK(expr != NULL);
	if (expr == NULL) {
		fe_test_close(&unit);
		return;
	}

	CHECK_I64(expr->type->kind, FE_TY_ULLONG);
	status = fe_const_eval(&unit.ctx, expr, FE_CONST_INTEGRAL, &constant);
	CHECK_I64(status, 1);
	if (status != 1 || constant.bits != count)
		printf("row %s on %s: count %lu, expected %lu\n", row->name, target_names[target], (unsigned long)constant.bits, (unsigned long)count);

	CHECK_U64(constant.bits, count);

	/* The value of the variable at every point, in the type of the variable. */
	width = (unsigned)(fe_type_size(&unit.ctx, loop->var_type, NULL) * 8);
	is_signed = fe_type_is_signed(&unit.ctx, loop->var_type);
	final_value = 0;
	for (point = 0; point < row->point_count; point++) {
		expected = row->points[point].value32;
		if (target == TARGET_LP64)
			expected = row->points[point].value64;

		if (row->points[point].index == count)
			final_value = expected;

		expr = fe_omp_loop_value(&unit.ctx, loop, loop->lb, loop->step, index_expr(&unit, row->points[point].index));
		CHECK(expr != NULL);
		if (expr == NULL)
			continue;

		CHECK_I64(expr->type->kind, loop->var_type->kind);
		status = fe_const_eval(&unit.ctx, expr, FE_CONST_INTEGRAL, &constant);
		CHECK_I64(status, 1);
		value = (int64_t)zc_int_wrap(constant.bits, width, is_signed);
		if (status != 1 || value != expected)
			printf("row %s on %s: value at %lu is %ld, expected %ld\n", row->name, target_names[target],
			       (unsigned long)row->points[point].index, (long)value, (long)expected);

		CHECK_I64(value, expected);
	}

	CHECK_U64(fe_test_error_count(&unit), 0);
	fe_test_close(&unit);

	/* The same loop as a plain program must give the same count and last value. */
	if (row->run != 0)
		check_row_run(row, target, count, final_value);
}

/*
 * Runs the loop of the row without OpenMP and compares what it prints (the
 * number of iterations and the last value of the variable) with the count
 * and the value at the count.
 */
static void
check_row_run(
	const struct loop_row *row,
	unsigned target,
	uint64_t count,
	int64_t final_value)
{
	const char *declaration;
	const char *header;
	struct zc_buf output;
	char expected[64];
	char program[1024];
	int status;
	int result;

	declaration = row->run_declaration;
	if (declaration == NULL)
		declaration = row->declaration;

	header = row->run_header;
	if (header == NULL)
		header = row->header;

	/* The program counts the iterations and prints the count and the variable. */
	strcpy(program, "int printf(const char *, ...);\nint main(void)\n{\nunsigned long iterations;\n");
	strcat(program, declaration);
	strcat(program, "\niterations = 0;\nfor (");
	strcat(program, header);
	strcat(program, ") iterations++;\n");
	if (row->variable_unsigned != 0)
		strcat(program, "printf(\"%lu %lu\\n\", iterations, (unsigned long)");
	else
		strcat(program, "printf(\"%lu %d\\n\", iterations, (int)");

	strcat(program, row->variable);
	strcat(program, ");\nreturn 0;\n}\n");
	CHECK(strlen(program) < sizeof(program) - 1);

	/* What the loop must print, from the count and the last value. */
	if (row->variable_unsigned != 0)
		sprintf(expected, "%lu %lu\n", (unsigned long)count, (unsigned long)final_value);
	else
		sprintf(expected, "%lu %d\n", (unsigned long)count, (int)final_value);

	zc_buf_init(&output);
	status = -1;
	result = fe_test_run(target_names[target], program, &status, &output);
	CHECK_I64(result, 0);
	CHECK_I64(status, 0);
	zc_buf_putc(&output, 0);
	if (result == 0) {
		if (strcmp((const char *)output.data, expected) != 0)
			printf("row %s on %s: the plain program\n%s", row->name, target_names[target], program);

		CHECK_STR((const char *)output.data, expected);
	}

	zc_buf_free(&output);
}

/*
 * Prints everything the unit reported, for the report of a failed check.
 */
static void
print_diagnostics(
	struct fe_test_unit *unit)
{
	char chunk[256];
	size_t count;

	/* Reads the diagnostics file back from its start and puts the write position at its end again. */
	fflush(unit->diag.stream);
	fseek(unit->diag.stream, 0, SEEK_SET);
	for (;;) {
		count = fread(chunk, 1, sizeof(chunk), unit->diag.stream);
		if (count == 0)
			break;

		fwrite(chunk, 1, count, stdout);
	}

	fseek(unit->diag.stream, 0, SEEK_END);
}

/*
 * Parses source and checks that it has exactly errors errors (not checked
 * when negative) and that a diagnostic holds text (not checked for NULL).
 */
static void
check_error(
	const char *source,
	const char *text,
	long errors)
{
	struct fe_test_unit unit;
	int status;

	status = open_unit(&unit, "x86_64", source);
	if (status != 0)
		return;

	fe_test_parse(&unit);
	if (errors >= 0)
		CHECK_U64(fe_test_error_count(&unit), (unsigned long)errors);

	if (text != NULL) {
		if (fe_test_diag_contains(&unit, text) == 0) {
			printf("missing \"%s\" in the diagnostics of\n%s", text, source);
			print_diagnostics(&unit);
		}

		CHECK(fe_test_diag_contains(&unit, text) != 0);
	}

	fe_test_close(&unit);
}

/*
 * One loop and the kinds of C, W and UW it must get on the targets with a
 * 32-bit long and on the one with a 64-bit long.
 */
struct type_row {
	const char *declaration;
	const char *header;
	enum fe_type_kind compare32;
	enum fe_type_kind compare64;
	enum fe_type_kind count32;
	enum fe_type_kind count64;
	enum fe_type_kind unsigned32;
	enum fe_type_kind unsigned64;
};

/*
 * Expected from [OMP52] 4.4.2 (printed page 91, lines 1 to 7) and the usual
 * arithmetic conversions: C is the type the test compares in; W is the
 * unsigned type of V's width when V is signed and C is unsigned, else V;
 * UW is the unsigned type of V's width.
 */
static const struct type_row type_rows[] = {
	{ "long i;", "i = -1; i < (unsigned)3u; i++",
	  FE_TY_ULONG, FE_TY_LONG, FE_TY_ULONG, FE_TY_LONG, FE_TY_ULONG, FE_TY_ULONG },
	{ "int i;", "i = 0; i < 5ul; i++",
	  FE_TY_ULONG, FE_TY_ULONG, FE_TY_UINT, FE_TY_UINT, FE_TY_UINT, FE_TY_UINT },
	{ "long i;", "i = 0; i < (unsigned)5u; i++",
	  FE_TY_ULONG, FE_TY_LONG, FE_TY_ULONG, FE_TY_LONG, FE_TY_ULONG, FE_TY_ULONG },
	{ "signed char c;", "c = 0; c < 100; c += 7",
	  FE_TY_INT, FE_TY_INT, FE_TY_SCHAR, FE_TY_SCHAR, FE_TY_UCHAR, FE_TY_UCHAR },
	{ "unsigned char uc;", "uc = 250; uc != 4; uc++",
	  FE_TY_INT, FE_TY_INT, FE_TY_UCHAR, FE_TY_UCHAR, FE_TY_UCHAR, FE_TY_UCHAR },
	{ "unsigned u;", "u = 10; u > 0; u -= 2",
	  FE_TY_UINT, FE_TY_UINT, FE_TY_UINT, FE_TY_UINT, FE_TY_UINT, FE_TY_UINT },
	{ "long long ll;", "ll = 0; ll < 10; ll += 4",
	  FE_TY_LLONG, FE_TY_LLONG, FE_TY_LLONG, FE_TY_LLONG, FE_TY_ULLONG, FE_TY_ULLONG },
	{ "unsigned short us;", "us = 0; us < 5u; us++",
	  FE_TY_UINT, FE_TY_UINT, FE_TY_USHORT, FE_TY_USHORT, FE_TY_USHORT, FE_TY_USHORT }
};

/*
 * Checks the types C, W and UW of the loops of type_rows on every target.
 */
static void
check_types(void)
{
	struct fe_test_unit unit;
	struct fe_omp *omp;
	unsigned row;
	unsigned target;
	int status;
	enum fe_type_kind compare;
	enum fe_type_kind count;
	enum fe_type_kind width;

	/* Every row on every target. */
	for (row = 0; row < sizeof(type_rows) / sizeof(type_rows[0]); row++) {
		for (target = 0; target < TARGET_COUNT; target++) {
			build_source(type_rows[row].declaration, "#pragma omp for", type_rows[row].header);
			status = open_unit(&unit, target_names[target], source_text);
			if (status != 0)
				continue;

			fe_test_parse(&unit);
			omp = find_omp(&unit);
			if (omp == NULL || omp->loop == NULL) {
				CHECK(omp != NULL && omp->loop != NULL);
				fe_test_close(&unit);
				continue;
			}

			compare = type_rows[row].compare32;
			count = type_rows[row].count32;
			width = type_rows[row].unsigned32;
			if (target == TARGET_LP64) {
				compare = type_rows[row].compare64;
				count = type_rows[row].count64;
				width = type_rows[row].unsigned64;
			}

			CHECK_I64(omp->loop->cmp_type->kind, compare);
			CHECK_I64(omp->loop->count_type->kind, count);
			CHECK_I64(omp->loop->uw_type->kind, width);
			fe_test_close(&unit);
		}
	}
}

/*
 * Checks the loops of pointer variables: the fields of the description and
 * the types of the trees (a tree over an array is not a constant).
 */
static void
check_pointers(void)
{
	/* The header, the operator at the root of the value (PLUS or MINUS), and whether the step is negated in the tree. */
	static const struct {
		const char *header;
		enum fe_punct op;
		int negated;
	} headers[] = {
		{ "p = a; p < a + 10; p++", FE_P_PLUS, 0 },
		{ "p = a + 10; p > a; p--", FE_P_MINUS, 0 },
		{ "p = a; p <= a + 9; p += 2", FE_P_PLUS, 0 },
		{ "p = a + 10; p >= a; p -= 3", FE_P_MINUS, 0 },
		{ "p = a; p != a + 10; p++", FE_P_PLUS, 0 },
		{ "p = a + 10; p > a; p += -1", FE_P_MINUS, 1 },
		{ "p = a; p < a + 10; p -= -1", FE_P_PLUS, 1 }
	};
	struct fe_test_unit unit;
	struct fe_omp *omp;
	const struct fe_omp_loop *loop;
	struct fe_expr *expr;
	unsigned header;
	unsigned target;
	int status;

	/* Every header on every target. */
	for (header = 0; header < sizeof(headers) / sizeof(headers[0]); header++) {
		for (target = 0; target < TARGET_COUNT; target++) {
			build_source("int a[10]; int *p;", "#pragma omp for", headers[header].header);
			status = open_unit(&unit, target_names[target], source_text);
			if (status != 0)
				continue;

			fe_test_parse(&unit);
			CHECK_U64(fe_test_error_count(&unit), 0);
			if (fe_test_error_count(&unit) != 0)
				print_diagnostics(&unit);

			omp = find_omp(&unit);
			if (omp == NULL || omp->loop == NULL) {
				CHECK(omp != NULL && omp->loop != NULL);
				fe_test_close(&unit);
				continue;
			}

			loop = omp->loop;
			CHECK_I64(loop->is_pointer, 1);
			CHECK_U64(loop->element_size, 4);
			CHECK(loop->count_type == unit.ctx.ptrdiff_type);
			CHECK_I64(loop->uw_type->kind, unit.ctx.size_type->kind);

			/* The count has the type unsigned long long and the value the type of the variable. */
			expr = fe_omp_loop_count(&unit.ctx, loop, loop->lb, loop->ub, loop->step);
			CHECK(expr != NULL);
			if (expr != NULL)
				CHECK_I64(expr->type->kind, FE_TY_ULLONG);

			expr = fe_omp_loop_value(&unit.ctx, loop, loop->lb, loop->step, index_expr(&unit, 3));
			CHECK(expr != NULL);
			if (expr != NULL) {
				CHECK_I64(expr->type->kind, FE_TY_POINTER);
				CHECK(expr->type->base->kind == FE_TY_INT);

				/* The tree is lb plus or minus index times the step, the step negated when the direction and the written sign differ. */
				CHECK_I64(expr->kind, FE_E_BINARY);
				CHECK_I64(expr->op, headers[header].op);
				CHECK(expr->right != NULL && expr->right->kind == FE_E_BINARY && expr->right->op == FE_P_STAR);
				if (expr->right != NULL && expr->right->right != NULL) {
					if (headers[header].negated != 0)
						CHECK(expr->right->right->kind == FE_E_BINARY && expr->right->right->op == FE_P_MINUS);
					else
						CHECK(expr->right->right->kind != FE_E_BINARY);
				}
			}

			CHECK_U64(fe_test_error_count(&unit), 0);
			fe_test_close(&unit);
		}
	}
}

/*
 * Checks a step that is 0 at run time: the loop of "i += k" gets the
 * count 10 when the step expression given is the constant 0.
 */
static void
check_step_zero(void)
{
	struct fe_test_unit unit;
	struct fe_omp *omp;
	struct fe_expr *expr;
	struct fe_const constant;
	unsigned target;
	int status;

	/* Expected from [OMP52] 4.4.2 and the front end's rule that a step of 0 divides by 1: (10 - 1) / 1 + 1 = 10. */
	for (target = 0; target < TARGET_COUNT; target++) {
		build_source("int i, k;", "#pragma omp for", "i = 0; i < 10; i += k");
		status = open_unit(&unit, target_names[target], source_text);
		if (status != 0)
			continue;

		fe_test_parse(&unit);
		CHECK_U64(fe_test_error_count(&unit), 0);
		omp = find_omp(&unit);
		if (omp == NULL || omp->loop == NULL) {
			CHECK(omp != NULL && omp->loop != NULL);
			fe_test_close(&unit);
			continue;
		}

		/* The step is not a constant, and it is not diagnosed. */
		CHECK_I64(omp->loop->step_is_constant, 0);
		CHECK(omp->loop->step != NULL);
		expr = fe_omp_loop_count(&unit.ctx, omp->loop, omp->loop->lb, omp->loop->ub, omp->loop->lb);
		CHECK(expr != NULL);
		if (expr != NULL) {
			status = fe_const_eval(&unit.ctx, expr, FE_CONST_INTEGRAL, &constant);
			CHECK_I64(status, 1);
			CHECK_U64(constant.bits, 10);
		}

		CHECK_U64(fe_test_error_count(&unit), 0);
		fe_test_close(&unit);
	}
}

/*
 * Checks the error for a pointer variable that points to a type of no size.
 * The front end does not let such a variable be stepped, so a loop over an
 * int pointer is read and then its variable is given the type of another
 * variable, and the check is run again on the construct.
 */
static void
check_pointer_types(void)
{
	static const char *const names[] = { "q", "v", "fp" };
	struct fe_test_unit unit;
	struct fe_omp *omp;
	struct fe_symbol *other;
	struct fe_symbol *variable;
	unsigned index;
	int status;

	/* Each type of no size: an incomplete structure, void and a function. */
	for (index = 0; index < sizeof(names) / sizeof(names[0]); index++) {
		build_source("int a[10]; int *p;", "#pragma omp for", "p = a; p < a + 10; p++");
		strcat(source_text, "struct s *q;\nvoid *v;\nint (*fp)(void);\n");
		status = open_unit(&unit, "x86_64", source_text);
		if (status != 0)
			continue;

		fe_test_parse(&unit);
		CHECK_U64(fe_test_error_count(&unit), 0);
		omp = find_omp(&unit);
		other = fe_scope_lookup(&unit.ctx, names[index]);
		CHECK(omp != NULL && omp->loop != NULL);
		CHECK(other != NULL);
		if (omp != NULL && omp->loop != NULL && other != NULL) {
			/* The variable now has the other type; the check reads it again. */
			variable = omp->loop->var;
			variable->type = other->type;
			omp->loop = NULL;
			status = fe_omp_loop_check(&unit.ctx, omp);
			CHECK_I64(status, -1);
			CHECK_U64(fe_test_error_count(&unit), 1);
			CHECK(fe_test_diag_contains(&unit, "must point to a complete object type") != 0);
			CHECK(omp->loop == NULL);
		}

		fe_test_close(&unit);
	}
}

/*
 * One loop that is not canonical (or not accepted), the text its
 * diagnostics hold and how many errors it gives.
 */
struct error_row {
	const char *declarations;
	const char *pragma;
	const char *statement;		/* the statement after the pragma, with its for header */
	const char *text;
};

/*
 * Expected from [OMP52] 4.4.1 (printed pages 87 to 90: the forms of the init,
 * the test and the increment, and the restriction on the increment with !=)
 * and the form this front end supports.
 */
static const struct error_row error_rows[] = {
	/* A for statement is required. */
	{ "int n;", "#pragma omp for", "while (n) g();", "must be followed by a for loop" },
	{ "int n;", "#pragma omp parallel for", "{ for (n = 0; n < 4; n++) g(); }", "'parallel for' directive must be followed by a for loop" },
	/* The init. */
	{ "int i, n;", "#pragma omp for", "for (; i < n; i++) g();", "the init of a canonical loop" },
	{ "int i, n;", "#pragma omp for", "for (i++; i < n; i++) g();", "the init of a canonical loop" },
	{ "int i, n;", "#pragma omp for", "for (int j = 0, l = 0; j < n; j++) g();", "the init of a canonical loop" },
	/* The test. */
	{ "int i, n;", "#pragma omp for", "for (i = 0; (long)i < n; i++) g();", "the test of a canonical loop" },
	{ "int i, n;", "#pragma omp for", "for (i = 0; ; i++) g();", "the test of a canonical loop" },
	{ "int i, n;", "#pragma omp for", "for (i = 0; i == n; i++) g();", "the test of a canonical loop" },
	{ "int i, n;", "#pragma omp for", "for (i = 0; n < n; i++) g();", "the test of a canonical loop" },
	{ "int i, n;", "#pragma omp for", "for (i = 0; i < i; i++) g();", "the test of a canonical loop" },
	/* The increment. */
	{ "int i, n;", "#pragma omp for", "for (i = 0; i < n; ) g();", "the increment of a canonical loop" },
	{ "int i, n;", "#pragma omp for", "for (i = 0; i < n; i *= 2) g();", "the increment of a canonical loop" },
	{ "int i, n;", "#pragma omp for", "for (i = 0; i < n; i = i * 2) g();", "the increment of a canonical loop" },
	{ "int i, j, n;", "#pragma omp for", "for (i = 0; i < n; j++) g();", "the increment of a canonical loop" },
	{ "int i, n;", "#pragma omp for", "for (i = 0; i < n; i = n - i) g();", "the increment of a canonical loop" },
	{ "int i, n;", "#pragma omp for", "for (i = 0; i < n; i += 1.5) g();", "the increment of a canonical loop" },
	/* A constant step that does not move toward the bound. */
	{ "int i, n;", "#pragma omp for", "for (i = 0; i < n; i -= 1) g();", "toward the bound" },
	{ "int i, n;", "#pragma omp for", "for (i = 0; i < n; i += -1) g();", "toward the bound" },
	{ "int i, n;", "#pragma omp for", "for (i = 0; i < n; i += 0) g();", "toward the bound" },
	{ "int i, n;", "#pragma omp for", "for (i = 10; i > 0; i += 1) g();", "toward the bound" },
	{ "int i, n;", "#pragma omp for", "for (i = 0; i < n; i--) g();", "toward the bound" },
	/* A test with != steps by one. */
	{ "int i;", "#pragma omp for", "for (i = 0; i != 10; i += 2) g();", "with '!='" },
	{ "int i, k;", "#pragma omp for", "for (i = 0; i != 10; i += k) g();", "with '!='" },
	{ "int i;", "#pragma omp for", "for (i = 0; i != 10; i += 0) g();", "with '!='" },
	/* The type of the variable. */
	{ "double d;", "#pragma omp for", "for (d = 0; d < 1; d++) g();", "must have an integer or pointer type" },
	/* A pointer to an incomplete type cannot be stepped, so the front end's own error is the only one. */
	{ "struct s *p;", "#pragma omp for", "for (p = 0; p != 0; p++) g();", "is not a number or a pointer to an object" },
	{ "void *p;", "#pragma omp for", "for (p = 0; p != 0; p++) g();", "is not a number or a pointer to an object" },
	{ "_Bool b;", "#pragma omp for", "for (b = 0; b < 1; b++) g();", "_Bool, enumerated or bit-precise type is not supported" },
	{ "enum e { A, B } x;", "#pragma omp for", "for (x = A; x < B; x++) g();", "_Bool, enumerated or bit-precise type is not supported" },
	/* The bound of a pointer variable. */
	{ "int a[10]; int *p; char *q;", "#pragma omp for", "for (p = a; p != q; p++) g();", "must point to the same type" },
	{ "int a[10]; int *p; int n;", "#pragma omp for", "for (p = a; p != n; p++) g();", "comparison have the wrong types" },
	{ "int a[10]; int *p; char *q;", "#pragma omp for", "for (p = a; p < q; p++) g();", "cannot be ordered" }
};

/*
 * Checks the errors of error_rows, one error each, and the mistakes that
 * are reported already.
 */
static void
check_errors(void)
{
	unsigned row;

	/* Every row gives exactly one error with its text. */
	for (row = 0; row < sizeof(error_rows) / sizeof(error_rows[0]); row++) {
		strcpy(source_text, "void g(void);\nvoid f(void)\n{\n");
		strcat(source_text, error_rows[row].declarations);
		strcat(source_text, "\n");
		strcat(source_text, error_rows[row].pragma);
		strcat(source_text, "\n");
		strcat(source_text, error_rows[row].statement);
		strcat(source_text, "\n}\n");
		check_error(source_text, error_rows[row].text, 1);
	}

	/* An undeclared name in the loop is the one error the front end reports; the loop adds none. */
	check_error("void g(void);\nvoid f(void)\n{\nint i;\n#pragma omp for\nfor (i = 0; i < nosuch; i++) g();\n}\n", "undeclared identifier 'nosuch'", 1);
	check_error("void g(void);\nvoid f(void)\n{\n#pragma omp for\nfor (nosuch = 0; nosuch < 4; nosuch++) g();\n}\n", "undeclared identifier 'nosuch'", -1);
	check_error("void g(void);\nvoid f(void)\n{\nint i;\n#pragma omp for\nfor (i = 0; i < 4; i += nosuch) g();\n}\n", "undeclared identifier 'nosuch'", 1);

	/* A loop of a construct that is not a loop construct is not looked at. */
	check_error("void g(void);\nvoid f(void)\n{\nint i;\n#pragma omp parallel\nfor (i = 0; i * 2 < 4; i = i * 2) g();\n}\n", NULL, 0);

	/* The accepted forms give no error, a step that is not a constant among them. */
	check_error("void g(void);\nvoid f(void)\n{\nint i, k;\n#pragma omp for\nfor (i = 0; i < 10; i += k) g();\n}\n", NULL, 0);
	check_error("void g(void);\nvoid f(void)\n{\nint i, k;\n#pragma omp for\nfor (i = 10; i > 0; i -= k) g();\n}\n", NULL, 0);
	check_error("void g(void);\nvoid f(void)\n{\nint i, k;\n#pragma omp for\nfor (i = 10; i > 0; i = i - k) g();\n}\n", NULL, 0);
	check_error("void g(void);\nvoid f(void)\n{\nint i, n;\n#pragma omp parallel for\nfor (i = 0; i < n; ++i) g();\n}\n", NULL, 0);
	check_error("void g(void);\nvoid f(void)\n{\nint i, n;\n#pragma omp for\nfor (i = n; i >= 0; --i) g();\n}\n", NULL, 0);
}

/*
 * Runs the cases and reports the result.
 */
int
main(void)
{
	unsigned row;
	unsigned target;
	int status;

	/* Every row on every target. */
	for (row = 0; row < sizeof(rows) / sizeof(rows[0]); row++) {
		for (target = 0; target < TARGET_COUNT; target++)
			check_row_on(&rows[row], target);
	}

	/* The types C, W and UW. */
	check_types();

	/* Pointer variables. */
	check_pointers();

	/* A step of 0 at run time. */
	check_step_zero();

	/* Pointers to a type of no size. */
	check_pointer_types();

	/* Loops that are not canonical. */
	check_errors();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_fe_omp_loop");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
