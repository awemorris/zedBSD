/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of what a process's threads wait for: what the system device
 * counts a thread as (src/kern/dev/system-device.c, built by
 * ps-state-wait-class.c), the sum it makes over the threads of a process
 * (include/kern/wait-summary.h),
 * and the state letter and WCHAN text ps writes from it
 * (userland/base/ps/state.c).  The expected values are worked out from the
 * rule -- a process shows R while a thread can run, D when none can and one
 * sleeps where a signal does not end the wait, S when none can run and all
 * sleep where a signal ends the wait; a thread that is idle, not started yet
 * or ended is not counted;
 * the address is the first sleeping thread's -- not taken from the code.
 *
 * sh tests/ps-state-wait-host-test.sh [WORKDIR]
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
static void check_letter(const char *what, uint32_t state, uint32_t threads, uint32_t sleeping, uint32_t uninterruptible, int kernel, char expected);
static void check_wchan(const char *what, uint64_t pc, const char *expected);

/* In ps-state-wait-class.c. */
unsigned thread_class_of(unsigned which);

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

	/* Which threads count: an idle one and ones not started or ended do not. */
	check_number("class: idle", thread_class_of(0U), WAIT_THREAD_GONE);
	check_number("class: new", thread_class_of(1U), WAIT_THREAD_GONE);
	check_number("class: runnable", thread_class_of(2U), WAIT_THREAD_RUNS);
	check_number("class: running", thread_class_of(3U), WAIT_THREAD_RUNS);
	check_number("class: sleeping", thread_class_of(4U), WAIT_THREAD_SLEEPS);
	check_number("class: zombie", thread_class_of(5U), WAIT_THREAD_GONE);

	/* A summary starts empty. */
	wait_summary_init(&summary);
	check_number("empty: live", summary.live, 0U);
	check_number("empty: first pc", summary.first_pc, 0U);
	check_number("empty: sleeping", summary.sleeping, 0U);
	check_number("empty: uninterruptible", summary.uninterruptible, 0U);
	check_text("empty: name", summary.first_name, "");

	/* A thread that runs is alive, and not asleep, whatever its record holds (K1, K2). */
	wait_summary_add_thread(&summary, WAIT_THREAD_RUNS, 0U, 0U, NULL);
	check_number("runs: live", summary.live, 1U);
	check_number("runs: sleeping", summary.sleeping, 0U);
	wait_summary_add_thread(&summary, WAIT_THREAD_RUNS, 0x9000U, 0U, "woken");
	check_number("woken: live", summary.live, 2U);
	check_number("woken: sleeping", summary.sleeping, 0U);
	check_number("woken: uninterruptible", summary.uninterruptible, 0U);
	check_number("woken: first pc", summary.first_pc, 0U);
	check_text("woken: name", summary.first_name, "");

	/* A thread that is gone, a zombie not yet joined, changes nothing (K5). */
	wait_summary_init(&summary);
	wait_summary_add_thread(&summary, WAIT_THREAD_GONE, 0x9000U, 0U, "gone");
	check_number("gone: live", summary.live, 0U);
	check_number("gone: sleeping", summary.sleeping, 0U);
	check_number("gone: first pc", summary.first_pc, 0U);

	/* A sleeper that a signal ends is not uninterruptible (K3). */
	wait_summary_init(&summary);
	wait_summary_add_thread(&summary, WAIT_THREAD_SLEEPS, 0x4000U, 1U, "pipe");
	check_number("interruptible: live", summary.live, 1U);
	check_number("interruptible: sleeping", summary.sleeping, 1U);
	check_number("interruptible: uninterruptible", summary.uninterruptible, 0U);
	check_number("interruptible: pc", summary.first_pc, 0x4000U);
	check_text("interruptible: name", summary.first_name, "pipe");

	/* A sleeper that a signal does not end is counted so (K4). */
	wait_summary_init(&summary);
	wait_summary_add_thread(&summary, WAIT_THREAD_SLEEPS, 0x1000U, 0U, "vm-fault");
	check_number("uninterruptible: sleeping", summary.sleeping, 1U);
	check_number("uninterruptible: uninterruptible", summary.uninterruptible, 1U);
	check_number("uninterruptible: first pc", summary.first_pc, 0x1000U);
	check_text("uninterruptible: name", summary.first_name, "vm-fault");

	/* A later sleeper is counted but does not replace the first (K7). */
	wait_summary_add_thread(&summary, WAIT_THREAD_SLEEPS, 0x2000U, 1U, "other");
	check_number("second: live", summary.live, 2U);
	check_number("second: sleeping", summary.sleeping, 2U);
	check_number("second: uninterruptible", summary.uninterruptible, 1U);
	check_number("second: first pc", summary.first_pc, 0x1000U);
	check_text("second: name", summary.first_name, "vm-fault");

	/* A sleeper read before its address was written is passed over for the next (K6). */
	wait_summary_init(&summary);
	wait_summary_add_thread(&summary, WAIT_THREAD_SLEEPS, 0U, 1U, "stale");
	check_number("no address: sleeping", summary.sleeping, 1U);
	check_number("no address: first pc", summary.first_pc, 0U);
	check_text("no address: name", summary.first_name, "");
	wait_summary_add_thread(&summary, WAIT_THREAD_SLEEPS, 0xa000U, 1U, "later");
	check_number("then address: sleeping", summary.sleeping, 2U);
	check_number("then address: first pc", summary.first_pc, 0xa000U);
	check_text("then address: name", summary.first_name, "later");

	/* A joined-or-not zombie beside a sleeper leaves one live sleeper (K8). */
	wait_summary_init(&summary);
	wait_summary_add_thread(&summary, WAIT_THREAD_GONE, 0U, 0U, NULL);
	wait_summary_add_thread(&summary, WAIT_THREAD_SLEEPS, 0x5000U, 1U, NULL);
	check_number("zombie and sleeper: live", summary.live, 1U);
	check_number("zombie and sleeper: sleeping", summary.sleeping, 1U);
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

	/* A process whose every thread sleeps where a signal ends the wait shows S (P1). */
	check_letter("running, one thread asleep", STATE_RUNNING, 1U, 1U, 0U, 0, 'S');
	check_letter("running, three of three asleep", STATE_RUNNING, 3U, 3U, 0U, 0, 'S');

	/* Every thread asleep and one of them not open to a signal shows D (P2). */
	check_letter("running, all asleep, one uninterruptible", STATE_RUNNING, 2U, 2U, 1U, 0, 'D');

	/* A thread that can run makes the process R, even beside an uninterruptible sleeper (P3). */
	check_letter("running, none asleep", STATE_RUNNING, 2U, 0U, 0U, 0, 'R');
	check_letter("running, two of three asleep", STATE_RUNNING, 3U, 2U, 0U, 0, 'R');
	check_letter("running, one thread can run, one in D", STATE_RUNNING, 2U, 1U, 1U, 0, 'R');

	/* A process without a thread count is not taken for a sleeping one (P4). */
	check_letter("running, no threads", STATE_RUNNING, 0U, 0U, 0U, 0, 'R');

	/* The kernel's own process is never shown as D (P5). */
	check_letter("kernel, all asleep, all uninterruptible", STATE_RUNNING, 3U, 3U, 3U, 1, 'S');

	/* The other states keep their letters, whatever the threads do (P6). */
	check_letter("stopped, asleep", STATE_STOPPED, 1U, 1U, 1U, 0, 'T');
	check_letter("exiting, asleep", STATE_EXITING, 1U, 1U, 1U, 0, 'X');
	check_letter("zombie", STATE_ZOMBIE, 0U, 0U, 0U, 0, 'Z');
	check_letter("dead", STATE_DEAD, 0U, 0U, 0U, 0, 'X');
	check_letter("new", STATE_NEW, 1U, 1U, 1U, 0, '?');
	check_letter("unknown state", 99U, 1U, 1U, 1U, 0, '?');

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
	uint32_t uninterruptible,
	int kernel,
	char expected)
{
	char actual[2];

	actual[0] = ps_state_letter(state, threads, sleeping, uninterruptible,
	    kernel);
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
