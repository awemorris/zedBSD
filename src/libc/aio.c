/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Implements POSIX asynchronous input and output.
 *
 * zedBSD completes every request synchronously: POSIX lets a request be
 * finished by the time the function that submitted it returns, so the
 * submitting function does the transfer and then announces the completion.
 *
 * A completion is announced as the request's sigevent says.  SIGEV_SIGNAL
 * queues the signal to the calling process with the code SI_ASYNCIO, which
 * the kernel gives only to a process that signals itself.  SIGEV_THREAD runs
 * the notification function in a new thread made by the shared SIGEV_THREAD
 * service; that thread starts with the signal mask of the thread that made
 * it, except that the service's reserved signal stays blocked.
 */

#include "syscall.h"
#include "sigev-thread.h"

#include <uapi/signal.h>
#include <uapi/syscall.h>
#include <aio.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdint.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

/* Forward declarations. */
static int aio_event_valid(const struct sigevent *event);
static int aio_submit(struct aiocb *control, int writing, int notify);
static void aio_notify(const struct sigevent *event);
static void aio_record_failure(struct aiocb *control, int error);

/*
 * Implements the aio read operation.
 */
int
aio_read(
	struct aiocb *control)
{
	int submitted;

	/* Reads at the request's offset and announces the completion. */
	submitted = aio_submit(control, 0, 1);

	/* Returns the computed result. */
	return submitted;
}

/*
 * Implements the aio write operation.
 */
int
aio_write(
	struct aiocb *control)
{
	int submitted;

	/* Writes at the request's offset and announces the completion. */
	submitted = aio_submit(control, 1, 1);

	/* Returns the computed result. */
	return submitted;
}

/*
 * Implements the aio error operation.
 */
int
aio_error(
	const struct aiocb *control)
{
	/* A request that was never submitted has no status. */
	if (control == NULL || !control->__aio_submitted)
		return EINVAL;

	/* Returns the status the completed request recorded. */
	return control->__aio_error;
}

/*
 * Implements the aio return operation.
 */
ssize_t
aio_return(
	struct aiocb *control)
{
	/* Handles the control availability. */
	if (control == NULL || !control->__aio_submitted ||
	    control->__aio_returned) {
		errno = EINVAL;

		/* Reports operation failure. */
		return -1;
	}

	/* Marks the result as taken. */
	control->__aio_returned = 1;

	/* Hands a failed request's error to the caller. */
	if (control->__aio_error != 0) {
		errno = control->__aio_error;

		/* Reports operation failure. */
		return -1;
	}

	/* Returns the computed result. */
	return control->__aio_result;
}

/*
 * Implements the aio cancel operation.
 */
int
aio_cancel(
	int descriptor,
	struct aiocb *control)
{
	/* Handles the control availability. */
	if (control != NULL && control->aio_fildes != descriptor) {
		errno = EINVAL;

		/* Reports operation failure. */
		return -1;
	}

	/* Every request has completed already. */
	return AIO_ALLDONE;
}

/*
 * Implements the aio suspend operation.
 */
int
aio_suspend(
	const struct aiocb *const controls[],
	int count,
	const struct timespec *timeout)
{
	int index;
	int slept;

	/* Handles the controls availability. */
	if (controls == NULL || count < 0 ||
	    (timeout != NULL &&
	     (timeout->tv_sec < 0 || timeout->tv_nsec < 0 ||
	      timeout->tv_nsec >= 1000000000L))) {
		errno = EINVAL;

		/* Reports operation failure. */
		return -1;
	}

	/* Looks for a request that has completed. */
	for (index = 0; index < count; index++) {
		/* A submitted request has completed already. */
		if (controls[index] != NULL && controls[index]->__aio_submitted)
			return 0;
	}

	/* Nothing completed, so waits out the timeout. */
	if (timeout != NULL) {
		slept = nanosleep(timeout, NULL);
		if (slept != 0)
			return -1;
	}

	/* Nothing completed within the time. */
	errno = EAGAIN;

	/* Reports operation failure. */
	return -1;
}

/*
 * Implements the aio fsync operation.
 */
int
aio_fsync(
	int operation,
	struct aiocb *control)
{
	int result;
	int valid;

	/* Handles the control availability. */
	if (control == NULL || (operation != O_SYNC && operation != O_DSYNC)) {
		errno = EINVAL;

		/* Reports operation failure. */
		return -1;
	}

	/* Refuses a notification the request cannot be announced with. */
	valid = aio_event_valid(&control->aio_sigevent);
	if (!valid) {
		errno = EINVAL;

		/* Reports operation failure. */
		return -1;
	}

	/* Synchronizes the file. */
	control->__aio_submitted = 1;
	control->__aio_returned = 0;
	if (operation == O_DSYNC)
		result = fdatasync(control->aio_fildes);
	else
		result = fsync(control->aio_fildes);

	/* Records how it went. */
	control->__aio_result = result;
	control->__aio_error = 0;
	if (result < 0)
		control->__aio_error = errno;

	/* Announces the completion. */
	aio_notify(&control->aio_sigevent);

	/* Reports successful completion. */
	return 0;
}

/*
 * Implements the lio listio operation.
 *
 * Each request is submitted as aio_read or aio_write would submit it, so it
 * is announced with its own sigevent.  With LIO_NOWAIT the event given to the
 * call is announced when every request has completed, which here is after the
 * last one.  With LIO_WAIT that event is ignored.
 */
int
lio_listio(
	int mode,
	struct aiocb *restrict const controls[restrict],
	int count,
	struct sigevent *restrict event)
{
	struct aiocb *control;
	int index;
	int failed;
	int error;
	int valid;
	int submitted;

	/* Handles the controls availability. */
	if ((mode != LIO_WAIT && mode != LIO_NOWAIT) || count < 0 ||
	    (count != 0 && controls == NULL)) {
		errno = EINVAL;

		/* Reports operation failure. */
		return -1;
	}

	/*
	 * Refuses an event that cannot be announced before any request starts,
	 * because only EAGAIN, EINTR and EIO leave started requests behind.
	 */
	if (mode == LIO_NOWAIT && event != NULL) {
		valid = aio_event_valid(event);
		if (!valid) {
			errno = EINVAL;

			/* Reports operation failure. */
			return -1;
		}
	}

	/* Submits each request in the list. */
	failed = 0;
	for (index = 0; index < count; index++) {
		control = controls[index];

		/* A null entry and LIO_NOP have nothing to do. */
		if (control == NULL || control->aio_lio_opcode == LIO_NOP)
			continue;

		/* Reads or writes, or marks an unknown operation as failed. */
		if (control->aio_lio_opcode == LIO_READ ||
		    control->aio_lio_opcode == LIO_WRITE) {
			submitted = aio_submit(control,
					       control->aio_lio_opcode == LIO_WRITE,
					       1);
			if (submitted != 0) {
				/* The request was refused: records why. */
				error = errno;
				aio_record_failure(control, error);
				failed = 1;
			} else if (mode == LIO_WAIT && control->__aio_error != 0) {
				/* LIO_WAIT reports a transfer that failed. */
				failed = 1;
			}
		} else {
			aio_record_failure(control, EINVAL);
			failed = 1;
		}
	}

	/* Announces that every request has completed. */
	if (mode == LIO_NOWAIT && event != NULL)
		aio_notify(event);

	/* Reports that some request did not complete successfully. */
	if (failed) {
		errno = EIO;

		/* Reports operation failure. */
		return -1;
	}

	/* Reports successful completion. */
	return 0;
}

/*
 * Tells whether a sigevent can be announced.
 *
 * POSIX does not say what an invalid sigevent does.  A notification dropped
 * silently would be worse than an error, so it is refused when the request is
 * submitted.
 */
static int
aio_event_valid(
	const struct sigevent *event)
{
	/* SIGEV_NONE announces nothing. */
	if (event->sigev_notify == SIGEV_NONE)
		return 1;

	/* SIGEV_SIGNAL needs a real signal number. */
	if (event->sigev_notify == SIGEV_SIGNAL) {
		if (event->sigev_signo >= 1 && event->sigev_signo <= SIGRTMAX)
			return 1;

		/* The signal number is out of range. */
		return 0;
	}

	/* SIGEV_THREAD needs a function to run. */
	if (event->sigev_notify == SIGEV_THREAD) {
		if (event->sigev_notify_function != NULL)
			return 1;

		/* There is no function to run. */
		return 0;
	}

	/* Any other notification type is unknown. */
	return 0;
}

/*
 * Transfers one request and announces its completion.
 *
 * Returns -1 with errno set when the request itself is invalid; a transfer
 * that fails is a completed request with an error, which aio_error reports.
 */
static int
aio_submit(
	struct aiocb *control,
	int writing,
	int notify)
{
	ssize_t result;
	int valid;

	/* Handles the control availability. */
	if (control == NULL || control->aio_reqprio != 0 ||
	    (control->aio_nbytes != 0 && control->aio_buf == NULL)) {
		errno = EINVAL;

		/* Reports operation failure. */
		return -1;
	}

	/* Refuses a notification the request cannot be announced with. */
	valid = aio_event_valid(&control->aio_sigevent);
	if (!valid) {
		errno = EINVAL;

		/* Reports operation failure. */
		return -1;
	}

	/* Transfers the data. */
	control->__aio_submitted = 1;
	control->__aio_returned = 0;
	if (writing) {
		result = pwrite(control->aio_fildes,
				(const void *)control->aio_buf,
				control->aio_nbytes, control->aio_offset);
	} else {
		result = pread(control->aio_fildes, (void *)control->aio_buf,
			       control->aio_nbytes, control->aio_offset);
	}

	/* Records how the transfer went. */
	control->__aio_result = result;
	control->__aio_error = 0;
	if (result < 0)
		control->__aio_error = errno;

	/* Announces the completion when the caller asked for it. */
	if (notify)
		aio_notify(&control->aio_sigevent);

	/* Reports successful completion. */
	return 0;
}

/*
 * Announces a completion as the sigevent says.
 *
 * The transfer finished before this runs, so a SIGEV_THREAD notification
 * whose thread cannot be made is lost: there is no caller left to tell.
 */
static void
aio_notify(
	const struct sigevent *event)
{
	uint64_t raw;
	int error;

	/* SIGEV_SIGNAL queues the signal with the code SI_ASYNCIO. */
	if (event->sigev_notify == SIGEV_SIGNAL) {
		raw = 0;
		memcpy(&raw, &event->sigev_value, sizeof(raw));
		(void)__syscall6(KERN_SYS_sigqueue, (uintptr_t)getpid(),
				 (uintptr_t)event->sigev_signo, (uintptr_t)raw,
				 KERN_SIGQUEUE_ASYNCIO, 0, 0);
		return;
	}

	/* SIGEV_THREAD runs the function in a new thread. */
	if (event->sigev_notify == SIGEV_THREAD) {
		error = __libc_sigev_start_thread(event->sigev_notify_function,
						  event->sigev_value,
						  event->sigev_notify_attributes);
		(void)error;
	}
}

/*
 * Records that a request failed without being transferred.
 *
 * The request then reads as submitted and completed with the error, so
 * aio_error and aio_return report it like any other failed request.
 */
static void
aio_record_failure(
	struct aiocb *control,
	int error)
{
	/* Marks the request submitted, completed and failed. */
	control->__aio_submitted = 1;
	control->__aio_returned = 0;
	control->__aio_result = -1;
	control->__aio_error = error;
}
