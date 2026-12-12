/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the x86_64 frame and spill code.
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
#include "x86_64/x64.h"

/* Checks frame leaf no slots. */
static void
test_frame_leaf_no_slots(void)
{
	CHECK_TODO();
}

/* Checks frame slots alignment. */
static void
test_frame_slots_alignment(void)
{
	CHECK_TODO();
}

/* Checks frame callee saved. */
static void
test_frame_callee_saved(void)
{
	CHECK_TODO();
}

/* Checks frame outgoing area. */
static void
test_frame_outgoing_area(void)
{
	CHECK_TODO();
}

/* Checks frame alloca. */
static void
test_frame_alloca(void)
{
	CHECK_TODO();
}

/* Checks frame varargs save area. */
static void
test_frame_varargs_save_area(void)
{
	CHECK_TODO();
}

/* Checks spill code gpr xmm. */
static void
test_spill_code_gpr_xmm(void)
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
	test_frame_leaf_no_slots();
	test_frame_slots_alignment();
	test_frame_callee_saved();
	test_frame_outgoing_area();
	test_frame_alloca();
	test_frame_varargs_save_area();
	test_spill_code_gpr_xmm();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_x64_frame");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
