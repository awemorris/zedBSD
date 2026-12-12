/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the linker's layout and output.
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

/* Checks exec kernel rules. */
static void
test_exec_kernel_rules(void)
{
	CHECK_TODO();
}

/* Checks rank order. */
static void
test_rank_order(void)
{
	CHECK_TODO();
}

/* Checks tbss no advance. */
static void
test_tbss_no_advance(void)
{
	CHECK_TODO();
}

/* Checks tls offset variant2. */
static void
test_tls_offset_variant2(void)
{
	CHECK_TODO();
}

/* Checks tls offset variant1. */
static void
test_tls_offset_variant1(void)
{
	CHECK_TODO();
}

/* Checks linker symbols. */
static void
test_linker_symbols(void)
{
	CHECK_TODO();
}

/* Checks section discard. */
static void
test_section_discard(void)
{
	CHECK_TODO();
}

/* Checks unsupported alloc type. */
static void
test_unsupported_alloc_type(void)
{
	CHECK_TODO();
}

/* Checks custom section start stop. */
static void
test_custom_section_start_stop(void)
{
	CHECK_TODO();
}

/* Checks output deterministic. */
static void
test_output_deterministic(void)
{
	CHECK_TODO();
}

/* Checks strip. */
static void
test_strip(void)
{
	CHECK_TODO();
}

/* Checks r load always. */
static void
test_r_load_always(void)
{
	CHECK_TODO();
}

/* Checks stack size limit. */
static void
test_stack_size_limit(void)
{
	CHECK_TODO();
}

/* Checks options words. */
static void
test_options_words(void)
{
	CHECK_TODO();
}

/* Checks ld program usage. */
static void
test_ld_program_usage(void)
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
	test_exec_kernel_rules();
	test_rank_order();
	test_tbss_no_advance();
	test_tls_offset_variant2();
	test_tls_offset_variant1();
	test_linker_symbols();
	test_section_discard();
	test_unsupported_alloc_type();
	test_custom_section_start_stop();
	test_output_deterministic();
	test_strip();
	test_r_load_always();
	test_stack_size_limit();
	test_options_words();
	test_ld_program_usage();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_ld_layout");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
