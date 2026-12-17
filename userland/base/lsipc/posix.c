/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The parts of lsipc that do not read the System V tables: the USE% text
 * and the POSIX objects of /dev/shm (lsipc.h is the specification).
 */

#include "userland/base/lsipc/lsipc.h"

#include <errno.h>
#include <stddef.h>
#include <stdint.h>

/* Marks an argument the unimplemented body does not read yet. */
#define UNUSED_PARAMETER(parameter) ((void)(parameter))

/*
 * Writes how much of a limit is used, as the USE% column shows it.
 */
int
lsipc_use_percent(
	uint64_t used,
	uint64_t limit,
	char *text,
	size_t size)
{
	UNUSED_PARAMETER(used);
	UNUSED_PARAMETER(limit);
	UNUSED_PARAMETER(text);
	UNUSED_PARAMETER(size);

	/* Not implemented yet. */
	return ENOSYS;
}

/*
 * Tells what a file of /dev/shm is and gives the object's name.
 */
unsigned int
lsipc_posix_classify(
	const char *entry,
	char *name,
	size_t size)
{
	UNUSED_PARAMETER(entry);
	UNUSED_PARAMETER(name);
	UNUSED_PARAMETER(size);

	/* Not implemented yet: nothing is an object. */
	return LSIPC_POSIX_NONE;
}

/*
 * Lists the POSIX objects of a directory.
 */
int
lsipc_posix_scan(
	const char *directory,
	struct lsipc_posix_object **objects,
	size_t *count)
{
	UNUSED_PARAMETER(directory);
	UNUSED_PARAMETER(objects);
	UNUSED_PARAMETER(count);

	/* Not implemented yet. */
	return ENOSYS;
}
