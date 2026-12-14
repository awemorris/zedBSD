/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of constexpr and of storage-class specifiers in compound
 * literals ([C23] 6.7.2, 6.6, 6.5.3.6).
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

static void test_constexpr_ice(void);
static void test_constexpr_struct_member(void);
static void test_constexpr_scope(void);
static void test_constexpr_exactness(void);
static void test_constexpr_type_errors(void);
static void test_constexpr_implicit_const(void);
static void test_constexpr_linkage(void);
static void test_constexpr_array_not_constant(void);
static void test_constexpr_union_member(void);
static void test_constexpr_null_pointer(void);
static void test_compound_literal_storage(void);
static void test_constexpr_float_named(void);

/* Checks a constexpr integer in integer constant expressions. */
static void
test_constexpr_ice(void)
{
	CHECK_TODO();
}

/* Checks members of constexpr structures. */
static void
test_constexpr_struct_member(void)
{
	CHECK_TODO();
}

/* Checks the scope of a constexpr identifier. */
static void
test_constexpr_scope(void)
{
	CHECK_TODO();
}

/* Checks the exact representation of constexpr values. */
static void
test_constexpr_exactness(void)
{
	CHECK_TODO();
}

/* Checks the types and specifiers constexpr refuses. */
static void
test_constexpr_type_errors(void)
{
	CHECK_TODO();
}

/* Checks that a constexpr object is const. */
static void
test_constexpr_implicit_const(void)
{
	CHECK_TODO();
}

/* Checks the linkage of a file-scope constexpr object. */
static void
test_constexpr_linkage(void)
{
	CHECK_TODO();
}

/* Checks that an array element is not a named constant. */
static void
test_constexpr_array_not_constant(void)
{
	CHECK_TODO();
}

/* Checks members of constexpr unions. */
static void
test_constexpr_union_member(void)
{
	CHECK_TODO();
}

/* Checks null pointers from named constants. */
static void
test_constexpr_null_pointer(void)
{
	CHECK_TODO();
}

/* Checks storage-class specifiers of compound literals. */
static void
test_compound_literal_storage(void)
{
	CHECK_TODO();
}

/* Checks named floating constants. */
static void
test_constexpr_float_named(void)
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
	test_constexpr_ice();
	test_constexpr_struct_member();
	test_constexpr_scope();
	test_constexpr_exactness();
	test_constexpr_type_errors();
	test_constexpr_implicit_const();
	test_constexpr_linkage();
	test_constexpr_array_not_constant();
	test_constexpr_union_member();
	test_constexpr_null_pointer();
	test_compound_literal_storage();
	test_constexpr_float_named();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_fe_constexpr");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
