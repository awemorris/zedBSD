/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the deadline of the real zsv1-client.c: a server that
 * listens and never answers (as init does once it is stopping the machine)
 * makes the call give up at the caller's deadline.
 *
 *   sessiond-power-client-test DIRECTORY
 *
 * The socket is made under a short relative name in DIRECTORY, which must
 * not hold it yet; no child and no thread is needed, as the kernel takes
 * the connection into the listen queue.
 */

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#include "userland/base/service/zsv1-client.h"

/* Writes the verdict of one check. */
#define CHECK(condition, text) \
	do { \
		if (!(condition)) { \
			printf("FAIL: %s (line %d)\n", (text), __LINE__); \
			failures++; \
		} \
	} while (0)

/* How many checks failed. */
static int failures;

static long long test_milliseconds(void);

/* The monotonic clock, in milliseconds. */
static long long
test_milliseconds(
	void)
{
	struct timespec now;

	(void)clock_gettime(CLOCK_MONOTONIC, &now);
	return (long long)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

/* Makes the silent server and asks it with a deadline of one second. */
int
main(
	int argc,
	char **argv)
{
	struct sockaddr_un address;
	struct zsv1_request request;
	struct zsv1_response response;
	long long start;
	long long spent;
	int listener;
	int result;
	int error;

	if (argc != 2 || chdir(argv[1]) != 0) {
		printf("FAIL: no work directory\n");
		return 1;
	}

	/* The server that listens and never accepts. */
	listener = socket(AF_UNIX, SOCK_STREAM, 0);
	memset(&address, 0, sizeof(address));
	address.sun_family = AF_UNIX;
	strcpy(address.sun_path, "init.sock");
	result = bind(listener, (const struct sockaddr *)&address, sizeof(address));
	if (listener < 0 || result != 0 || listen(listener, 4) != 0) {
		printf("FAIL: no server (errno %d)\n", errno);
		return 1;
	}

	/* The call gives up at its own deadline. */
	memset(&request, 0, sizeof(request));
	request.command = ZSV1_COMMAND_POWEROFF;
	start = test_milliseconds();
	result = zsv1_client_call_within("init.sock", &request, &response, 1U);
	error = errno;
	spent = test_milliseconds() - start;
	CHECK(result == -1 && error == ETIMEDOUT, "silent server: ETIMEDOUT");
	CHECK(spent >= 900 && spent <= 2000, "silent server: after about one second");

	/* No server at the path fails at once. */
	start = test_milliseconds();
	result = zsv1_client_call_within("absent.sock", &request, &response, 1U);
	error = errno;
	spent = test_milliseconds() - start;
	CHECK(result == -1 && error == ENOENT && spent <= 500, "no server: ENOENT at once");

	if (failures != 0) {
		printf("sessiond-power-client: %d checks failed\n", failures);
		return 1;
	}
	printf("sessiond-power-client: all checks passed\n");
	return 0;
}
