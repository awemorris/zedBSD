/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of #embed, __has_embed and __VA_OPT__ ([C23] 6.10.4,
 * 6.10.2, 6.10.5.1).
 *
 * Every expectation is worked out by hand from the text of the standard
 * (the numbering of N3220), not from another compiler.
 */

#include <stdio.h>
#include <stdint.h>
#include <string.h>

#define CHECK_IMPLEMENTATION
#include "tests/check.h"
#include "lib/zc.h"
#include "lib/zc_target.h"
#include "cpp/pp.h"
#include "ir/ir.h"
#include "fe/fe.h"
#include "tests/unit/fe_testlib.h"

static void test_embed_bytes(void);
static void test_embed_limit(void);
static void test_embed_prefix_suffix(void);
static void test_embed_errors(void);
static void test_embed_macro_name(void);
static void test_has_embed(void);
static void test_embed_in_initializer(void);
static void test_embed_dependency(void);
static void test_embed_too_large(void);
static void test_va_opt(void);

/* Checks the expansion of a resource's bytes. */
static void
test_embed_bytes(void)
{
	CHECK_TODO();
}

/* Checks the limit parameter. */
static void
test_embed_limit(void)
{
	CHECK_TODO();
}

/* Checks the prefix, suffix and if_empty parameters. */
static void
test_embed_prefix_suffix(void)
{
	CHECK_TODO();
}

/* Checks the errors of #embed. */
static void
test_embed_errors(void)
{
	CHECK_TODO();
}

/* Checks a resource named by a macro. */
static void
test_embed_macro_name(void)
{
	CHECK_TODO();
}

/* Checks __has_embed. */
static void
test_has_embed(void)
{
	CHECK_TODO();
}

/* Checks #embed in an array initializer. */
static void
test_embed_in_initializer(void)
{
	CHECK_TODO();
}

/* Checks that a resource is a dependency. */
static void
test_embed_dependency(void)
{
	CHECK_TODO();
}

/* Checks the size limit of a resource. */
static void
test_embed_too_large(void)
{
	CHECK_TODO();
}

/* Checks __VA_OPT__. */
static void
test_va_opt(void)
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
	test_embed_bytes();
	test_embed_limit();
	test_embed_prefix_suffix();
	test_embed_errors();
	test_embed_macro_name();
	test_has_embed();
	test_embed_in_initializer();
	test_embed_dependency();
	test_embed_too_large();
	test_va_opt();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_pp_embed");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
