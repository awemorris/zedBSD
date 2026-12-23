/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The peer of a connection on Linux: SO_PEERCRED's user and process, and the
 * program /proc names for that process (keiland-backend.h).
 */

#include "userland/desktop/wayland/backend/keiland-backend.h"

#include <errno.h>
#include <stdio.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>

/*
 * Gives the user at the other end of a connected local socket.
 */
int
kl_backend_peer_uid(
	int descriptor,
	uid_t *uid)
{
	struct ucred credentials;
	socklen_t length;
	int status;

	/* Reads the credentials the kernel recorded when the connection was made. */
	length = sizeof(credentials);
	status = getsockopt(descriptor, SOL_SOCKET, SO_PEERCRED, &credentials, &length);
	if (status != 0)
		return errno;

	/* Gives the caller the user that runs the peer process. */
	*uid = credentials.uid;

	/* Succeeded: *uid is the peer's user. */
	return 0;
}

/*
 * Gives the process at the other end of a connected local socket.
 */
int
kl_backend_peer_pid(
	int descriptor,
	pid_t *pid)
{
	struct ucred credentials;
	socklen_t length;
	int status;

	/* Reads the credentials the kernel recorded when the connection was made. */
	length = sizeof(credentials);
	status = getsockopt(descriptor, SOL_SOCKET, SO_PEERCRED, &credentials, &length);
	if (status != 0)
		return errno;

	/* Gives the caller the peer's process. */
	*pid = credentials.pid;

	/* Succeeded: *pid is the peer's process. */
	return 0;
}

/*
 * Gives the path of the program at the other end of a connected local
 * socket.
 */
int
kl_backend_peer_program(
	int descriptor,
	char *path,
	size_t size)
{
	char link[64];
	ssize_t length;
	pid_t pid;
	int error;

	/* Finds the peer's process, as the kernel recorded it at the connection. */
	error = kl_backend_peer_pid(descriptor, &pid);
	if (error != 0)
		return error;

	/* A process outside this process's view has no id here. */
	if (pid <= 0)
		return ENOENT;

	/* A buffer with no room holds no path. */
	if (size == 0)
		return ENAMETOOLONG;

	/* Reads which file the peer's process runs. */
	snprintf(link, sizeof(link), "/proc/%ld/exe", (long)pid);
	length = readlink(link, path, size);
	if (length < 0)
		return errno;

	/* A path that filled the buffer may have been cut, and leaves no room for its end. */
	if ((size_t)length >= size)
		return ENAMETOOLONG;

	/* readlink gives the bytes alone; the path ends here. */
	path[length] = '\0';

	/* Succeeded: path names the peer's program. */
	return 0;
}
