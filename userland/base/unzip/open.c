/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Opens an archive named by a path for the unzip command: the source that
 * reads its descriptor, and the messages for what unzip_load reports.
 */

#include "userland/base/unzip/unzip.h"

#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* The descriptor behind an archive that was opened from a path. */
struct open_file {
	int fd;
};

static int report_load(const char *path, int result);
static int read_descriptor(void *context, void *buffer, size_t size, off_t position);
static int unzip_read_at(int fd, void *buffer, size_t size, off_t position);

/*
 * Opens an archive and reads its central directory.
 *
 * Returns an exit status; on success the archive must be closed with
 * unzip_close.  A message has been written when it is not success.
 */
int
unzip_open(
	struct unzip_archive *archive,
	const char *path)
{
	struct open_file *file;
	struct stat status;
	int descriptor;
	int result;
	int error;

	/* Starts with nothing held, so that unzip_close is safe on every way out. */
	memset(archive, 0, sizeof(*archive));

	/* Opens the file without waiting for a FIFO's writer. */
	descriptor = open(path, O_RDONLY | O_NONBLOCK);
	if (descriptor < 0) {
		unzip_report(path, strerror(errno));
		return UNZIP_NO_ARCHIVE;
	}

	/* Keeps the descriptor where unzip_close finds it. */
	file = malloc(sizeof(*file));
	if (file == NULL) {
		unzip_report(path, "out of memory");
		(void)close(descriptor);
		return UNZIP_FAILED;
	}
	file->fd = descriptor;
	archive->source = read_descriptor;
	archive->context = file;

	/* Only a regular file has a fixed length and can be read at any place. */
	error = fstat(file->fd, &status);
	if (error != 0) {
		unzip_report(path, strerror(errno));
		return UNZIP_NO_ARCHIVE;
	}

	/* Refuses a directory, a device or a pipe. */
	if (!S_ISREG(status.st_mode)) {
		unzip_report(path, "not a regular file");
		return UNZIP_NO_ARCHIVE;
	}
	archive->length = status.st_size;

	/* Reads the central directory and says why when it cannot be. */
	result = unzip_load(archive);
	if (result != UNZIP_LOAD_OK) {
		error = report_load(path, result);
		return error;
	}

	/* Succeeded: the entries are ready, their names still unconverted. */
	return UNZIP_SUCCESS;
}

/*
 * Releases everything an archive opened by unzip_open holds.
 */
void
unzip_close(
	struct unzip_archive *archive)
{
	struct open_file *file;

	/* The names, the entries and the directory copy. */
	unzip_unload(archive);

	/* The descriptor and the place it was kept. */
	file = archive->context;
	if (file != NULL) {
		(void)close(file->fd);
		free(file);
	}

	memset(archive, 0, sizeof(*archive));
}

/* Writes the message for what unzip_load reported; returns the exit status. */
static int
report_load(
	const char *path,
	int result)
{
	/* Each failure of unzip_load has its words and its status. */
	switch (result) {
	case UNZIP_LOAD_SPLIT:
		unzip_report(path, "a split archive is not supported");
		break;
	case UNZIP_LOAD_LARGE:
		unzip_report(path, "the central directory is too large");
		return UNZIP_FAILED;
	case UNZIP_LOAD_MEMORY:
		unzip_report(path, "out of memory");
		return UNZIP_FAILED;
	case UNZIP_LOAD_READ:
		unzip_report(path, "cannot read the central directory");
		break;
	case UNZIP_LOAD_DAMAGED:
		unzip_report(path, "the central directory is damaged");
		break;
	case UNZIP_LOAD_OVERLAP:
		unzip_report(path, "entries overlap; the archive is refused");
		break;
	default:
		unzip_report(path, "not a ZIP archive, or damaged");
		break;
	}

	/* Everything else is the archive's fault. */
	return UNZIP_BROKEN;
}

/* The source of an archive opened from a path: reads its descriptor. */
static int
read_descriptor(
	void *context,
	void *buffer,
	size_t size,
	off_t position)
{
	const struct open_file *file;
	int failed;

	/* Reads at the place from the file behind the context. */
	file = context;
	failed = unzip_read_at(file->fd, buffer, size, position);
	if (failed != 0)
		return -1;

	/* Succeeded: the buffer is full. */
	return 0;
}

/* Reads exactly size bytes of a file at position; returns 0, or -1 when it ends early or cannot be read. */
static int
unzip_read_at(
	int fd,
	void *buffer,
	size_t size,
	off_t position)
{
	unsigned char *into;
	size_t done;
	ssize_t got;

	/* Reads until all of it arrived. */
	into = buffer;
	done = 0;
	while (done < size) {
		got = pread(fd, into + done, size - done, position + (off_t)done);
		if (got < 0 && errno == EINTR)
			continue;

		/* A file that ends early does not have what was promised. */
		if (got <= 0)
			return -1;

		done += (size_t)got;
	}

	/* Succeeded: the buffer is full. */
	return 0;
}
