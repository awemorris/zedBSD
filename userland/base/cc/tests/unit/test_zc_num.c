/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the fixed-width integer arithmetic.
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

/* Checks wrap. */
static void
test_wrap(void)
{
	CHECK_TODO();
}

/* Checks add sub overflow. */
static void
test_add_sub_overflow(void)
{
	CHECK_TODO();
}

/* Checks mul overflow. */
static void
test_mul_overflow(void)
{
	CHECK_TODO();
}

/* Checks div rem. */
static void
test_div_rem(void)
{
	CHECK_TODO();
}

/* Checks shift. */
static void
test_shift(void)
{
	CHECK_TODO();
}

/* Checks compare. */
static void
test_compare(void)
{
	CHECK_TODO();
}

/* Checks parse. */
static void
test_parse(void)
{
	CHECK_TODO();
}

/* Checks random against wide. */
static void
test_random_against_wide(void)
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
	test_wrap();
	test_add_sub_overflow();
	test_mul_overflow();
	test_div_rem();
	test_shift();
	test_compare();
	test_parse();
	test_random_against_wide();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_zc_num");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
