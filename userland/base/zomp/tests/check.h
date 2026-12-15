/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The checks of the OpenMP runtime's host test programs.
 *
 * Each test program is one translation unit that defines
 * CHECK_IMPLEMENTATION before including this header, so the counters and
 * the reporting functions are defined exactly once.  A failed check prints
 * one line "FAIL file:line: text (actual ..., expected ...)" and the
 * program goes on; the last line of the output, written by check_report,
 * is "<program>: PASS n", "<program>: FAIL f of n" or "<program>: TODO t",
 * and the test runner reads only that line.
 */

#ifndef ZOMP_TESTS_CHECK_H
#define ZOMP_TESTS_CHECK_H

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* How many checks ran in this test program. */
extern unsigned long check_count;

/* How many checks failed in this test program. */
extern unsigned long check_failures;

/* How many tests are still unwritten (CHECK_TODO) in this test program. */
extern unsigned long check_todos;

/*
 * Records a failed boolean check.
 */
void check_fail(const char *file, int line, const char *text);

/*
 * Records a failed comparison of two unsigned 64-bit values.
 */
void check_fail_u64(const char *file, int line, const char *text, uint64_t actual, uint64_t expected);

/*
 * Records a failed comparison of two signed 64-bit values.
 */
void check_fail_i64(const char *file, int line, const char *text, int64_t actual, int64_t expected);

/*
 * Records a failed comparison of two strings (either may be NULL).
 */
void check_fail_str(const char *file, int line, const char *text, const char *actual, const char *expected);

/*
 * Records a failed comparison of two byte ranges, printing the first
 * differing offset and the 16 bytes around it of both.
 */
void check_fail_mem(const char *file, int line, const char *text, const void *actual, const void *expected, size_t size);

/*
 * Called in a child process made with fork, before it does anything that
 * may abort: keeps the child from writing a core dump.  A core size limit
 * of 0 is not enough, because a core pattern that pipes the dump to a
 * program ignores it; a limit of 1 byte stops the dump in both cases.
 */
void check_child_no_core(void);

/*
 * Arms the watchdog of a test program: after seconds the program gets
 * SIGALRM and dies, which the runner reports as a failure.  A test that
 * hangs (a lost wake-up, a deadlock) fails this way instead of stopping the
 * run.  The runtime's tests use 60 seconds, 300 under ThreadSanitizer.
 */
void check_watchdog(unsigned int seconds);

/*
 * Prints the summary line of program and returns the exit status: 0 when
 * every check passed (TODO included), 1 when one failed.
 */
int check_report(const char *program);

/* Checks that expression is true. */
#define CHECK(expression) \
	((void)(check_count++, (expression) ? 0 : (check_fail(__FILE__, __LINE__, #expression), 0)))

/* Checks that two values are equal as uint64_t. */
#define CHECK_U64(actual, expected) \
	((void)(check_count++, ((uint64_t)(actual) == (uint64_t)(expected)) ? 0 : \
	(check_fail_u64(__FILE__, __LINE__, #actual " == " #expected, (uint64_t)(actual), (uint64_t)(expected)), 0)))

/* Checks that two values are equal as int64_t. */
#define CHECK_I64(actual, expected) \
	((void)(check_count++, ((int64_t)(actual) == (int64_t)(expected)) ? 0 : \
	(check_fail_i64(__FILE__, __LINE__, #actual " == " #expected, (int64_t)(actual), (int64_t)(expected)), 0)))

/* Checks that two strings are equal; NULL is a failure. */
#define CHECK_STR(actual, expected) \
	((void)(check_count++, ((actual) != NULL && (expected) != NULL && strcmp((actual), (expected)) == 0) ? 0 : \
	(check_fail_str(__FILE__, __LINE__, #actual " == " #expected, (actual), (expected)), 0)))

/* Checks that two byte ranges of size bytes are equal. */
#define CHECK_MEM(actual, expected, size) \
	((void)(check_count++, (memcmp((actual), (expected), (size)) == 0) ? 0 : \
	(check_fail_mem(__FILE__, __LINE__, #actual " == " #expected, (actual), (expected), (size)), 0)))

/* Marks a test that is not written yet. */
#define CHECK_TODO() ((void)check_todos++)

#ifdef CHECK_IMPLEMENTATION

#include <sys/resource.h>
#include <unistd.h>

unsigned long check_count;
unsigned long check_failures;
unsigned long check_todos;

/*
 * Records a failed boolean check.
 */
void
check_fail(
	const char *file,
	int line,
	const char *text)
{
	/* Counts the failure and names the check. */
	check_failures++;
	printf("FAIL %s:%d: %s\n", file, line, text);
}

/*
 * Records a failed comparison of two unsigned 64-bit values.
 */
void
check_fail_u64(
	const char *file,
	int line,
	const char *text,
	uint64_t actual,
	uint64_t expected)
{
	/* Counts the failure and shows both values in hexadecimal. */
	check_failures++;
	printf("FAIL %s:%d: %s (actual 0x%lx, expected 0x%lx)\n", file, line, text, (unsigned long)actual, (unsigned long)expected);
}

/*
 * Records a failed comparison of two signed 64-bit values.
 */
void
check_fail_i64(
	const char *file,
	int line,
	const char *text,
	int64_t actual,
	int64_t expected)
{
	/* Counts the failure and shows both values in decimal. */
	check_failures++;
	printf("FAIL %s:%d: %s (actual %ld, expected %ld)\n", file, line, text, (long)actual, (long)expected);
}

/*
 * Records a failed comparison of two strings.
 */
void
check_fail_str(
	const char *file,
	int line,
	const char *text,
	const char *actual,
	const char *expected)
{
	const char *shown_actual;
	const char *shown_expected;

	/* Shows a missing string as "(null)" rather than passing NULL to printf. */
	shown_actual = actual;
	if (shown_actual == NULL)
		shown_actual = "(null)";
	shown_expected = expected;
	if (shown_expected == NULL)
		shown_expected = "(null)";

	/* Counts the failure and shows both strings. */
	check_failures++;
	printf("FAIL %s:%d: %s (actual \"%s\", expected \"%s\")\n", file, line, text, shown_actual, shown_expected);
}

/*
 * Records a failed comparison of two byte ranges.
 */
void
check_fail_mem(
	const char *file,
	int line,
	const char *text,
	const void *actual,
	const void *expected,
	size_t size)
{
	const unsigned char *left;
	const unsigned char *right;
	size_t first;
	size_t start;
	size_t end;
	size_t index;

	left = actual;
	right = expected;

	/* Finds the first byte that differs. */
	for (first = 0; first < size; first++) {
		if (left[first] != right[first])
			break;
	}

	/* Chooses the 16 bytes around it to show. */
	start = first & ~(size_t)15;
	end = start + 16;
	if (end > size)
		end = size;

	/* Counts the failure and shows both ranges in hexadecimal. */
	check_failures++;
	printf("FAIL %s:%d: %s (first difference at offset 0x%lx)\n", file, line, text, (unsigned long)first);
	printf("  actual   %04lx:", (unsigned long)start);
	for (index = start; index < end; index++)
		printf(" %02x", left[index]);
	printf("\n");
	printf("  expected %04lx:", (unsigned long)start);
	for (index = start; index < end; index++)
		printf(" %02x", right[index]);
	printf("\n");
}

/*
 * Keeps a child process from writing a core dump.
 */
void
check_child_no_core(void)
{
	struct rlimit limit;

	/* Sets the core size limit to 1 byte, which also stops a dump that is piped to a program. */
	limit.rlim_cur = 1;
	limit.rlim_max = 1;
	setrlimit(RLIMIT_CORE, &limit);
}

/*
 * Arms the watchdog of the test program.
 */
void
check_watchdog(
	unsigned int seconds)
{
	/* Lets the default action of SIGALRM end a program that hangs. */
	alarm(seconds);
}

/*
 * Prints the summary line of program and returns the exit status.
 */
int
check_report(
	const char *program)
{
	/* Reports the failures first: a failed check outweighs unwritten tests. */
	if (check_failures > 0) {
		printf("%s: FAIL %lu of %lu\n", program, check_failures, check_count);
		return 1;
	}

	/* Reports unwritten tests as TODO, which is not a failure. */
	if (check_todos > 0) {
		printf("%s: TODO %lu\n", program, check_todos);
		return 0;
	}

	/* Succeeded: every check passed. */
	printf("%s: PASS %lu\n", program, check_count);
	return 0;
}

#endif

#endif
