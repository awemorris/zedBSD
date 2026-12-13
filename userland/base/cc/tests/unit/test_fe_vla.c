/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the variable length array declarations of the front end:
 * the declarators (C99 6.7.5.2, 6.7.5.3), their constraints, the sizeof of
 * a variable length array (6.5.3.4) and the jumps into their scope
 * (6.8.4.2, 6.8.6.1).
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

/* Checks vla declarator. */
static void
test_vla_declarator(void)
{
	CHECK_TODO();
}

/* Checks vla prototype star. */
static void
test_vla_prototype_star(void)
{
	CHECK_TODO();
}

/* Checks param array static and qualifiers. */
static void
test_param_array_static_and_qualifiers(void)
{
	CHECK_TODO();
}

/* Checks vla constraints. */
static void
test_vla_constraints(void)
{
	CHECK_TODO();
}

/* Checks vla initializer error. */
static void
test_vla_initializer_error(void)
{
	CHECK_TODO();
}

/* Checks vla sizeof kind. */
static void
test_vla_sizeof_kind(void)
{
	CHECK_TODO();
}

/* Checks vla compatibility. */
static void
test_vla_compatibility(void)
{
	CHECK_TODO();
}

/* Checks vla typedef. */
static void
test_vla_typedef(void)
{
	CHECK_TODO();
}

/* Checks vla goto into scope. */
static void
test_vla_goto_into_scope(void)
{
	CHECK_TODO();
}

/* Checks vla switch into scope. */
static void
test_vla_switch_into_scope(void)
{
	CHECK_TODO();
}

/* Checks vla depths recorded. */
static void
test_vla_depths_recorded(void)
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
	test_vla_declarator();
	test_vla_prototype_star();
	test_param_array_static_and_qualifiers();
	test_vla_constraints();
	test_vla_initializer_error();
	test_vla_sizeof_kind();
	test_vla_compatibility();
	test_vla_typedef();
	test_vla_goto_into_scope();
	test_vla_switch_into_scope();
	test_vla_depths_recorded();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_fe_vla");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
