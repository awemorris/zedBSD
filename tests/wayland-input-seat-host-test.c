/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the input devices asked from the session manager
 * (userland/desktop/wayland/backend/zedbsd/input-zedbsd.c): a node whose
 * descriptor still reads is not asked for again, and one whose descriptor
 * reports its end, or was closed, is asked for again.
 *
 * The real input-zedbsd.c is included.  A thread of the test stands for the
 * session manager on a socket pair: each OPEN is answered with the read end
 * of a new pipe, whose write end the test keeps, so that closing it makes
 * the descriptor report its end as an ended device does.  The evdev ioctls
 * are the test's own, and no node of the host is opened.
 *
 *   sh tests/wayland-input-seat-host-test.sh
 */

#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <unistd.h>

static int test_ioctl(int descriptor, unsigned long request, ...);

#define ioctl	test_ioctl
#include SEAT_INPUT_C
#undef ioctl

/* The most opens the test's session manager answers. */
#define TEST_OPENS	8U

static int test_server;
static volatile unsigned test_asked;
static int test_writers[TEST_OPENS];
static unsigned test_failures;

/* Every evdev ioctl succeeds with nothing to report. */
static int
test_ioctl(
	int descriptor,
	unsigned long request,
	...)
{
	(void)descriptor;
	(void)request;
	return 0;
}

/* Answers each OPEN with a pipe's read end. */
static void *
test_manager(
	void *argument)
{
	union {
		struct cmsghdr header;
		char space[CMSG_SPACE(sizeof(int))];
	} control;
	struct msghdr message;
	struct cmsghdr *part;
	struct iovec vector;
	char line[64];
	char answer[] = "OK\n";
	ssize_t length;
	int ends[2];
	int error;

	(void)argument;
	for (;;) {
		length = read(test_server, line, sizeof(line) - 1U);
		if (length <= 0 || test_asked >= TEST_OPENS)
			break;
		error = pipe(ends);
		if (error != 0)
			break;
		test_writers[test_asked] = ends[1];
		test_asked++;
		memset(&message, 0, sizeof(message));
		memset(&control, 0, sizeof(control));
		vector.iov_base = answer;
		vector.iov_len = strlen(answer);
		message.msg_iov = &vector;
		message.msg_iovlen = 1;
		message.msg_control = control.space;
		message.msg_controllen = sizeof(control.space);
		part = CMSG_FIRSTHDR(&message);
		part->cmsg_level = SOL_SOCKET;
		part->cmsg_type = SCM_RIGHTS;
		part->cmsg_len = CMSG_LEN(sizeof(int));
		memcpy(CMSG_DATA(part), &ends[0], sizeof(int));
		(void)sendmsg(test_server, &message, 0);
		(void)close(ends[0]);
	}
	return NULL;
}

static void
test_check(
	int condition,
	const char *what)
{
	if (condition) {
		printf("  ok %s\n", what);
		return;
	}
	printf("  NG %s\n", what);
	test_failures++;
}

int
main(
	void)
{
	static struct kl_backend backend;
	static struct kl_backend_input_node node;
	pthread_t manager;
	int ends[2];
	int first;
	int other;
	int error;

	error = socketpair(AF_UNIX, SOCK_STREAM, 0, ends);
	if (error != 0 || pthread_mutex_init(&backend.seat_lock, NULL) != 0)
		return 2;
	backend.seat_lock_ready = 1U;
	backend.options.seat_descriptor = ends[0];
	backend.events_descriptor = -1;
	backend.cancel[0] = -1;
	backend.cancel[1] = -1;
	test_server = ends[1];
	error = pthread_create(&manager, NULL, test_manager, NULL);
	if (error != 0)
		return 2;
	alarm(20U);

	/* The first asking is answered; the second, while the first still reads, asks nothing. */
	error = kl_backend_input_open(&backend, "/dev/input/event0", &node);
	first = node.descriptor;
	test_check(error == 0 && test_asked == 1U, "a node is asked for and given");
	error = kl_backend_input_open(&backend, "/dev/input/event0", &node);
	test_check(error == EEXIST && test_asked == 1U && node.descriptor == -1, "a node still read is not asked for again");

	/* Another node is its own. */
	error = kl_backend_input_open(&backend, "/dev/input/event1", &node);
	other = node.descriptor;
	test_check(error == 0 && test_asked == 2U, "another node is asked for");

	/* A descriptor that reports its end is asked for anew. */
	(void)close(test_writers[0]);
	error = kl_backend_input_open(&backend, "/dev/input/event0", &node);
	test_check(error == 0 && test_asked == 3U && node.descriptor != first, "a node whose descriptor ended is asked for again");
	kl_backend_input_close(&backend, first);
	error = kl_backend_input_open(&backend, "/dev/input/event0", &node);
	test_check(error == EEXIST && test_asked == 3U, "closing the ended descriptor keeps the new one");

	/* A closed descriptor is forgotten, so that its number, used again, is not taken for the node. */
	kl_backend_input_close(&backend, other);
	test_check(dup2(STDIN_FILENO, other) == other, "the closed number is used by something else");
	error = kl_backend_input_open(&backend, "/dev/input/event1", &node);
	test_check(error == 0 && test_asked == 4U, "a closed node is asked for again");

	printf("%u failures\n", test_failures);
	return test_failures == 0U ? 0 : 1;
}
