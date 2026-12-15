/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * A stand-in for unlink() used by compress-host-test.sh.
 *
 * The host build of compress is compiled with unlink renamed to
 * compress_test_unlink.  This one refuses to remove a file named
 * nounlink-f, which stands for an input in a directory the user cannot write
 * to (the output, made beside it, would not exist there), and passes every
 * other name to the real unlink.
 */

#include <errno.h>
#include <string.h>
#include <unistd.h>

int compress_test_unlink(const char *path);

/* Removes a file, except the one the test wants to be undeletable. */
int
compress_test_unlink(
	const char *path)
{
	const char *name;
	int result;
	int same;

	/* Takes the last component of the path. */
	name = strrchr(path, '/');
	if (name == NULL)
		name = path;
	else
		name = name + 1;

	/* Compares the name with the undeletable file's. */
	same = strcmp(name, "nounlink-f");

	/* Refuses the undeletable file as a read-only directory would. */
	if (same == 0) {
		errno = EACCES;
		return -1;
	}

	/* Removes anything else. */
	result = unlink(path);

	/* Reports what unlink reported. */
	return result;
}
