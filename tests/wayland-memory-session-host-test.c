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
 * at all answers its request as failed, and so does the manager's going.
 * A line cut short keeps its rest, and no other line passes or breaks a
 * kept one.  All of it with both of the errnos that say there was no
 * memory.  The refusals counted match those injected.  It also checks the
 * lines of a lock asked for on the login screen: LOCKED from the screen, and
 * LOCK to the session, which answers no request.
 *
 * cc -std=gnu11 -D_GNU_SOURCE -U_FORTIFY_SOURCE -Wall -Wextra -Werror -g -I. \
 *    -no-pie -Wl,--unresolved-symbols=ignore-all -Wl,--wrap=write -Wl,--wrap=sendmsg \
 *    -fsanitize=address,undefined tests/wayland-memory-session-host-test.c \
 *    userland/desktop/wayland/backend/backend.c \
 *    userland/desktop/wayland/backend/zedbsd/power-outcome.c \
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

/* How many writes the wrap still refuses, and with what; the bytes the next write or send is cut short to (0 for whole). */
static unsigned test_refusals;
static int test_errno;
static size_t test_short;

/* What the host heard. */
static unsigned test_answers;
static unsigned test_request;
static int test_error;

/* The checks done and failed. */
static unsigned test_checks;
static unsigned test_failures;

ssize_t __real_write(int descriptor, const void *bytes, size_t size);
ssize_t __real_sendmsg(int descriptor, const struct msghdr *message, int flags);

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
	if (test_short != 0U && test_short < size) {
		size = test_short;
		test_short = 0U;
	}
	return __real_write(descriptor, bytes, size);
}

/* A send with a descriptor that is cut short while told to. */
ssize_t
__wrap_sendmsg(
	int descriptor,
	const struct msghdr *message,
	int flags)
{
	struct msghdr cut;
	struct iovec vector;

	cut = *message;
	vector = message->msg_iov[0];
	if (test_short != 0U && test_short < vector.iov_len) {
		vector.iov_len = test_short;
		test_short = 0U;
	}
	cut.msg_iov = &vector;
	return __real_sendmsg(descriptor, &cut, flags);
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

/* A session's backend, its descriptor one end of a pair. */
static void
backend_start(
	void)
{
	int pair[2];

	test_backend = calloc(1U, sizeof(*test_backend));
	check(socketpair(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK, 0, pair) == 0, "socket pair");
	test_backend->options.session_descriptor = pair[0];
	test_backend->options.greeter_descriptor = -1;
	test_backend->host.session_answer = answered;
	test_sessiond = pair[1];
	test_refusals = 0U;
	test_short = 0U;
	test_answers = 0U;
}

/* Lines refused with one of the errnos. */
static void
case_refused(
	int refusal)
{
	uint64_t due;
	uint32_t before;

	backend_start();

	/* A Log Out whose line found no memory counts as said, and goes out by a later tick. */
	test_refusals = 2U;
	test_errno = refusal;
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

	/* A sleep whose line is dropped is an error, whatever the last sleep's outcome was. */
	test_answers = 0U;
	test_backend->power_outcome.kind = KL_BACKEND_SLEEP_SLEPT;
	test_refusals = 1U;
	test_errno = refusal;
	test_backend->power_asked = KL_BACKEND_POWER_SUSPEND;
	check(kl_backend_session_send(test_backend, KL_BACKEND_SESSION_POWER, "POWER suspend\n") == 0, "the sleep is kept");
	test_refusals = 1U;
	test_errno = EPIPE;
	ticks(6000U, 2U);
	check(test_answers == 1U && test_request == KL_BACKEND_SESSION_POWER, "the sleep is answered once");
	check(test_backend->power_outcome.kind == KL_BACKEND_SLEEP_ERROR, "as an error, not as the last sleep");
	check(test_backend->power_asked == 0U && test_backend->session_request == KL_BACKEND_SESSION_NONE, "and it may be asked again");

	/* Another error of the first write is the caller's, as before. */
	test_refusals = 1U;
	check(kl_backend_session_cancel(test_backend) == EPIPE, "an ordinary failure is returned");
}

/* A line cut short, and the lines that would pass or break a kept one. */
static void
case_order(
	int refusal)
{
	uint32_t before;
	int lent[2];

	backend_start();
	test_errno = refusal;

	/* The first write takes only a part: the rest follows, and the line counts as said. */
	test_short = 3U;
	check(kl_backend_session_unlock(test_backend, 1U, "open sesame") == 0, "a cut request counts as said");
	check(strcmp(received(), "UNL") == 0, "its start went");
	check(test_backend->session_request == KL_BACKEND_SESSION_UNLOCK, "its answer is awaited");
	check(kl_backend_session_deferred(test_backend) == 1U, "the cut is counted");

	/* A line said meanwhile goes after the rest of it. */
	check(kl_backend_session_lock_state(test_backend, 0U) == 0, "UNLOCKED behind it");
	ticks(1000U, 3U);
	check(strcmp(received(), "OCK password\nopen sesame\nUNLOCKED\n") == 0, "the rest, then the next line");
	check(!buffer_holds("sesame"), "the secret is erased once sent");
	test_backend->session_request = KL_BACKEND_SESSION_NONE;

	/* EXTEND_PREPARE waits behind a kept line. */
	test_refusals = 1U;
	check(kl_backend_session_lock_state(test_backend, 1U) == 0, "LOCKED kept");
	check(kl_backend_session_extend_prepare(test_backend) == 0, "EXTEND_PREPARE kept behind it");
	check(strcmp(received(), "") == 0, "neither has passed");
	ticks(2000U, 3U);
	check(strcmp(received(), "LOCKED\nEXTEND_PREPARE\n") == 0, "both sent, in order");

	/* A line with a descriptor does not pass a kept one: its caller is told to wait. */
	check(socketpair(AF_UNIX, SOCK_STREAM, 0, lent) == 0, "a connection to lend");
	test_refusals = 1U;
	check(kl_backend_session_lock_state(test_backend, 1U) == 0, "LOCKED kept");
	check(kl_backend_session_admin_allow(test_backend, 7U, lent[0]) == EAGAIN, "ALLOW must wait");
	check(test_backend->admin_awaited == 0U && strcmp(received(), "") == 0, "nothing of it was sent");
	ticks(3000U, 3U);
	check(strcmp(received(), "LOCKED\n") == 0, "the kept line alone");

	/* A line with a descriptor cut short sends its rest later. */
	before = kl_backend_session_deferred(test_backend);
	test_short = 4U;
	check(kl_backend_session_admin_allow(test_backend, 7U, lent[0]) == 0, "a cut ALLOW counts as said");
	check(test_backend->admin_awaited == 7U, "its answer is awaited");
	ticks(4000U, 3U);
	check(strcmp(received(), "ADMIN ALLOW 7\n") == 0, "the whole line arrived");
	check(kl_backend_session_deferred(test_backend) == before + 1U, "the cut is counted");
	(void)close(lent[0]);
	(void)close(lent[1]);

	/* The manager goes while a request is still kept: it is answered. */
	test_refusals = 1U;
	check(kl_backend_session_unlock(test_backend, 1U, "open sesame") == 0, "UNLOCK kept");
	(void)close(test_sessiond);
	kl_backend_tick(test_backend, 5000U);
	check(test_answers == 1U && test_request == KL_BACKEND_SESSION_UNLOCK && test_error == EPIPE, "the kept request is answered");
	check(test_backend->session_request == KL_BACKEND_SESSION_NONE && !buffer_holds("sesame"), "and nothing of it stays");
}

/* The login screen's RELEASED goes behind a line still kept, and is tried at once. */
static void
case_released(
	int refusal)
{
	backend_start();
	test_backend->options.greeter_descriptor = test_backend->options.session_descriptor;
	test_backend->options.session_descriptor = -1;
	test_errno = refusal;

	test_refusals = 1U;
	check(kl_backend_session_send(test_backend, KL_BACKEND_SESSION_NONE, "STYLES\n") == 0, "STYLES kept");
	check(shutdown(test_sessiond, SHUT_WR) == 0, "the manager's sign to go");
	kl_backend_tick(test_backend, 1000U);
	check(strcmp(received(), "STYLES\nRELEASED\n") == 0, "RELEASED after the kept line");
}

/* The login screen says LOCKED for the session that starts; the session hears LOCK, which answers no request. */
static void
case_lock(void)
{
	backend_start();
	test_backend->options.greeter_descriptor = test_backend->options.session_descriptor;
	test_backend->options.session_descriptor = -1;
	check(kl_backend_session_lock_state(test_backend, 1U) == 0, "the login screen asks for a locked session");
	check(strcmp(received(), "LOCKED\n") == 0, "LOCKED sent once");
	check(kl_backend_session_lock_state(test_backend, 0U) == ENOTSUP, "the login screen has nothing to unlock");
	check(strcmp(received(), "") == 0, "nothing sent for it");

	/* LOCK before GO is kept for the tick. */
	backend_start();
	check(write(test_sessiond, "LOCK\nGO\n", 8U) == 8, "the manager says LOCK then GO");
	check(kl_backend_session_ready(test_backend) == 0, "GO is heard");
	check(strcmp(received(), "READY\n") == 0, "READY said");
	ticks(1000U, 2U);
	check(test_answers == 1U && test_request == KL_BACKEND_SESSION_LOCK && test_error == 0, "LOCK reaches the host once");

	/* A LOCK while an UNLOCK waits takes nothing of its wait. */
	check(kl_backend_session_unlock(test_backend, 1U, "open sesame") == 0, "UNLOCK asked");
	(void)received();
	check(write(test_sessiond, "LOCK\n", 5U) == 5, "the manager says LOCK");
	ticks(2000U, 2U);
	check(test_answers == 2U && test_request == KL_BACKEND_SESSION_LOCK, "LOCK is told apart");
	check(test_backend->session_request == KL_BACKEND_SESSION_UNLOCK, "the UNLOCK still waits");
	check(write(test_sessiond, "OK\n", 3U) == 3, "the manager answers");
	ticks(3000U, 2U);
	check(test_answers == 3U && test_request == KL_BACKEND_SESSION_UNLOCK && test_error == 0, "the UNLOCK is answered");
}

int
main(void)
{
	static const int refusals[2] = { ENOMEM, ENOBUFS };
	unsigned turn;

	for (turn = 0U; turn < 2U; turn++) {
		case_refused(refusals[turn]);
		case_order(refusals[turn]);
		case_released(refusals[turn]);
	}

	case_lock();

	printf("memory session host test: %u checks, %u failures\n", test_checks, test_failures);
	return test_failures != 0U;
}
