/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of _Thread_local (C17 6.7.1, 6.2.4): the storage-class
 * rules, the thread_local mark of the module symbol, the access model the
 * driver's options choose, and the object file the tools make for it.
 */

#include <stdio.h>
#include <stdint.h>
#include <string.h>

#define CHECK_IMPLEMENTATION
#include "tests/check.h"
#include "lib/zc.h"
#include "lib/zc_target.h"
#include "lib/zc_elf.h"
#include "cpp/pp.h"
#include "ir/ir.h"
#include "fe/fe.h"
#include "driver/ccd.h"
#include "tests/unit/fe_testlib.h"

/* Checks thread local storage rules. */
static void
test_thread_local_storage_rules(void)
{
	CHECK_TODO();
}

/* Checks thread local ir symbol. */
static void
test_thread_local_ir_symbol(void)
{
	CHECK_TODO();
}

/* Checks tls driver shared code. */
static void
test_tls_driver_shared_code(void)
{
	CHECK_TODO();
}

/* Checks tls model selection. */
static void
test_tls_model_selection(void)
{
	CHECK_TODO();
}

/* Checks tls object file. */
static void
test_tls_object_file(void)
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
	test_thread_local_storage_rules();
	test_thread_local_ir_symbol();
	test_tls_driver_shared_code();
	test_tls_model_selection();
	test_tls_object_file();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_fe_tls");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
