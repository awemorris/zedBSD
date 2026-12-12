/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of declarations.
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

/* Checks decl declarators. */
static void
test_decl_declarators(void)
{
	CHECK_TODO();
}

/* Checks decl typedef ambiguity. */
static void
test_decl_typedef_ambiguity(void)
{
	CHECK_TODO();
}

/* Checks decl specifiers. */
static void
test_decl_specifiers(void)
{
	CHECK_TODO();
}

/* Checks decl struct union. */
static void
test_decl_struct_union(void)
{
	CHECK_TODO();
}

/* Checks decl params. */
static void
test_decl_params(void)
{
	CHECK_TODO();
}

/* Checks decl old style. */
static void
test_decl_old_style(void)
{
	CHECK_TODO();
}

/* Checks decl linkage. */
static void
test_decl_linkage(void)
{
	CHECK_TODO();
}

/* Checks decl redeclaration. */
static void
test_decl_redeclaration(void)
{
	CHECK_TODO();
}

/* Checks decl tags scope. */
static void
test_decl_tags_scope(void)
{
	CHECK_TODO();
}

/* Checks decl attributes syntax. */
static void
test_decl_attributes_syntax(void)
{
	CHECK_TODO();
}

/* Checks decl recovery. */
static void
test_decl_recovery(void)
{
	CHECK_TODO();
}

/* Checks decl anonymous flexible. */
static void
test_decl_anonymous_flexible(void)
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
	test_decl_declarators();
	test_decl_typedef_ambiguity();
	test_decl_specifiers();
	test_decl_struct_union();
	test_decl_params();
	test_decl_old_style();
	test_decl_linkage();
	test_decl_redeclaration();
	test_decl_tags_scope();
	test_decl_attributes_syntax();
	test_decl_recovery();
	test_decl_anonymous_flexible();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_fe_decl");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
