/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the riscv64 C99 and C17 back end (run once those standards are supported).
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
#include "riscv64/rv.h"

/* Checks rv c17 atomics. */
static void
test_rv_c17_atomics(void)
{
	CHECK_TODO();
}

/* Checks rv c17 tls sequences. */
static void
test_rv_c17_tls_sequences(void)
{
	CHECK_TODO();
}

/* Checks rv c17 vla stack. */
static void
test_rv_c17_vla_stack(void)
{
	CHECK_TODO();
}

/* Checks rv c17 complex. */
static void
test_rv_c17_complex(void)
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
	test_rv_c17_atomics();
	test_rv_c17_tls_sequences();
	test_rv_c17_vla_stack();
	test_rv_c17_complex();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_rv_c17");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
