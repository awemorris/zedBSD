/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the C11 and C17 additions of the front end: _Alignas
 * and _Alignof (C17 6.7.5, 6.5.3.4), _Noreturn (6.7.4), generic
 * selection (6.5.1.1), the u8, u and U literals (6.4.4.4, 6.4.5), and the
 * diagnostics that change with the standard.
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

/* Checks alignas. */
static void
test_alignas(void)
{
	CHECK_TODO();
}

/* Checks alignas errors. */
static void
test_alignas_errors(void)
{
	CHECK_TODO();
}

/* Checks alignof. */
static void
test_alignof(void)
{
	CHECK_TODO();
}

/* Checks noreturn. */
static void
test_noreturn(void)
{
	CHECK_TODO();
}

/* Checks generic selection. */
static void
test_generic_selection(void)
{
	CHECK_TODO();
}

/* Checks generic errors. */
static void
test_generic_errors(void)
{
	CHECK_TODO();
}

/* Checks utf literals. */
static void
test_utf_literals(void)
{
	CHECK_TODO();
}

/* Checks utf literal errors. */
static void
test_utf_literal_errors(void)
{
	CHECK_TODO();
}

/* Checks c17 extension table. */
static void
test_c17_extension_table(void)
{
	CHECK_TODO();
}

/* Checks c17 translate gate. */
static void
test_c17_translate_gate(void)
{
	CHECK_TODO();
}

/* Checks c17 run. */
static void
test_c17_run(void)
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
	test_alignas();
	test_alignas_errors();
	test_alignof();
	test_noreturn();
	test_generic_selection();
	test_generic_errors();
	test_utf_literals();
	test_utf_literal_errors();
	test_c17_extension_table();
	test_c17_translate_gate();
	test_c17_run();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_fe_c17");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
