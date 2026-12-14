/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of what a process's threads wait for (BUG-788, BUG-789):
 * the sum the system device makes over the threads of a process
 * (include/kern/wait-summary.h), and the state letter and WCHAN text ps
 * writes from it (userland/base/ps/state.c).  The expected values are worked
 * out from the rule -- a running process whose every thread sleeps shows S,
 * and the address is the first sleeping thread's -- not taken from the code.
 *
 * cc -std=c99 -O1 -Wall -Wextra -Werror -Iinclude \
 *    -fsanitize=address,undefined -fno-sanitize-recover=all \
 *    tests/ps-state-wait-host-test.c userland/base/ps/state.c \
 *    -o <out> && <out>
 *
 * The last line is "ps-state-wait-host-test: PASS".
 */

#include <kern/wait-summary.h>

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "../userland/base/ps/state.h"

/* The state numbers KERN_SYSTEM_GET_PROCESS reports. */
#define STATE_NEW	0U
#define STATE_RUNNING	1U
#define STATE_STOPPED	2U
#define STATE_EXITING	3U
#define STATE_ZOMBIE	4U
#define STATE_DEAD	5U

/* The number of checks that failed. */
static unsigned failures;

/* The number of checks made. */
static unsigned checks;

static void check_number(const char *what, uint64_t actual, uint64_t expected);
static void check_text(const char *what, const char *actual, const char *expected);
static void check_letter(const char *what, uint32_t state, uint32_t threads, uint32_t sleeping, char expected);
static void check_wchan(const char *what, uint64_t pc, const char *expected);

/*
 * Runs the checks and reports PASS or FAIL.
 */
int
main(
	void)
{
	struct wait_summary summary;
	char name[WAIT_NAME_MAX];
	char wide[WAIT_NAME_MAX + 8U];

	/* A summary starts empty. */
	wait_summary_init(&summary);
	check_number("empty: first pc", summary.first_pc, 0U);
	check_number("empty: sleeping", summary.sleeping, 0U);
	check_number("empty: uninterruptible", summary.uninterruptible, 0U);
	check_text("empty: name", summary.first_name, "");

	/* A thread that is not asleep changes nothing, whatever else it holds. */
	wait_summary_add(&summary, 0U, 0U, "ignored");
	check_number("awake thread: sleeping", summary.sleeping, 0U);
	check_number("awake thread: first pc", summary.first_pc, 0U);
	check_text("awake thread: name", summary.first_name, "");

	/* The first sleeping thread gives the address and the name. */
	wait_summary_add(&summary, 0x1000U, 0U, "vm-fault");
	check_number("first: sleeping", summary.sleeping, 1U);
	check_number("first: uninterruptible", summary.uninterruptible, 1U);
	check_number("first: first pc", summary.first_pc, 0x1000U);
	check_text("first: name", summary.first_name, "vm-fault");

	/* A later thread is counted but does not replace the first. */
	wait_summary_add(&summary, 0x2000U, 1U, "other");
	check_number("second: sleeping", summary.sleeping, 2U);
	check_number("second: uninterruptible", summary.uninterruptible, 1U);
	check_number("second: first pc", summary.first_pc, 0x1000U);
	check_text("second: name", summary.first_name, "vm-fault");

	/* An awake thread between sleeping ones is not counted. */
	wait_summary_add(&summary, 0U, 0U, NULL);
	wait_summary_add(&summary, 0x3000U, 0U, NULL);
	check_number("third: sleeping", summary.sleeping, 3U);
	check_number("third: uninterruptible", summary.uninterruptible, 2U);

	/* An interruptible sleeper is the first when it comes first. */
	wait_summary_init(&summary);
	wait_summary_add(&summary, 0x4000U, 1U, "pipe");
	check_number("interruptible first: uninterruptible", summary.uninterruptible, 0U);
	check_number("interruptible first: pc", summary.first_pc, 0x4000U);
	check_text("interruptible first: name", summary.first_name, "pipe");

	/* A sleep that names no queue leaves an empty name. */
	wait_summary_init(&summary);
	wait_summary_add(&summary, 0x5000U, 0U, NULL);
	check_text("unnamed: name", summary.first_name, "");

	/* A name that fits keeps all its characters; one that does not is cut with a NUL. */
	wait_name_copy(name, "123456789abcdef");
	check_text("name of 15 characters", name, "123456789abcdef");
	memset(wide, 'x', sizeof(wide) - 1U);
	wide[sizeof(wide) - 1U] = '\0';
	memset(name, 'q', sizeof(name));
	wait_name_copy(name, wide);
	check_number("long name: length", strlen(name), WAIT_NAME_MAX - 1U);
	check_number("long name: last byte", (unsigned char)name[WAIT_NAME_MAX - 1U], 0U);

	/* A process whose every thread sleeps shows S. */
	check_letter("running, one thread asleep", STATE_RUNNING, 1U, 1U, 'S');
	check_letter("running, three of three asleep", STATE_RUNNING, 3U, 3U, 'S');

	/* A process with a thread that runs shows R. */
	check_letter("running, none asleep", STATE_RUNNING, 2U, 0U, 'R');
	check_letter("running, two of three asleep", STATE_RUNNING, 3U, 2U, 'R');

	/* A process without a thread count is not taken for a sleeping one. */
	check_letter("running, no threads", STATE_RUNNING, 0U, 0U, 'R');

	/* The other states keep their letters, whatever the threads do. */
	check_letter("stopped, asleep", STATE_STOPPED, 1U, 1U, 'T');
	check_letter("exiting, asleep", STATE_EXITING, 1U, 1U, 'X');
	check_letter("zombie", STATE_ZOMBIE, 0U, 0U, 'Z');
	check_letter("dead", STATE_DEAD, 0U, 0U, 'X');
	check_letter("new", STATE_NEW, 1U, 1U, '?');
	check_letter("unknown state", 99U, 1U, 1U, '?');

	/* The WCHAN text is the address in hexadecimal, or a dash for none. */
	check_wchan("no address", 0U, "-");
	check_wchan("small address", 0x1aU, "1a");
	check_wchan("kernel address", 0xffffffff80123456ULL, "ffffffff80123456");

	/* Reports the result. */
	if (failures != 0U) {
		printf("ps-state-wait-host-test: FAIL (%u of %u checks)\n", failures, checks);
		return 1;
	}

	printf("ps-state-wait-host-test: %u checks\n", checks);
	printf("ps-state-wait-host-test: PASS\n");
	return 0;
}

/* Compares a number with the one the rule gives. */
static void
check_number(
	const char *what,
	uint64_t actual,
	uint64_t expected)
{
	checks++;
	if (actual != expected) {
		failures++;
		printf("FAIL %s: got %llu, expected %llu\n", what,
		    (unsigned long long)actual, (unsigned long long)expected);
	}
}

/* Compares a text with the one the rule gives. */
static void
check_text(
	const char *what,
	const char *actual,
	const char *expected)
{
	checks++;
	if (strcmp(actual, expected) != 0) {
		failures++;
		printf("FAIL %s: got \"%s\", expected \"%s\"\n", what, actual, expected);
	}
}

/* Checks the letter of one state. */
static void
check_letter(
	const char *what,
	uint32_t state,
	uint32_t threads,
	uint32_t sleeping,
	char expected)
{
	char actual[2];

	actual[0] = ps_state_letter(state, threads, sleeping);
	actual[1] = '\0';
	check_text(what, actual, (const char[]){ expected, '\0' });
}

/* Checks the WCHAN text of one address. */
static void
check_wchan(
	const char *what,
	uint64_t pc,
	const char *expected)
{
	char text[32];

	ps_wchan_text(text, sizeof(text), pc);
	check_text(what, text, expected);
}
