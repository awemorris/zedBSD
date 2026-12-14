/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the c11 utility and of the order of the editions: its
 * defaults, the standards it accepts, its predefined macros and the C11
 * rules the front end applies ([C23] Annex M.4, [C17] Annex M.3).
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
#include "driver/ccd.h"
#include "ir/ir.h"
#include "fe/fe.h"
#include "tests/unit/fe_testlib.h"

static void test_c11_defaults(void);
static void test_c11_standard_restriction(void);
static void test_c11_predefines(void);
static void test_c11_language(void);
static void test_c11_ansi_rejected(void);
static void test_ordered_standards(void);

/* Checks the defaults of the c11 utility. */
static void
test_c11_defaults(void)
{
	CHECK_TODO();
}

/* Checks the -std values c11, cc and c17 accept. */
static void
test_c11_standard_restriction(void)
{
	CHECK_TODO();
}

/* Checks the predefined macros of c11 and cc -std=c11. */
static void
test_c11_predefines(void)
{
	CHECK_TODO();
}

/* Checks a C11 source compiled by c11 and refused by c99. */
static void
test_c11_language(void)
{
	CHECK_TODO();
}

/* Checks that c11 refuses -ansi. */
static void
test_c11_ansi_rejected(void)
{
	CHECK_TODO();
}

/* Checks that C11 and C23 follow the C17 rules of the front end. */
static void
test_ordered_standards(void)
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
	test_c11_defaults();
	test_c11_standard_restriction();
	test_c11_predefines();
	test_c11_language();
	test_c11_ansi_rejected();
	test_ordered_standards();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_ccd_c11");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
