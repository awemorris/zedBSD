/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The files of the browser's library on a POSIX system (see library-file.h).
 * The lock is a flock of the file "lock" in the folder; that file is never
 * removed, since a process waiting for it would then lock another file.  An
 * append is one write without flushing to the disk; a replacement writes a
 * new file, flushes it and renames it over.
 */

#include "shell/library-file.h"

#include <sys/file.h>
#include <sys/stat.h>
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

/* How long one wait for the lock lasts, in ns, and how many waits are made. */
#define LIBRARY_LOCK_WAIT_NS	20000000L
#define LIBRARY_LOCK_WAITS	100U

/* The modes of the folders and the files: the user's alone. */
#define LIBRARY_FOLDER_MODE	0700
#define LIBRARY_FILE_MODE	0600

static char *library_path(const char *folder, const char *name, const char *suffix);
static int library_folder_one(const char *folder);
static int library_write_all(int descriptor, const char *data, size_t length);

/*
 * Reports the time now.
 */
int64_t
library_clock_ms(
	void)
{
	struct timespec now;
	int status;

	/* The system's clock of the calendar. */
	status = clock_gettime(CLOCK_REALTIME, &now);
	if (status != 0)
		return (int64_t)time(NULL) * 1000;

	/* Succeeded: in milliseconds. */
	return (int64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000L;
}

/*
 * Makes the folder of the library and the folders it is in.
 */
int
library_folder_make(
	const char *folder)
{
	char *path;
	char *slash;
	size_t length;
	int error;

	/* The folder itself is the usual case. */
	error = library_folder_one(folder);
	if (error != ENOENT)
		return error;

	/* A folder it is in is missing: makes each in turn from the top. */
	length = strlen(folder);
	path = malloc(length + 1U);
	if (path == NULL)
		return ENOMEM;

	/* Makes each folder of the path, one slash at a time. */
	memcpy(path, folder, length + 1U);
	error = 0;
	slash = path;
	while (error == 0) {
		slash = strchr(slash + 1, '/');
		if (slash == NULL)
			break;

		/* Ends the path at this slash, makes that folder and puts the slash back. */
		*slash = '\0';
		error = library_folder_one(path);
		*slash = '/';
	}

	/* Then the folder itself. */
	if (error == 0)
		error = library_folder_one(path);

	/* The path is no longer needed. */
	free(path);

	/* Reports why the folder could not be made. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Takes the lock of a folder.
 */
int
library_lock(
	const char *folder,
	int *lock)
{
	struct timespec pause;
	char *path;
	unsigned int waits;
	int descriptor;
	int locked;
	int error;

	/* Opens the lock's file, making it when it is not there. */
	path = library_path(folder, "lock", "");
	if (path == NULL)
		return ENOMEM;

	/* Opens the lock's file, making it when it is not there. */
	descriptor = open(path, O_RDWR | O_CREAT | O_CLOEXEC, LIBRARY_FILE_MODE);
	error = errno;
	free(path);
	if (descriptor < 0)
		return error;

	/* Tries for the lock, waiting a little between tries while another holds it. */
	waits = 0U;
	pause.tv_sec = 0;
	pause.tv_nsec = LIBRARY_LOCK_WAIT_NS;
	while (1) {
		locked = flock(descriptor, LOCK_EX | LOCK_NB);
		if (locked == 0)
			break;

		/* An interrupted try is made again. */
		error = errno;
		if (error == EINTR)
			continue;

		/* Any other failure but a held lock ends the taking. */
		if (error != EWOULDBLOCK && error != EAGAIN) {
			close(descriptor);
			return error;
		}

		/* Gives up after the most waits. */
		if (waits >= LIBRARY_LOCK_WAITS) {
			close(descriptor);
			return EBUSY;
		}

		/* Waits a moment and tries again. */
		waits++;
		nanosleep(&pause, NULL);
	}

	/* Succeeded: the lock is held until the descriptor is closed. */
	*lock = descriptor;
	return 0;
}

/*
 * Gives up the lock.
 */
void
library_unlock(
	int lock)
{
	/* Closing the only descriptor of the open file gives up its flock. */
	close(lock);
}

/*
 * Reads a whole file of the folder.
 */
int
library_file_read(
	const char *folder,
	const char *name,
	size_t most,
	char **data,
	size_t *length)
{
	struct stat information;
	char *path;
	char *bytes;
	size_t size;
	size_t used;
	ssize_t got;
	int descriptor;
	int status;
	int error;

	/* Opens the file. */
	path = library_path(folder, name, "");
	if (path == NULL)
		return ENOMEM;

	/* Opens the file to read it. */
	descriptor = open(path, O_RDONLY | O_CLOEXEC);
	error = errno;
	free(path);
	if (descriptor < 0)
		return error;

	/* Refuses a file larger than the caller takes. */
	status = fstat(descriptor, &information);
	if (status != 0) {
		error = errno;
		close(descriptor);
		return error;
	}

	/* Refuses a file too large to be read. */
	if (information.st_size < 0 || (uint64_t)information.st_size > (uint64_t)most) {
		close(descriptor);
		return EFBIG;
	}

	/* Reads it whole, ending it with a NUL. */
	size = (size_t)information.st_size;
	bytes = malloc(size + 1U);
	if (bytes == NULL) {
		close(descriptor);
		return ENOMEM;
	}

	/* Reads the whole file. */
	used = 0U;
	while (used < size) {
		got = read(descriptor, bytes + used, size - used);
		if (got == 0)
			break;

		/* An interrupted read is made again. */
		if (got < 0 && errno == EINTR)
			continue;

		/* A failed read gives nothing. */
		if (got < 0) {
			error = errno;
			free(bytes);
			close(descriptor);
			return error;
		}

		/* Counts what arrived. */
		used += (size_t)got;
	}

	/* Ends the bytes and closes the file. */
	bytes[used] = '\0';
	close(descriptor);

	/* Succeeded: the bytes are the caller's. */
	*data = bytes;
	*length = used;
	return 0;
}

/*
 * Appends bytes to a file of the folder.
 */
int
library_file_append(
	const char *folder,
	const char *name,
	const char *data,
	size_t length)
{
	struct stat information;
	char *path;
	char *joined;
	const char *bytes;
	size_t total;
	ssize_t got;
	off_t start;
	char last;
	int truncated;
	int descriptor;
	int status;
	int error;

	/* Opens the file at its end, making it when it is not there. */
	path = library_path(folder, name, "");
	if (path == NULL)
		return ENOMEM;

	/* Opens the file to add to it, making it when it is not there. */
	descriptor = open(path, O_RDWR | O_APPEND | O_CREAT | O_CLOEXEC, LIBRARY_FILE_MODE);
	error = errno;
	free(path);
	if (descriptor < 0)
		return error;

	/* Where the file ends now. */
	status = fstat(descriptor, &information);
	if (status != 0) {
		error = errno;
		close(descriptor);
		return error;
	}

	/* The size before the write, to which a failed write goes back. */
	start = information.st_size;

	/* A last line with no newline (a write cut short) is ended first. */
	last = '\n';
	if (start > 0) {
		got = pread(descriptor, &last, 1U, start - 1);
		if (got != 1) {
			error = EIO;
			if (got < 0)
				error = errno;

			/* Closes the file that could not be checked. */
			close(descriptor);
			return error;
		}
	}

	/* The bytes given are written as they are, unless a newline must go first. */
	joined = NULL;
	bytes = data;
	total = length;
	if (last != '\n') {
		joined = malloc(length + 1U);
		if (joined == NULL) {
			close(descriptor);
			return ENOMEM;
		}

		/* The newline, then the bytes. */
		joined[0] = '\n';
		memcpy(joined + 1, data, length);
		bytes = joined;
		total = length + 1U;
	}

	/* Writes them; a part written is taken back. */
	error = library_write_all(descriptor, bytes, total);
	if (error != 0) {
		/* A cut that fails too leaves the part written; the error reported is still the write's. */
		truncated = ftruncate(descriptor, start);
		(void)truncated;
	}

	/* Frees the joined bytes and closes the file. */
	free(joined);
	status = close(descriptor);
	if (status != 0 && error == 0)
		error = errno;

	/* Reports why the bytes could not be added. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Replaces a file of the folder.
 */
int
library_file_replace(
	const char *folder,
	const char *name,
	const char *data,
	size_t length)
{
	char *path;
	char *temporary;
	int descriptor;
	int status;
	int error;

	/* The file's name and its new one's. */
	path = library_path(folder, name, "");
	temporary = library_path(folder, name, ".new");
	if (path == NULL || temporary == NULL) {
		free(path);
		free(temporary);
		return ENOMEM;
	}

	/* Writes the new file and flushes it before it is seen under the old name. */
	error = 0;
	descriptor = open(temporary, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, LIBRARY_FILE_MODE);
	if (descriptor < 0)
		error = errno;

	/* Writes the temporary file and makes it durable. */
	if (error == 0) {
		error = library_write_all(descriptor, data, length);
		if (error == 0) {
			status = fsync(descriptor);
			if (status != 0)
				error = errno;
		}

		/* Closes it, keeping the first failure. */
		status = close(descriptor);
		if (status != 0 && error == 0)
			error = errno;
	}

	/* Renames it over the old one. */
	if (error == 0) {
		status = rename(temporary, path);
		if (status != 0)
			error = errno;
	}

	/* The paths are no longer needed. */
	free(path);
	free(temporary);
	if (error != 0)
		return error;

	/*
	 * Flushes the folder's new entry.  The file is replaced already, so a
	 * folder that cannot be flushed is not an error of the replacement.
	 */
	descriptor = open(folder, O_RDONLY | O_CLOEXEC);
	if (descriptor >= 0) {
		(void)fsync(descriptor);
		close(descriptor);
	}

	/* Succeeded: the file holds the new bytes in full. */
	return 0;
}

/* Joins a folder, a name and a suffix into a path the caller frees. */
static char *
library_path(
	const char *folder,
	const char *name,
	const char *suffix)
{
	char *path;
	size_t length;

	/* The folder, a slash, the name, the suffix and the end. */
	length = strlen(folder) + 1U + strlen(name) + strlen(suffix) + 1U;
	path = malloc(length);
	if (path == NULL)
		return NULL;

	/* Writes folder/name and its ending. */
	snprintf(path, length, "%s/%s%s", folder, name, suffix);

	/* Succeeded: the path is the caller's. */
	return path;
}

/* Makes one folder; one that is already there is fine. */
static int
library_folder_one(
	const char *folder)
{
	struct stat information;
	int status;
	int is_folder;

	/* Makes it for the user alone. */
	status = mkdir(folder, LIBRARY_FOLDER_MODE);
	if (status == 0)
		return 0;

	/* A failure other than a name already taken is reported. */
	if (errno != EEXIST)
		return errno;

	/* What is there must be a folder. */
	status = stat(folder, &information);
	if (status != 0)
		return errno;

	/* Refuses a file standing where the folder should be. */
	is_folder = S_ISDIR(information.st_mode);
	if (!is_folder)
		return ENOTDIR;

	/* Succeeded: the folder is there. */
	return 0;
}

/* Writes every byte, going on after a short write or a signal. */
static int
library_write_all(
	int descriptor,
	const char *data,
	size_t length)
{
	size_t used;
	ssize_t written;

	/* Writes until every byte has gone. */
	used = 0U;
	while (used < length) {
		written = write(descriptor, data + used, length - used);
		if (written < 0 && errno == EINTR)
			continue;

		/* Another failure ends the writing. */
		if (written < 0)
			return errno;

		/* A write that takes nothing would go on for ever. */
		if (written == 0)
			return EIO;

		/* Counts what went. */
		used += (size_t)written;
	}

	/* Succeeded: all of it is written. */
	return 0;
}
