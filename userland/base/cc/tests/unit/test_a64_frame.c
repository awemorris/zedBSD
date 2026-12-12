/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the arm64 frame and spill code.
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
#include "arm64/a64.h"

/* Checks a64 frame leaf. */
static void
test_a64_frame_leaf(void)
{
	CHECK_TODO();
}

/* Checks a64 frame record at bottom. */
static void
test_a64_frame_record_at_bottom(void)
{
	CHECK_TODO();
}

/* Checks a64 frame slots alignment. */
static void
test_a64_frame_slots_alignment(void)
{
	CHECK_TODO();
}

/* Checks a64 frame callee saved gpr fpr. */
static void
test_a64_frame_callee_saved_gpr_fpr(void)
{
	CHECK_TODO();
}

/* Checks a64 frame outgoing area. */
static void
test_a64_frame_outgoing_area(void)
{
	CHECK_TODO();
}

/* Checks a64 frame alloca. */
static void
test_a64_frame_alloca(void)
{
	CHECK_TODO();
}

/* Checks a64 frame varargs save areas. */
static void
test_a64_frame_varargs_save_areas(void)
{
	CHECK_TODO();
}

/* Checks a64 frame large offset uses x15. */
static void
test_a64_frame_large_offset_uses_x15(void)
{
	CHECK_TODO();
}

/* Checks a64 frame large frame adjust. */
static void
test_a64_frame_large_frame_adjust(void)
{
	CHECK_TODO();
}

/* Checks a64 spill code gpr fpr. */
static void
test_a64_spill_code_gpr_fpr(void)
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
	test_a64_frame_leaf();
	test_a64_frame_record_at_bottom();
	test_a64_frame_slots_alignment();
	test_a64_frame_callee_saved_gpr_fpr();
	test_a64_frame_outgoing_area();
	test_a64_frame_alloca();
	test_a64_frame_varargs_save_areas();
	test_a64_frame_large_offset_uses_x15();
	test_a64_frame_large_frame_adjust();
	test_a64_spill_code_gpr_fpr();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_a64_frame");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
