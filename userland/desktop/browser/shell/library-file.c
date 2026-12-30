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
	memcpy(path, folder, length + 1U);
	error = 0;
	slash = path;
	while (error == 0) {
		slash = strchr(slash + 1, '/');
		if (slash == NULL)
			break;
		*slash = '\0';
		error = library_folder_one(path);
		*slash = '/';
	}

	/* Then the folder itself. */
	if (error == 0)
		error = library_folder_one(path);
	free(path);

	return error;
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
		error = errno;
		if (error == EINTR)
			continue;
		if (error != EWOULDBLOCK && error != EAGAIN) {
			close(descriptor);
			return error;
		}
		if (waits >= LIBRARY_LOCK_WAITS) {
			close(descriptor);
			return EBUSY;
		}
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
	used = 0U;
	while (used < size) {
		got = read(descriptor, bytes + used, size - used);
		if (got == 0)
			break;
		if (got < 0 && errno == EINTR)
			continue;
		if (got < 0) {
			error = errno;
			free(bytes);
			close(descriptor);
			return error;
		}
		used += (size_t)got;
	}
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
	int descriptor;
	int status;
	int error;

	/* Opens the file at its end, making it when it is not there. */
	path = library_path(folder, name, "");
	if (path == NULL)
		return ENOMEM;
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
	start = information.st_size;

	/* A last line with no newline (a write cut short) is ended first. */
	last = '\n';
	if (start > 0) {
		got = pread(descriptor, &last, 1U, start - 1);
		if (got != 1) {
			error = EIO;
			if (got < 0)
				error = errno;
			close(descriptor);
			return error;
		}
	}
	joined = NULL;
	bytes = data;
	total = length;
	if (last != '\n') {
		joined = malloc(length + 1U);
		if (joined == NULL) {
			close(descriptor);
			return ENOMEM;
		}
		joined[0] = '\n';
		memcpy(joined + 1, data, length);
		bytes = joined;
		total = length + 1U;
	}

	/* Writes them; a part written is taken back. */
	error = library_write_all(descriptor, bytes, total);
	if (error != 0)
		(void)ftruncate(descriptor, start);
	free(joined);
	status = close(descriptor);
	if (status != 0 && error == 0)
		error = errno;

	return error;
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
	if (error == 0) {
		error = library_write_all(descriptor, data, length);
		if (error == 0) {
			status = fsync(descriptor);
			if (status != 0)
				error = errno;
		}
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

	/* Makes it for the user alone. */
	status = mkdir(folder, LIBRARY_FOLDER_MODE);
	if (status == 0)
		return 0;
	if (errno != EEXIST)
		return errno;

	/* What is there must be a folder. */
	status = stat(folder, &information);
	if (status != 0)
		return errno;
	if (!S_ISDIR(information.st_mode))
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

	used = 0U;
	while (used < length) {
		written = write(descriptor, data + used, length - used);
		if (written < 0 && errno == EINTR)
			continue;
		if (written < 0)
			return errno;
		if (written == 0)
			return EIO;
		used += (size_t)written;
	}

	/* Succeeded: all of it is written. */
	return 0;
}
