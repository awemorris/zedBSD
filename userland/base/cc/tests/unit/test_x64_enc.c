/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the x86_64 encoder against bytes worked out by hand from the instruction set reference.
 */

#include <stdio.h>
#include <stdint.h>

#define CHECK_IMPLEMENTATION
#include "tests/check.h"
#include "lib/zc.h"
#include "lib/zc_target.h"
#include "ir/ir.h"
#include "cg/cg.h"
#include "as/as.h"
#include "x86_64/x64.h"

/* Checks enc crt instructions. */
static void
test_enc_crt_instructions(void)
{
	CHECK_TODO();
}

/* Checks enc rex bits. */
static void
test_enc_rex_bits(void)
{
	CHECK_TODO();
}

/* Checks enc modrm register. */
static void
test_enc_modrm_register(void)
{
	CHECK_TODO();
}

/* Checks enc modrm memory. */
static void
test_enc_modrm_memory(void)
{
	CHECK_TODO();
}

/* Checks enc immediates. */
static void
test_enc_immediates(void)
{
	CHECK_TODO();
}

/* Checks enc alu shift mul div. */
static void
test_enc_alu_shift_mul_div(void)
{
	CHECK_TODO();
}

/* Checks enc movsx movzx. */
static void
test_enc_movsx_movzx(void)
{
	CHECK_TODO();
}

/* Checks enc branches. */
static void
test_enc_branches(void)
{
	CHECK_TODO();
}

/* Checks enc setcc aliases. */
static void
test_enc_setcc_aliases(void)
{
	CHECK_TODO();
}

/* Checks enc sse. */
static void
test_enc_sse(void)
{
	CHECK_TODO();
}

/* Checks enc x87. */
static void
test_enc_x87(void)
{
	CHECK_TODO();
}

/* Checks enc fixups. */
static void
test_enc_fixups(void)
{
	CHECK_TODO();
}

/* Checks enc apply fixup. */
static void
test_enc_apply_fixup(void)
{
	CHECK_TODO();
}

/* Checks enc atomics tls. */
static void
test_enc_atomics_tls(void)
{
	CHECK_TODO();
}

/* Checks enc errors. */
static void
test_enc_errors(void)
{
	CHECK_TODO();
}

/* Checks enc every mnemonic has vector. */
static void
test_enc_every_mnemonic_has_vector(void)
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
	test_enc_crt_instructions();
	test_enc_rex_bits();
	test_enc_modrm_register();
	test_enc_modrm_memory();
	test_enc_immediates();
	test_enc_alu_shift_mul_div();
	test_enc_movsx_movzx();
	test_enc_branches();
	test_enc_setcc_aliases();
	test_enc_sse();
	test_enc_x87();
	test_enc_fixups();
	test_enc_apply_fixup();
	test_enc_atomics_tls();
	test_enc_errors();
	test_enc_every_mnemonic_has_vector();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_x64_enc");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
