/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of translation phases 1 to 3.
 */

#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>

#define CHECK_IMPLEMENTATION
#include "tests/check.h"
#include "lib/zc.h"
#include "lib/zc_target.h"
#include "cpp/pp.h"

ZC_STUB_STATIC static struct pp_state *make_lex_state(const struct pp_options *options, struct zc_diag *diag);
ZC_STUB_STATIC static void free_lex_state(struct pp_state *pp);

/*
 * Makes a preprocessor state with only its options, diagnostic sink,
 * intern table and arena set, for the tests of phases 1 to 3, which call
 * pp_source_load and pp_lex_token directly.  The mark ZC_STUB_STATIC goes
 * when the first test uses it.
 */
ZC_STUB_STATIC static struct pp_state *
make_lex_state(
	const struct pp_options *options,
	struct zc_diag *diag)
{
	struct pp_state *pp;

	/* Allocates a zero-filled state and gives it what phases 1 to 3 use. */
	pp = zc_xcalloc(1, sizeof(*pp));
	pp->options = options;
	pp->diag = diag;
	zc_intern_init(&pp->intern);
	zc_arena_init(&pp->arena, 0);

	/* Succeeded: the state can load sources and lex tokens. */
	return pp;
}

/* Frees a state made by make_lex_state. */
ZC_STUB_STATIC static void
free_lex_state(
	struct pp_state *pp)
{
	/* Frees the tables, then the state. */
	zc_arena_free(&pp->arena);
	zc_intern_free(&pp->intern);
	free(pp);
}

/* Checks trigraphs. */
static void
test_trigraphs(void)
{
	CHECK_TODO();
}

/* Checks splice and loc. */
static void
test_splice_and_loc(void)
{
	CHECK_TODO();
}

/* Checks crlf. */
static void
test_crlf(void)
{
	CHECK_TODO();
}

/* Checks missing newline. */
static void
test_missing_newline(void)
{
	CHECK_TODO();
}

/* Checks comments. */
static void
test_comments(void)
{
	CHECK_TODO();
}

/* Checks pp numbers. */
static void
test_pp_numbers(void)
{
	CHECK_TODO();
}

/* Checks punctuators. */
static void
test_punctuators(void)
{
	CHECK_TODO();
}

/* Checks chars strings. */
static void
test_chars_strings(void)
{
	CHECK_TODO();
}

/* Checks header name. */
static void
test_header_name(void)
{
	CHECK_TODO();
}

/* Checks other chars. */
static void
test_other_chars(void)
{
	CHECK_TODO();
}

/* Checks assembler quotes. */
static void
test_assembler_quotes(void)
{
	CHECK_TODO();
}

/* Checks spelling lexer. */
static void
test_spelling_lexer(void)
{
	CHECK_TODO();
}

/* Checks system flag from source. */
static void
test_system_flag_from_source(void)
{
	CHECK_TODO();
}

/* Checks random bytes. */
static void
test_random_bytes(void)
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
	test_trigraphs();
	test_splice_and_loc();
	test_crlf();
	test_missing_newline();
	test_comments();
	test_pp_numbers();
	test_punctuators();
	test_chars_strings();
	test_header_name();
	test_other_chars();
	test_assembler_quotes();
	test_spelling_lexer();
	test_system_flag_from_source();
	test_random_bytes();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_pp_lex");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
