/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Implements the zedBSD C library shm support.
 *
 * A shared memory object is a regular file in /dev/shm.  The name of an
 * object is a slash and one name part (XSH shm_open, DESCRIPTION: the name
 * follows the pathname construction rules, and names that begin with a slash
 * name the same object in every process).  zedBSD fixes the construction
 * rule: the name begins with '/', has no other '/', and the part is neither
 * "." nor "..", so the name can never leave /dev/shm.
 */

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

/* The size of the path buffer: "/dev/shm/", the longest name part and the NUL. */
#define SHM_PATH_SIZE (sizeof("/dev/shm/") + NAME_MAX)

static int shm_path(const char *name, char path[SHM_PATH_SIZE]);
static int shm_fail(int fd, int error);

/*
 * Implements the shm open operation.
 *
 * Only O_RDONLY and O_RDWR, with O_CREAT, O_EXCL and O_TRUNC, are taken from
 * flags; every other bit is dropped (XSH shm_open, DESCRIPTION: other flag
 * values give unspecified results).  O_RDONLY with O_TRUNC is undefined in the
 * standard and is refused here.  The descriptor is close-on-exec, and an
 * object that is not a regular file (a symbolic link, a FIFO or a directory
 * that another user placed in the world-writable /dev/shm) is refused.
 */
int
shm_open(
	const char *name,
	int flags,
	mode_t mode)
{
	char path[SHM_PATH_SIZE];
	struct stat status;
	int access_mode;
	int open_flags;
	int fd;
	int error;
	int status_flags;
	int result;
	int is_regular;

	/* Resolves the name to a path. */
	result = shm_path(name, path);
	if (result != 0)
		return -1;

	/* Takes the access mode, which must be read-only or read-write. */
	access_mode = flags & O_ACCMODE;
	if (access_mode != O_RDONLY && access_mode != O_RDWR) {
		errno = EINVAL;

		/* Reports operation failure. */
		return -1;
	}

	/* Refuses a read-only open that asks to truncate, which the standard leaves undefined. */
	if (access_mode == O_RDONLY && (flags & O_TRUNC) != 0) {
		errno = EINVAL;

		/* Reports operation failure. */
		return -1;
	}

	/*
	 * Builds the flags of the open.
	 *
	 * O_NOFOLLOW and O_NONBLOCK keep a planted symbolic link or FIFO from
	 * being followed or waited on; O_NONBLOCK is taken off again below.
	 * O_NOCTTY keeps a terminal node, which /dev/shm should not hold, from
	 * becoming the controlling terminal as a side effect of the open.
	 */
	open_flags = access_mode;
	open_flags |= flags & (O_CREAT | O_EXCL | O_TRUNC);
	open_flags |= O_CLOEXEC | O_NOCTTY | O_NOFOLLOW | O_NONBLOCK;

	/* Opens the object. */
	fd = open(path, open_flags, mode);
	if (fd < 0) {
		error = errno;

		/* A symbolic link is not a shared memory object. */
		if (error == ELOOP)
			errno = EINVAL;

		/* Reports operation failure. */
		return -1;
	}

	/* Reads the kind of the object. */
	result = fstat(fd, &status);
	if (result != 0) {
		error = errno;

		/* Reports the failure of fstat. */
		return shm_fail(fd, error);
	}

	/* Refuses an object that is not a regular file. */
	is_regular = S_ISREG(status.st_mode);
	if (!is_regular)
		return shm_fail(fd, EINVAL);

	/* Reads the status flags so that O_NONBLOCK can be taken off. */
	status_flags = fcntl(fd, F_GETFL);
	if (status_flags < 0) {
		error = errno;

		/* Reports the failure of F_GETFL. */
		return shm_fail(fd, error);
	}

	/* Takes O_NONBLOCK off, so the descriptor reports the flags the caller asked for. */
	result = fcntl(fd, F_SETFL, status_flags & ~O_NONBLOCK);
	if (result != 0) {
		error = errno;

		/* Reports the failure of F_SETFL. */
		return shm_fail(fd, error);
	}

	/* Returns the descriptor. */
	return fd;
}

/*
 * Implements the shm unlink operation.
 */
int
shm_unlink(
	const char *name)
{
	char path[SHM_PATH_SIZE];
	int result;
	int removed;

	/* Resolves the name to a path. */
	result = shm_path(name, path);
	if (result != 0)
		return -1;

	/* Removes the object. */
	removed = unlink(path);

	/* Returns the unlink result. */
	return removed;
}

/*
 * Supports the shm path operation.
 *
 * It checks the name and writes "/dev/shm/" and the name part into path.
 */
static int
shm_path(
	const char *name,
	char path[SHM_PATH_SIZE])
{
	const char *part;
	const char *slash;
	size_t length;
	int same;

	/* Refuses a missing name. */
	if (name == NULL) {
		errno = EINVAL;

		/* Reports operation failure. */
		return -1;
	}

	/* Refuses a name that does not begin with a slash. */
	if (name[0] != '/') {
		errno = EINVAL;

		/* Reports operation failure. */
		return -1;
	}

	/* Refuses an empty name part. */
	part = name + 1;
	if (part[0] == '\0') {
		errno = EINVAL;

		/* Reports operation failure. */
		return -1;
	}

	/* Refuses a second slash, so the name stays inside /dev/shm. */
	slash = strchr(part, '/');
	if (slash != NULL) {
		errno = EINVAL;

		/* Reports operation failure. */
		return -1;
	}

	/* Refuses ".", which names /dev/shm itself. */
	same = strcmp(part, ".");
	if (same == 0) {
		errno = EINVAL;

		/* Reports operation failure. */
		return -1;
	}

	/* Refuses "..", which names /dev. */
	same = strcmp(part, "..");
	if (same == 0) {
		errno = EINVAL;

		/* Reports operation failure. */
		return -1;
	}

	/* Refuses a name part longer than one directory entry can hold. */
	length = strlen(part);
	if (length > NAME_MAX) {
		errno = ENAMETOOLONG;

		/* Reports operation failure. */
		return -1;
	}

	/* Builds the path. */
	memcpy(path, "/dev/shm/", sizeof("/dev/shm/") - 1U);
	memcpy(path + sizeof("/dev/shm/") - 1U, part, length + 1U);

	/* Reports successful completion. */
	return 0;
}

/*
 * Supports the shm open operation by closing a descriptor that is not
 * returned.
 *
 * The close must not change the error the caller reports, so error is put
 * back in errno afterwards.
 */
static int
shm_fail(
	int fd,
	int error)
{
	/* Closes the descriptor that is not returned. */
	close(fd);

	/* Puts back the error that made the open fail. */
	errno = error;

	/* Reports operation failure. */
	return -1;
}
