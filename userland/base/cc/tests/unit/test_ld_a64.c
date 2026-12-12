/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the arm64 relocations.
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

/* Checks ld a64 abs prel. */
static void
test_ld_a64_abs_prel(void)
{
	CHECK_TODO();
}

/* Checks ld a64 branch ranges. */
static void
test_ld_a64_branch_ranges(void)
{
	CHECK_TODO();
}

/* Checks ld a64 adrp pages. */
static void
test_ld_a64_adrp_pages(void)
{
	CHECK_TODO();
}

/* Checks ld a64 lo12 scales. */
static void
test_ld_a64_lo12_scales(void)
{
	CHECK_TODO();
}

/* Checks ld a64 got static. */
static void
test_ld_a64_got_static(void)
{
	CHECK_TODO();
}

/* Checks ld a64 got dynamic. */
static void
test_ld_a64_got_dynamic(void)
{
	CHECK_TODO();
}

/* Checks ld a64 plt entry bytes. */
static void
test_ld_a64_plt_entry_bytes(void)
{
	CHECK_TODO();
}

/* Checks ld a64 call via plt. */
static void
test_ld_a64_call_via_plt(void)
{
	CHECK_TODO();
}

/* Checks ld a64 tprel formula. */
static void
test_ld_a64_tprel_formula(void)
{
	CHECK_TODO();
}

/* Checks ld a64 tls le hi lo. */
static void
test_ld_a64_tls_le_hi_lo(void)
{
	CHECK_TODO();
}

/* Checks ld a64 tls ie static constant. */
static void
test_ld_a64_tls_ie_static_constant(void)
{
	CHECK_TODO();
}

/* Checks ld a64 tls ie dynamic tprel64. */
static void
test_ld_a64_tls_ie_dynamic_tprel64(void)
{
	CHECK_TODO();
}

/* Checks ld a64 unknown type error. */
static void
test_ld_a64_unknown_type_error(void)
{
	CHECK_TODO();
}

/* Checks ld a64 tlsdesc rejected. */
static void
test_ld_a64_tlsdesc_rejected(void)
{
	CHECK_TODO();
}

/* Checks ld a64 tls gd relax le. */
static void
test_ld_a64_tls_gd_relax_le(void)
{
	CHECK_TODO();
}

/* Checks ld a64 tls gd relax ie. */
static void
test_ld_a64_tls_gd_relax_ie(void)
{
	CHECK_TODO();
}

/* Checks ld a64 tls gd shared. */
static void
test_ld_a64_tls_gd_shared(void)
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
	test_ld_a64_abs_prel();
	test_ld_a64_branch_ranges();
	test_ld_a64_adrp_pages();
	test_ld_a64_lo12_scales();
	test_ld_a64_got_static();
	test_ld_a64_got_dynamic();
	test_ld_a64_plt_entry_bytes();
	test_ld_a64_call_via_plt();
	test_ld_a64_tprel_formula();
	test_ld_a64_tls_le_hi_lo();
	test_ld_a64_tls_ie_static_constant();
	test_ld_a64_tls_ie_dynamic_tprel64();
	test_ld_a64_unknown_type_error();
	test_ld_a64_tlsdesc_rejected();
	test_ld_a64_tls_gd_relax_le();
	test_ld_a64_tls_gd_relax_ie();
	test_ld_a64_tls_gd_shared();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_ld_a64");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
