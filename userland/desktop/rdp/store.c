/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The Remote Desktop program's files.  Each is read whole and checked against
 * its limit, and written as a new file (0600) that replaces the old one only
 * once it is complete, so a failure leaves the old file as it was.  Symbolic
 * links are never followed.
 */

#include "store.h"

#include "userland/desktop/librdp/rdp-known.h"

#include <sys/stat.h>

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* The two files. */
#define STORE_HOSTS_NAME	"rdp-hosts"
#define STORE_KNOWN_NAME	"rdp-known-hosts"

/* The most bytes of the saved connections' file. */
#define STORE_HOSTS_MAX		(256U * 1024U)

/* The port of a saved connection that names none. */
#define STORE_RDP_PORT		3389U

static int store_make_folder(const char *path);
static int store_path(char *path, size_t size, const char *folder, const char *name, const char *suffix);
static int store_read(const char *folder, const char *name, size_t limit, char **text, size_t *text_size);
static int store_read_file(int fd, size_t limit, char **text, size_t *text_size);
static int store_write(const char *folder, const char *name, const char *text, size_t size);
static int store_write_all(int fd, const char *text, size_t size);
static int store_sync_folder(const char *folder);

/*
 * Makes the folder when missing and gives its path.
 */
int
rdp_store_folder(
	char *path,
	size_t size)
{
	const char *home;
	int length;
	int error;

	/* Refuses a missing room; without a home there is nowhere to keep files. */
	if (path == NULL || size == 0U)
		return EINVAL;

	/* A failure gives an empty path. */
	path[0] = '\0';
	home = getenv("HOME");
	if (home == NULL || home[0] == '\0')
		return ENOENT;

	/* $HOME/.config first, then the desktop's folder in it. */
	length = snprintf(path, size, "%s/.config", home);
	if (length < 0 || (size_t)length >= size) {
		path[0] = '\0';
		return ENAMETOOLONG;
	}

	/* Makes $HOME/.config when it is missing. */
	error = store_make_folder(path);
	if (error != 0) {
		path[0] = '\0';
		return error;
	}

	/* The desktop's own folder in it. */
	length = snprintf(path, size, "%s/.config/keiland", home);
	if (length < 0 || (size_t)length >= size) {
		path[0] = '\0';
		return ENAMETOOLONG;
	}

	/* Makes that one when it is missing. */
	error = store_make_folder(path);
	if (error != 0) {
		path[0] = '\0';
		return error;
	}

	/* Succeeded: the folder is there. */
	return 0;
}

/*
 * Reads the saved connections; a missing file is an empty list.
 */
int
rdp_store_hosts_load(
	const char *folder,
	struct rdp_host_list *list)
{
	char *text;
	size_t size;
	int error;

	/* The list is the only answer. */
	if (list == NULL)
		return EINVAL;

	/* Starts from an empty list. */
	memset(list, 0, sizeof(*list));

	/* Reads the whole file. */
	error = store_read(folder, STORE_HOSTS_NAME, STORE_HOSTS_MAX, &text, &size);
	if (error != 0)
		return error;

	/* A missing file reads as an empty list. */
	if (text == NULL)
		return 0;

	/* Takes the blocks apart. */
	error = rdp_hosts_parse(text, size, STORE_RDP_PORT, list);
	free(text);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Writes the saved connections.
 */
int
rdp_store_hosts_save(
	const char *folder,
	const struct rdp_host_list *list)
{
	char *text;
	size_t size;
	int error;

	/* There must be a list to write. */
	if (list == NULL)
		return EINVAL;

	/* A list that dropped blocks would lose them from the file. */
	if (list->dropped != 0U)
		return E2BIG;

	/* Makes the file's text. */
	error = rdp_hosts_format(list, &text, &size);
	if (error != 0)
		return error;

	/* A text over the file's limit would not read back. */
	if (size > STORE_HOSTS_MAX) {
		free(text);
		return EFBIG;
	}

	/* Writes it in the old file's place. */
	error = store_write(folder, STORE_HOSTS_NAME, text, size);
	free(text);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Looks up a server's remembered certificate.
 */
int
rdp_store_known_load(
	const char *folder,
	const char *host,
	uint16_t port,
	char *fingerprint,
	size_t size)
{
	char *text;
	size_t text_size;
	int error;

	/* There must be room for a whole fingerprint. */
	if (fingerprint == NULL || size < RDP_KNOWN_FINGERPRINT)
		return EINVAL;

	/* "" means not remembered. */
	fingerprint[0] = '\0';

	/* Reads the whole file. */
	error = store_read(folder, STORE_KNOWN_NAME, RDP_KNOWN_FILE_MAX, &text, &text_size);
	if (error != 0)
		return error;

	/* A missing file remembers no server. */
	if (text == NULL)
		return 0;

	/* Looks for the server's line. */
	error = rdp_known_find(text, text_size, host, port, fingerprint, size);
	free(text);
	if (error != 0)
		return error;

	/* Succeeded: "" when the server is not in the file. */
	return 0;
}

/*
 * Remembers a server's certificate, reading the file again just before it is
 * written so that another window's lines are kept.
 */
int
rdp_store_known_save(
	const char *folder,
	const char *host,
	uint16_t port,
	const char *fingerprint)
{
	char *text;
	char *made;
	size_t text_size;
	size_t made_size;
	int error;

	/* Reads the file as it is now. */
	error = store_read(folder, STORE_KNOWN_NAME, RDP_KNOWN_FILE_MAX, &text, &text_size);
	if (error != 0)
		return error;

	/* The file with the server's line put in or replaced. */
	made = NULL;
	made_size = 0U;
	if (text == NULL) {
		error = rdp_known_set("", 0U, host, port, fingerprint, &made, &made_size);
	} else {
		error = rdp_known_set(text, text_size, host, port, fingerprint, &made, &made_size);
	}

	/* The old text is not needed once the new one is made. */
	free(text);
	if (error != 0)
		return error;

	/* Writes it in the old file's place. */
	error = store_write(folder, STORE_KNOWN_NAME, made, made_size);
	free(made);
	if (error != 0)
		return error;

	/* Succeeded: the certificate is remembered. */
	return 0;
}

/* Makes a folder (0700) unless one is there. */
static int
store_make_folder(
	const char *path)
{
	struct stat status;
	int result;

	/* Makes it; a folder just made is what was asked. */
	result = mkdir(path, 0700);

	/* Succeeded: the folder was made. */
	if (result == 0)
		return 0;

	/* Anything but "there already" is the failure. */
	if (errno != EEXIST)
		return errno;

	/* Something is there: it has to be a folder. */
	result = stat(path, &status);
	if (result != 0)
		return errno;

	/* A file in the folder's place is no folder. */
	if (!S_ISDIR(status.st_mode))
		return ENOTDIR;

	/* Succeeded. */
	return 0;
}

/* Writes folder/name+suffix into path; EINVAL without a folder. */
static int
store_path(
	char *path,
	size_t size,
	const char *folder,
	const char *name,
	const char *suffix)
{
	int length;

	/* Without a folder there is no file. */
	if (folder == NULL || folder[0] == '\0')
		return EINVAL;

	/* The name, then the suffix of a new file. */
	length = snprintf(path, size, "%s/%s%s", folder, name, suffix);
	if (length < 0 || (size_t)length >= size)
		return ENAMETOOLONG;

	/* Succeeded. */
	return 0;
}

/*
 * Reads a whole file: *text is from malloc, or NULL when there is no file.
 * EINVAL for what is not a regular file, ELOOP for a symbolic link, EFBIG for
 * a file over the limit.
 */
static int
store_read(
	const char *folder,
	const char *name,
	size_t limit,
	char **text,
	size_t *text_size)
{
	char path[RDP_STORE_PATH + 64U];
	int fd;
	int error;

	/* A failure and a missing file give no text. */
	*text = NULL;
	*text_size = 0U;
	error = store_path(path, sizeof(path), folder, name, "");
	if (error != 0)
		return error;

	/* Not waiting on a pipe put in the file's place. */
	fd = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
	if (fd < 0) {
		if (errno == ENOENT)
			return 0;

		/* Any other failure to open it is reported. */
		return errno;
	}

	/* Reads it and closes it. */
	error = store_read_file(fd, limit, text, text_size);
	(void)close(fd);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Reads an open regular file of no more than limit bytes. */
static int
store_read_file(
	int fd,
	size_t limit,
	char **text,
	size_t *text_size)
{
	struct stat status;
	char *buffer;
	size_t used;
	ssize_t got;
	int result;

	/* Looks at what was opened. */
	result = fstat(fd, &status);
	if (result != 0)
		return errno;

	/* A device or a pipe is not read. */
	if (!S_ISREG(status.st_mode))
		return EINVAL;

	/* A file over the limit is not read. */
	if (status.st_size < 0 || (uint64_t)status.st_size > (uint64_t)limit)
		return EFBIG;

	/* One byte over the limit shows a file that grew past it. */
	buffer = malloc(limit + 1U);
	if (buffer == NULL)
		return ENOMEM;

	/* Reads until the end of the file or past the limit. */
	used = 0U;
	while (used <= limit) {
		got = read(fd, buffer + used, limit + 1U - used);
		if (got < 0) {
			if (errno == EINTR)
				continue;

			/* The reason is kept while the buffer is freed. */
			result = errno;
			free(buffer);
			return result;
		}

		/* The file has ended. */
		if (got == 0)
			break;

		/* Moves past what was read. */
		used += (size_t)got;
	}

	/* A file that grew past the limit is refused. */
	if (used > limit) {
		free(buffer);
		return EFBIG;
	}

	/* Succeeded: the caller owns the text. */
	*text = buffer;
	*text_size = used;
	return 0;
}

/*
 * Writes a file anew and puts it in the old one's place: name.new, 0600,
 * flushed, renamed, and the folder flushed.
 */
static int
store_write(
	const char *folder,
	const char *name,
	const char *text,
	size_t size)
{
	char path[RDP_STORE_PATH + 64U];
	char fresh[RDP_STORE_PATH + 64U];
	struct stat status;
	int fd;
	int result;
	int error;

	/* The file, and the new file beside it. */
	error = store_path(path, sizeof(path), folder, name, "");
	if (error != 0)
		return error;

	/* The new file's name. */
	error = store_path(fresh, sizeof(fresh), folder, name, ".new");
	if (error != 0)
		return error;

	/* Opens the new file, not following a link put in its place. */
	fd = open(fresh, O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK, 0600);
	if (fd < 0)
		return errno;

	/* A pipe or a device left under the name is refused, not written to. */
	error = 0;
	result = fstat(fd, &status);
	if (result != 0) {
		error = errno;
	} else if (!S_ISREG(status.st_mode)) {
		(void)close(fd);
		return EINVAL;
	}

	/* The umask does not decide who reads the file. */
	if (error == 0) {
		result = fchmod(fd, 0600);
		if (result != 0)
			error = errno;
	}

	/* Writes the whole text. */
	if (error == 0)
		error = store_write_all(fd, text, size);

	/* The text must reach the disk before the rename. */
	if (error == 0) {
		result = fsync(fd);
		if (result != 0)
			error = errno;
	}

	/* A close can report a write that failed. */
	result = close(fd);
	if (result != 0 && error == 0)
		error = errno;

	/* The new file takes the old one's place only when complete. */
	if (error == 0) {
		result = rename(fresh, path);
		if (result != 0)
			error = errno;
	}

	/* The old file stays, and the new one is removed. */
	if (error != 0) {
		(void)unlink(fresh);
		return error;
	}

	/* The rename must survive a crash. */
	error = store_sync_folder(folder);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Writes all of the text. */
static int
store_write_all(
	int fd,
	const char *text,
	size_t size)
{
	size_t done;
	ssize_t put;

	/* Writes until every byte is out. */
	done = 0U;
	while (done < size) {
		put = write(fd, text + done, size - done);
		if (put < 0) {
			if (errno == EINTR)
				continue;

			/* Any other error is reported. */
			return errno;
		}

		/* Moves past what was written. */
		done += (size_t)put;
	}

	/* Succeeded. */
	return 0;
}

/* Flushes the folder, so that the rename survives a crash. */
static int
store_sync_folder(
	const char *folder)
{
	int fd;
	int result;
	int error;

	/* Opens the folder itself. */
	fd = open(folder, O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		return errno;

	/* A folder that opens can be flushed. */
	error = 0;
	result = fsync(fd);
	if (result != 0 && errno != EINVAL)
		error = errno;

	/* Closes the folder, whatever the flush said. */
	(void)close(fd);
	if (error != 0)
		return error;

	/* Succeeded: a file system that cannot flush a folder is accepted. */
	return 0;
}
