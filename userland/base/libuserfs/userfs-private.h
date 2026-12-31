/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/* What the parts of libuserfs share. */

#ifndef LIBUSERFS_USERFS_PRIVATE_H
#define LIBUSERFS_USERFS_PRIVATE_H

#include "userfs.h"

/* One channel and its mount. */
struct userfs_session {
	int descriptor;				/* of /dev/userfs */
	struct userfs_operations operations;
	void *context;				/* given to every operation */
};

/* A received record, aligned for the request at its start. */
union userfs_message {
	struct userfs_request request;
	unsigned char bytes[USERFS_MESSAGE_MAX];
	uint64_t alignment;
};

/* One request, from its receipt to its answer. */
struct userfs_call {
	struct userfs_session *session;
	uint64_t id;				/* of the reply */
	union userfs_message message;		/* the record, with the names */
};

/* A directory's list being written into an unlinked file. */
struct userfs_list {
	int descriptor;
	uint64_t length;			/* the bytes written so far */
	int error;				/* why the list cannot be used, or 0 */
};

/* The errno an answer may carry: the given one when the kernel takes it, otherwise EIO. */
int userfs_private_error(int error);

#endif
