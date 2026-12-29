/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Linux C-library compatibility shims for the Keiland IKVF build.
 *
 * All Linux C libraries receive a hidden sysctlbyname stub that fails with
 * ENOENT.  Non-glibc Linux C libraries (such as musl) additionally receive
 * hidden implementations of close_range, closefrom, arc4random_buf and
 * posix_spawn_file_actions_addclosefrom_np.
 */

#include <sys/sysctl.h>

#include <errno.h>

#ifndef __GLIBC__
#include <stdlib.h>
#include <sys/random.h>
#include <sys/syscall.h>
#include <unistd.h>
#endif

/*
 * Refuses sysctl lookups on Linux, where no zedBSD sysctl tree exists.
 */
__attribute__((visibility("hidden")))
int
sysctlbyname(
	const char *name,
	void *oldp,
	size_t *oldlenp,
	const void *newp,
	size_t newlen)
{
	(void)name;
	(void)oldp;
	(void)oldlenp;
	(void)newp;
	(void)newlen;

	/* Reports that no matching sysctl entry exists on Linux. */
	errno = ENOENT;
	return -1;
}

#ifndef __GLIBC__

/*
 * Closes or marks close-on-exec every file descriptor in [first, last].
 */
__attribute__((visibility("hidden")))
int
close_range(
	unsigned int first,
	unsigned int last,
	int flags)
{
	long status;

	/* Invokes the kernel close_range system call directly. */
	status = syscall(SYS_close_range, first, last, (unsigned int)flags);
	if (status < 0)
		return -1;

	/* Succeeded: the kernel updated the requested descriptor range. */
	return 0;
}

/*
 * Closes every file descriptor greater than or equal to lowfd.
 *
 * Negative starting descriptors are clamped to zero.  Failure of the
 * underlying close_range system call aborts rather than falling back to
 * /proc/self/fd or allowing descriptors to leak to a child process.
 */
__attribute__((visibility("hidden")))
void
closefrom(
	int lowfd)
{
	unsigned int first;
	int status;

	/* Clamps negative starting descriptors to zero before closing. */
	first = 0U;
	if (lowfd > 0)
		first = (unsigned int)lowfd;

	/* Closes every descriptor from first upward; refuses to continue on error. */
	status = close_range(first, ~0U, 0);
	if (status != 0)
		abort();

	/* Succeeded: every descriptor at or above first is closed. */
	return;
}

/*
 * Fills a buffer with cryptographically strong random bytes from getrandom.
 *
 * Short reads and EINTR interruptions are retried until the entire buffer
 * is filled.  Any other failure aborts so callers never observe unseeded
 * memory.
 */
__attribute__((visibility("hidden")))
void
arc4random_buf(
	void *buffer,
	size_t size)
{
	unsigned char *cursor;
	size_t remaining;
	ssize_t filled;

	/* Nothing to fill when the requested length is zero. */
	if (size == 0U)
		return;

	/* Loops over getrandom until every requested byte has been written. */
	cursor = (unsigned char *)buffer;
	remaining = size;
	while (remaining > 0U) {
		/* Requests the remaining random bytes from the kernel pool. */
		filled = getrandom(cursor, remaining, 0U);
		if (filled < 0) {
			if (errno == EINTR)
				continue;
			abort();
		}

		/* Refuses a zero-length reply instead of spinning forever. */
		if (filled == 0)
			abort();

		/* Advances past the bytes written by this call. */
		cursor += (size_t)filled;
		remaining -= (size_t)filled;
	}

	/* Succeeded: the full output buffer holds kernel random bytes. */
	return;
}

/*
 * Marks descriptors from from upward as close-on-exec in the calling process.
 *
 * Because musl's posix_spawn_file_actions_t cannot encode a closefrom
 * action, this applies CLOSE_RANGE_CLOEXEC immediately to the parent
 * descriptor table.  Limitation: any descriptor opened without O_CLOEXEC
 * by another thread between this call and posix_spawn can still be
 * inherited by the child process.
 */
__attribute__((visibility("hidden")))
int
posix_spawn_file_actions_addclosefrom_np(
	posix_spawn_file_actions_t *actions,
	int from)
{
	int status;
	int error;

	/* Refuses a missing action list. */
	if (actions == NULL)
		return EINVAL;

	/* Refuses a negative starting descriptor. */
	if (from < 0)
		return EBADF;

	/* Marks all descriptors from from upward close-on-exec in the parent. */
	status = close_range((unsigned int)from, ~0U, (int)CLOSE_RANGE_CLOEXEC);
	if (status != 0) {
		error = errno;
		return error;
	}

	/* Succeeded: existing descriptors at or above from will close on exec. */
	return 0;
}

#endif
