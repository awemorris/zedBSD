/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The self-checks of the C17 conformance test programs.
 *
 * A program includes only this header and the freestanding headers; it
 * declares the library functions it uses itself, which is allowed without
 * a header.  Every check prints "not ok LINE: TEXT" when it fails, and
 * c17_finish prints the last line "c17: NAME PASS n" or
 * "c17: NAME FAIL f of n" and returns the exit status.  The static
 * functions are defined here; every program uses both, so none is unused.
 */

#ifndef ZCC_TESTS_C17_C17CHECK_H
#define ZCC_TESTS_C17_C17CHECK_H

int printf(const char *format, ...);
void exit(int status);

/* How many checks ran in this program. */
static int c17_checks;

/* How many checks failed in this program. */
static int c17_failures;

/* Records one check: prints "not ok LINE: TEXT" when it failed. */
static void c17_check(int passed, int line, const char *text);

/* Prints the summary line of the program and returns the exit status. */
static int c17_finish(const char *name);

/* Checks a condition, naming its line and its text when it fails. */
#define C17_CHECK(condition) c17_check((condition) != 0, __LINE__, #condition)

/* Records one check: prints "not ok LINE: TEXT" when it failed. */
static void
c17_check(
	int passed,
	int line,
	const char *text)
{
	/* Counts the check, and the failure with its line and text. */
	c17_checks++;
	if (!passed) {
		c17_failures++;
		printf("not ok %d: %s\n", line, text);
	}
}

/* Prints the summary line of the program and returns the exit status. */
static int
c17_finish(
	const char *name)
{
	/* Reports the failures with the exit status 1. */
	if (c17_failures > 0) {
		printf("c17: %s FAIL %d of %d\n", name, c17_failures, c17_checks);
		return 1;
	}

	/* Succeeded: every check passed. */
	printf("c17: %s PASS %d\n", name, c17_checks);
	return 0;
}

#endif
