/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The deadline and the cancellation of one call into a backend, and the errno
 * a program is shown for a backend's answer (backend.h).
 */

#include "userland/desktop/remotefiles/backend.h"

#include <errno.h>
#include <stdint.h>
#include <string.h>

static int64_t call_now_ms(void);
static int64_t call_after_ms(int64_t now_ms, int64_t wait_ms);

/*
 * Starts a call that ends after timeout_ms.
 *
 * A patience that is not 0 lets rf_call_progress move the end further while
 * bytes keep arriving.
 */
void
rf_call_begin(
	struct rf_call *call,
	atomic_int *given_up,
	int64_t timeout_ms,
	int64_t patience_ms)
{
	int64_t now_ms;

	/* Takes the time the deadline is counted from. */
	now_ms = call_now_ms();

	/* Fills the call, with nothing told by the backend yet. */
	call->deadline_ms = call_after_ms(now_ms, timeout_ms);
	call->patience_ms = patience_ms;
	call->given_up = given_up;
	call->unsure = 0;
	memset(call->detail, 0, sizeof(call->detail));
}

/*
 * Tells a backend whether the call must end now.
 */
int
rf_call_ended(
	const struct rf_call *call)
{
	int given_up;
	int64_t now_ms;

	/* The framework giving the call up is seen before the deadline. */
	if (call->given_up != NULL) {
		/* A flag that is not 0 means the framework no longer waits. */
		given_up = atomic_load(call->given_up);
		if (given_up != 0)
			return ECANCELED;
	}

	/* Ends the call when its time has passed. */
	now_ms = call_now_ms();
	if (now_ms >= call->deadline_ms)
		return ETIMEDOUT;

	/* Succeeded: the call may go on. */
	return 0;
}

/*
 * Moves the end of a call on because bytes arrived.
 */
void
rf_call_progress(
	struct rf_call *call)
{
	int64_t now_ms;
	int64_t moved_ms;

	/* A call without patience keeps the end it was given. */
	if (call->patience_ms == 0)
		return;

	/* The end only ever moves later. */
	now_ms = call_now_ms();
	moved_ms = call_after_ms(now_ms, call->patience_ms);
	if (moved_ms > call->deadline_ms)
		call->deadline_ms = moved_ms;
}

/*
 * Turns a backend's answer into the errno a program sees.
 */
int
rf_error_shown(
	int error)
{
	/* Picks the answer a program may be shown. */
	switch (error) {
	case 0:
	case ENOENT:
	case ENOTDIR:
	case EISDIR:
	case EEXIST:
	case ENOTEMPTY:
	case EINVAL:
	case ENAMETOOLONG:
	case EFBIG:
	case EROFS:
	case EACCES:
	case ENOSPC:
	case EDQUOT:
	case EBUSY:
	case EOPNOTSUPP:
	case ENOTCONN:
	case ETIMEDOUT:
		return error;
	case ELOOP:
		/* The mount has no links, so a loop of them is a name that is not there. */
		return ENOENT;
	case ECANCELED:
		/* A call the framework gave up is one the program waited too long for. */
		return ETIMEDOUT;
	default:
		break;
	}

	/* Anything else, the answers of open among them, is a plain failure. */
	return EIO;
}

/* Reads the monotonic clock in milliseconds. */
static int64_t
call_now_ms(
	void)
{
	struct timespec now;
	int read_clock;
	int64_t now_ms;

	/* Reads the clock that never goes back. */
	read_clock = clock_gettime(CLOCK_MONOTONIC, &now);
	if (read_clock != 0)
		return 0;

	/* Counts in 64 bits, so that a narrow time_t cannot overflow. */
	now_ms = (int64_t)now.tv_sec * 1000;
	now_ms += (int64_t)(now.tv_nsec / 1000000);

	/* Succeeded: the time in milliseconds. */
	return now_ms;
}

/* Adds a wait to a time, stopping at the largest time there is. */
static int64_t
call_after_ms(
	int64_t now_ms,
	int64_t wait_ms)
{
	/* A wait past the end of the range means no end that will be reached. */
	if (wait_ms > INT64_MAX - now_ms)
		return INT64_MAX;

	/* Succeeded: the later time. */
	return now_ms + wait_ms;
}
