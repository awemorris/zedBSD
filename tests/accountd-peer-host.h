/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test shim providing getpeereid(3) over Linux SO_PEERCRED.
 */

#ifndef ACCOUNTD_PEER_HOST_H
#define ACCOUNTD_PEER_HOST_H

#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include <stddef.h>
#include <sys/socket.h>
#include <sys/types.h>

/* Reads the effective user and group ids of the peer on a local socket. */
static inline int
getpeereid(
	int descriptor,
	uid_t *euid,
	gid_t *egid)
{
	struct ucred credentials;
	socklen_t size;
	int status;

	/* Asks the kernel for the peer's credentials on the socket. */
	size = sizeof(credentials);
	status = getsockopt(descriptor, SOL_SOCKET, SO_PEERCRED, &credentials, &size);
	if (status != 0)
		return -1;

	/* Writes the peer's effective user id when the caller asks for it. */
	if (euid != NULL)
		*euid = credentials.uid;

	/* Writes the peer's effective group id when the caller asks for it. */
	if (egid != NULL)
		*egid = credentials.gid;

	/* Succeeded: the peer's credentials were read. */
	return 0;
}

#endif
