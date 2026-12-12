/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the assembler's directives.
 */

#include <stdio.h>
#include <stdint.h>

#define CHECK_IMPLEMENTATION
#include "tests/check.h"
#include "lib/zc.h"
#include "lib/zc_obj.h"
#include "lib/zc_target.h"
#include "as/as.h"
#include "tests/unit/as_toy.h"

/* Checks dir default sections order. */
static void
test_dir_default_sections_order(void)
{
	CHECK_TODO();
}

/* Checks dir section flags types. */
static void
test_dir_section_flags_types(void)
{
	CHECK_TODO();
}

/* Checks dir section redefine error. */
static void
test_dir_section_redefine_error(void)
{
	CHECK_TODO();
}

/* Checks dir push pop previous. */
static void
test_dir_push_pop_previous(void)
{
	CHECK_TODO();
}

/* Checks dir binding visibility. */
static void
test_dir_binding_visibility(void)
{
	CHECK_TODO();
}

/* Checks dir type size. */
static void
test_dir_type_size(void)
{
	CHECK_TODO();
}

/* Checks dir align x86 vs p2. */
static void
test_dir_align_x86_vs_p2(void)
{
	CHECK_TODO();
}

/* Checks dir align fill max. */
static void
test_dir_align_fill_max(void)
{
	CHECK_TODO();
}

/* Checks dir data sizes and ranges. */
static void
test_dir_data_sizes_and_ranges(void)
{
	CHECK_TODO();
}

/* Checks dir word per target. */
static void
test_dir_word_per_target(void)
{
	CHECK_TODO();
}

/* Checks dir strings. */
static void
test_dir_strings(void)
{
	CHECK_TODO();
}

/* Checks dir space. */
static void
test_dir_space(void)
{
	CHECK_TODO();
}

/* Checks dir comm lcomm. */
static void
test_dir_comm_lcomm(void)
{
	CHECK_TODO();
}

/* Checks dir set equ assign. */
static void
test_dir_set_equ_assign(void)
{
	CHECK_TODO();
}

/* Checks dir file symbol. */
static void
test_dir_file_symbol(void)
{
	CHECK_TODO();
}

/* Checks dir ignored. */
static void
test_dir_ignored(void)
{
	CHECK_TODO();
}

/* Checks dir unknown error. */
static void
test_dir_unknown_error(void)
{
	CHECK_TODO();
}

/* Checks dir bss nonzero error. */
static void
test_dir_bss_nonzero_error(void)
{
	CHECK_TODO();
}

/* Checks dir target hook. */
static void
test_dir_target_hook(void)
{
	CHECK_TODO();
}

/* Checks dir target state. */
static void
test_dir_target_state(void)
{
	CHECK_TODO();
}

/* Checks dir section default lookup order. */
static void
test_dir_section_default_lookup_order(void)
{
	CHECK_TODO();
}

/* Checks dir tls sections. */
static void
test_dir_tls_sections(void)
{
	CHECK_TODO();
}

/* Checks dir every directive used. */
static void
test_dir_every_directive_used(void)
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
	test_dir_default_sections_order();
	test_dir_section_flags_types();
	test_dir_section_redefine_error();
	test_dir_push_pop_previous();
	test_dir_binding_visibility();
	test_dir_type_size();
	test_dir_align_x86_vs_p2();
	test_dir_align_fill_max();
	test_dir_data_sizes_and_ranges();
	test_dir_word_per_target();
	test_dir_strings();
	test_dir_space();
	test_dir_comm_lcomm();
	test_dir_set_equ_assign();
	test_dir_file_symbol();
	test_dir_ignored();
	test_dir_unknown_error();
	test_dir_bss_nonzero_error();
	test_dir_target_hook();
	test_dir_target_state();
	test_dir_section_default_lookup_order();
	test_dir_tls_sections();
	test_dir_every_directive_used();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_as_dir");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
