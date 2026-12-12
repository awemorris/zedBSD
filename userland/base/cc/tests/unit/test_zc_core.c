/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of memory, buffers, vectors, hash tables, interning, diagnostics and files.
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

/* Checks arena alignment. */
static void
test_arena_alignment(void)
{
	CHECK_TODO();
}

/* Checks arena large. */
static void
test_arena_large(void)
{
	CHECK_TODO();
}

/* Checks arena zero size. */
static void
test_arena_zero_size(void)
{
	CHECK_TODO();
}

/* Checks buf append growth. */
static void
test_buf_append_growth(void)
{
	CHECK_TODO();
}

/* Checks buf printf. */
static void
test_buf_printf(void)
{
	CHECK_TODO();
}

/* Checks buf le. */
static void
test_buf_le(void)
{
	CHECK_TODO();
}

/* Checks buf align. */
static void
test_buf_align(void)
{
	CHECK_TODO();
}

/* Checks vec push at. */
static void
test_vec_push_at(void)
{
	CHECK_TODO();
}

/* Checks hash insert order. */
static void
test_hash_insert_order(void)
{
	CHECK_TODO();
}

/* Checks hash collisions. */
static void
test_hash_collisions(void)
{
	CHECK_TODO();
}

/* Checks intern identity. */
static void
test_intern_identity(void)
{
	CHECK_TODO();
}

/* Checks diag format. */
static void
test_diag_format(void)
{
	CHECK_TODO();
}

/* Checks file roundtrip. */
static void
test_file_roundtrip(void)
{
	CHECK_TODO();
}

/* Checks path ops. */
static void
test_path_ops(void)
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
	test_arena_alignment();
	test_arena_large();
	test_arena_zero_size();
	test_buf_append_growth();
	test_buf_printf();
	test_buf_le();
	test_buf_align();
	test_vec_push_at();
	test_hash_insert_order();
	test_hash_collisions();
	test_intern_identity();
	test_diag_format();
	test_file_roundtrip();
	test_path_ops();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_zc_core");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
