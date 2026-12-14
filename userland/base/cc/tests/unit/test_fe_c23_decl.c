/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the C23 front end, part two: function declarators,
 * va_start, identifier lists, unnamed parameters, labels and the empty
 * initializer ([C23] 6.7.7.4, 6.9.2, 6.8.2, 6.8.3, 6.7.11, 7.16.1.4).
 *
 * Every expectation is worked out by hand from the text of the standard
 * (the numbering of N3220), not from another compiler.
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

static void test_empty_parens_prototype(void);
static void test_ellipsis_only(void);
static void test_va_start_second_ignored(void);
static void test_kr_definition_removed(void);
static void test_unnamed_parameters(void);
static void test_label_before_declaration(void);
static void test_label_at_end(void);
static void test_empty_initializer_scalar(void);
static void test_empty_initializer_aggregate(void);
static void test_empty_initializer_vla(void);
static void test_compound_literal_empty(void);
static void test_va_zero_named_abi(void);

/* Checks that () is a prototype in C23. */
static void
test_empty_parens_prototype(void)
{
	CHECK_TODO();
}

/* Checks a parameter list of only .... */
static void
test_ellipsis_only(void)
{
	CHECK_TODO();
}

/* Checks that the second argument of va_start is not evaluated. */
static void
test_va_start_second_ignored(void)
{
	CHECK_TODO();
}

/* Checks the removal of identifier lists. */
static void
test_kr_definition_removed(void)
{
	CHECK_TODO();
}

/* Checks unnamed parameters of a function definition. */
static void
test_unnamed_parameters(void)
{
	CHECK_TODO();
}

/* Checks a label before a declaration. */
static void
test_label_before_declaration(void)
{
	CHECK_TODO();
}

/* Checks a label at the end of a compound statement. */
static void
test_label_at_end(void)
{
	CHECK_TODO();
}

/* Checks the empty initializer of scalars. */
static void
test_empty_initializer_scalar(void)
{
	CHECK_TODO();
}

/* Checks the empty initializer of aggregates and unions. */
static void
test_empty_initializer_aggregate(void)
{
	CHECK_TODO();
}

/* Checks the empty initializer of a variable length array. */
static void
test_empty_initializer_vla(void)
{
	CHECK_TODO();
}

/* Checks the empty initializer of compound literals. */
static void
test_compound_literal_empty(void)
{
	CHECK_TODO();
}

/* Checks a variadic function with no named parameter. */
static void
test_va_zero_named_abi(void)
{
	CHECK_TODO();
}

/*
 * Runs every test of this program and reports the counts.
 */
int
main(void)
{
	int status;

	/* Runs the tests in the order they are written. */
	test_empty_parens_prototype();
	test_ellipsis_only();
	test_va_start_second_ignored();
	test_kr_definition_removed();
	test_unnamed_parameters();
	test_label_before_declaration();
	test_label_at_end();
	test_empty_initializer_scalar();
	test_empty_initializer_aggregate();
	test_empty_initializer_vla();
	test_compound_literal_empty();
	test_va_zero_named_abi();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_fe_c23_decl");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
