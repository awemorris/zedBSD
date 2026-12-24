/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The child processes of the operating-system layer on Windows (os-child.h):
 * this layer has no isolated child there, so wb_os_child_available says so
 * and nothing else does anything.
 */

#include "base/os-child.h"

#include <errno.h>

/*
 * Reports whether this system can start an isolated child.
 */
int
wb_os_child_available(
	void)
{
	/* No isolation here. */
	return 0;
}

/*
 * Reports whether there is a program that may be run.
 */
int
wb_os_child_program(
	const char *path)
{
	/* None can be started here, whatever the path. */
	(void)path;
	return 0;
}

/*
 * Creates a file with no name to share with a child.
 */
int
wb_os_child_shared_file(
	size_t size,
	int *descriptor)
{
	/* Leaves the output in its failure state. */
	(void)size;
	if (descriptor != NULL)
		*descriptor = -1;

	/* Not on this system. */
	return ENOTSUP;
}

/*
 * Creates a pipe to talk to a child over.
 */
int
wb_os_child_pipe(
	int toward_child,
	int *parent_end,
	int *child_end)
{
	/* Leaves the outputs in their failure state. */
	(void)toward_child;
	if (parent_end != NULL)
		*parent_end = -1;
	if (child_end != NULL)
		*child_end = -1;

	/* Not on this system. */
	return ENOTSUP;
}

/*
 * Starts a child.
 */
int
wb_os_child_spawn(
	const struct wb_os_child_plan *plan,
	struct wb_os_child **child)
{
	/* Leaves the output in its failure state. */
	(void)plan;
	if (child != NULL)
		*child = NULL;

	/* Not on this system. */
	return ENOTSUP;
}

/*
 * Lowers a child's scheduling priority.
 */
int
wb_os_child_nice(
	struct wb_os_child *child,
	int nice)
{
	/* Not on this system. */
	(void)child;
	(void)nice;
	return ENOTSUP;
}

/*
 * Ends a child at once.
 */
int
wb_os_child_kill(
	struct wb_os_child *child)
{
	/* Not on this system. */
	(void)child;
	return ENOTSUP;
}

/*
 * Collects a child that has ended.
 */
int
wb_os_child_reap(
	struct wb_os_child *child,
	int block,
	struct wb_os_child_end *end)
{
	/* Not on this system. */
	(void)child;
	(void)block;
	(void)end;
	return ENOTSUP;
}

/*
 * Waits until one of the descriptors can be read or written.
 */
int
wb_os_child_wait(
	struct wb_os_child_wait_item *items,
	size_t count,
	int timeout_ms)
{
	/* Not on this system. */
	(void)items;
	(void)count;
	(void)timeout_ms;
	return ENOTSUP;
}

/*
 * Blocks SIGPIPE in the calling thread alone.
 */
int
wb_os_child_block_sigpipe(
	void)
{
	/* Windows has no SIGPIPE. */
	return ENOTSUP;
}

/*
 * Writes what fits to a descriptor.
 */
int
wb_os_child_write(
	int descriptor,
	const void *bytes,
	size_t length,
	size_t *written)
{
	/* Leaves the output in its failure state. */
	(void)descriptor;
	(void)bytes;
	(void)length;
	if (written != NULL)
		*written = 0U;

	/* Not on this system. */
	return ENOTSUP;
}

/*
 * Reads what there is from a descriptor.
 */
int
wb_os_child_read(
	int descriptor,
	void *bytes,
	size_t capacity,
	size_t *count)
{
	/* Leaves the output in its failure state. */
	(void)descriptor;
	(void)bytes;
	(void)capacity;
	if (count != NULL)
		*count = 0U;

	/* Not on this system. */
	return ENOTSUP;
}

/*
 * Reads exactly a length of a shared file from an offset.
 */
int
wb_os_child_read_at(
	int descriptor,
	void *bytes,
	size_t length,
	uint64_t offset)
{
	/* Not on this system. */
	(void)descriptor;
	(void)bytes;
	(void)length;
	(void)offset;
	return ENOTSUP;
}

/*
 * Closes a descriptor of this layer.
 */
void
wb_os_child_close(
	int descriptor)
{
	/* The layer made no descriptor here. */
	(void)descriptor;
}
