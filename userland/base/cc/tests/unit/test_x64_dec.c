/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the independent x86_64 decoder and the encoder round trip.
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
#include "tests/x64dec.h"

/* Checks dec known bytes. */
static void
test_dec_known_bytes(void)
{
	CHECK_TODO();
}

/* Checks dec alternative forms. */
static void
test_dec_alternative_forms(void)
{
	CHECK_TODO();
}

/* Checks dec prefixes. */
static void
test_dec_prefixes(void)
{
	CHECK_TODO();
}

/* Checks dec errors. */
static void
test_dec_errors(void)
{
	CHECK_TODO();
}

/* Checks enc roundtrip random. */
static void
test_enc_roundtrip_random(void)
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
	test_dec_known_bytes();
	test_dec_alternative_forms();
	test_dec_prefixes();
	test_dec_errors();
	test_enc_roundtrip_random();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_x64_dec");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
