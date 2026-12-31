/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Reading /etc/sudoers.
 *
 * A symbolic link is followed, and what is checked (a regular file of root's
 * that no one but root and root's group may write, not larger than 64 KiB) is
 * the open descriptor the text is then read from, so it cannot be changed
 * between the check and the read.  Three failures are kept apart: there is no
 * file, the file is wrong (a name that leads to no file to read among them),
 * and it could not be looked at.  The last one is never taken for one of the
 * others, since a caller can bring it about by giving sudo too few resources.
 */

#include "userland/base/sudo/sudoers.h"

#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <unistd.h>

/*
 * The text of the file while it is read and parsed.  It is static because of
 * its size; sudo has one thread, and nothing keeps it after the parse.  One
 * byte more than the largest file tells a file that is too large.
 */
static char sudoers_text[SUDOERS_FILE_MAX + 1U];

static int sudoers_open_failed(const char *path, int reason, struct sudoers_error *error);
static int sudoers_refuse(struct sudoers_error *error, int result, const char *reason);
static int sudoers_text_read(int descriptor, size_t *length);

/*
 * Opens, checks and reads a file of rules.
 */
int
sudoers_load(
	const char *path,
	struct sudoers *rules,
	struct sudoers_error *error)
{
	struct stat status;
	size_t length;
	int descriptor;
	int result;
	int reason;

	/* The messages of this file name it. */
	error->name = path;
	error->line = 0;
	error->reason[0] = '\0';

	/* Through a link, never waiting on a FIFO. */
	descriptor = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
	if (descriptor < 0) {
		reason = errno;
		result = sudoers_open_failed(path, reason, error);
		return result;
	}

	/* What was opened, not what the name says now. */
	reason = fstat(descriptor, &status);
	if (reason != 0) {
		reason = errno;
		(void)close(descriptor);
		result = sudoers_refuse(error, SUDOERS_UNREADABLE, strerror(reason));
		return result;
	}

	/* A file that is not the rules' is not read. */
	result = sudoers_status(0, &status, error);
	if (result != SUDOERS_GOOD) {
		(void)close(descriptor);
		return result;
	}

	/* The whole of it. */
	reason = sudoers_text_read(descriptor, &length);
	(void)close(descriptor);
	if (reason != 0) {
		result = sudoers_refuse(error, SUDOERS_UNREADABLE, strerror(reason));
		return result;
	}

	/* A file that grew past the limit since the look at it. */
	if (length > SUDOERS_FILE_MAX) {
		result = sudoers_refuse(error, SUDOERS_BROKEN, "the file is larger than 64 KiB");
		return result;
	}

	/* Its grammar. */
	reason = sudoers_parse(sudoers_text, length, path, rules, error);
	if (reason != 0)
		return SUDOERS_BROKEN;

	/* Succeeded: the rules are read. */
	return SUDOERS_GOOD;
}

/*
 * Whether the status of an open file, or of the open that failed, is good.
 */
int
sudoers_status(
	int open_error,
	const struct stat *status,
	struct sudoers_error *error)
{
	int result;
	int regular;

	/* Not on a line of the file. */
	error->line = 0;
	error->reason[0] = '\0';

	/* No file at all. */
	if (open_error == ENOENT)
		return SUDOERS_ABSENT;

	/* Links that lead round are the file's own fault; any other failure to open is not. */
	if (open_error == ELOOP) {
		result = sudoers_refuse(error, SUDOERS_BROKEN, "it has too many symbolic links");
		return result;
	}

	/* Anything else: the file could not be looked at. */
	if (open_error != 0) {
		result = sudoers_refuse(error, SUDOERS_UNREADABLE, strerror(open_error));
		return result;
	}

	/* A regular file. */
	regular = S_ISREG(status->st_mode);
	if (!regular) {
		result = sudoers_refuse(error, SUDOERS_BROKEN, "it is not a regular file");
		return result;
	}

	/* Root's own. */
	if (status->st_uid != (uid_t)SUDOERS_OWNER) {
		result = sudoers_refuse(error, SUDOERS_BROKEN, "it is not owned by root");
		return result;
	}

	/* That not everyone may write. */
	if ((status->st_mode & 002) != 0) {
		result = sudoers_refuse(error, SUDOERS_BROKEN, "everyone may write it");
		return result;
	}

	/* Nor any group but root's. */
	if ((status->st_mode & 020) != 0 && status->st_gid != (gid_t)SUDOERS_GROUP) {
		result = sudoers_refuse(error, SUDOERS_BROKEN, "a group other than root's may write it");
		return result;
	}

	/* Small enough to read whole. */
	if (status->st_size > (off_t)SUDOERS_FILE_MAX) {
		result = sudoers_refuse(error, SUDOERS_BROKEN, "the file is larger than 64 KiB");
		return result;
	}

	/* Succeeded: the file is one to read. */
	return SUDOERS_GOOD;
}

/*
 * The open of the file failed with reason.  A name that is there but leads to
 * no file to read (a link to none, or through a file, a socket, a name too
 * long) is wrong: the built-in rule does not come back.  A lack of resources
 * and the like says nothing about the file, which could not be looked at then.
 */
static int
sudoers_open_failed(
	const char *path,
	int reason,
	struct sudoers_error *error)
{
	struct stat status;
	int looked;
	int failed;
	int result;
	int linked;

	/* The name itself, not what it leads to. */
	looked = 0;
	failed = lstat(path, &status);
	if (failed != 0)
		looked = errno;

	/* No file, or a link to none. */
	if (reason == ENOENT) {
		if (looked != 0 && looked != ENOENT) {
			result = sudoers_refuse(error, SUDOERS_UNREADABLE, strerror(looked));
			return result;
		}

		/* No file at all is not a failure of the file. */
		linked = 0;
		if (looked == 0)
			linked = S_ISLNK(status.st_mode);

		/* A link that leads nowhere is the file's fault. */
		if (linked) {
			result = sudoers_refuse(error, SUDOERS_BROKEN, "it is a link to a file that is not there");
			return result;
		}

		/* No file, and nothing there. */
		return SUDOERS_ABSENT;
	}

	/* What the name leads to cannot be a file of rules. */
	if (looked == 0 &&
	    (reason == ENOTDIR || reason == ENAMETOOLONG || reason == ENXIO || reason == ENODEV || reason == EOPNOTSUPP)) {
		result = sudoers_refuse(error, SUDOERS_BROKEN, strerror(reason));
		return result;
	}

	/* The rest as the failure says. */
	result = sudoers_status(reason, NULL, error);
	return result;
}

/* Keeps why a file is not used and returns result. */
static int
sudoers_refuse(
	struct sudoers_error *error,
	int result,
	const char *reason)
{
	/* The reason; strerror's and this file's own are short. */
	(void)snprintf(error->reason, sizeof(error->reason), "%s", reason);

	/* The kind of failure. */
	return result;
}

/* Reads a descriptor to its end, or to one byte past the limit.  Returns 0, or the errno value. */
static int
sudoers_text_read(
	int descriptor,
	size_t *length)
{
	size_t used;
	ssize_t amount;

	/* Each piece, until the end or a full buffer. */
	used = 0;
	while (used < sizeof(sudoers_text)) {
		amount = read(descriptor, sudoers_text + used, sizeof(sudoers_text) - used);
		if (amount < 0 && errno == EINTR)
			continue;

		/* A failed read is said by its errno value. */
		if (amount < 0)
			return errno;

		/* The end of the file. */
		if (amount == 0)
			break;

		/* The bytes read so far. */
		used += (size_t)amount;
	}

	/* Succeeded: what the file holds. */
	*length = used;
	return 0;
}
