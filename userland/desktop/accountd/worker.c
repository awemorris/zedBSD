/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * accountd's network worker (worker.h).
 *
 * The daemon does not yet speak to any service: every job ends with the
 * result "failed".
 */

#include "worker.h"
#include "protocol.h"

#include <errno.h>
#include <stddef.h>
#include <sys/socket.h>

#include <keiland/keiland_online_account.h>

/* The room of a result frame that carries the result alone. */
#define AC_RESULT_ROOM	(ACP_HEADER_SIZE + ACP_ITEM_HEADER_SIZE + 4U)

static int send_all(int job, const unsigned char *bytes, size_t length);

/*
 * Does one job and answers over the job's socket.
 */
int
ac_worker_run(
	int job)
{
	struct acp_writer writer;
	unsigned char frame[AC_RESULT_ROOM];
	size_t length;
	int error;

	/* The result alone. */
	acp_begin(&writer, frame, sizeof(frame), ACP_OP_JOB_RESULT, 0);
	acp_put_u32(&writer, ACP_TAG_RESULT, KL_ONLINE_FAILED);
	length = acp_end(&writer);
	if (length == 0)
		return 1;

	/* A store that closed the socket cancelled the job. */
	error = send_all(job, frame, length);
	if (error != 0)
		return 1;

	/* Succeeded: the store has the result. */
	return 0;
}

/* Sends a whole frame over the job's socket. */
static int
send_all(
	int job,
	const unsigned char *bytes,
	size_t length)
{
	size_t done;
	ssize_t sent;

	/* As much as the socket takes each time. */
	done = 0;
	while (done < length) {
		sent = send(job, bytes + done, length - done, MSG_NOSIGNAL);
		if (sent < 0) {
			if (errno == EINTR)
				continue;
			return errno;
		}
		done += (size_t)sent;
	}

	/* Succeeded. */
	return 0;
}
