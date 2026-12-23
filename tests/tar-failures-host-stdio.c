/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Stands in for some calls of pax in tar-failures-host-test.sh.
 *
 * PAX_TEST_READ_LIMIT is a number of bytes: once the run has read them, every
 * read fails with EIO.  With PAX_TEST_FLUSH set, a flush of standard output
 * succeeds without writing, as one does that has nothing left to write.  A
 * change of owner, which takes a privileged user, is only written to standard
 * error.
 */

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/types.h>

size_t pax_test_fread(void *buffer, size_t size, size_t count, FILE *file);
int pax_test_ferror(FILE *file);
int pax_test_fflush(FILE *file);
int pax_test_fchownat(int directory, const char *path, uid_t user, gid_t group, int flags);

/* The bytes read so far, and the last file a read was made to fail on. */
static size_t bytes_read;
static FILE *failed_file;

/*
 * Reads as fread does, up to the limit of the run.
 */
size_t
pax_test_fread(
	void *buffer,
	size_t size,
	size_t count,
	FILE *file)
{
	const char *setting;
	size_t limit;
	size_t result;

	/* Without a limit, this is fread. */
	setting = getenv("PAX_TEST_READ_LIMIT");
	if (setting == NULL)
		return fread(buffer, size, count, file);

	/* pax reads bytes, so a count is a number of them. */
	limit = (size_t)strtoul(setting, NULL, 10) - bytes_read;
	if (count <= limit) {
		result = fread(buffer, size, count, file);
		bytes_read += result;
		return result;
	}

	/* What the limit leaves is read, and the rest is an error. */
	result = fread(buffer, size, limit, file);
	bytes_read += result;
	failed_file = file;
	errno = EIO;
	return result;
}

/*
 * Tells of an error as ferror does, and of those made here.
 */
int
pax_test_ferror(
	FILE *file)
{
	/* A read that was made to fail left its mark here. */
	if (file == failed_file)
		return 1;
	return ferror(file);
}

/*
 * Flushes as fflush does, but for the standard output when the run asks.
 */
int
pax_test_fflush(
	FILE *file)
{
	const char *setting;

	/* The mark of an earlier error stays with the stream. */
	setting = getenv("PAX_TEST_FLUSH");
	if (setting != NULL && file == stdout)
		return 0;
	return fflush(file);
}

/*
 * Tells of the file whose owner would be changed, and changes nothing.
 */
int
pax_test_fchownat(
	int directory,
	const char *path,
	uid_t user,
	gid_t group,
	int flags)
{
	(void)directory;
	(void)flags;

	/* Succeeded: the name is in what the run wrote. */
	fprintf(stderr, "owner %s %lu %lu\n", path, (unsigned long)user, (unsigned long)group);
	return 0;
}
