/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Calendar core's files (folder.h).  A file is read only when it is a
 * regular file of at most CE_ICS_MAX bytes and is reached without following
 * a link; it is written to a new file beside it, put on the disk, and
 * renamed over it.
 */

#include "folder.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int ce_bytes_read(const char *path, char **bytes, size_t *length);
static int ce_folder_sync(const char *path);

/*
 * Reads each .ics file of a folder and hands it to each, which may take the
 * groups by setting them to NULL.  A folder that is not there is empty.
 * *skipped counts the files that could not be read.
 */
int
ce_folder_read(
	const char *folder,
	int (*each)(void *context, struct ce_file *file),
	void *context,
	unsigned *skipped)
{
	char path[CE_PATH_MAX];
	struct ce_file file;
	struct ce_ics *ics;
	struct dirent *entry;
	struct stat found;
	size_t length;
	DIR *directory;
	int error;

	if (folder == NULL || each == NULL)
		return EINVAL;
	directory = opendir(folder);
	if (directory == NULL)
		return errno == ENOENT ? 0 : errno;

	error = 0;
	while (error == 0) {
		entry = readdir(directory);
		if (entry == NULL)
			break;
		length = strlen(entry->d_name);
		if (length <= 4 || strcmp(entry->d_name + length - 4, ".ics") != 0)
			continue;
		if ((size_t)snprintf(path, sizeof(path), "%s/%s", folder, entry->d_name) >= sizeof(path))
			continue;
		if (lstat(path, &found) != 0)
			continue;

		memset(&file, 0, sizeof(file));
		file.path = entry->d_name;
		file.size = (int64_t)found.st_size;
		file.changed_ns = (int64_t)found.st_mtim.tv_sec * 1000000000 + found.st_mtim.tv_nsec;

		/* A file that cannot be read is left alone and counted. */
		ics = NULL;
		error = ce_file_read(path, &ics);
		if (error == 0)
			error = ce_ics_groups(ics, &file.groups, &file.count);
		ce_ics_free(ics);
		if (error == ENOMEM)
			break;
		if (error != 0 && skipped != NULL)
			*skipped += 1;
		error = each(context, &file);
		if (file.groups != NULL)
			ce_groups_free(file.groups, file.count);
	}

	closedir(directory);
	if (error != 0)
		return error;

	/* Succeeded: every file was handed over. */
	return 0;
}

/*
 * Reads one file.
 */
int
ce_file_read(
	const char *path,
	struct ce_ics **ics)
{
	char *bytes;
	size_t length;
	int error;

	if (path == NULL || ics == NULL)
		return EINVAL;
	*ics = NULL;
	error = ce_bytes_read(path, &bytes, &length);
	if (error != 0)
		return error;
	error = ce_ics_read(bytes, length, ics);
	free(bytes);
	if (error != 0)
		return error;

	/* Succeeded: the file is read. */
	return 0;
}

/*
 * Writes one file in place of the one there.
 */
int
ce_file_write(
	const char *path,
	const struct ce_ics *ics)
{
	char *text;
	size_t length;
	int error;

	if (path == NULL || ics == NULL)
		return EINVAL;
	error = ce_ics_write(ics, &text, &length);
	if (error != 0)
		return error;
	error = ce_file_save(path, text, length);
	free(text);
	if (error != 0)
		return error;

	/* Succeeded: the file holds the text. */
	return 0;
}

/*
 * Writes bytes to a new file beside path, puts them on the disk, and renames
 * the new file over path; then the folder is put on the disk too.  The new
 * file's name is short, as the name it replaces may be as long as may be.
 */
int
ce_file_save(
	const char *path,
	const void *bytes,
	size_t length)
{
	char fresh[CE_PATH_MAX + 32U];
	const unsigned char *from;
	struct stat found;
	const char *slash;
	mode_t mode;
	ssize_t written;
	size_t done;
	int status;
	int error;
	int fd;

	if (path == NULL || (bytes == NULL && length != 0))
		return EINVAL;
	slash = strrchr(path, '/');
	if (slash == NULL)
		return EINVAL;
	(void)snprintf(fresh, sizeof(fresh), "%.*s/.calendar-%ld.new", (int)(slash - path), path, (long)getpid());

	/* A file that was there keeps who may read it. */
	mode = 0600;
	status = lstat(path, &found);
	if (status == 0 && S_ISREG(found.st_mode))
		mode = found.st_mode & 0777;

	fd = open(fresh, O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW, mode);
	if (fd < 0)
		return errno;

	error = 0;
	from = bytes;
	for (done = 0; done < length; done += (size_t)written) {
		written = write(fd, from + done, length - done);
		if (written <= 0) {
			error = written < 0 ? errno : EIO;
			break;
		}
	}
	if (error == 0 && fsync(fd) != 0)
		error = errno;
	if (close(fd) != 0 && error == 0)
		error = errno;
	if (error == 0 && rename(fresh, path) != 0)
		error = errno;
	if (error != 0) {
		(void)unlink(fresh);
		return error;
	}

	/* The new name is on the disk with the folder. */
	error = ce_folder_sync(path);
	if (error != 0)
		return error;

	/* Succeeded: the file is written. */
	return 0;
}

/*
 * Copies a file to a place that holds nothing yet; a copy already there is
 * kept as it is.
 */
int
ce_file_keep(
	const char *from,
	const char *to)
{
	struct stat found;
	char *bytes;
	size_t length;
	int error;

	if (from == NULL || to == NULL)
		return EINVAL;
	if (lstat(to, &found) == 0)
		return 0;
	error = ce_bytes_read(from, &bytes, &length);
	if (error == ENOENT)
		return 0;
	if (error != 0)
		return error;
	error = ce_file_save(to, bytes, length);
	free(bytes);
	if (error != 0)
		return error;

	/* Succeeded: the copy is kept. */
	return 0;
}

/* Reads the bytes of a regular file of a size that is read. */
static int
ce_bytes_read(
	const char *path,
	char **bytes,
	size_t *length)
{
	struct stat found;
	char *text;
	ssize_t got;
	size_t done;
	size_t size;
	int error;
	int fd;

	/* A pipe or a device put here must not hold the reader up. */
	fd = open(path, O_RDONLY | O_NOFOLLOW | O_NONBLOCK);
	if (fd < 0)
		return errno;
	if (fstat(fd, &found) != 0) {
		error = errno;
		(void)close(fd);
		return error;
	}
	if (!S_ISREG(found.st_mode)) {
		(void)close(fd);
		return ENOTSUP;
	}
	if ((uint64_t)found.st_size > CE_ICS_MAX) {
		(void)close(fd);
		return EMSGSIZE;
	}

	size = (size_t)found.st_size;
	text = malloc(size + 1);
	if (text == NULL) {
		(void)close(fd);
		return ENOMEM;
	}
	error = 0;
	for (done = 0; done < size; done += (size_t)got) {
		got = read(fd, text + done, size - done);
		if (got < 0) {
			error = errno;
			break;
		}
		if (got == 0)
			break;
	}
	(void)close(fd);
	if (error != 0) {
		free(text);
		return error;
	}
	text[done] = '\0';

	/* Succeeded: the bytes are the caller's. */
	*bytes = text;
	*length = done;
	return 0;
}

/* Puts the folder of a path on the disk. */
static int
ce_folder_sync(
	const char *path)
{
	char folder[CE_PATH_MAX];
	const char *slash;
	int error;
	int fd;

	slash = strrchr(path, '/');
	(void)snprintf(folder, sizeof(folder), "%.*s", (int)(slash - path), path);
	fd = open(folder, O_RDONLY | O_DIRECTORY);
	if (fd < 0)
		return errno;

	/* A file system that cannot sync a folder says EINVAL. */
	error = 0;
	if (fsync(fd) != 0 && errno != EINVAL)
		error = errno;
	(void)close(fd);
	if (error != 0)
		return error;

	/* Succeeded: the folder is on the disk. */
	return 0;
}
