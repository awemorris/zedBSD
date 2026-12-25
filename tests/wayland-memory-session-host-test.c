/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of lines to the session manager that find no memory
 * (session-zedbsd.c and backend.c, against a socket pair standing for
 * sessiond): the line is kept and sent once by a later tick, in order with
 * those after it, its secret erased once sent; a line that cannot be sent
 * at all answers its request as failed.  The refusals counted match those
 * injected.
 *
 * cc -std=gnu11 -D_GNU_SOURCE -U_FORTIFY_SOURCE -Wall -Wextra -Werror -g -I. \
 *    -no-pie -Wl,--unresolved-symbols=ignore-all -Wl,--wrap=write \
 *    -fsanitize=address,undefined tests/wayland-memory-session-host-test.c \
 *    userland/desktop/wayland/backend/backend.c \
 *    userland/desktop/wayland/backend/zedbsd/session-zedbsd.c -o <out> && ASAN_OPTIONS=detect_leaks=0 <out>
 */

#include "userland/desktop/wayland/backend/backend-private.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

/* The backend under test and sessiond's end of the pair. */
static struct kl_backend *test_backend;
static int test_sessiond;

/* How many writes the wrap still refuses, and with what. */
static unsigned test_refusals;
static int test_errno;

/* What the host heard. */
static unsigned test_answers;
static unsigned test_request;
static int test_error;

/* The checks done and failed. */
static unsigned test_checks;
static unsigned test_failures;

ssize_t __real_write(int descriptor, const void *bytes, size_t size);

/* A write that fails while told to. */
ssize_t
__wrap_write(
	int descriptor,
	const void *bytes,
	size_t size)
{
	if (test_refusals != 0U) {
		test_refusals--;
		errno = test_errno;
		return -1;
	}
	return __real_write(descriptor, bytes, size);
}

/* The host's answer callback. */
static void
answered(
	void *data,
	unsigned request,
	int error)
{
	(void)data;
	test_answers++;
	test_request = request;
	test_error = error;
}

/* Counts a check, and says which failed. */
static void
check(
	int passed,
	const char *what)
{
	test_checks++;
	if (!passed) {
		test_failures++;
		fprintf(stderr, "FAIL %s\n", what);
	}
}

/* What sessiond received, as a string ("" for nothing). */
static const char *
received(
	void)
{
	static char text[2048];
	ssize_t got;
	size_t used;

	used = 0U;
	for (;;) {
		got = read(test_sessiond, text + used, sizeof(text) - 1U - used);
		if (got <= 0)
			break;
		used += (size_t)got;
	}
	text[used] = '\0';
	return text;
}

/* Ticks the backend as the hand-over's timer does: at the time it asks, from now on. */
static void
ticks(
	uint64_t from,
	unsigned count)
{
	unsigned turn;

	for (turn = 0U; turn < count; turn++)
		kl_backend_tick(test_backend, from + turn * 25U);
}

/* Whether the unsent buffer holds a text anywhere. */
static int
buffer_holds(
	const char *text)
{
	size_t length;
	size_t at;

	length = strlen(text);
	for (at = 0U; at + length <= sizeof(test_backend->session_unsent); at++) {
		if (memcmp(test_backend->session_unsent + at, text, length) == 0)
			return 1;
	}
	return 0;
}

int
main(void)
{
	uint64_t due;
	uint32_t before;
	int pair[2];

	/* A session's backend, its descriptor one end of a pair. */
	test_backend = calloc(1U, sizeof(*test_backend));
	check(socketpair(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK, 0, pair) == 0, "socket pair");
	test_backend->options.session_descriptor = pair[0];
	test_backend->options.greeter_descriptor = -1;
	test_backend->host.session_answer = answered;
	test_sessiond = pair[1];

	/* A Log Out whose line found no memory counts as said, and goes out by a later tick. */
	test_refusals = 2U;
	test_errno = ENOMEM;
	check(kl_backend_session_logout(test_backend) == 0, "Log Out counts as asked");
	check(strcmp(received(), "") == 0, "nothing sent yet");
	check(kl_backend_session_deferred(test_backend) == 1U, "one refusal counted");
	(void)kl_backend_wait(test_backend, &due);
	check(due != UINT64_MAX, "a time is asked for");
	kl_backend_tick(test_backend, 1000U);
	(void)kl_backend_wait(test_backend, &due);
	check(due == 1020U, "the next try waits 20 ms");
	kl_backend_tick(test_backend, 1010U);
	check(kl_backend_session_deferred(test_backend) == 1U, "not tried before its time");
	kl_backend_tick(test_backend, 1020U);
	check(kl_backend_session_deferred(test_backend) == 2U && strcmp(received(), "") == 0, "refused again and counted again");
	kl_backend_tick(test_backend, 1040U);
	check(strcmp(received(), "LOGOUT\n") == 0, "sent once");
	ticks(2000U, 5U);
	check(strcmp(received(), "") == 0 && test_answers == 0U, "not sent again");

	/* A later line waits behind a kept one. */
	test_refusals = 1U;
	check(kl_backend_session_lock_state(test_backend, 1U) == 0, "LOCKED kept");
	check(kl_backend_session_cancel(test_backend) == 0, "CANCEL kept behind it");
	check(strcmp(received(), "") == 0, "neither sent yet");
	ticks(3000U, 3U);
	check(strcmp(received(), "LOCKED\nCANCEL\n") == 0, "both sent, in order");

	/* A request with a secret: kept, sent, then erased; a second request is refused meanwhile. */
	before = kl_backend_session_deferred(test_backend);
	test_refusals = 1U;
	check(kl_backend_session_unlock(test_backend, 1U, "open sesame") == 0, "UNLOCK kept");
	check(test_backend->session_request == KL_BACKEND_SESSION_UNLOCK, "its answer is awaited");
	check(kl_backend_session_unlock(test_backend, 1U, "other") == EBUSY, "one request at a time");
	ticks(4000U, 3U);
	check(strcmp(received(), "UNLOCK password\nopen sesame\n") == 0, "the request and the secret sent once");
	check(!buffer_holds("sesame"), "the secret is erased once sent");
	check(kl_backend_session_deferred(test_backend) == before + 1U, "counted once");
	test_backend->session_request = KL_BACKEND_SESSION_NONE;

	/* A line that cannot be sent at all answers its request as failed. */
	test_refusals = 1U;
	test_backend->power_asked = 1U;
	check(kl_backend_session_send(test_backend, KL_BACKEND_SESSION_POWER, "POWER poweroff\n") == 0, "POWER kept");
	test_refusals = 1U;
	test_errno = EPIPE;
	ticks(5000U, 2U);
	check(test_answers == 1U && test_request == KL_BACKEND_SESSION_POWER && test_error == EPIPE, "the request is answered as failed");
	check(test_backend->power_asked == 0U && test_backend->session_request == KL_BACKEND_SESSION_NONE, "and may be asked again");
	check(strcmp(received(), "") == 0, "nothing sent");

	/* Another error of the first write is the caller's, as before. */
	test_refusals = 1U;
	check(kl_backend_session_cancel(test_backend) == EPIPE, "an ordinary failure is returned");

	printf("memory session host test: %u checks, %u failures\n", test_checks, test_failures);
	return test_failures != 0U;
}
