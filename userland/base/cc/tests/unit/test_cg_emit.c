/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the shared assembly text.
 */

#include <stdio.h>
#include <stdint.h>

#define CHECK_IMPLEMENTATION
#include "tests/check.h"
#include "lib/zc.h"
#include "lib/zc_target.h"
#include "ir/ir.h"
#include "cg/cg.h"
#include "tests/unit/cg_fake.h"

/* Checks section choice. */
static void
test_section_choice(void)
{
	CHECK_TODO();
}

/* Checks tls type marker. */
static void
test_tls_type_marker(void)
{
	CHECK_TODO();
}

/* Checks data bytes and zero runs. */
static void
test_data_bytes_and_zero_runs(void)
{
	CHECK_TODO();
}

/* Checks data relocs. */
static void
test_data_relocs(void)
{
	CHECK_TODO();
}

/* Checks linkage directives. */
static void
test_linkage_directives(void)
{
	CHECK_TODO();
}

/* Checks block label. */
static void
test_block_label(void)
{
	CHECK_TODO();
}

/* Checks local label. */
static void
test_local_label(void)
{
	CHECK_TODO();
}

/* Checks arm64 type marker. */
static void
test_arm64_type_marker(void)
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
	test_section_choice();
	test_tls_type_marker();
	test_data_bytes_and_zero_runs();
	test_data_relocs();
	test_linkage_directives();
	test_block_label();
	test_local_label();
	test_arm64_type_marker();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_cg_emit");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
