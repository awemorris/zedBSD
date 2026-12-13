/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the code of variable length arrays: the IR the front end
 * makes for their declarations, sizes, scopes and jumps (C99 6.7.5.2,
 * 6.5.3.4, 6.8.6.1), and the results of running the units in the IR
 * interpreter.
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

/* Checks vla ir shape. */
static void
test_vla_ir_shape(void)
{
	CHECK_TODO();
}

/* Checks vla basic run. */
static void
test_vla_basic_run(void)
{
	CHECK_TODO();
}

/* Checks vla sizeof run. */
static void
test_vla_sizeof_run(void)
{
	CHECK_TODO();
}

/* Checks vla size fixed at declaration. */
static void
test_vla_size_fixed_at_declaration(void)
{
	CHECK_TODO();
}

/* Checks vla two dimensions run. */
static void
test_vla_two_dimensions_run(void)
{
	CHECK_TODO();
}

/* Checks vla parameter run. */
static void
test_vla_parameter_run(void)
{
	CHECK_TODO();
}

/* Checks vla loop restores stack. */
static void
test_vla_loop_restores_stack(void)
{
	CHECK_TODO();
}

/* Checks vla break continue restore. */
static void
test_vla_break_continue_restore(void)
{
	CHECK_TODO();
}

/* Checks vla goto out restores. */
static void
test_vla_goto_out_restores(void)
{
	CHECK_TODO();
}

/* Checks vla typedef run. */
static void
test_vla_typedef_run(void)
{
	CHECK_TODO();
}

/* Checks vla pointer compound assign. */
static void
test_vla_pointer_compound_assign(void)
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
	test_vla_ir_shape();
	test_vla_basic_run();
	test_vla_sizeof_run();
	test_vla_size_fixed_at_declaration();
	test_vla_two_dimensions_run();
	test_vla_parameter_run();
	test_vla_loop_restores_stack();
	test_vla_break_continue_restore();
	test_vla_goto_out_restores();
	test_vla_typedef_run();
	test_vla_pointer_compound_assign();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_fe_vla_gen");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
