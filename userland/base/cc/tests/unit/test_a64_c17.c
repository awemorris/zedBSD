/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the arm64 C99 and C17 back end (run once those standards are supported).
 */

#include <stdio.h>
#include <stdint.h>

#define CHECK_IMPLEMENTATION
#include "tests/check.h"
#include "lib/zc.h"
#include "lib/zc_target.h"
#include "ir/ir.h"
#include "cg/cg.h"
#include "as/as.h"
#include "ld/ld.h"
#include "arm64/a64.h"

/* Checks a64 c17 atomic load store orders. */
static void
test_a64_c17_atomic_load_store_orders(void)
{
	CHECK_TODO();
}

/* Checks a64 c17 rmw loop expansion. */
static void
test_a64_c17_rmw_loop_expansion(void)
{
	CHECK_TODO();
}

/* Checks a64 c17 cmpxchg expansion. */
static void
test_a64_c17_cmpxchg_expansion(void)
{
	CHECK_TODO();
}

/* Checks a64 c17 fences. */
static void
test_a64_c17_fences(void)
{
	CHECK_TODO();
}

/* Checks a64 c17 tls le ie gd sequences. */
static void
test_a64_c17_tls_le_ie_gd_sequences(void)
{
	CHECK_TODO();
}

/* Checks a64 c17 vla stack save restore. */
static void
test_a64_c17_vla_stack_save_restore(void)
{
	CHECK_TODO();
}

/* Checks a64 complex float hfa. */
static void
test_a64_complex_float_hfa(void)
{
	CHECK_TODO();
}

/* Checks a64 complex long double. */
static void
test_a64_complex_long_double(void)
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
	test_a64_c17_atomic_load_store_orders();
	test_a64_c17_rmw_loop_expansion();
	test_a64_c17_cmpxchg_expansion();
	test_a64_c17_fences();
	test_a64_c17_tls_le_ie_gd_sequences();
	test_a64_c17_vla_stack_save_restore();
	test_a64_complex_float_hfa();
	test_a64_complex_long_double();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_a64_c17");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
