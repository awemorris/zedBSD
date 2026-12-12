/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the linker's inputs and symbol resolution.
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

/* Checks strong beats weak. */
static void
test_strong_beats_weak(void)
{
	CHECK_TODO();
}

/* Checks weak first kept. */
static void
test_weak_first_kept(void)
{
	CHECK_TODO();
}

/* Checks duplicate strong. */
static void
test_duplicate_strong(void)
{
	CHECK_TODO();
}

/* Checks common merge. */
static void
test_common_merge(void)
{
	CHECK_TODO();
}

/* Checks common beats weak. */
static void
test_common_beats_weak(void)
{
	CHECK_TODO();
}

/* Checks strong beats common. */
static void
test_strong_beats_common(void)
{
	CHECK_TODO();
}

/* Checks undefined weak zero. */
static void
test_undefined_weak_zero(void)
{
	CHECK_TODO();
}

/* Checks undefined strong error. */
static void
test_undefined_strong_error(void)
{
	CHECK_TODO();
}

/* Checks undefined consumed ok. */
static void
test_undefined_consumed_ok(void)
{
	CHECK_TODO();
}

/* Checks hidden undefined error. */
static void
test_hidden_undefined_error(void)
{
	CHECK_TODO();
}

/* Checks visibility merge. */
static void
test_visibility_merge(void)
{
	CHECK_TODO();
}

/* Checks archive pull. */
static void
test_archive_pull(void)
{
	CHECK_TODO();
}

/* Checks archive group loop. */
static void
test_archive_group_loop(void)
{
	CHECK_TODO();
}

/* Checks archive weak no pull. */
static void
test_archive_weak_no_pull(void)
{
	CHECK_TODO();
}

/* Checks archive first member wins. */
static void
test_archive_first_member_wins(void)
{
	CHECK_TODO();
}

/* Checks comdat dedupe. */
static void
test_comdat_dedupe(void)
{
	CHECK_TODO();
}

/* Checks archive gnu long names. */
static void
test_archive_gnu_long_names(void)
{
	CHECK_TODO();
}

/* Checks archive bsd long names. */
static void
test_archive_bsd_long_names(void)
{
	CHECK_TODO();
}

/* Checks shared satisfies. */
static void
test_shared_satisfies(void)
{
	CHECK_TODO();
}

/* Checks read shared. */
static void
test_read_shared(void)
{
	CHECK_TODO();
}

/* Checks object beats shared. */
static void
test_object_beats_shared(void)
{
	CHECK_TODO();
}

/* Checks bad archive. */
static void
test_bad_archive(void)
{
	CHECK_TODO();
}

/* Checks entry missing. */
static void
test_entry_missing(void)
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
	test_strong_beats_weak();
	test_weak_first_kept();
	test_duplicate_strong();
	test_common_merge();
	test_common_beats_weak();
	test_strong_beats_common();
	test_undefined_weak_zero();
	test_undefined_strong_error();
	test_undefined_consumed_ok();
	test_hidden_undefined_error();
	test_visibility_merge();
	test_archive_pull();
	test_archive_group_loop();
	test_archive_weak_no_pull();
	test_archive_first_member_wins();
	test_comdat_dedupe();
	test_archive_gnu_long_names();
	test_archive_bsd_long_names();
	test_shared_satisfies();
	test_read_shared();
	test_object_beats_shared();
	test_bad_archive();
	test_entry_missing();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_ld_sym");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
