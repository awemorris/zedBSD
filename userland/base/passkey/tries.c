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
 */

#include "tries.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

/* The longest path of a count's file, and the bytes of its text (the digit and the line end). */
#define TRIES_PATH_MAX	256U
#define TRIES_TEXT_SIZE	2U

static int tries_open(uid_t uid, int flags, int *descriptor);
static int tries_read(int descriptor, unsigned *tries);
static int tries_write(int descriptor, unsigned tries);

/*
 * Counts a try of an account's PIN before it is looked at, and keeps the
 * count's lock in the descriptor it gives.
 */
int
passkey_tries_begin(
	uid_t uid,
	int *descriptor)
{
	unsigned tries;
	int opened;
	int error;

	/* The directory, root's alone (a new root has none); the open tells whether it is there. */
	(void)mkdir("/var/db", 0755);
	(void)mkdir(PASSKEY_TRIES_DIRECTORY, 0700);

	/* The account's count, made when it is not there, under its lock. */
	error = tries_open(uid, O_RDWR | O_CREAT, &opened);
	if (error != 0)
		return error;

	/* Off when the count is used up or does not read; the value before the read is an off one. */
	tries = PASSKEY_TRIES_MAX;
	error = tries_read(opened, &tries);
	if (error == 0 && tries >= PASSKEY_TRIES_MAX)
		error = EPERM;

	/* One more try, on the disk before the PIN is looked at. */
	if (error == 0)
		error = tries_write(opened, tries + 1U);
	if (error != 0) {
		(void)close(opened);
		return error;
	}

	/* Succeeded: the caller holds the count's lock until passkey_tries_end. */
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

/* Ends a try that nobody judged: the count goes back one, and the lock is let go. */
void
passkey_tries_undo(
	int descriptor)
{
	unsigned tries;
	int error;

	/* The count as the try wrote it; one that cannot be read or written stays as counted, which is the careful side. */
	tries = 0U;
	error = tries_read(descriptor, &tries);
	if (error == 0 && tries > 0U)
		(void)tries_write(descriptor, tries - 1U);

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
