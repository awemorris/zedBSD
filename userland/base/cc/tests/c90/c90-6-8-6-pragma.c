/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * C90 conformance: the pragma directive and the null directive.
 *
 * Clauses: 6.8.6, 6.8.7.
 *
 * The pragmas used here are not known to the implementation, which must
 * ignore them and translate the program as if they were not there.
 */

#include "c90check.h"

/* A pragma at file scope, before any declaration. */
#pragma zedbsd_unknown_pragma at file scope

/* A pragma with several tokens, strings and numbers in it. */
#pragma zedbsd_unknown_pragma "a string" 12 + 3 ( parenthesized ) , comma

/* A pragma with no tokens after its name. */
#pragma zedbsd_unknown_pragma

/* A pragma with no tokens at all after the directive name. */
#pragma

/* A null directive at file scope, which has no effect. */
#

/* A pragma whose name has the form of standard pragmas of later versions of the language, which this version leaves to the implementation. */
#pragma STDC FP_CONTRACT OFF

/* An object defined between the pragmas, whose value is not affected by them. */
static int between = 17;

/* A pragma after the definition. */
#pragma zedbsd_unknown_pragma after the object

/* A function whose body holds pragmas and null directives between its statements. */
static int pragmas_in_body(int value);

/* Checks that pragmas at file scope and in a function have no effect on the program. */
static void check_pragmas(void);

/* Checks that the null directive has no effect, written in several forms. */
static void check_null_directives(void);

/*
 * Runs the checks of this program.
 */
int
main(void)
{
	int status;

	/* Runs each group of checks. */
	check_pragmas();
	check_null_directives();

	/* Reports the checks of this program. */
	status = c90_finish("c90-6-8-6-pragma");

	/* Ends with the status of the checks. */
	return status;
}

/* A function whose body holds pragmas and null directives between its statements. */
static int
pragmas_in_body(
	int value)
{
	int result;

	/* Starts the result from the argument. */
	result = value;
#pragma zedbsd_unknown_pragma in the body

	/* Changes the result between two pragmas. */
	result = result * 2;
#pragma zedbsd_unknown_pragma "another" 3.5
	result = result + 1;

	/* Reports the result, unaffected by the pragmas. */
	return result;
}

/* Checks that pragmas at file scope and in a function have no effect on the program. */
static void
check_pragmas(void)
{
	int local;

	/* Sets a local object between pragmas inside a function. */
#pragma zedbsd_unknown_pragma before the first statement
	local = 5;
#pragma zedbsd_unknown_pragma between the statements
	local = local + 1;

	/* 6.8.6: a pragma that the implementation does not recognize is ignored, and the translation goes on. */
	C90_CHECK(local == 6);
	C90_CHECK(between == 17);
	C90_CHECK(pragmas_in_body(10) == 21);
	C90_CHECK(pragmas_in_body(0) == 1);

	/* 6.8.6: a pragma inside an expression statement list does not change the order of the statements. */
	local = 1;
#pragma zedbsd_unknown_pragma
	local = local * 10;
#pragma
	local = local + 3;
	C90_CHECK(local == 13);
}

/* Checks that the null directive has no effect, written in several forms. */
static void
check_null_directives(void)
{
	int local;

	/* Sets a local object around null directives. */
	local = 2;
#
	local = local + 3;
 #
	local = local * 2;
# /* a comment between the number sign and the end of the line */
	local = local + 1;
	  #  

	/* 6.8.7: the null directives in several forms between the statements did not disturb the arithmetic. */
	C90_CHECK(local == 11);

	/* 6.8.7: a null directive, a line with only the number sign, has no effect. */
#
#
#
	C90_CHECK(local == 11);

	/* 6.8.7: a null directive is allowed inside a skipped group too. */
#if 0
#
#pragma zedbsd_unknown_pragma in a skipped group
#else
	local = 100;
#endif
	C90_CHECK(local == 100);
}
