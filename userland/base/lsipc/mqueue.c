/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The POSIX message queues of lsipc: the columns of their list and the
 * reading of the named queues from the kernel (lsipc.h is the
 * specification).  The names live in a table of the kernel, not in a
 * directory, so they are read one slot at a time from /dev/system.
 */

#include "userland/base/lsipc/lsipc.h"

#include <uapi/hosted.h>

#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#if !KERN_UAPI_HOST_LIBC
#include <fcntl.h>
#include <sys/ioctl.h>
#include <unistd.h>
#endif

/* How many queues the array of a reading holds before the first growth. */
#define MQUEUE_FIRST_CAPACITY	16U

/* The columns of the list of POSIX message queues. */
const struct lstable_column lsipc_mqueue_columns[LSIPC_MQUEUE_COUNT] = {
	{ "NAME", "Name of the queue", LSTABLE_COLUMN_DEFAULT },
	{ "OWNER", "Owner", LSTABLE_COLUMN_DEFAULT },
	{ "PERMS", "Permissions", LSTABLE_COLUMN_DEFAULT },
	{ "USED-BYTES", "Bytes of the queued messages", LSTABLE_COLUMN_DEFAULT },
	{ "MSGS", "Messages in the queue", LSTABLE_COLUMN_DEFAULT | LSTABLE_COLUMN_RIGHT },
	{ "MAXMSG", "Most messages the queue holds", LSTABLE_COLUMN_RIGHT },
	{ "MSGSIZE", "Longest message the queue takes", LSTABLE_COLUMN_RIGHT },
	{ "UID", "Owner's user ID", LSTABLE_COLUMN_RIGHT },
	{ "GID", "Owner's group ID", LSTABLE_COLUMN_RIGHT }
};

/*
 * Orders two queues by their names, byte by byte.
 */
int
lsipc_mqueue_compare(
	const void *left,
	const void *right)
{
	const struct system_mqueue_info *first;
	const struct system_mqueue_info *second;
	int order;

	/* Compares the names; no two queues share one. */
	first = left;
	second = right;
	order = strcmp(first->name, second->name);

	/* Reports which name comes first. */
	return order;
}

#if KERN_UAPI_HOST_LIBC

/*
 * Gives no queues: a host C library has no /dev/system to read.
 */
int
lsipc_mqueue_read(
	struct system_mqueue_info **queues,
	size_t *count)
{
	/* Refuses a missing argument. */
	if (queues == NULL || count == NULL)
		return EINVAL;

	/* Reports an empty list. */
	*queues = NULL;
	*count = 0;

	/* Succeeded: nothing to read. */
	return 0;
}

#else

/*
 * Reads the named queues of the kernel into a new array in the order of their names.
 */
int
lsipc_mqueue_read(
	struct system_mqueue_info **queues,
	size_t *count)
{
	struct system_mqueue_info *found;
	struct system_mqueue_info *grown;
	struct system_mqueue_info queue;
	size_t found_count;
	size_t capacity;
	uint32_t index;
	int descriptor;
	int status;
	int error;

	/* Refuses a missing argument. */
	if (queues == NULL || count == NULL)
		return EINVAL;

	/* Starts with an empty list, which stays when there is no queue. */
	*queues = NULL;
	*count = 0;

	/* Opens the system device that answers for the kernel's tables. */
	descriptor = open("/dev/system", O_RDONLY);
	if (descriptor < 0) {
		/* Reports why the device could not be opened. */
		error = errno;
		return error;
	}

	/* Asks for each slot in turn until the kernel says the table has ended. */
	found = NULL;
	found_count = 0;
	capacity = 0;
	error = 0;
	for (index = 0U;; index++) {
		memset(&queue, 0, sizeof(queue));
		queue.index = index;
		queue.version = KERN_SYSTEM_MQUEUE_VERSION;
		queue.struct_size = sizeof(queue);
		status = ioctl(descriptor, KERN_SYSTEM_GET_MQUEUE, &queue);
		if (status != 0) {
			/* An empty slot is passed over; the end of the table is not an error. */
			if (errno == ENXIO)
				continue;
			if (errno != ENOENT)
				error = errno;
			break;
		}

		/* Grows the array when it is full. */
		if (found_count == capacity) {
			if (capacity == 0)
				capacity = MQUEUE_FIRST_CAPACITY;
			else
				capacity *= 2U;
			grown = realloc(found, capacity * sizeof(found[0]));
			if (grown == NULL) {
				error = ENOMEM;
				break;
			}
			found = grown;
		}

		/* Keeps the queue with its name closed. */
		queue.name[sizeof(queue.name) - 1U] = '\0';
		found[found_count] = queue;
		found_count++;
	}

	/* Closes the device; nothing more is asked of it. */
	(void)close(descriptor);

	/* Drops the list when the table could not be read. */
	if (error != 0) {
		free(found);
		return error;
	}

	/* Puts the queues in the order of their names. */
	if (found_count > 1U)
		qsort(found, found_count, sizeof(found[0]), lsipc_mqueue_compare);

	/* Hands the list to the caller. */
	*queues = found;
	*count = found_count;

	/* Succeeded: the queues are read. */
	return 0;
}

#endif
