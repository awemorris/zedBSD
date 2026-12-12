/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The tree's x86_64 .S files through the preprocessor and the assembler, checked with the independent decoder.
 */

#include <stdio.h>
#include <stdint.h>

#define CHECK_IMPLEMENTATION
#include "tests/check.h"
#include "lib/zc.h"
#include "lib/zc_obj.h"
#include "lib/zc_target.h"
#include "as/as.h"
#include "tests/unit/as_toy.h"
#include "cpp/pp.h"
#include "tests/x64dec.h"

/* Checks crt0 x86 64. */
static void
test_crt0_x86_64(void)
{
	CHECK_TODO();
}

/* Checks crt1 x86 64. */
static void
test_crt1_x86_64(void)
{
	CHECK_TODO();
}

/* Checks syscall amd64. */
static void
test_syscall_amd64(void)
{
	CHECK_TODO();
}

/* Checks entry amd64. */
static void
test_entry_amd64(void)
{
	CHECK_TODO();
}

/* Checks tlsdesc amd64. */
static void
test_tlsdesc_amd64(void)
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
	test_crt0_x86_64();
	test_crt1_x86_64();
	test_syscall_amd64();
	test_entry_amd64();
	test_tlsdesc_amd64();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_as_crt");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
