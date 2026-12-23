/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Stands in for the rename calls of mv in mv-cross-device-host-test.sh.
 *
 * Every rename reports another file system, as the kernel does before it
 * looks at the names, so one directory of the host is enough to run the
 * copy and removal of mv.
 */

#include <errno.h>

int mv_test_rename(const char *source, const char *destination);
int mv_test_renameat2(int source_directory, const char *source, int destination_directory, const char *destination, unsigned flags);

/*
 * Refuses a rename as one to another file system.
 */
int
mv_test_rename(
	const char *source,
	const char *destination)
{
	(void)source;
	(void)destination;

	/* No name is on the same file system. */
	errno = EXDEV;
	return -1;
}

/*
 * Refuses a rename with flags as one to another file system.
 */
int
mv_test_renameat2(
	int source_directory,
	const char *source,
	int destination_directory,
	const char *destination,
	unsigned flags)
{
	(void)source_directory;
	(void)source;
	(void)destination_directory;
	(void)destination;
	(void)flags;

	/* No name is on the same file system. */
	errno = EXDEV;
	return -1;
}
