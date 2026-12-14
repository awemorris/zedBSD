/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * getlogin and getlogin_r: the name of the user logged in on this terminal.
 *
 * The name is looked up in the user accounting database by the terminal of
 * the process: the first of the descriptors 0, 1 and 2 that is a terminal
 * gives the name of the line, and the last user record of that line gives
 * the name.  The database is read with a descriptor of its own, so the
 * position that getutxent keeps is not disturbed.
 */

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <string.h>
#include <unistd.h>
#include <utmpx.h>

/*
 * The name that getlogin returns.
 *
 * It is not per thread: the specification lets getlogin be not thread-safe,
 * and getlogin_r is the interface for callers that need to be.  It is
 * overwritten by each successful call.
 */
static char login_name[UT_NAMESIZE + 1];

static int find_terminal_line(char *path, size_t size);
static int find_login_name(const char *line, char *name);
static int getlogin_find(char *name, size_t size);

/*
 * Returns the login name of the terminal of the process.
 *
 * The result is a static string that the next call overwrites, or NULL with
 * errno set when no login name is known.
 */
char *
getlogin(
	void)
{
	int error;

	/* Looks the name up. */
	error = getlogin_find(login_name, sizeof(login_name));
	if (error != 0) {
		errno = error;
		return NULL;
	}

	/* Succeeded: the login name. */
	return login_name;
}

/*
 * Copies the login name of the terminal of the process into a buffer.
 *
 * It returns 0, or the error number: EINVAL for a null buffer, ENOTTY when
 * none of the descriptors 0, 1 and 2 is a terminal, ENOENT when the
 * database has no user on the terminal and ERANGE when the buffer is small.
 */
int
getlogin_r(
	char *name,
	size_t size)
{
	int error;

	/* Refuses a missing buffer. */
	if (name == NULL)
		return EINVAL;

	/* Looks the name up. */
	error = getlogin_find(name, size);
	if (error != 0)
		return error;

	/* Succeeded: the name is in the buffer. */
	return 0;
}

/*
 * Finds the terminal of the process among the descriptors 0, 1 and 2.
 *
 * It stores the name of the first one that is a terminal in path and returns
 * 0, or returns ENOTTY.
 */
static int
find_terminal_line(
	char *path,
	size_t size)
{
	int descriptor;
	int error;

	/* Asks each standard descriptor for the name of its terminal. */
	for (descriptor = 0;
	     descriptor <= 2;
	     descriptor++) {
		error = ttyname_r(descriptor, path, size);
		if (error == 0)
			return 0;
	}

	/* None of them is a terminal. */
	return ENOTTY;
}

/*
 * Reads the database and copies the user of the last record on a line.
 *
 * Only USER_PROCESS records count.  The last one wins, so that an old record
 * that was never marked dead does not hide a newer login.  It returns 0, or
 * the error number: ENOENT when there is no such record.
 */
static int
find_login_name(
	const char *line,
	char *name)
{
	struct utmpx record;
	off_t offset;
	ssize_t count;
	int descriptor;
	int found;
	int different;
	int error;

	/* Opens the database with a descriptor that is private to this call. */
	descriptor = open(_PATH_UTMP, O_RDONLY | O_CLOEXEC);
	if (descriptor < 0)
		return errno;

	/* Reads every record and keeps the user of the last one on the line. */
	offset = 0;
	found = 0;
	error = 0;
	count = pread(descriptor, &record, sizeof(record), offset);
	while (count == (ssize_t)sizeof(record)) {
		if (record.ut_type == USER_PROCESS) {
			different = strncmp(record.ut_line, line, UT_LINESIZE);
			if (different == 0) {
				memcpy(name, record.ut_user, UT_NAMESIZE);
				name[UT_NAMESIZE] = '\0';
				found = 1;
			}
		}

		/* Moves on to the next record. */
		offset += (off_t)sizeof(record);
		count = pread(descriptor, &record, sizeof(record), offset);
	}

	/* A read that failed or stopped inside a record is an input/output error. */
	if (count != 0) {
		error = EIO;
	}

	/* The database is no longer needed. */
	close(descriptor);

	/* The database could not be read through. */
	if (error != 0)
		return error;

	/* No user is logged in on the line, or the name is empty. */
	if (found == 0 || name[0] == '\0')
		return ENOENT;

	/* Succeeded: the user of the line is in name. */
	return 0;
}

/*
 * Looks up the login name of the terminal and copies it into a buffer.
 *
 * It returns 0, or an error number as getlogin_r describes.
 */
static int
getlogin_find(
	char *name,
	size_t size)
{
	char path[PATH_MAX];
	char user[UT_NAMESIZE + 1];
	const char *line;
	const char *slash;
	size_t length;
	int error;

	/* Finds the terminal of the process. */
	error = find_terminal_line(path, sizeof(path));
	if (error != 0)
		return error;

	/* The line name is what follows the last slash, as the writers store it. */
	line = path;
	slash = strrchr(path, '/');
	if (slash != NULL) {
		line = slash + 1;
	}

	/* Looks the line up in the database. */
	error = find_login_name(line, user);
	if (error != 0)
		return error;

	/* The name must fit the buffer, with its terminator. */
	length = strnlen(user, UT_NAMESIZE);
	if (length + 1 > size)
		return ERANGE;

	/* Copies the name. */
	memcpy(name, user, length);
	name[length] = '\0';

	/* Succeeded: the login name is in the buffer. */
	return 0;
}
