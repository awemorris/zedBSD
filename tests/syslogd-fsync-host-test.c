/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of syslogd's flush policy (userland/base/syslogd/syslogd-policy.h).
 *
 * Checks which writes are followed by an fsync: an ordinary line, a notice,
 * a warning and an error are not; critical, alert and emergency are, in any
 * facility; a kernel panic line is; the final write before the exit is.  It
 * also checks that the priority is read from a received message and that
 * panic lines are found in kernel log text.
 *
 *   cc -std=gnu99 -Wall -Wextra -Werror -Iuserland/base/syslogd \
 *      -fsanitize=address,undefined tests/syslogd-fsync-host-test.c \
 *      -o build/tmp/syslogd-fsync-host-test
 *   build/tmp/syslogd-fsync-host-test
 *
 * It prints one line per failed check and "syslogd-fsync-host-test: PASS"
 * with the number of checks at the end; the exit status is nonzero on a
 * failure.  A scratch copy of the header can be put first on the include path
 * to test a changed policy.
 */

#include <stdio.h>
#include <string.h>

#include "syslogd-policy.h"

static int checks;
static int failures;

static void
check(
	int condition,
	const char *what)
{
	checks++;
	if (!condition) {
		failures++;
		printf("FAIL: %s\n", what);
	}
}

static int
priority_of(
	const char *text)
{
	return syslogd_message_priority(text, strlen(text));
}

static int
panic_in(
	const char *text)
{
	return syslogd_kernel_text_has_panic(text, strlen(text));
}

/* The decision: priority, panic line and shutdown. */
static void
test_decision(void)
{
	int severity;
	int facility;

	/* Ordinary lines are not flushed. */
	check(syslogd_fsync_needed(LOG_INFO, 0, 0) == 0, "info: no fsync");
	check(syslogd_fsync_needed(LOG_NOTICE, 0, 0) == 0, "notice: no fsync");
	check(syslogd_fsync_needed(LOG_WARNING, 0, 0) == 0, "warning: no fsync");
	check(syslogd_fsync_needed(LOG_ERR, 0, 0) == 0, "err: no fsync");
	check(syslogd_fsync_needed(LOG_DEBUG, 0, 0) == 0, "debug: no fsync");
	check(syslogd_fsync_needed(SYSLOGD_PRIORITY_NONE, 0, 0) == 0,
	      "no priority: no fsync");

	/* Critical and above are flushed. */
	check(syslogd_fsync_needed(LOG_CRIT, 0, 0) == 1, "crit: fsync");
	check(syslogd_fsync_needed(LOG_ALERT, 0, 0) == 1, "alert: fsync");
	check(syslogd_fsync_needed(LOG_EMERG, 0, 0) == 1, "emerg: fsync");

	/* The facility bits do not change the decision. */
	for (facility = 0; facility <= (23 << 3); facility += (1 << 3)) {
		for (severity = LOG_EMERG; severity <= LOG_DEBUG; severity++) {
			check(syslogd_fsync_needed(facility | severity, 0, 0) ==
			      (severity <= LOG_CRIT),
			      "facility does not matter");
		}
	}

	/* A panic line is flushed whatever its priority. */
	check(syslogd_fsync_needed(LOG_INFO, 1, 0) == 1, "panic with info: fsync");
	check(syslogd_fsync_needed(SYSLOGD_PRIORITY_NONE, 1, 0) == 1,
	      "panic without priority: fsync");

	/* The last write before the exit is flushed whatever it holds. */
	check(syslogd_fsync_needed(LOG_INFO, 0, 1) == 1, "shutdown with info: fsync");
	check(syslogd_fsync_needed(SYSLOGD_PRIORITY_NONE, 0, 1) == 1,
	      "shutdown without priority: fsync");
	check(syslogd_fsync_needed(LOG_ERR, 0, 1) == 1, "shutdown with err: fsync");
}

/* The priority of a received message. */
static void
test_priority(void)
{
	check(priority_of("<14>Dec 14 10:00:00 sh: hello") == 14, "<14> is 14");
	check(priority_of("<2>x") == 2, "<2> is 2");
	check(priority_of("<0>x") == 0, "<0> is 0");
	check(priority_of("<27>Dec 14 10:00:00 d: x") == 27, "<27> is 27");
	check(priority_of("no prefix") == SYSLOGD_PRIORITY_NONE, "no prefix");
	check(priority_of("<>x") == SYSLOGD_PRIORITY_NONE, "empty number");
	check(priority_of("<1x>x") == SYSLOGD_PRIORITY_NONE, "non-digit");
	check(priority_of("<14") == SYSLOGD_PRIORITY_NONE, "unterminated");
	check(priority_of("<99999>x") == SYSLOGD_PRIORITY_NONE, "too large");
	check(priority_of("") == SYSLOGD_PRIORITY_NONE, "empty text");

	/* A message that reads as critical is flushed; an info one is not. */
	check(syslogd_fsync_needed(priority_of("<35>Dec 14 10:00:00 su: x"), 0, 0) == 0,
	      "<35> (auth.err) is not flushed");
	check(syslogd_fsync_needed(priority_of("<10>Dec 14 10:00:00 su: x"), 0, 0) == 1,
	      "<10> (user.crit) is flushed");
	check(syslogd_fsync_needed(priority_of("<26>Dec 14 10:00:00 d: x"), 0, 0) == 1,
	      "<26> (daemon.crit) is flushed");
	check(syslogd_fsync_needed(priority_of("<14>Dec 14 10:00:00 d: x"), 0, 0) == 0,
	      "<14> (user.info) is not flushed");
}

/* Panic lines in kernel log text. */
static void
test_panic_lines(void)
{
	check(panic_in("kernel panic: out of memory\n") == 1, "panic line");
	check(panic_in("fatal: src/kern/sched/sched.c:10: queue empty\n") == 1,
	      "fatal line");
	check(panic_in("boot ok\nkernel panic: x\n") == 1, "panic after other line");
	check(panic_in("boot ok\nfatal: a:1: b") == 1, "last line without newline");
	check(panic_in("boot ok\nusb: attached\n") == 0, "ordinary lines");
	check(panic_in("") == 0, "empty text");
	check(panic_in("note: kernel panic: x\n") == 0,
	      "panic text inside a line is not a panic line");
	check(panic_in("kernel panic:\n") == 0, "prefix needs its space");
	check(syslogd_panic_line("kernel panic: x", 15) == 1, "line form");
	check(syslogd_panic_line("kernel", 6) == 0, "short line");
}

int
main(void)
{
	test_decision();
	test_priority();
	test_panic_lines();

	if (failures != 0) {
		printf("syslogd-fsync-host-test: %d of %d checks FAILED\n",
		       failures, checks);
		return 1;
	}
	printf("syslogd-fsync-host-test: PASS (%d checks)\n", checks);
	return 0;
}
