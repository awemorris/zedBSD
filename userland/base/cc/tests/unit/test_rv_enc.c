/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the riscv64 encoder and the independent decoder.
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
#include "riscv64/rv.h"
#include "tests/rvdec.h"

/* Checks rv enc crt instructions. */
static void
test_rv_enc_crt_instructions(void)
{
	CHECK_TODO();
}

/* Checks rv enc formats. */
static void
test_rv_enc_formats(void)
{
	CHECK_TODO();
}

/* Checks rv enc immediate bounds. */
static void
test_rv_enc_immediate_bounds(void)
{
	CHECK_TODO();
}

/* Checks rv enc rv64i all. */
static void
test_rv_enc_rv64i_all(void)
{
	CHECK_TODO();
}

/* Checks rv enc m all. */
static void
test_rv_enc_m_all(void)
{
	CHECK_TODO();
}

/* Checks rv enc fd all. */
static void
test_rv_enc_fd_all(void)
{
	CHECK_TODO();
}

/* Checks rv enc pseudos. */
static void
test_rv_enc_pseudos(void)
{
	CHECK_TODO();
}

/* Checks rv enc li sequences. */
static void
test_rv_enc_li_sequences(void)
{
	CHECK_TODO();
}

/* Checks rv enc fixups. */
static void
test_rv_enc_fixups(void)
{
	CHECK_TODO();
}

/* Checks rv enc modifier placement errors. */
static void
test_rv_enc_modifier_placement_errors(void)
{
	CHECK_TODO();
}

/* Checks rv enc atomics fence. */
static void
test_rv_enc_atomics_fence(void)
{
	CHECK_TODO();
}

/* Checks rv enc errors. */
static void
test_rv_enc_errors(void)
{
	CHECK_TODO();
}

/* Checks rv enc roundtrip random. */
static void
test_rv_enc_roundtrip_random(void)
{
	CHECK_TODO();
}

/* Checks rv dec known words. */
static void
test_rv_dec_known_words(void)
{
	CHECK_TODO();
}

/* Checks rv apply fixup forms. */
static void
test_rv_apply_fixup_forms(void)
{
	CHECK_TODO();
}

/* Checks rv every mnemonic has vector. */
static void
test_rv_every_mnemonic_has_vector(void)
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
	test_rv_enc_crt_instructions();
	test_rv_enc_formats();
	test_rv_enc_immediate_bounds();
	test_rv_enc_rv64i_all();
	test_rv_enc_m_all();
	test_rv_enc_fd_all();
	test_rv_enc_pseudos();
	test_rv_enc_li_sequences();
	test_rv_enc_fixups();
	test_rv_enc_modifier_placement_errors();
	test_rv_enc_atomics_fence();
	test_rv_enc_errors();
	test_rv_enc_roundtrip_random();
	test_rv_dec_known_words();
	test_rv_apply_fixup_forms();
	test_rv_every_mnemonic_has_vector();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_rv_enc");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
