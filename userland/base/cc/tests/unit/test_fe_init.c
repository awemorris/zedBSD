/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of initializers.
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

/* Checks init scalars. */
static void
test_init_scalars(void)
{
	CHECK_TODO();
}

/* Checks init arrays. */
static void
test_init_arrays(void)
{
	CHECK_TODO();
}

/* Checks init brace elision. */
static void
test_init_brace_elision(void)
{
	CHECK_TODO();
}

/* Checks init strings. */
static void
test_init_strings(void)
{
	CHECK_TODO();
}

/* Checks init unions. */
static void
test_init_unions(void)
{
	CHECK_TODO();
}

/* Checks init bitfields. */
static void
test_init_bitfields(void)
{
	CHECK_TODO();
}

/* Checks init static relocs. */
static void
test_init_static_relocs(void)
{
	CHECK_TODO();
}

/* Checks init errors. */
static void
test_init_errors(void)
{
	CHECK_TODO();
}

/* Checks init flexible. */
static void
test_init_flexible(void)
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
	test_init_scalars();
	test_init_arrays();
	test_init_brace_elision();
	test_init_strings();
	test_init_unions();
	test_init_bitfields();
	test_init_static_relocs();
	test_init_errors();
	test_init_flexible();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_fe_init");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
