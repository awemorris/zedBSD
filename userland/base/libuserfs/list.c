/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The list of a directory, an unlinked file of struct userfs_entry records
 * that the kernel reads after the OPENDIR is answered with it.
 */

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "userfs-private.h"

/* The name a list's file has before it is unlinked. */
#define USERFS_LIST_TEMPLATE		"/userfs-list.XXXXXX"

/* A record starts on this many bytes. */
#define USERFS_ENTRY_ALIGN		8U

/* One record with the longest name and its zeroes. */
union userfs_record {
	struct userfs_entry entry;
	unsigned char bytes[sizeof(struct userfs_entry) + USERFS_NAME_MAX + USERFS_ENTRY_ALIGN];
};

/* Makes an empty list in a directory on UFS or tmpfs. */
int
userfs_list_begin(
	const char *directory,
	struct userfs_list **result)
{
	struct userfs_list *list;
	char *path;
	size_t size;
	int status;
	int error;

	if (result == NULL)
		return EINVAL;
	*result = NULL;
	if (directory == NULL)
		return EINVAL;

	size = strlen(directory) + sizeof(USERFS_LIST_TEMPLATE);
	path = malloc(size);
	list = calloc(1U, sizeof(*list));
	if (path == NULL || list == NULL) {
		free(path);
		free(list);
		return ENOMEM;
	}
	(void)snprintf(path, size, "%s%s", directory, USERFS_LIST_TEMPLATE);

	list->descriptor = mkstemp(path);
	if (list->descriptor < 0) {
		error = errno;
		free(path);
		free(list);
		return error;
	}

	/* Only the descriptor keeps the file, so nothing else can rewrite it. */
	error = 0;
	status = unlink(path);
	if (status != 0)
		error = errno;
	free(path);
	if (error == 0) {
		status = fcntl(list->descriptor, F_SETFD, FD_CLOEXEC);
		if (status != 0)
			error = errno;
	}
	if (error != 0) {
		userfs_list_end(list);
		return error;
	}

	/* Succeeded: the list is empty. */
	*result = list;
	return 0;
}

/* Adds one name of the directory, which is neither "." nor "..". */
int
userfs_list_add(
	struct userfs_list *list,
	uint64_t node,
	uint32_t type,
	const char *name)
{
	union userfs_record record;
	size_t length;
	size_t size;
	size_t done;
	ssize_t written;
	int dot;

	if (list == NULL || name == NULL)
		return EINVAL;
	if (list->error != 0)
		return list->error;

	length = strlen(name);
	dot = strcmp(name, ".") == 0 || strcmp(name, "..") == 0;
	if (node == 0U || length == 0U || length > USERFS_NAME_MAX || dot != 0 || strchr(name, '/') != NULL)
		return EINVAL;
	if (type != S_IFREG && type != S_IFDIR)
		return EINVAL;

	size = (sizeof(record.entry) + length + USERFS_ENTRY_ALIGN - 1U) / USERFS_ENTRY_ALIGN * USERFS_ENTRY_ALIGN;
	if (size > USERFS_LIST_MAX - list->length) {
		list->error = EFBIG;
		return EFBIG;
	}

	memset(&record, 0, sizeof(record));
	record.entry.position = list->length;
	record.entry.node = node;
	record.entry.size = (uint32_t)size;
	record.entry.type = type;
	record.entry.name_offset = (uint32_t)sizeof(record.entry);
	record.entry.name_length = (uint32_t)length;
	memcpy(record.bytes + sizeof(record.entry), name, length);

	for (done = 0U; done < size; done += (size_t)written) {
		written = write(list->descriptor, record.bytes + done, size - done);
		if (written < 0 && errno == EINTR) {
			written = 0;
			continue;
		}
		if (written <= 0) {
			/* A part of a record may be in the file now, so the list is lost. */
			list->error = written < 0 ? errno : EIO;
			return list->error;
		}
	}
	list->length += size;

	/* Succeeded: the name is in the list. */
	return 0;
}

/* Discards a list that was not answered with. */
void
userfs_list_end(
	struct userfs_list *list)
{
	if (list == NULL)
		return;

	(void)close(list->descriptor);
	free(list);
}
