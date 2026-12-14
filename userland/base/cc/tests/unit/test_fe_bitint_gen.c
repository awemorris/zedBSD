/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the code for bit-precise integer types: the canonical
 * form of values in their containers, run through the IR interpreter on
 * the three targets ([C23] 6.2.5, 6.2.6.2, [X64], [AAPCS64]).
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

static void test_bitint_wrap_unsigned(void);
static void test_bitint_signed_values(void);
static void test_bitint_shift_normalize(void);
static void test_bitint_same_ir_conversion(void);
static void test_bitint_memory_normalize(void);
static void test_bitint_call_abi(void);
static void test_bitint_varargs(void);
static void test_bitint_bitfield_access(void);
static void test_bitint_conversion_from_float(void);
static void test_bitint_compare_switch(void);

/* Checks the wrap of unsigned bit-precise arithmetic. */
static void
test_bitint_wrap_unsigned(void)
{
	CHECK_TODO();
}

/* Checks signed bit-precise values. */
static void
test_bitint_signed_values(void)
{
	CHECK_TODO();
}

/* Checks the canonical form after a shift. */
static void
test_bitint_shift_normalize(void)
{
	CHECK_TODO();
}

/* Checks conversions between types of one container. */
static void
test_bitint_same_ir_conversion(void)
{
	CHECK_TODO();
}

/* Checks the canonical form of a value read from memory. */
static void
test_bitint_memory_normalize(void)
{
	CHECK_TODO();
}

/* Checks bit-precise arguments and results of calls. */
static void
test_bitint_call_abi(void)
{
	CHECK_TODO();
}

/* Checks a bit-precise variadic argument. */
static void
test_bitint_varargs(void)
{
	CHECK_TODO();
}

/* Checks bit-precise bit-field access. */
static void
test_bitint_bitfield_access(void)
{
	CHECK_TODO();
}

/* Checks conversions from floating types. */
static void
test_bitint_conversion_from_float(void)
{
	CHECK_TODO();
}

/* Checks comparisons and switch on bit-precise values. */
static void
test_bitint_compare_switch(void)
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
	test_bitint_wrap_unsigned();
	test_bitint_signed_values();
	test_bitint_shift_normalize();
	test_bitint_same_ir_conversion();
	test_bitint_memory_normalize();
	test_bitint_call_abi();
	test_bitint_varargs();
	test_bitint_bitfield_access();
	test_bitint_conversion_from_float();
	test_bitint_compare_switch();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_fe_bitint_gen");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
