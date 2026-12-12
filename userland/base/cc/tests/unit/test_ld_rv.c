/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the riscv64 relocations.
 */

#include <stdio.h>
#include <stdint.h>

#define CHECK_IMPLEMENTATION
#include "tests/check.h"
#include "lib/zc.h"
#include "lib/zc_elf.h"
#include "lib/zc_obj.h"
#include "lib/zc_target.h"
#include "ld/ld.h"
#include "tests/rvdec.h"
#include "riscv64/rv.h"

/* Checks ldrv branch jal. */
static void
test_ldrv_branch_jal(void)
{
	CHECK_TODO();
}

/* Checks ldrv rvc branch jump. */
static void
test_ldrv_rvc_branch_jump(void)
{
	CHECK_TODO();
}

/* Checks ldrv call plt static. */
static void
test_ldrv_call_plt_static(void)
{
	CHECK_TODO();
}

/* Checks ldrv call plt dynamic. */
static void
test_ldrv_call_plt_dynamic(void)
{
	CHECK_TODO();
}

/* Checks ldrv pcrel pair. */
static void
test_ldrv_pcrel_pair(void)
{
	CHECK_TODO();
}

/* Checks ldrv pcrel lo without hi. */
static void
test_ldrv_pcrel_lo_without_hi(void)
{
	CHECK_TODO();
}

/* Checks ldrv got static and pie. */
static void
test_ldrv_got_static_and_pie(void)
{
	CHECK_TODO();
}

/* Checks ldrv abs hi lo static. */
static void
test_ldrv_abs_hi_lo_static(void)
{
	CHECK_TODO();
}

/* Checks ldrv data 64 pie. */
static void
test_ldrv_data_64_pie(void)
{
	CHECK_TODO();
}

/* Checks ldrv add sub set. */
static void
test_ldrv_add_sub_set(void)
{
	CHECK_TODO();
}

/* Checks ldrv tls le. */
static void
test_ldrv_tls_le(void)
{
	CHECK_TODO();
}

/* Checks ldrv tls ie static and dynamic. */
static void
test_ldrv_tls_ie_static_and_dynamic(void)
{
	CHECK_TODO();
}

/* Checks ldrv tls gd dynamic local and preemptible. */
static void
test_ldrv_tls_gd_dynamic_local_and_preemptible(void)
{
	CHECK_TODO();
}

/* Checks ldrv tls gd static error. */
static void
test_ldrv_tls_gd_static_error(void)
{
	CHECK_TODO();
}

/* Checks ldrv align error. */
static void
test_ldrv_align_error(void)
{
	CHECK_TODO();
}

/* Checks ldrv flags. */
static void
test_ldrv_flags(void)
{
	CHECK_TODO();
}

/* Checks ldrv unknown type. */
static void
test_ldrv_unknown_type(void)
{
	CHECK_TODO();
}

/* Checks ldrv field bounds. */
static void
test_ldrv_field_bounds(void)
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
	test_ldrv_branch_jal();
	test_ldrv_rvc_branch_jump();
	test_ldrv_call_plt_static();
	test_ldrv_call_plt_dynamic();
	test_ldrv_pcrel_pair();
	test_ldrv_pcrel_lo_without_hi();
	test_ldrv_got_static_and_pie();
	test_ldrv_abs_hi_lo_static();
	test_ldrv_data_64_pie();
	test_ldrv_add_sub_set();
	test_ldrv_tls_le();
	test_ldrv_tls_ie_static_and_dynamic();
	test_ldrv_tls_gd_dynamic_local_and_preemptible();
	test_ldrv_tls_gd_static_error();
	test_ldrv_align_error();
	test_ldrv_flags();
	test_ldrv_unknown_type();
	test_ldrv_field_bounds();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_ld_rv");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
