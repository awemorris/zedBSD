/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Runs the POSIX message-queue decisions on the host.
 *
 * It checks the shape and length of a queue name, the limits of a queue's
 * attributes and the bytes it reserves, the place a message takes in the
 * priority order, and the moment a send must notify a registered process.
 * Every expected value is derived by hand from the interface rules.
 *
 * Build and run from the top of the tree:
 *   cc -std=c99 -O2 -Wall -Wextra -Werror -Iinclude src/kern/ipc/posix-mq-logic.c \
 *      tests/posix-mq-logic-host-test.c -o build/tmp/posix-mq-logic-host-test
 *   build/tmp/posix-mq-logic-host-test
 */

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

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
static void test_name(void);
static void test_attr(void);
static void test_insert_at(void);
static void test_notify_due(void);

/*
 * Runs every check and reports the outcome.
 */
int
main(
	void)
{
	/* Runs each group of checks. */
	test_name();
	test_attr();
	test_insert_at();
	test_notify_due();

	/* Reports the failed checks. */
	if (test_failures != 0U) {
		printf("posix-mq-logic-host-test: FAIL %u/%u\n", test_failures, test_total);
		return 1;
	}

	/* Succeeded: every check held. */
	printf("posix-mq-logic-host-test: PASS %u\n", test_total);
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

/* Checks the shape and the length limit of a queue name. */
static void
test_name(
	void)
{
	char name[300];
	int error;

	/* A slash and one character is the shortest usable name. */
	test_expect(ipc_logic_mq_name("/q", 2U) == 0, "\"/q\" is a usable name");

	/* A name without the leading slash is malformed. */
	error = ipc_logic_mq_name("q", 1U);
	test_expect(error == EINVAL, "\"q\" has no leading slash: EINVAL");

	/* The slash alone names nothing. */
	error = ipc_logic_mq_name("/", 1U);
	test_expect(error == EINVAL, "\"/\" alone: EINVAL");

	/* A second slash names a path. */
	error = ipc_logic_mq_name("/a/b", 4U);
	test_expect(error == EINVAL, "\"/a/b\" holds a second slash: EINVAL");

	/* 255 characters after the slash is the longest usable name. */
	memset(name, 'a', sizeof(name));
	name[0] = '/';
	test_expect(ipc_logic_mq_name(name, 256U) == 0, "255 characters after the slash: usable");

	/* One more character is too long. */
	error = ipc_logic_mq_name(name, 257U);
	test_expect(error == ENAMETOOLONG, "256 characters after the slash: ENAMETOOLONG");

	/* A malformed long name reports the shape first. */
	name[3] = '/';
	error = ipc_logic_mq_name(name, 257U);
	test_expect(error == EINVAL, "a long name with a second slash: EINVAL first");
}

/* Checks the creation limits and the reserved bytes. */
static void
test_attr(
	void)
{
	uint64_t reserve;
	int error;

	/* A queue of no messages is malformed. */
	reserve = 7U;
	error = ipc_logic_mq_attr(0, 8192, &reserve);
	test_expect(error == EINVAL, "maxmsg 0: EINVAL");
	test_expect(reserve == 7U, "a refused attribute set leaves the reserve alone");

	/* A message size of 0 is malformed. */
	error = ipc_logic_mq_attr(10, 0, &reserve);
	test_expect(error == EINVAL, "msgsize 0: EINVAL");

	/* A negative count is malformed. */
	error = ipc_logic_mq_attr(-1, 1, &reserve);
	test_expect(error == EINVAL, "maxmsg -1: EINVAL");

	/* A count past 1024 has no room. */
	error = ipc_logic_mq_attr(1025, 1, &reserve);
	test_expect(error == ENOSPC, "maxmsg 1025: ENOSPC");

	/* A size past 65536 has no room. */
	error = ipc_logic_mq_attr(1, 65537, &reserve);
	test_expect(error == ENOSPC, "msgsize 65537: ENOSPC");

	/* 1024 messages of 4097 bytes pass 4 MiB (4194304). */
	error = ipc_logic_mq_attr(1024, 4097, &reserve);
	test_expect(error == ENOSPC, "1024 x 4097 passes 4 MiB: ENOSPC");

	/* 1024 messages of 4096 bytes are exactly 4 MiB and allowed. */
	error = ipc_logic_mq_attr(1024, 4096, &reserve);
	test_expect(error == 0, "1024 x 4096 is exactly 4 MiB: allowed");

	/* The default queue reserves 10 * (8192 + 32) = 82240 bytes. */
	error = ipc_logic_mq_attr(10, 8192, &reserve);
	test_expect(error == 0, "10 x 8192 is allowed");
	test_expect(reserve == 82240U, "10 x 8192 reserves 82240 bytes");
}

/* Checks the place a message takes in the priority order. */
static void
test_insert_at(
	void)
{
	uint32_t four[4];
	uint32_t two[2];
	uint32_t one[1];

	/* A priority equal to the last queued one goes after the whole run of it. */
	four[0] = 9U;
	four[1] = 5U;
	four[2] = 5U;
	four[3] = 1U;
	test_expect(ipc_logic_mq_insert_at(four, 4U, 5U) == 3U,
	    "priority 5 into 9 5 5 1 goes before the 1, after both 5s");

	/* A priority above every queued one goes first. */
	two[0] = 9U;
	two[1] = 5U;
	test_expect(ipc_logic_mq_insert_at(two, 2U, 10U) == 0U,
	    "priority 10 into 9 5 goes first");

	/* An empty queue takes the message at position 0. */
	test_expect(ipc_logic_mq_insert_at(NULL, 0U, 0U) == 0U,
	    "any priority into an empty queue goes to 0");

	/* A priority below every queued one goes last. */
	one[0] = 3U;
	test_expect(ipc_logic_mq_insert_at(one, 1U, 0U) == 1U,
	    "priority 0 into 3 goes last");
}

/* Checks when a send notifies. */
static void
test_notify_due(
	void)
{
	/* The first message of an empty queue notifies when registered and nobody waits. */
	test_expect(ipc_logic_mq_notify_due(0U, 1U, 0U) == 1U,
	    "empty queue, registered, no receiver: notify");

	/* A message into a non-empty queue does not. */
	test_expect(ipc_logic_mq_notify_due(1U, 1U, 0U) == 0U,
	    "queue not empty: no notification");

	/* Without a registration there is nothing to send. */
	test_expect(ipc_logic_mq_notify_due(0U, 0U, 0U) == 0U,
	    "not registered: no notification");

	/* A waiting receiver takes the message instead. */
	test_expect(ipc_logic_mq_notify_due(0U, 1U, 1U) == 0U,
	    "a receiver is waiting: no notification");
}
