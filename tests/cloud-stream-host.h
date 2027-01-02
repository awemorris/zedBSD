/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What tests/cloud-stream-host-test.c changes in the daemon's stream: its
 * times come from the environment, and the user a peer is said to be can be
 * made another than the daemon's.
 */

#ifndef CLOUD_STREAM_HOST_H
#define CLOUD_STREAM_HOST_H

#include "tests/accountd-peer-host.h"

#include <stdlib.h>
#include <unistd.h>

/* A time of the stream in ms: the environment's, else the daemon's own. */
static inline int
cl_stream_test_ms(
	const char *name,
	int own)
{
	const char *value;

	value = getenv(name);
	if (value == NULL)
		return own;

	return atoi(value);
}

#define CL_STREAM_CHECK_MS	cl_stream_test_ms("CL_STREAM_TEST_CHECK_MS", 60000)
#define CL_STREAM_REQUEST_MS	cl_stream_test_ms("CL_STREAM_TEST_REQUEST_MS", 10000)
#define CL_STREAM_IDLE_MS	cl_stream_test_ms("CL_STREAM_TEST_IDLE_MS", 300000)
#define CL_STREAM_LIMIT_MS	cl_stream_test_ms("CL_STREAM_TEST_LIMIT_MS", 30000)
#define CL_STREAM_AGAIN_MS	cl_stream_test_ms("CL_STREAM_TEST_AGAIN_MS", 5000)

/* getpeereid, saying another user when CL_STREAM_TEST_UID is set. */
static inline int
cl_stream_test_peereid(
	int descriptor,
	uid_t *euid,
	gid_t *egid)
{
	const char *other;
	int status;

	status = getpeereid(descriptor, euid, egid);
	other = getenv("CL_STREAM_TEST_UID");
	if (status == 0 && other != NULL)
		*euid = *euid + 1U;

	return status;
}

#define getpeereid	cl_stream_test_peereid

#endif
