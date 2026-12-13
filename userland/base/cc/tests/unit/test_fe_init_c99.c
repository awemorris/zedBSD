/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the C99 initializers: designations (C99 6.7.8) and
 * compound literals (6.5.2.5), checked against the examples of those
 * sections by the initializer items and by running the unit in the IR
 * interpreter.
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

/* Checks designation parse. */
static void
test_designation_parse(void)
{
	CHECK_TODO();
}

/* Checks designated array. */
static void
test_designated_array(void)
{
	CHECK_TODO();
}

/* Checks designated struct. */
static void
test_designated_struct(void)
{
	CHECK_TODO();
}

/* Checks designated nested. */
static void
test_designated_nested(void)
{
	CHECK_TODO();
}

/* Checks designated override. */
static void
test_designated_override(void)
{
	CHECK_TODO();
}

/* Checks designated unknown size. */
static void
test_designated_unknown_size(void)
{
	CHECK_TODO();
}

/* Checks designated union. */
static void
test_designated_union(void)
{
	CHECK_TODO();
}

/* Checks designated anonymous member. */
static void
test_designated_anonymous_member(void)
{
	CHECK_TODO();
}

/* Checks designator errors. */
static void
test_designator_errors(void)
{
	CHECK_TODO();
}

/* Checks compound literal block. */
static void
test_compound_literal_block(void)
{
	CHECK_TODO();
}

/* Checks compound literal file scope. */
static void
test_compound_literal_file_scope(void)
{
	CHECK_TODO();
}

/* Checks compound literal lvalue. */
static void
test_compound_literal_lvalue(void)
{
	CHECK_TODO();
}

/* Checks compound literal errors. */
static void
test_compound_literal_errors(void)
{
	CHECK_TODO();
}

/* Checks flexible member initializer error. */
static void
test_flexible_member_initializer_error(void)
{
	CHECK_TODO();
}

/* Checks init c99 run. */
static void
test_init_c99_run(void)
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
	test_designation_parse();
	test_designated_array();
	test_designated_struct();
	test_designated_nested();
	test_designated_override();
	test_designated_unknown_size();
	test_designated_union();
	test_designated_anonymous_member();
	test_designator_errors();
	test_compound_literal_block();
	test_compound_literal_file_scope();
	test_compound_literal_lvalue();
	test_compound_literal_errors();
	test_flexible_member_initializer_error();
	test_init_c99_run();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_fe_init_c99");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
