/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The self-checks of the C23 conformance test programs.
 *
 * A program includes only this header and the freestanding headers; it
 * declares the library functions it uses itself, which is allowed without
 * a header.  Every check prints "not ok LINE: TEXT" when it fails, and
 * c23_finish prints the last line "c23: NAME PASS n" or
 * "c23: NAME FAIL f of n" and returns the exit status.  The static
 * functions are defined here; every program uses both, so none is unused.
 */

#ifndef ZCC_TESTS_C23_C23CHECK_H
#define ZCC_TESTS_C23_C23CHECK_H

int printf(const char *format, ...);
void exit(int status);

/* How many checks ran in this program. */
static int c23_checks;

/* How many checks failed in this program. */
static int c23_failures;

/* Records one check: prints "not ok LINE: TEXT" when it failed. */
static void c23_check(int passed, int line, const char *text);

/* Prints the summary line of the program and returns the exit status. */
static int c23_finish(const char *name);

/* Checks a condition, naming its line and its text when it fails. */
#define C23_CHECK(condition) c23_check((condition) != 0, __LINE__, #condition)

/* Records one check: prints "not ok LINE: TEXT" when it failed. */
static void
c23_check(
	int passed,
	int line,
	const char *text)
{
	/* Counts the check, and the failure with its line and text. */
	c23_checks++;
	if (!passed) {
		c23_failures++;
		printf("not ok %d: %s\n", line, text);
	}
}

/* Prints the summary line of the program and returns the exit status. */
static int
c23_finish(
	const char *name)
{
	/* Reports the failures with the exit status 1. */
	if (c23_failures > 0) {
		printf("c23: %s FAIL %d of %d\n", name, c23_failures, c23_checks);
		return 1;
	}

	/* Succeeded: every check passed. */
	printf("c23: %s PASS %d\n", name, c23_checks);
	return 0;
}

#endif
