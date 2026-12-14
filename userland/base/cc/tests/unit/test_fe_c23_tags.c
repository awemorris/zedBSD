/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of C23 tags and enumerations: fixed underlying types,
 * values beyond int, tag redefinition and compatibility ([C23] 6.7.3.3,
 * 6.7.3.4, 6.2.7).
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

static void test_enum_fixed_underlying(void);
static void test_enum_fixed_errors(void);
static void test_enum_fixed_forward(void);
static void test_enum_bool_underlying(void);
static void test_enum_beyond_int(void);
static void test_enum_member_types_during(void);
static void test_tag_redefinition_same_scope(void);
static void test_tag_redefinition_mismatch(void);
static void test_tag_compatible_across_scopes(void);
static void test_tag_self_reference(void);
static void test_enum_regression_c17(void);

/* Checks an enumeration with a fixed underlying type. */
static void
test_enum_fixed_underlying(void)
{
	CHECK_TODO();
}

/* Checks the errors of fixed underlying types. */
static void
test_enum_fixed_errors(void)
{
	CHECK_TODO();
}

/* Checks the forward declaration of a fixed enumeration. */
static void
test_enum_fixed_forward(void)
{
	CHECK_TODO();
}

/* Checks an enumeration over bool. */
static void
test_enum_bool_underlying(void)
{
	CHECK_TODO();
}

/* Checks enumerations with values beyond int. */
static void
test_enum_beyond_int(void)
{
	CHECK_TODO();
}

/* Checks the types of enumeration constants during the list. */
static void
test_enum_member_types_during(void)
{
	CHECK_TODO();
}

/* Checks the redefinition of a tag in the same scope. */
static void
test_tag_redefinition_same_scope(void)
{
	CHECK_TODO();
}

/* Checks redefinitions whose content differs. */
static void
test_tag_redefinition_mismatch(void)
{
	CHECK_TODO();
}

/* Checks tag compatibility across scopes. */
static void
test_tag_compatible_across_scopes(void)
{
	CHECK_TODO();
}

/* Checks the comparison of a self-referencing tag. */
static void
test_tag_self_reference(void)
{
	CHECK_TODO();
}

/* Checks that the C17 enumeration rules hold. */
static void
test_enum_regression_c17(void)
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
	test_enum_fixed_underlying();
	test_enum_fixed_errors();
	test_enum_fixed_forward();
	test_enum_bool_underlying();
	test_enum_beyond_int();
	test_enum_member_types_during();
	test_tag_redefinition_same_scope();
	test_tag_redefinition_mismatch();
	test_tag_compatible_across_scopes();
	test_tag_self_reference();
	test_enum_regression_c17();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_fe_c23_tags");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
