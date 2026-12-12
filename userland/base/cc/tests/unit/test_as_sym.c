/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of assembler symbols and fixups.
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

/* Checks sym local resolution. */
static void
test_sym_local_resolution(void)
{
	CHECK_TODO();
}

/* Checks sym global same section relocates. */
static void
test_sym_global_same_section_relocates(void)
{
	CHECK_TODO();
}

/* Checks sym temporary to section symbol. */
static void
test_sym_temporary_to_section_symbol(void)
{
	CHECK_TODO();
}

/* Checks sym keep symbol. */
static void
test_sym_keep_symbol(void)
{
	CHECK_TODO();
}

/* Checks sym local fixup kept by target. */
static void
test_sym_local_fixup_kept_by_target(void)
{
	CHECK_TODO();
}

/* Checks sym constant fixup range. */
static void
test_sym_constant_fixup_range(void)
{
	CHECK_TODO();
}

/* Checks sym numeric labels. */
static void
test_sym_numeric_labels(void)
{
	CHECK_TODO();
}

/* Checks sym undefined becomes global. */
static void
test_sym_undefined_becomes_global(void)
{
	CHECK_TODO();
}

/* Checks sym weak undefined. */
static void
test_sym_weak_undefined(void)
{
	CHECK_TODO();
}

/* Checks sym pc relative data. */
static void
test_sym_pc_relative_data(void)
{
	CHECK_TODO();
}

/* Checks sym equated chain and cycle. */
static void
test_sym_equated_chain_and_cycle(void)
{
	CHECK_TODO();
}

/* Checks sym size eval. */
static void
test_sym_size_eval(void)
{
	CHECK_TODO();
}

/* Checks sym symbol order. */
static void
test_sym_symbol_order(void)
{
	CHECK_TODO();
}

/* Checks sym errors continue. */
static void
test_sym_errors_continue(void)
{
	CHECK_TODO();
}

/* Checks keep symbol names. */
static void
test_keep_symbol_names(void)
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
	test_sym_local_resolution();
	test_sym_global_same_section_relocates();
	test_sym_temporary_to_section_symbol();
	test_sym_keep_symbol();
	test_sym_local_fixup_kept_by_target();
	test_sym_constant_fixup_range();
	test_sym_numeric_labels();
	test_sym_undefined_becomes_global();
	test_sym_weak_undefined();
	test_sym_pc_relative_data();
	test_sym_equated_chain_and_cycle();
	test_sym_size_eval();
	test_sym_symbol_order();
	test_sym_errors_continue();
	test_keep_symbol_names();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_as_sym");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
