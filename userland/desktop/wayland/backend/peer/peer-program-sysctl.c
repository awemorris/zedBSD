/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The program of a connection's peer where the system answers
 * KERN_PROC_PATHNAME by process (zedBSD and FreeBSD; keiland-backend.h).
 */

#include "userland/desktop/wayland/backend/keiland-backend.h"

#include <errno.h>
#include <sys/types.h>
#include <sys/sysctl.h>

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
	int name[4];
	size_t length;
	pid_t pid;
	int error;
	int status;

	/* Finds the peer's process, as the system recorded it at the connection. */
	error = kl_backend_peer_pid(descriptor, &pid);
	if (error != 0)
		return error;

	/* A process id that names no process would ask about the caller itself. */
	if (pid <= 0)
		return ENOENT;

	/* A buffer with no room holds no path. */
	if (size == 0)
		return ENAMETOOLONG;

	/* Asks the system for the path the peer's program was started from. */
	name[0] = CTL_KERN;
	name[1] = KERN_PROC;
	name[2] = KERN_PROC_PATHNAME;
	name[3] = (int)pid;
	length = size;
	status = sysctl(name, 4, path, &length, NULL, 0);
	if (status != 0) {
		/* The system's word for a buffer too small is out of memory. */
		if (errno == ENOMEM)
			return ENAMETOOLONG;

		return errno;
	}

	/* An answer of no bytes is no path. */
	if (length == 0)
		return ENOENT;

	/*
	 * The path ends within the answer, even when the peer was running a new
	 * program while it was read.
	 */
	path[length - 1U] = '\0';
	if (path[0] == '\0')
		return ENOENT;

	/* Succeeded: path names the peer's program. */
	return 0;
}
