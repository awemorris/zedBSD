/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the software floating point: encodings, exact decimal conversion, the four operations and conversions.
 */

#include <stdio.h>
#include <stdint.h>

#define CHECK_IMPLEMENTATION
#include "tests/check.h"
#include "lib/zc.h"
#include "lib/zc_num.h"
#include "lib/zc_target.h"
#include "lib/zc_elf.h"
#include "lib/zc_obj.h"

/* Checks encode known. */
static void
test_encode_known(void)
{
	CHECK_TODO();
}

/* Checks decode roundtrip. */
static void
test_decode_roundtrip(void)
{
	CHECK_TODO();
}

/* Checks parse exact. */
static void
test_parse_exact(void)
{
	CHECK_TODO();
}

/* Checks parse halfway. */
static void
test_parse_halfway(void)
{
	CHECK_TODO();
}

/* Checks parse limits. */
static void
test_parse_limits(void)
{
	CHECK_TODO();
}

/* Checks parse long digits. */
static void
test_parse_long_digits(void)
{
	CHECK_TODO();
}

/* Checks arith basic. */
static void
test_arith_basic(void)
{
	CHECK_TODO();
}

/* Checks arith special. */
static void
test_arith_special(void)
{
	CHECK_TODO();
}

/* Checks subnormal rounding. */
static void
test_subnormal_rounding(void)
{
	CHECK_TODO();
}

/* Checks int conversion. */
static void
test_int_conversion(void)
{
	CHECK_TODO();
}

/* Checks compare. */
static void
test_compare(void)
{
	CHECK_TODO();
}

/* Checks random double ops. */
static void
test_random_double_ops(void)
{
	CHECK_TODO();
}

/* Checks parse hex. */
static void
test_parse_hex(void)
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
	test_encode_known();
	test_decode_roundtrip();
	test_parse_exact();
	test_parse_halfway();
	test_parse_limits();
	test_parse_long_digits();
	test_arith_basic();
	test_arith_special();
	test_subnormal_rounding();
	test_int_conversion();
	test_compare();
	test_random_double_ops();
	test_parse_hex();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_zc_float");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
