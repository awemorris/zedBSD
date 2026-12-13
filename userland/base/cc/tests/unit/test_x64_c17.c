/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the x86_64 lowering of the C99 and C17 operations: the
 * stack save and restore of variable length arrays, the thread-local
 * access models ([TLS] 4.1.6, 4.3.6, 4.4.6), the atomics ([SDM3] 8.1.2,
 * 8.2), and the complex values of the calling convention ([X64] 3.2.3),
 * compared with MIR texts written by hand, and run on the host through
 * the loader where the host is x86_64.
 */

#include <stdio.h>
#include <stdint.h>
#include <string.h>

#define CHECK_IMPLEMENTATION
#include "tests/check.h"
#include "lib/zc.h"
#include "lib/zc_target.h"
#include "ir/ir.h"
#include "cg/cg.h"
#include "x86_64/x64.h"
#include "tests/x64run.h"

/* Checks x64 stacksave restore. */
static void
test_x64_stacksave_restore(void)
{
	CHECK_TODO();
}

/* Checks x64 tls local exec. */
static void
test_x64_tls_local_exec(void)
{
	CHECK_TODO();
}

/* Checks x64 tls initial exec. */
static void
test_x64_tls_initial_exec(void)
{
	CHECK_TODO();
}

/* Checks x64 tls general dynamic. */
static void
test_x64_tls_general_dynamic(void)
{
	CHECK_TODO();
}

/* Checks x64 atomic load store. */
static void
test_x64_atomic_load_store(void)
{
	CHECK_TODO();
}

/* Checks x64 atomic rmw. */
static void
test_x64_atomic_rmw(void)
{
	CHECK_TODO();
}

/* Checks x64 atomic rmw unused. */
static void
test_x64_atomic_rmw_unused(void)
{
	CHECK_TODO();
}

/* Checks x64 cmpxchg. */
static void
test_x64_cmpxchg(void)
{
	CHECK_TODO();
}

/* Checks x64 fence. */
static void
test_x64_fence(void)
{
	CHECK_TODO();
}

/* Checks x64 classify complex. */
static void
test_x64_classify_complex(void)
{
	CHECK_TODO();
}

/* Checks x64 complex return and call. */
static void
test_x64_complex_return_and_call(void)
{
	CHECK_TODO();
}

/* Checks x64 c17 run. */
static void
test_x64_c17_run(void)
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
	test_x64_stacksave_restore();
	test_x64_tls_local_exec();
	test_x64_tls_initial_exec();
	test_x64_tls_general_dynamic();
	test_x64_atomic_load_store();
	test_x64_atomic_rmw();
	test_x64_atomic_rmw_unused();
	test_x64_cmpxchg();
	test_x64_fence();
	test_x64_classify_complex();
	test_x64_complex_return_and_call();
	test_x64_c17_run();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_x64_c17");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
