/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The system's time zone (machine/time-zone.c): reads /etc/timezone,
 * /var/db/zoneinfo, or the zoneinfo/ suffix of the /etc/localtime symlink
 * in that order, taking the first valid Olson name.  POSIX across every
 * operating system, called on the compositor's machine thread.
 */

#include "userland/desktop/wayland/backend/backend-private.h"

#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* Default system paths for the time zone configuration. */
#define TZ_PATH_TIMEZONE	"/etc/timezone"
#define TZ_PATH_ZONEINFO	"/var/db/zoneinfo"
#define TZ_PATH_LOCALTIME	"/etc/localtime"

/* Maximum bytes read from a text time zone file, and readlink buffer size. */
#define TZ_READ_MAX		256U
#define TZ_LINK_MAX		1024U

static int tz_valid(const char *name);
static int tz_read_file(const char *path, char *out, size_t out_size);
static int tz_read_symlink(const char *path, char *out, size_t out_size);
static int tz_copy_result(const char *candidate, char *name, size_t size);

/*
 * Reads the system's time zone into name (size bytes with its NUL).
 * Returns 0 (empty name when none is set), EINVAL, or ERANGE.
 */
int
kl_backend_time_zone_read(
	char *name,
	size_t size)
{
	int error;

	/* Reads from the standard system paths. */
	error = kl_backend_time_zone_from(TZ_PATH_TIMEZONE,
					  TZ_PATH_ZONEINFO,
					  TZ_PATH_LOCALTIME,
					  name,
					  size);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Reads the system's time zone from explicit paths into name (size bytes
 * with its NUL).  Returns 0 (empty name when none is valid), EINVAL, or
 * ERANGE.
 */
int
kl_backend_time_zone_from(
	const char *timezone_path,
	const char *zoneinfo_path,
	const char *localtime_path,
	char *name,
	size_t size)
{
	char candidate[KL_BACKEND_TIME_ZONE];
	int found;
	int error;

	/* Requires a destination buffer of at least one byte. */
	if (name == NULL || size == 0U)
		return EINVAL;

	/* Leaves an empty name when no source yields a valid zone. */
	name[0] = '\0';

	/* First choice: the first line of /etc/timezone. */
	found = tz_read_file(timezone_path, candidate, sizeof(candidate));
	if (found) {
		error = tz_copy_result(candidate, name, size);
		return error;
	}

	/* Second choice: the first line of /var/db/zoneinfo. */
	found = tz_read_file(zoneinfo_path, candidate, sizeof(candidate));
	if (found) {
		error = tz_copy_result(candidate, name, size);
		return error;
	}

	/* Third choice: the zoneinfo/ suffix of the /etc/localtime symlink. */
	found = tz_read_symlink(localtime_path, candidate, sizeof(candidate));
	if (found) {
		error = tz_copy_result(candidate, name, size);
		return error;
	}

	/* None of the sources held a valid time zone name. */
	return 0;
}

/* Copies a validated zone name into the caller's buffer if it fits. */
static int
tz_copy_result(
	const char *candidate,
	char *name,
	size_t size)
{
	size_t length;

	/* Checks that the name and its NUL fit in the caller's buffer. */
	length = strlen(candidate);
	if (length + 1U > size)
		return ERANGE;

	/* Copies the zone name. */
	memcpy(name, candidate, length + 1U);
	return 0;
}

/* Reads the first line of a regular file and checks it against the Olson rule. */
static int
tz_read_file(
	const char *path,
	char *out,
	size_t out_size)
{
	char buffer[TZ_READ_MAX];
	struct stat file_status;
	size_t total;
	size_t line_length;
	size_t index;
	ssize_t got;
	int descriptor;
	int status;
	int valid;

	/* Skips a source with no path. */
	if (path == NULL)
		return 0;

	/* Opens nonblocking so a FIFO never stalls, and checks for a regular file. */
	descriptor = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
	if (descriptor < 0)
		return 0;
	status = fstat(descriptor, &file_status);
	if (status != 0 || !S_ISREG(file_status.st_mode)) {
		(void)close(descriptor);
		return 0;
	}

	/* Reads at most TZ_READ_MAX bytes from the file. */
	total = 0U;
	while (total < TZ_READ_MAX) {
		got = read(descriptor, buffer + total, TZ_READ_MAX - total);
		if (got < 0) {
			if (errno == EINTR)
				continue;
			(void)close(descriptor);
			return 0;
		}
		if (got == 0)
			break;
		total += (size_t)got;
	}
	(void)close(descriptor);

	/* Finds the end of the first line. */
	line_length = 0U;
	while (line_length < total && buffer[line_length] != '\n')
		line_length++;

	/* Rejects embedded NUL bytes on the first line. */
	for (index = 0U; index < line_length; index++) {
		if (buffer[index] == '\0')
			return 0;
	}

	/* Strips a trailing carriage return if present. */
	if (line_length > 0U && buffer[line_length - 1U] == '\r')
		line_length--;

	/* Rejects lines that do not fit in out. */
	if (line_length >= out_size)
		return 0;

	/* Copies the candidate name and checks the Olson name rules. */
	memcpy(out, buffer, line_length);
	out[line_length] = '\0';
	valid = tz_valid(out);
	if (!valid) {
		out[0] = '\0';
		return 0;
	}

	/* Valid zone name found. */
	return 1;
}

/* Reads a symlink target and extracts a valid zone name after zoneinfo/. */
static int
tz_read_symlink(
	const char *path,
	char *out,
	size_t out_size)
{
	char target[TZ_LINK_MAX];
	const char *suffix;
	const char *found;
	ssize_t got;
	size_t length;
	int valid;

	/* Skips a source with no path. */
	if (path == NULL)
		return 0;

	/* Reads the symlink target; non-symlinks and overlong targets are ignored. */
	got = readlink(path, target, sizeof(target));
	if (got <= 0 || (size_t)got >= sizeof(target))
		return 0;
	target[got] = '\0';

	/* Extracts the portion after a zoneinfo/ directory component. */
	suffix = NULL;
	if (strncmp(target, "zoneinfo/", 9U) == 0) {
		suffix = target + 9U;
	} else {
		found = strstr(target, "/zoneinfo/");
		if (found != NULL)
			suffix = found + 10U;
	}
	if (suffix == NULL)
		return 0;

	/* Validates length and content against the Olson name rules. */
	length = strlen(suffix);
	if (length >= out_size)
		return 0;
	valid = tz_valid(suffix);
	if (!valid)
		return 0;

	/* Copies the validated zone name. */
	memcpy(out, suffix, length + 1U);
	return 1;
}

/* Reports whether a name is a valid Olson time zone name (1 to 64 bytes). */
static int
tz_valid(
	const char *name)
{
	size_t length;
	size_t index;
	char character;

	/* One byte at least, and at most KL_BACKEND_TIME_ZONE - 1 bytes. */
	length = strlen(name);
	if (length == 0U || length >= KL_BACKEND_TIME_ZONE)
		return 0;

	/* Not an absolute path, and not an option. */
	if (name[0] == '/' || name[0] == '-')
		return 0;

	/* Each byte must be a letter, a digit, or one of the four allowed marks. */
	for (index = 0U; index < length; index++) {
		character = name[index];
		if (character >= 'a' && character <= 'z')
			continue;
		if (character >= 'A' && character <= 'Z')
			continue;
		if (character >= '0' && character <= '9')
			continue;
		if (character == '/' || character == '_' || character == '+' || character == '-')
			continue;

		/* A byte the name may not hold. */
		return 0;
	}

	/* No parent directory step. */
	if (strstr(name, "..") != NULL)
		return 0;

	/* No empty component. */
	if (strstr(name, "//") != NULL)
		return 0;

	/* Valid Olson name. */
	return 1;
}
