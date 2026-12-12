/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * IR through code generation and the assembler.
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
#include "ir/ir.h"
#include "cg/cg.h"

/* Checks pipeline ir modules. */
static void
test_pipeline_ir_modules(void)
{
	CHECK_TODO();
}

/* Checks pipeline every mir form. */
static void
test_pipeline_every_mir_form(void)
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
	test_pipeline_ir_modules();
	test_pipeline_every_mir_form();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_as_pipeline");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
