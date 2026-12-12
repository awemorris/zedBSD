/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of types and layout.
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

/* Checks type sizes. */
static void
test_type_sizes(void)
{
	CHECK_TODO();
}

/* Checks type struct layout. */
static void
test_type_struct_layout(void)
{
	CHECK_TODO();
}

/* Checks type bitfield layout. */
static void
test_type_bitfield_layout(void)
{
	CHECK_TODO();
}

/* Checks type packed aligned. */
static void
test_type_packed_aligned(void)
{
	CHECK_TODO();
}

/* Checks type compatible. */
static void
test_type_compatible(void)
{
	CHECK_TODO();
}

/* Checks type composite. */
static void
test_type_composite(void)
{
	CHECK_TODO();
}

/* Checks type promotions. */
static void
test_type_promotions(void)
{
	CHECK_TODO();
}

/* Checks type usual arith. */
static void
test_type_usual_arith(void)
{
	CHECK_TODO();
}

/* Checks type ir. */
static void
test_type_ir(void)
{
	CHECK_TODO();
}

/* Checks type agg. */
static void
test_type_agg(void)
{
	CHECK_TODO();
}

/* Checks type print. */
static void
test_type_print(void)
{
	CHECK_TODO();
}

/* Checks type anonymous flexible. */
static void
test_type_anonymous_flexible(void)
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
	test_type_sizes();
	test_type_struct_layout();
	test_type_bitfield_layout();
	test_type_packed_aligned();
	test_type_compatible();
	test_type_composite();
	test_type_promotions();
	test_type_usual_arith();
	test_type_ir();
	test_type_agg();
	test_type_print();
	test_type_anonymous_flexible();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_fe_type");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
