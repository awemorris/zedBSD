/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of scopes and name spaces.
 */

#include <stdio.h>
#include <stdint.h>

#define CHECK_IMPLEMENTATION
#include "tests/check.h"
#include "lib/zc.h"
#include "lib/zc_target.h"
#include "cpp/pp.h"
#include "ir/ir.h"
#include "fe/fe.h"
#include "tests/unit/fe_testlib.h"

/* Checks scope shadow. */
static void
test_scope_shadow(void)
{
	CHECK_TODO();
}

/* Checks scope tags. */
static void
test_scope_tags(void)
{
	CHECK_TODO();
}

/* Checks scope typedef rule. */
static void
test_scope_typedef_rule(void)
{
	CHECK_TODO();
}

/* Checks scope labels. */
static void
test_scope_labels(void)
{
	CHECK_TODO();
}

/* Checks scope entities. */
static void
test_scope_entities(void)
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
	test_scope_shadow();
	test_scope_tags();
	test_scope_typedef_rule();
	test_scope_labels();
	test_scope_entities();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_fe_scope");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
