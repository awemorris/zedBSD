/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the C23 attributes ([C23] 6.7.13).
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

static void test_attr_syntax(void);
static void test_attr_underscored(void);
static void test_attr_unknown(void);
static void test_deprecated(void);
static void test_nodiscard(void);
static void test_maybe_unused(void);
static void test_fallthrough(void);
static void test_noreturn_attr(void);
static void test_function_type_attrs(void);
static void test_attr_keyword_as_identifier(void);
static void test_attr_c17_not_parsed(void);
static void test_attr_names_match_cpp(void);

/* Checks the syntax of attribute specifier sequences. */
static void
test_attr_syntax(void)
{
	CHECK_TODO();
}

/* Checks the __name__ spelling of attributes. */
static void
test_attr_underscored(void)
{
	CHECK_TODO();
}

/* Checks unknown and prefixed attributes. */
static void
test_attr_unknown(void)
{
	CHECK_TODO();
}

/* Checks the deprecated attribute. */
static void
test_deprecated(void)
{
	CHECK_TODO();
}

/* Checks the nodiscard attribute. */
static void
test_nodiscard(void)
{
	CHECK_TODO();
}

/* Checks the maybe_unused attribute. */
static void
test_maybe_unused(void)
{
	CHECK_TODO();
}

/* Checks the fallthrough attribute. */
static void
test_fallthrough(void)
{
	CHECK_TODO();
}

/* Checks the noreturn attribute. */
static void
test_noreturn_attr(void)
{
	CHECK_TODO();
}

/* Checks the function type attributes. */
static void
test_function_type_attrs(void)
{
	CHECK_TODO();
}

/* Checks keywords in attribute tokens. */
static void
test_attr_keyword_as_identifier(void)
{
	CHECK_TODO();
}

/* Checks that [[ is not an attribute before C23. */
static void
test_attr_c17_not_parsed(void)
{
	CHECK_TODO();
}

/* Checks that the front end and the preprocessor know the same attributes. */
static void
test_attr_names_match_cpp(void)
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
	test_attr_syntax();
	test_attr_underscored();
	test_attr_unknown();
	test_deprecated();
	test_nodiscard();
	test_maybe_unused();
	test_fallthrough();
	test_noreturn_attr();
	test_function_type_attrs();
	test_attr_keyword_as_identifier();
	test_attr_c17_not_parsed();
	test_attr_names_match_cpp();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_fe_attr");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
