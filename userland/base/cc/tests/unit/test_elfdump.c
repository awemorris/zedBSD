/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the independent ELF dump with ELF images worked out by hand from the generic ABI.
 */

#include <stdio.h>
#include <stdint.h>

#define CHECK_IMPLEMENTATION
#include "tests/check.h"
#include "lib/zc.h"
#include "lib/zc_num.h"
#include "lib/zc_target.h"
#include "lib/zc_elf.h"
#include "lib/zc_obj.h"

/* Checks elfdump empty rel. */
static void
test_elfdump_empty_rel(void)
{
	CHECK_TODO();
}

/* Checks elfdump sections symbols. */
static void
test_elfdump_sections_symbols(void)
{
	CHECK_TODO();
}

/* Checks elfdump rela. */
static void
test_elfdump_rela(void)
{
	CHECK_TODO();
}

/* Checks elfdump exec segments. */
static void
test_elfdump_exec_segments(void)
{
	CHECK_TODO();
}

/* Checks elfdump dynamic. */
static void
test_elfdump_dynamic(void)
{
	CHECK_TODO();
}

/* Checks elfdump fuzz. */
static void
test_elfdump_fuzz(void)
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
	test_elfdump_empty_rel();
	test_elfdump_sections_symbols();
	test_elfdump_rela();
	test_elfdump_exec_segments();
	test_elfdump_dynamic();
	test_elfdump_fuzz();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_elfdump");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
