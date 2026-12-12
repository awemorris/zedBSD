/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of dynamic linking.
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

/* Checks sysv hash. */
static void
test_sysv_hash(void)
{
	CHECK_TODO();
}

/* Checks hash table layout. */
static void
test_hash_table_layout(void)
{
	CHECK_TODO();
}

/* Checks pie got relative. */
static void
test_pie_got_relative(void)
{
	CHECK_TODO();
}

/* Checks pie glob dat. */
static void
test_pie_glob_dat(void)
{
	CHECK_TODO();
}

/* Checks plt jump slot. */
static void
test_plt_jump_slot(void)
{
	CHECK_TODO();
}

/* Checks pc32 shared data error. */
static void
test_pc32_shared_data_error(void)
{
	CHECK_TODO();
}

/* Checks abs64 data. */
static void
test_abs64_data(void)
{
	CHECK_TODO();
}

/* Checks 32 in pie error. */
static void
test_32_in_pie_error(void)
{
	CHECK_TODO();
}

/* Checks dynamic tags. */
static void
test_dynamic_tags(void)
{
	CHECK_TODO();
}

/* Checks interp and phdrs. */
static void
test_interp_and_phdrs(void)
{
	CHECK_TODO();
}

/* Checks relro page end. */
static void
test_relro_page_end(void)
{
	CHECK_TODO();
}

/* Checks pie got weak and abs. */
static void
test_pie_got_weak_and_abs(void)
{
	CHECK_TODO();
}

/* Checks tls symbol value. */
static void
test_tls_symbol_value(void)
{
	CHECK_TODO();
}

/* Checks exports for shared refs. */
static void
test_exports_for_shared_refs(void)
{
	CHECK_TODO();
}

/* Checks shared output. */
static void
test_shared_output(void)
{
	CHECK_TODO();
}

/* Checks shared tls gd. */
static void
test_shared_tls_gd(void)
{
	CHECK_TODO();
}

/* Checks shared tls ie static flag. */
static void
test_shared_tls_ie_static_flag(void)
{
	CHECK_TODO();
}

/* Checks pie tls gd shared symbol. */
static void
test_pie_tls_gd_shared_symbol(void)
{
	CHECK_TODO();
}

/* Checks check dynamic elf. */
static void
test_check_dynamic_elf(void)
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
	test_sysv_hash();
	test_hash_table_layout();
	test_pie_got_relative();
	test_pie_glob_dat();
	test_plt_jump_slot();
	test_pc32_shared_data_error();
	test_abs64_data();
	test_32_in_pie_error();
	test_dynamic_tags();
	test_interp_and_phdrs();
	test_relro_page_end();
	test_pie_got_weak_and_abs();
	test_tls_symbol_value();
	test_exports_for_shared_refs();
	test_shared_output();
	test_shared_tls_gd();
	test_shared_tls_ie_static_flag();
	test_pie_tls_gd_shared_symbol();
	test_check_dynamic_elf();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_ld_dyn");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
