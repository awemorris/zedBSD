/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the arm64 encoder, the shared immediate helpers and the independent decoder.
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
#include "ld/ld.h"
#include "arm64/a64.h"
#include "tests/a64dec.h"

/* Checks a64 enc crt instructions. */
static void
test_a64_enc_crt_instructions(void)
{
	CHECK_TODO();
}

/* Checks a64 enc registers. */
static void
test_a64_enc_registers(void)
{
	CHECK_TODO();
}

/* Checks a64 enc add sub imm. */
static void
test_a64_enc_add_sub_imm(void)
{
	CHECK_TODO();
}

/* Checks a64 enc logical imm. */
static void
test_a64_enc_logical_imm(void)
{
	CHECK_TODO();
}

/* Checks a64 enc mov aliases. */
static void
test_a64_enc_mov_aliases(void)
{
	CHECK_TODO();
}

/* Checks a64 enc shifts extends. */
static void
test_a64_enc_shifts_extends(void)
{
	CHECK_TODO();
}

/* Checks a64 enc load store. */
static void
test_a64_enc_load_store(void)
{
	CHECK_TODO();
}

/* Checks a64 enc branches. */
static void
test_a64_enc_branches(void)
{
	CHECK_TODO();
}

/* Checks a64 enc fp. */
static void
test_a64_enc_fp(void)
{
	CHECK_TODO();
}

/* Checks a64 enc system. */
static void
test_a64_enc_system(void)
{
	CHECK_TODO();
}

/* Checks a64 enc fixups. */
static void
test_a64_enc_fixups(void)
{
	CHECK_TODO();
}

/* Checks a64 logical immediate vectors. */
static void
test_a64_logical_immediate_vectors(void)
{
	CHECK_TODO();
}

/* Checks a64 add immediate vectors. */
static void
test_a64_add_immediate_vectors(void)
{
	CHECK_TODO();
}

/* Checks a64 patch field. */
static void
test_a64_patch_field(void)
{
	CHECK_TODO();
}

/* Checks a64 enc atomics tls. */
static void
test_a64_enc_atomics_tls(void)
{
	CHECK_TODO();
}

/* Checks a64 enc errors. */
static void
test_a64_enc_errors(void)
{
	CHECK_TODO();
}

/* Checks a64 enc roundtrip random. */
static void
test_a64_enc_roundtrip_random(void)
{
	CHECK_TODO();
}

/* Checks a64 dec known words. */
static void
test_a64_dec_known_words(void)
{
	CHECK_TODO();
}

/* Checks a64 enc every mnemonic has vector. */
static void
test_a64_enc_every_mnemonic_has_vector(void)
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
	test_a64_enc_crt_instructions();
	test_a64_enc_registers();
	test_a64_enc_add_sub_imm();
	test_a64_enc_logical_imm();
	test_a64_enc_mov_aliases();
	test_a64_enc_shifts_extends();
	test_a64_enc_load_store();
	test_a64_enc_branches();
	test_a64_enc_fp();
	test_a64_enc_system();
	test_a64_enc_fixups();
	test_a64_logical_immediate_vectors();
	test_a64_add_immediate_vectors();
	test_a64_patch_field();
	test_a64_enc_atomics_tls();
	test_a64_enc_errors();
	test_a64_enc_roundtrip_random();
	test_a64_dec_known_words();
	test_a64_enc_every_mnemonic_has_vector();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_a64_enc");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
