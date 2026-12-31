/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The search of a path in an EFI system partition without the case of its
 * names (esp-path.h).
 */

#include "esp-path.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

static int esp_path_walk(int directory_fd, const char *path, char *found, size_t offset, size_t size);

/*
 * Finds a path whatever the case of its names, and writes it as it is on the
 * disk.
 *
 * Returns 0; ENOENT when there is none; ENAMETOOLONG when found is too small;
 * or the errno of a directory that cannot be read.
 */
int
esp_path_find(
	int directory_fd,
	const char *path,
	char *found,
	size_t size)
{
	int error;

	/* Walks the path a name at a time, with nothing of it written yet. */
	error = esp_path_walk(directory_fd, path, found, 0U, size);
	if (error != 0)
		return error;

	/* Succeeded: found is the path as it is on the disk. */
	return 0;
}

/*
 * Finds what is left of a path below a directory, and writes its names at
 * offset in found, after those of the directories above it.
 */
static int
esp_path_walk(
	int directory_fd,
	const char *path,
	char *found,
	size_t offset,
	size_t size)
{
	struct dirent *entry;
	DIR *directory;
	const char *rest;
	size_t length;
	size_t name_length;
	size_t start;
	int list_fd;
	int child_fd;
	int difference;
	int error;

	/* Splits off the first name of what is left. */
	length = strcspn(path, "/");
	rest = path + length;
	if (*rest == '/')
		rest++;

	/* Opens the directory anew for the list, so that the reading starts at its first entry. */
	list_fd = openat(directory_fd, ".", O_RDONLY | O_DIRECTORY);
	if (list_fd < 0)
		return errno;
	directory = fdopendir(list_fd);
	if (directory == NULL) {
		error = errno;
		close(list_fd);
		return error;
	}

	/* Takes the first entry of the name, in any case, below which the rest of the path is there. */
	error = ENOENT;
	for (;;) {
		/* Reads the next entry; a read that failed is told apart from the end. */
		errno = 0;
		entry = readdir(directory);
		if (entry == NULL) {
			if (errno != 0)
				error = errno;
			break;
		}

		/* Only a name of the same length that differs at most in case is the one. */
		name_length = strlen(entry->d_name);
		if (name_length != length)
			continue;
		difference = strncasecmp(entry->d_name, path, length);
		if (difference != 0)
			continue;

		/* The name as it is on the disk goes after those before it, with room for its end. */
		start = offset;
		if (offset != 0U)
			start = offset + 1U;
		if (start + length + 1U > size) {
			error = ENAMETOOLONG;
			break;
		}
		if (offset != 0U)
			found[offset] = '/';
		memcpy(found + start, entry->d_name, length);
		found[start + length] = '\0';

		/* The last name of the path is the one that was looked for. */
		if (*rest == '\0') {
			error = 0;
			break;
		}

		/* A name before the last has to be a directory; a file or a link is passed over. */
		child_fd = openat(directory_fd, entry->d_name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW);
		if (child_fd < 0) {
			if (errno == ENOTDIR || errno == ELOOP || errno == ENOENT)
				continue;
			error = errno;
			break;
		}

		/* Looks for the rest below it; another of the name may have it when this one has not. */
		error = esp_path_walk(child_fd, rest, found, start + length, size);
		close(child_fd);
		if (error != ENOENT)
			break;
	}
	closedir(directory);

	/* Reports why there is no such path. */
	if (error != 0)
		return error;

	/* Succeeded: found holds the path down to its last name. */
	return 0;
}
