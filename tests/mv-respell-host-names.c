/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Stands in for the names of a file system that takes a name in any case, for
 * mv in mv-respell-host-test.sh.
 *
 * The last component of a pathname that is looked at is taken in lower case,
 * which is how the test makes its files.  A rename gives the new name as it
 * was written, so the host shows which spelling mv asked for.
 */

#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

int mv_test_lstat(const char *path, struct stat *status);
int mv_test_stat(const char *path, struct stat *status);
int mv_test_rename(const char *source, const char *destination);
int mv_test_renameat2(int source_directory, const char *source, int destination_directory, const char *destination, unsigned flags);

/* Writes a pathname with its last component in lower case. */
static const char *
fold_leaf(
	const char *path,
	char *folded)
{
	size_t length;
	size_t start;
	size_t at;

	/* Copies the pathname, which the test keeps short. */
	length = strlen(path);
	if (length >= PATH_MAX)
		return path;
	memcpy(folded, path, length + 1);

	/* The last component starts after the last slash before the end. */
	start = length;
	while (start > 1 && folded[start - 1] == '/')
		start--;
	while (start > 0 && folded[start - 1] != '/')
		start--;
	for (at = start; at < length; at++)
		folded[at] = (char)tolower((unsigned char)folded[at]);

	return folded;
}

/*
 * Looks a name up in any case, without following a link.
 */
int
mv_test_lstat(
	const char *path,
	struct stat *status)
{
	char folded[PATH_MAX];
	const char *name;

	name = fold_leaf(path, folded);
	return (lstat)(name, status);
}

/*
 * Looks a name up in any case.
 */
int
mv_test_stat(
	const char *path,
	struct stat *status)
{
	char folded[PATH_MAX];
	const char *name;

	name = fold_leaf(path, folded);
	return (stat)(name, status);
}

/*
 * Renames the name found in any case to the new one as it is written.
 */
int
mv_test_rename(
	const char *source,
	const char *destination)
{
	char folded[PATH_MAX];
	const char *name;

	name = fold_leaf(source, folded);
	return (rename)(name, destination);
}

/*
 * Renames as mv_test_rename does, refusing a name another object has.
 */
int
mv_test_renameat2(
	int source_directory,
	const char *source,
	int destination_directory,
	const char *destination,
	unsigned flags)
{
	struct stat from;
	struct stat existing;

	(void)source_directory;
	(void)destination_directory;
	(void)flags;

	/* A name of the source's own object is free. */
	if (mv_test_lstat(destination, &existing) == 0 &&
	    mv_test_lstat(source, &from) == 0 &&
	    existing.st_ino != from.st_ino) {
		errno = EEXIST;
		return -1;
	}

	return mv_test_rename(source, destination);
}
