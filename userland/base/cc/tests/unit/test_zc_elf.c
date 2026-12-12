/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the target table, the ELF constants and codecs, the relocatable writer and the reader.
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

/* Checks target table. */
static void
test_target_table(void)
{
	CHECK_TODO();
}

/* Checks reloc numbers match rtld checker. */
static void
test_reloc_numbers_match_rtld_checker(void)
{
	CHECK_TODO();
}

/* Checks field codec. */
static void
test_field_codec(void)
{
	CHECK_TODO();
}

/* Checks write minimal. */
static void
test_write_minimal(void)
{
	CHECK_TODO();
}

/* Checks write symbol order. */
static void
test_write_symbol_order(void)
{
	CHECK_TODO();
}

/* Checks write errors. */
static void
test_write_errors(void)
{
	CHECK_TODO();
}

/* Checks roundtrip. */
static void
test_roundtrip(void)
{
	CHECK_TODO();
}

/* Checks read rejects. */
static void
test_read_rejects(void)
{
	CHECK_TODO();
}

/* Checks read group. */
static void
test_read_group(void)
{
	CHECK_TODO();
}

/* Checks read shared. */
static void
test_read_shared(void)
{
	CHECK_TODO();
}

/* Checks read fuzz. */
static void
test_read_fuzz(void)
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
	test_target_table();
	test_reloc_numbers_match_rtld_checker();
	test_field_codec();
	test_write_minimal();
	test_write_symbol_order();
	test_write_errors();
	test_roundtrip();
	test_read_rejects();
	test_read_group();
	test_read_shared();
	test_read_fuzz();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_zc_elf");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
