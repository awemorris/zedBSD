/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host tests of the parts of Remote Files that need no server: the deadline and
 * cancellation of a call and the errno a program is shown.
 *
 * Run through tests/remote-parts-host-test.sh.
 */

#include "userland/desktop/remotefiles/backend.h"

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

/*
 * One answer of a backend and the errno a program is to see for it.
 */
struct shown_case {
	int given;
	int shown;
};

/* The failures of every section so far; the exit status of the program. */
static int parts_failures;

static void expect_number(const char *what, long long got, long long want);
static void sleep_ms(int milliseconds);
static void test_call_ended(void);
static void test_call_progress(void);
static void test_error_shown(void);

/*
 * Runs every section and reports the number of failures.
 */
int
main(
	int argc,
	char **argv)
{
	(void)argc;
	(void)argv;

	/* Runs the sections of the call. */
	test_call_ended();
	test_call_progress();
	test_error_shown();

	/* Reports the number of failures. */
	if (parts_failures != 0) {
		printf("parts: %d failure(s)\n", parts_failures);
		return 1;
	}

	/* Succeeded: every section passed. */
	printf("parts: all checks passed\n");
	return 0;
}

/* Records a failure when two numbers differ. */
static void
expect_number(
	const char *what,
	long long got,
	long long want)
{
	/* Says which check failed and what it saw. */
	if (got != want) {
		printf("FAIL %s: got %lld, want %lld\n", what, got, want);
		parts_failures++;
	}
}

/* Waits for some milliseconds. */
static void
sleep_ms(
	int milliseconds)
{
	struct timespec wait;

	wait.tv_sec = milliseconds / 1000;
	wait.tv_nsec = (long)(milliseconds % 1000) * 1000000L;
	(void)nanosleep(&wait, NULL);
}

/* Checks what ends a call and which of the two ends is seen first. */
static void
test_call_ended(
	void)
{
	struct rf_call call;
	atomic_int given_up;
	int ended;

	/* A new call with time left goes on. */
	atomic_store(&given_up, 0);
	rf_call_begin(&call, &given_up, 60000, 0);
	ended = rf_call_ended(&call);
	expect_number("new call goes on", ended, 0);
	expect_number("new call is sure", call.unsure, 0);
	expect_number("new call has no words", call.detail[0], 0);

	/* Giving it up ends it. */
	atomic_store(&given_up, 1);
	ended = rf_call_ended(&call);
	expect_number("given up", ended, ECANCELED);

	/* A call whose time has passed times out. */
	atomic_store(&given_up, 0);
	rf_call_begin(&call, &given_up, 0, 0);
	ended = rf_call_ended(&call);
	expect_number("deadline passed", ended, ETIMEDOUT);

	/* Given up is seen before the deadline. */
	atomic_store(&given_up, 1);
	ended = rf_call_ended(&call);
	expect_number("given up before timed out", ended, ECANCELED);

	/* A call with nothing that can give it up is only ended by time. */
	rf_call_begin(&call, NULL, 60000, 0);
	ended = rf_call_ended(&call);
	expect_number("no flag goes on", ended, 0);
	rf_call_begin(&call, NULL, 1, 0);
	sleep_ms(5);
	ended = rf_call_ended(&call);
	expect_number("no flag times out", ended, ETIMEDOUT);

	/* A very long timeout does not wrap around into the past. */
	rf_call_begin(&call, NULL, INT64_MAX, 0);
	ended = rf_call_ended(&call);
	expect_number("largest timeout goes on", ended, 0);
}

/* Checks that progress moves the end later, and only with patience. */
static void
test_call_progress(
	void)
{
	struct rf_call call;
	int64_t deadline;
	int ended;

	/* No patience keeps the deadline as it was. */
	rf_call_begin(&call, NULL, 50, 0);
	deadline = call.deadline_ms;
	sleep_ms(5);
	rf_call_progress(&call);
	expect_number("patience 0 keeps the end", call.deadline_ms, deadline);

	/* Patience moves the end to now plus the patience. */
	rf_call_begin(&call, NULL, 20, 60000);
	deadline = call.deadline_ms;
	sleep_ms(30);
	rf_call_progress(&call);
	expect_number("patience moves the end", call.deadline_ms > deadline + 50000, 1);
	ended = rf_call_ended(&call);
	expect_number("moved call goes on", ended, 0);

	/* A patience shorter than what is left never shortens the call. */
	rf_call_begin(&call, NULL, 60000, 10);
	deadline = call.deadline_ms;
	rf_call_progress(&call);
	expect_number("patience never shortens", call.deadline_ms, deadline);
}

/* Checks the errno a program is shown for each answer of a backend. */
static void
test_error_shown(
	void)
{
	static const struct shown_case cases[] = {
		{ 0, 0 },
		{ ENOENT, ENOENT },
		{ ENOTDIR, ENOTDIR },
		{ EISDIR, EISDIR },
		{ EEXIST, EEXIST },
		{ ENOTEMPTY, ENOTEMPTY },
		{ EINVAL, EINVAL },
		{ ENAMETOOLONG, ENAMETOOLONG },
		{ EFBIG, EFBIG },
		{ EROFS, EROFS },
		{ ELOOP, ENOENT },
		{ EACCES, EACCES },
		{ ENOSPC, ENOSPC },
		{ EDQUOT, EDQUOT },
		{ EBUSY, EBUSY },
		{ EOPNOTSUPP, EOPNOTSUPP },
		{ ENOTCONN, ENOTCONN },
		{ ETIMEDOUT, ETIMEDOUT },
		{ ECANCELED, ETIMEDOUT },
		{ EPERM, EIO },
		{ EAGAIN, EIO },
		{ EPROTONOSUPPORT, EIO },
		{ ENOMEM, EIO },
		{ EIO, EIO },
		{ EBADF, EIO },
		{ EPIPE, EIO },
		{ ECONNREFUSED, EIO },
		{ 100000, EIO }
	};
	size_t index;
	int shown;

	/* Every row of the table. */
	for (index = 0; index < sizeof(cases) / sizeof(cases[0]); index++) {
		shown = rf_error_shown(cases[index].given);
		expect_number("error shown", shown, cases[index].shown);
	}
}
