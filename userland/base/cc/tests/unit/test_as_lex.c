/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the assembler's tokenizer.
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

/* Checks lex names. */
static void
test_lex_names(void)
{
	CHECK_TODO();
}

/* Checks lex numbers. */
static void
test_lex_numbers(void)
{
	CHECK_TODO();
}

/* Checks lex local refs. */
static void
test_lex_local_refs(void)
{
	CHECK_TODO();
}

/* Checks lex strings escapes. */
static void
test_lex_strings_escapes(void)
{
	CHECK_TODO();
}

/* Checks lex punct. */
static void
test_lex_punct(void)
{
	CHECK_TODO();
}

/* Checks lex errors. */
static void
test_lex_errors(void)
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
	test_lex_names();
	test_lex_numbers();
	test_lex_local_refs();
	test_lex_strings_escapes();
	test_lex_punct();
	test_lex_errors();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_as_lex");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
