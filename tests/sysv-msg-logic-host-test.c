/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Runs the System V message-selection rule on the host.
 *
 * It checks which message of a queue a receive picks for a zero, a
 * positive, an excepted and a negative message type, including the
 * smallest 64-bit type request.  Every expected value is derived by hand
 * from the receive rule of the interface.
 *
 * Build and run from the top of the tree:
 *   cc -std=c99 -O2 -Wall -Wextra -Werror -Iinclude src/kern/ipc/sysv-msg-logic.c \
 *      tests/sysv-msg-logic-host-test.c -o build/tmp/sysv-msg-logic-host-test
 *   build/tmp/sysv-msg-logic-host-test
 */

#include <errno.h>
#include <stdint.h>
#include <stdio.h>

#include <kern/ipc-logic.h>

/*
 * The number of checks made and the number that failed.
 *
 * Every check adds to the first; a check that does not hold also adds to
 * the second.  main reports both at the end.
 */
static unsigned test_total;
static unsigned test_failures;

static void test_expect(int condition, const char *what);
static void test_select_index(const int64_t *types, uint32_t count, int64_t msgtyp, unsigned except, uint32_t expected, const char *what);
static void test_select_none(const int64_t *types, uint32_t count, int64_t msgtyp, unsigned except, const char *what);
static void test_select(void);
static void test_step(void);

/*
 * Runs every check and reports the outcome.
 */
int
main(
	void)
{
	/* Runs each group of checks. */
	test_select();
	test_step();

	/* Reports the failed checks. */
	if (test_failures != 0U) {
		printf("sysv-msg-logic-host-test: FAIL %u/%u\n", test_failures, test_total);
		return 1;
	}

	/* Succeeded: every check held. */
	printf("sysv-msg-logic-host-test: PASS %u\n", test_total);
	return 0;
}

/* Counts a check and names it when it did not hold. */
static void
test_expect(
	int condition,
	const char *what)
{
	/* Counts the check. */
	test_total++;

	/* A check that holds needs no report. */
	if (condition)
		return;

	/* Names the failed check. */
	printf("FAIL: %s\n", what);
	test_failures++;
}

/* Checks that a selection succeeds with the expected index. */
static void
test_select_index(
	const int64_t *types,
	uint32_t count,
	int64_t msgtyp,
	unsigned except,
	uint32_t expected,
	const char *what)
{
	uint32_t index;
	int error;

	/* Runs the selection with an index that no check expects. */
	index = 99U;
	error = ipc_logic_msg_select(types, count, msgtyp, except, &index);
	test_expect(error == 0, what);
	test_expect(index == expected, what);
}

/* Checks that a selection finds no message. */
static void
test_select_none(
	const int64_t *types,
	uint32_t count,
	int64_t msgtyp,
	unsigned except,
	const char *what)
{
	uint32_t index;
	int error;

	/* Runs the selection and expects the no-message answer. */
	index = 99U;
	error = ipc_logic_msg_select(types, count, msgtyp, except, &index);
	test_expect(error == ENOMSG, what);
}

/* Checks the choice of a message among a queue. */
static void
test_select(
	void)
{
	static const int64_t queue1[] = { 5, 3, 7 };
	static const int64_t queue2[] = { 5, 3, 7, 3 };
	static const int64_t queue4[] = { 5, 3, 7, 2, 2 };
	static const int64_t queue6[] = { 5, 5, 3 };
	static const int64_t queue8[] = { 1, INT64_MAX };
	static const int64_t queue9[] = { 4, 2, 3, 2 };

	/* Type 0 takes the head of the queue. */
	test_select_index(queue1, 3U, 0, 0U, 0U, "type 0 takes the first message");

	/* A positive type takes the first message of that type. */
	test_select_index(queue2, 4U, 3, 0U, 1U, "a positive type takes the first of that type");

	/* A type nobody queued finds nothing. */
	test_select_none(queue1, 3U, 4, 0U, "a missing type finds no message");

	/* A negative type takes the lowest type at or below the absolute value. */
	test_select_index(queue4, 5U, -4, 0U, 3U, "a negative type takes the lowest type, its first");

	/* A negative type below every queued type finds nothing. */
	test_select_none(queue1, 3U, -2, 0U, "a negative type with no type at or below it finds nothing");

	/* The except flag takes the first message of another type. */
	test_select_index(queue6, 3U, 5, 1U, 2U, "except takes the first message that is not that type");

	/* An empty queue finds nothing. */
	test_select_none(queue1, 0U, 0, 0U, "an empty queue finds no message");

	/* The smallest request does not overflow and finds the lowest type. */
	test_select_index(queue8, 2U, INT64_MIN, 0U, 0U, "the smallest 64-bit request takes the lowest type");

	/* Of equal lowest types the earlier message stays chosen. */
	test_select_index(queue9, 4U, -3, 0U, 1U, "equal lowest types keep the earlier message");
}

/* Checks the one-message judgment a list walk uses. */
static void
test_step(
	void)
{
	/* A higher type does not replace the best so far. */
	test_expect(ipc_logic_msg_step(-4, 0U, 1U, 2, 3) == IPC_LOGIC_MSG_SKIP,
	    "a higher type does not replace the best");

	/* The lowest possible type ends the walk even with a best kept. */
	test_expect(ipc_logic_msg_step(-4, 0U, 1U, 2, 1) == IPC_LOGIC_MSG_TAKE,
	    "type 1 is taken at once for a negative request");

	/* A positive type takes the matching message. */
	test_expect(ipc_logic_msg_step(3, 0U, 0U, 0, 3) == IPC_LOGIC_MSG_TAKE,
	    "the wanted type is taken");

	/* The except flag reverses that choice. */
	test_expect(ipc_logic_msg_step(3, 1U, 0U, 0, 3) == IPC_LOGIC_MSG_SKIP,
	    "the excepted type is skipped");
}
