/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Calendar core's copies (copy.h).
 *
 * A copy is a new event of one's own made from an account's: it has a UID of
 * its own, it names the event it came from, and no line of it names another
 * person, so that putting it into an account later sends nobody anything.
 * Its turns fall at the same moments as the source's.  What it could not
 * keep is told to the caller, and what is written to a file is read back
 * before it is kept.
 */

#include "copy.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

/* The longest path, with its NUL. */
#define COPY_PATH_MAX	2048U

/* The most temporary names tried beside the file of a copy. */
#define COPY_TEMPORARY_MAX	100U

/* A test can read back other bytes than were written. */
#ifdef CE_COPY_TEST_READ
ssize_t CE_COPY_TEST_READ(int fd, void *bytes, size_t length);
#else
#define CE_COPY_TEST_READ	read
#endif

static int copy_temporary(const char *folder, const char *file, char *path, size_t room, int *fd);
static int copy_fill(int fd, const char *text, size_t length);
static int copy_compare(const char *path, const char *text, size_t length);
static int copy_folder_sync(const char *folder);

/*
 * Makes the name of a calendar made here from a wanted one: the spaces around
 * it are taken off, a slash, a control character and a dot at the start
 * become a hyphen, and the name is cut between two characters.  EINVAL says
 * nothing is left, or that it is the memos' folder.
 */
int
ce_copy_name(
	const char *wanted,
	char name[CE_COPY_NAME_MAX + 1U])
{
	const char *from;
	size_t length;
	size_t i;
	unsigned char byte;
	int space;
	int same;

	/* Refuses missing arguments. */
	if (wanted == NULL || name == NULL)
		return EINVAL;
	name[0] = '\0';

	/* The spaces around the name are not part of it. */
	from = wanted;
	for (;;) {
		byte = (unsigned char)from[0];
		space = byte < 0x80U && isspace(byte);
		if (space == 0)
			break;
		from++;
	}
	length = strlen(from);
	while (length > 0U) {
		byte = (unsigned char)from[length - 1U];
		space = byte < 0x80U && isspace(byte);
		if (space == 0)
			break;
		length--;
	}

	/* The name is cut between two characters. */
	if (length > CE_COPY_NAME_MAX) {
		length = CE_COPY_NAME_MAX;
		while (length > 0U && ((unsigned char)from[length] & 0xC0U) == 0x80U)
			length--;
		while (length > 0U && from[length - 1U] == ' ')
			length--;
	}
	if (length == 0U)
		return EINVAL;
	memcpy(name, from, length);
	name[length] = '\0';

	/* A folder cannot take these, and a dot at the start would hide it. */
	for (i = 0; i < length; i++) {
		byte = (unsigned char)name[i];
		if (byte == '/' || byte < 0x20U || byte == 0x7fU)
			name[i] = '-';
	}
	for (i = 0; i < length && name[i] == '.'; i++)
		name[i] = '-';

	/* The memos' folder is no calendar. */
	same = strcasecmp(name, "Memos");
	if (same == 0) {
		name[0] = '\0';
		return EINVAL;
	}

	/* Succeeded: the name can be a calendar's. */
	return 0;
}

/*
 * Writes a copy into a folder under a name that is not there yet: beside it
 * first, synced and read back, then renamed.  A failure leaves only what was
 * there before.
 */
int
ce_copy_write(
	const char *folder,
	const char *file,
	const char *text,
	size_t length)
{
	char path[COPY_PATH_MAX];
	char temporary[COPY_PATH_MAX];
	struct stat found;
	const char *slash;
	int needed;
	int status;
	int error;
	int fd;

	/* Refuses missing arguments and a name that leaves the folder or hides. */
	if (folder == NULL || file == NULL || text == NULL || folder[0] == '\0')
		return EINVAL;
	slash = strchr(file, '/');
	if (file[0] == '\0' || file[0] == '.' || slash != NULL)
		return EINVAL;
	fd = -1;
	needed = snprintf(path, sizeof(path), "%s/%s", folder, file);
	if (needed < 0 || (size_t)needed >= sizeof(path))
		return ENAMETOOLONG;

	/* A file of the name is never written over. */
	status = lstat(path, &found);
	if (status == 0)
		return EEXIST;
	if (errno != ENOENT)
		return errno;

	/* The bytes go beside it first, and are read back. */
	error = copy_temporary(folder, file, temporary, sizeof(temporary), &fd);
	if (error != 0)
		return error;
	error = copy_fill(fd, text, length);
	status = close(fd);
	if (status != 0 && error == 0)
		error = errno;
	if (error == 0)
		error = copy_compare(temporary, text, length);

	/* The name is taken only while it is still free. */
	if (error == 0) {
		status = lstat(path, &found);
		if (status == 0) {
			error = EEXIST;
		} else if (errno != ENOENT) {
			error = errno;
		}
	}
	if (error == 0) {
		status = rename(temporary, path);
		if (status != 0)
			error = errno;
	}
	if (error != 0) {
		(void)unlink(temporary);
		return error;
	}

	/* The new name is on the disk with the folder. */
	error = copy_folder_sync(folder);
	if (error != 0) {
		(void)unlink(path);
		return error;
	}

	/* Succeeded: the copy is kept. */
	return 0;
}

/*
 * Opens a temporary file of its own beside the file of a copy; one left
 * over is never written over.
 */
static int
copy_temporary(
	const char *folder,
	const char *file,
	char *path,
	size_t room,
	int *fd)
{
	unsigned i;
	int needed;
	int opened;

	/* The plain name first, then numbered ones. */
	for (i = 0; i < COPY_TEMPORARY_MAX; i++) {
		if (i == 0U) {
			needed = snprintf(path, room, "%s/.%s.new", folder, file);
		} else {
			needed = snprintf(path, room, "%s/.%s.new.%u", folder, file, i);
		}
		if (needed < 0 || (size_t)needed >= room)
			return ENAMETOOLONG;
		opened = open(path, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW, 0600);
		if (opened >= 0) {
			*fd = opened;
			return 0;
		}
		if (errno != EEXIST)
			return errno;
	}

	/* Every name is taken. */
	return EEXIST;
}

/* Writes the bytes into a file and syncs it. */
static int
copy_fill(
	int fd,
	const char *text,
	size_t length)
{
	ssize_t written;
	size_t done;
	int status;

	/* Writes until everything is in the file. */
	for (done = 0; done < length; done += (size_t)written) {
		written = write(fd, text + done, length - done);
		if (written < 0)
			return errno;
		if (written == 0)
			return EIO;
	}
	status = fsync(fd);
	if (status != 0)
		return errno;

	/* Succeeded: the bytes are on the disk. */
	return 0;
}

/* Tells whether a file holds exactly the bytes; EIO when it does not. */
static int
copy_compare(
	const char *path,
	const char *text,
	size_t length)
{
	char bytes[4096];
	ssize_t got;
	size_t done;
	int error;
	int same;
	int fd;

	/* Reads the file again, as it is on the disk. */
	fd = open(path, O_RDONLY | O_NOFOLLOW);
	if (fd < 0)
		return errno;
	error = 0;
	done = 0;
	for (;;) {
		got = CE_COPY_TEST_READ(fd, bytes, sizeof(bytes));
		if (got < 0) {
			error = errno;
			break;
		}
		if (got == 0)
			break;
		if ((size_t)got > length - done) {
			error = EIO;
			break;
		}
		same = memcmp(bytes, text + done, (size_t)got);
		if (same != 0) {
			error = EIO;
			break;
		}
		done += (size_t)got;
	}
	(void)close(fd);
	if (error != 0)
		return error;
	if (done != length)
		return EIO;

	/* Succeeded: the file holds the copy. */
	return 0;
}

/* Puts a folder's entries on the disk. */
static int
copy_folder_sync(
	const char *folder)
{
	int status;
	int error;
	int fd;

	fd = open(folder, O_RDONLY | O_DIRECTORY);
	if (fd < 0)
		return errno;

	/* A file system that cannot sync a folder says EINVAL. */
	error = 0;
	status = fsync(fd);
	if (status != 0 && errno != EINVAL)
		error = errno;
	(void)close(fd);
	if (error != 0)
		return error;

	/* Succeeded: the folder is on the disk. */
	return 0;
}
