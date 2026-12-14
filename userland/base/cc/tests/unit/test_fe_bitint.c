/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the bit-precise integer types in the front end: layout,
 * the range of N, ranks, promotions, constants, constant folding and
 * bit-fields ([C23] 6.2.5, 6.3.1.1, 6.4.4.2, 6.7.3.1).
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

static void test_bitint_layout(void);
static void test_bitint_range_errors(void);
static void test_bitint_distinct_types(void);
static void test_bitint_no_promotion(void);
static void test_bitint_rank(void);
static void test_bitint_constants(void);
static void test_bitint_constant_folding(void);
static void test_bitint_conversions_const(void);
static void test_bitint_bitfield(void);
static void test_bitint_generic_specifier(void);
static void test_bitint_atomic(void);
static void test_bitint_enum_rejected(void);

/* Checks the size and alignment of bit-precise types. */
static void
test_bitint_layout(void)
{
	CHECK_TODO();
}

/* Checks the range of N. */
static void
test_bitint_range_errors(void)
{
	CHECK_TODO();
}

/* Checks that each N is a distinct type. */
static void
test_bitint_distinct_types(void)
{
	CHECK_TODO();
}

/* Checks that bit-precise types are not promoted. */
static void
test_bitint_no_promotion(void)
{
	CHECK_TODO();
}

/* Checks the conversion ranks of bit-precise types. */
static void
test_bitint_rank(void)
{
	CHECK_TODO();
}

/* Checks the types of wb constants. */
static void
test_bitint_constants(void)
{
	CHECK_TODO();
}

/* Checks constant folding of bit-precise values. */
static void
test_bitint_constant_folding(void)
{
	CHECK_TODO();
}

/* Checks constant conversions to bit-precise types. */
static void
test_bitint_conversions_const(void)
{
	CHECK_TODO();
}

/* Checks bit-precise bit-fields. */
static void
test_bitint_bitfield(void)
{
	CHECK_TODO();
}

/* Checks the specifier combinations of _BitInt. */
static void
test_bitint_generic_specifier(void)
{
	CHECK_TODO();
}

/* Checks an atomic bit-precise type. */
static void
test_bitint_atomic(void)
{
	CHECK_TODO();
}

/* Checks a bit-precise underlying type of an enumeration. */
static void
test_bitint_enum_rejected(void)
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
	test_bitint_layout();
	test_bitint_range_errors();
	test_bitint_distinct_types();
	test_bitint_no_promotion();
	test_bitint_rank();
	test_bitint_constants();
	test_bitint_constant_folding();
	test_bitint_conversions_const();
	test_bitint_bitfield();
	test_bitint_generic_specifier();
	test_bitint_atomic();
	test_bitint_enum_rejected();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_fe_bitint");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
