/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the x86_64 static relocations.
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

/* Checks pc32. */
static void
test_pc32(void)
{
	CHECK_TODO();
}

/* Checks plt32 local. */
static void
test_plt32_local(void)
{
	CHECK_TODO();
}

/* Checks plt32 against section symbol. */
static void
test_plt32_against_section_symbol(void)
{
	CHECK_TODO();
}

/* Checks abs64. */
static void
test_abs64(void)
{
	CHECK_TODO();
}

/* Checks 32s range. */
static void
test_32s_range(void)
{
	CHECK_TODO();
}

/* Checks 32 range. */
static void
test_32_range(void)
{
	CHECK_TODO();
}

/* Checks gotpcrel static slot. */
static void
test_gotpcrel_static_slot(void)
{
	CHECK_TODO();
}

/* Checks rex gotpcrelx relax. */
static void
test_rex_gotpcrelx_relax(void)
{
	CHECK_TODO();
}

/* Checks gotpcrelx no relax option. */
static void
test_gotpcrelx_no_relax_option(void)
{
	CHECK_TODO();
}

/* Checks tls le. */
static void
test_tls_le(void)
{
	CHECK_TODO();
}

/* Checks tls ie to le mov. */
static void
test_tls_ie_to_le_mov(void)
{
	CHECK_TODO();
}

/* Checks tls ie to le add. */
static void
test_tls_ie_to_le_add(void)
{
	CHECK_TODO();
}

/* Checks tls gd to le. */
static void
test_tls_gd_to_le(void)
{
	CHECK_TODO();
}

/* Checks tls ld to le. */
static void
test_tls_ld_to_le(void)
{
	CHECK_TODO();
}

/* Checks bad gd sequence. */
static void
test_bad_gd_sequence(void)
{
	CHECK_TODO();
}

/* Checks unsupported reloc. */
static void
test_unsupported_reloc(void)
{
	CHECK_TODO();
}

/* Checks undefined weak pc32. */
static void
test_undefined_weak_pc32(void)
{
	CHECK_TODO();
}

/* Checks static hello libc. */
static void
test_static_hello_libc(void)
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
	test_pc32();
	test_plt32_local();
	test_plt32_against_section_symbol();
	test_abs64();
	test_32s_range();
	test_32_range();
	test_gotpcrel_static_slot();
	test_rex_gotpcrelx_relax();
	test_gotpcrelx_no_relax_option();
	test_tls_le();
	test_tls_ie_to_le_mov();
	test_tls_ie_to_le_add();
	test_tls_gd_to_le();
	test_tls_ld_to_le();
	test_bad_gd_sequence();
	test_unsupported_reloc();
	test_undefined_weak_pc32();
	test_static_hello_libc();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_ld_x64");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
