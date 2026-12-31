/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * passkey's count of the wrong PINs in a row of each account (tries.h).
 * The count is passkey's, so it holds whichever program asks passkey.
 *
 * Each try holds the file's lock from its count to its end, so tries made
 * at once take their turns and no more than PASSKEY_TRIES_MAX are looked
 * at.  A count that cannot be read or written turns the PIN off; the
 * password and the keys still sign in, and they repair a damaged file.
 *
 * An account without a password waits instead: after PASSKEY_TRIES_MAX
 * wrong PINs, one more is looked at every PASSKEY_TRIES_WAIT_S seconds from
 * the last one looked at.  The time is written before the PIN is looked at,
 * so killing the process gives no free tries; a time that is missing, is not
 * a number or is ahead of the clock (from before a restart) starts a whole
 * wait now.
 */

#include "tries.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

/* The longest path of a count's file, and the bytes of its text (the digit and the line end). */
#define TRIES_PATH_MAX	256U
#define TRIES_TEXT_SIZE	2U

/* The room for the text of a time's file: more digits than a number can have, so a longer one is seen. */
#define TRIES_TIME_SIZE	32U

static int tries_open(uid_t uid, int flags, int *descriptor);
static int tries_read(int descriptor, unsigned *tries);
static int tries_write(int descriptor, unsigned tries);
static int tries_wait(uid_t uid);
static int tries_now(unsigned long long *seconds);
static int tries_time_read(uid_t uid, unsigned long long *seconds);
static int tries_time_write(uid_t uid, unsigned long long seconds);

/*
 * Counts a try of an account's PIN before it is looked at, and keeps the
 * count's lock in the descriptor it gives.
 */
int
passkey_tries_begin(
	uid_t uid,
	int waits,
	int *descriptor,
	unsigned *before)
{
	unsigned long long now;
	unsigned tries;
	unsigned counted;
	int opened;
	int error;

	/* The directory, root's alone (a new root has none); the open tells whether it is there. */
	(void)mkdir("/var/db", 0755);
	(void)mkdir(PASSKEY_TRIES_DIRECTORY, 0700);

	/* The account's count, made when it is not there, under its lock. */
	error = tries_open(uid, O_RDWR | O_CREAT, &opened);
	if (error != 0)
		return error;

	/* The count; a damaged one is a used up one, which an account that waits may still try from. */
	tries = PASSKEY_TRIES_MAX;
	error = tries_read(opened, &tries);
	if (error == EPERM && waits) {
		tries = PASSKEY_TRIES_MAX;
		error = 0;
	}

	/* A count used up is off for an account with a password; one without waits for its turn. */
	if (error == 0 && tries >= PASSKEY_TRIES_MAX) {
		if (waits) {
			error = tries_wait(uid);
		} else {
			error = EPERM;
		}
	}

	/* One more try, on the disk before the PIN is looked at; a try after a wait counts no higher. */
	counted = tries + 1U;
	if (tries >= PASSKEY_TRIES_MAX)
		counted = PASSKEY_TRIES_MAX;
	if (error == 0)
		error = tries_write(opened, counted);
	if (error != 0) {
		(void)close(opened);
		return error;
	}

	/* The last free try starts the wait, taken now too; one that cannot be written starts it at the next try. */
	if (waits && tries < PASSKEY_TRIES_MAX && counted == PASSKEY_TRIES_MAX) {
		now = 0U;
		error = tries_now(&now);
		if (error == 0)
			(void)tries_time_write(uid, now);
	}

	/* Succeeded: the caller holds the count's lock until passkey_tries_end. */
	*before = tries;
	*descriptor = opened;
	return 0;
}

/* Ends a try: a good one starts the count again, and the lock is let go. */
void
passkey_tries_end(
	int descriptor,
	int good)
{
	/* A count that cannot be written stays as counted, which is the careful side. */
	if (good)
		(void)tries_write(descriptor, 0U);

	/* The close lets the lock go. */
	(void)close(descriptor);
}

/* Ends a try that nobody judged: the count goes back to what it was, and the lock is let go. */
void
passkey_tries_undo(
	int descriptor,
	unsigned before)
{
	/*
	 * A count that cannot be written stays as counted, which is the careful
	 * side.  The time of the look stays too: a try after a wait that nobody
	 * judged is still the last look.
	 */
	(void)tries_write(descriptor, before);

	/* The close lets the lock go. */
	(void)close(descriptor);
}

/* Starts an account's count again, when it has one. */
void
passkey_tries_clear(
	uid_t uid)
{
	int descriptor;
	int error;

	/* An account with no count has nothing to clear. */
	error = tries_open(uid, O_RDWR, &descriptor);
	if (error != 0)
		return;

	/* None wrong, whatever the file held. */
	(void)tries_write(descriptor, 0U);
	(void)close(descriptor);
}

/* Opens an account's count file and takes its lock; never through a link. */
static int
tries_open(
	uid_t uid,
	int flags,
	int *descriptor)
{
	char path[TRIES_PATH_MAX];
	int opened;
	int locked;
	int error;

	/* The file is named by the user ID. */
	snprintf(path, sizeof(path), "%s/%u", PASSKEY_TRIES_DIRECTORY, (unsigned)uid);
	opened = open(path, flags | O_NOFOLLOW | O_CLOEXEC, 0600);
	if (opened < 0)
		return errno;

	/* Waited for while another try of the account holds it. */
	do {
		locked = flock(opened, LOCK_EX);
	} while (locked != 0 && errno == EINTR);
	if (locked != 0) {
		error = errno;
		(void)close(opened);
		return error;
	}

	/* Succeeded: the descriptor holds the lock until it is closed. */
	*descriptor = opened;
	return 0;
}

/*
 * Reads the count: an empty file is none; anything but a digit up to
 * PASSKEY_TRIES_MAX and a line end is damaged (EPERM).
 */
static int
tries_read(
	int descriptor,
	unsigned *tries)
{
	char text[TRIES_TEXT_SIZE + 1U];
	ssize_t length;

	/* One byte more than a count has, so a longer file is seen. */
	length = pread(descriptor, text, sizeof(text), 0);
	if (length < 0)
		return errno;

	/* A file just made. */
	if (length == 0) {
		*tries = 0U;
		return 0;
	}

	/* A digit and its line end. */
	if (length != (ssize_t)TRIES_TEXT_SIZE || text[1] != '\n')
		return EPERM;
	if (text[0] < '0' || text[0] > '0' + PASSKEY_TRIES_MAX)
		return EPERM;

	/* Succeeded. */
	*tries = (unsigned)(text[0] - '0');
	return 0;
}

/* Writes the count over the file and flushes it, so that it outlives this process and a restart. */
static int
tries_write(
	int descriptor,
	unsigned tries)
{
	char text[TRIES_TEXT_SIZE];
	ssize_t written;
	int status;

	/* The digit and the line end, at the start. */
	text[0] = (char)('0' + tries);
	text[1] = '\n';
	written = pwrite(descriptor, text, sizeof(text), 0);
	if (written < 0)
		return errno;
	if (written != (ssize_t)sizeof(text))
		return EIO;

	/* Nothing of a longer, damaged text is left after it. */
	status = ftruncate(descriptor, (off_t)sizeof(text));
	if (status != 0)
		return errno;

	/* On the disk. */
	status = fsync(descriptor);
	if (status != 0)
		return errno;

	/* Succeeded. */
	return 0;
}

/*
 * Lets an account without a password try once more after its wait, and
 * starts the next wait before the PIN is looked at.  Returns 0 when it may,
 * EPERM when the wait is not over or the look cannot be recorded.
 */
static int
tries_wait(
	uid_t uid)
{
	unsigned long long now;
	unsigned long long last;
	int error;
	int read_error;

	/* The clock the time is kept by. */
	now = 0U;
	error = tries_now(&now);
	if (error != 0)
		return EPERM;

	/* A time that does not read, or is ahead of the clock, starts a whole wait now. */
	last = 0U;
	read_error = tries_time_read(uid, &last);
	if (read_error != 0 || last > now) {
		(void)tries_time_write(uid, now);
		return EPERM;
	}

	/* Not over: the time stays, so that tries during the wait do not make it longer. */
	if (now - last < PASSKEY_TRIES_WAIT_S)
		return EPERM;

	/* Over: the look is on the disk before it is made, or it is not made. */
	error = tries_time_write(uid, now);
	if (error != 0)
		return EPERM;

	/* Succeeded: one try. */
	return 0;
}

/* Gives the monotonic clock in seconds. */
static int
tries_now(
	unsigned long long *seconds)
{
	struct timespec now;
	int status;

	/* The clock that no one can set back; it starts again at a restart. */
	status = clock_gettime(CLOCK_MONOTONIC, &now);
	if (status != 0)
		return errno;

	/* Succeeded: whole seconds. */
	*seconds = (unsigned long long)now.tv_sec;
	return 0;
}

/* Reads the time of an account's last look; anything but one decimal number and a line end is an error. */
static int
tries_time_read(
	uid_t uid,
	unsigned long long *seconds)
{
	char path[TRIES_PATH_MAX];
	char text[TRIES_TIME_SIZE];
	char *end;
	unsigned long long value;
	ssize_t length;
	int descriptor;
	int error;

	/* The file, never through a link. */
	snprintf(path, sizeof(path), "%s/%u.wait", PASSKEY_TRIES_DIRECTORY, (unsigned)uid);
	descriptor = open(path, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
	if (descriptor < 0)
		return errno;

	/* Its text. */
	length = pread(descriptor, text, sizeof(text) - 1U, 0);
	error = 0;
	if (length < 0)
		error = errno;
	(void)close(descriptor);
	if (error != 0)
		return error;

	/* A digit first (no sign, no space) and the line end last. */
	if (length < 2 || text[0] < '0' || text[0] > '9' || text[length - 1] != '\n')
		return EPERM;
	text[length] = '\0';

	/* A number that fits, with nothing after it but the line end. */
	errno = 0;
	value = strtoull(text, &end, 10);
	if (errno != 0 || end != text + length - 1)
		return EPERM;

	/* Succeeded: the time. */
	*seconds = value;
	return 0;
}

/* Writes the time of an account's last look and flushes it, so that it outlives this process. */
static int
tries_time_write(
	uid_t uid,
	unsigned long long seconds)
{
	char path[TRIES_PATH_MAX];
	char text[TRIES_TIME_SIZE];
	ssize_t written;
	int descriptor;
	int length;
	int status;
	int error;

	/* The file, made when it is not there, never through a link. */
	snprintf(path, sizeof(path), "%s/%u.wait", PASSKEY_TRIES_DIRECTORY, (unsigned)uid);
	descriptor = open(path, O_WRONLY | O_CREAT | O_NOFOLLOW | O_CLOEXEC, 0600);
	if (descriptor < 0)
		return errno;

	/* The number and the line end, over what was there. */
	length = snprintf(text, sizeof(text), "%llu\n", seconds);
	error = 0;
	written = pwrite(descriptor, text, (size_t)length, 0);
	if (written != (ssize_t)length)
		error = EIO;

	/* Nothing of a longer text is left after it, and it is on the disk. */
	if (error == 0) {
		status = ftruncate(descriptor, (off_t)length);
		if (status != 0)
			error = errno;
	}
	if (error == 0) {
		status = fsync(descriptor);
		if (status != 0)
			error = errno;
	}
	(void)close(descriptor);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}
