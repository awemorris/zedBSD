/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The checks of the ls* commands' host tests.
 *
 * A test includes this file once, calls the checks, and ends main with
 * check_finish, which prints one line "PASS <name> <checks>" or
 * "FAIL <name> <failures>/<checks>" and gives the exit status.  Each failed
 * check prints the file, the line and what differed.
 */

#ifndef TESTS_LS_COMMANDS_CHECK_H
#define TESTS_LS_COMMANDS_CHECK_H

#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* How many checks ran and how many failed; one pair per test program. */
static unsigned long check_count;
static unsigned long check_failures;

/*
 * Records one check of a condition.
 */
static __inline void
check_true(
	const char *file,
	int line,
	int condition,
	const char *text)
{
	/* Counts the check, and reports it when it failed. */
	check_count++;
	if (!condition) {
		check_failures++;
		printf("%s:%d: check failed: %s\n", file, line, text);
	}
}

/*
 * Records one check that two strings are equal (NULL equals only NULL).
 */
static __inline void
check_string(
	const char *file,
	int line,
	const char *actual,
	const char *expected)
{
	int equal;

	/* Two NULLs are equal; one NULL is not equal to a string. */
	equal = 0;
	if (actual == NULL && expected == NULL)
		equal = 1;
	else if (actual != NULL && expected != NULL && strcmp(actual, expected) == 0)
		equal = 1;

	/* Counts the check, and reports both strings when they differ. */
	check_count++;
	if (!equal) {
		check_failures++;
		printf("%s:%d: got \"%s\", expected \"%s\"\n",
		       file,
		       line,
		       actual != NULL ? actual : "(null)",
		       expected != NULL ? expected : "(null)");
	}
}

/*
 * Records one check that two unsigned numbers are equal.
 */
static __inline void
check_unsigned(
	const char *file,
	int line,
	uint64_t actual,
	uint64_t expected,
	const char *text)
{
	/* Counts the check, and reports both numbers when they differ. */
	check_count++;
	if (actual != expected) {
		check_failures++;
		printf("%s:%d: %s: got %" PRIu64 ", expected %" PRIu64 "\n", file, line, text, actual, expected);
	}
}

/*
 * Prints the test's result line and gives its exit status.
 */
static __inline int
check_finish(
	const char *name)
{
	/* A test that checked nothing has not tested anything. */
	if (check_count == 0) {
		printf("FAIL %s no checks\n", name);
		return EXIT_FAILURE;
	}

	/* Reports the failures. */
	if (check_failures != 0) {
		printf("FAIL %s %lu/%lu\n", name, check_failures, check_count);
		return EXIT_FAILURE;
	}

	/* Succeeded: every check held. */
	printf("PASS %s %lu\n", name, check_count);
	return EXIT_SUCCESS;
}

/*
 * The checks with the place they are written; each names a real check, not
 * a pattern of statements.
 */
#define CHECK(condition) check_true(__FILE__, __LINE__, (condition) != 0, #condition)
#define CHECK_STRING(actual, expected) check_string(__FILE__, __LINE__, (actual), (expected))
#define CHECK_UNSIGNED(actual, expected) check_unsigned(__FILE__, __LINE__, (uint64_t)(actual), (uint64_t)(expected), #actual)

#endif
