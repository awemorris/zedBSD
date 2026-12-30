/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The SMB backend of Remote Files (backend.h).  Its server object is the
 * struct rf_smb_server of smb-connect.h.
 */

#ifndef REMOTEFILES_SMB_H
#define REMOTEFILES_SMB_H

#include "userland/desktop/remotefiles/backend.h"
#include "userland/desktop/remotefiles/smb-connect.h"

/*
 * One open file.  It is in the server's list, so that a close of the server
 * frees it.
 */
struct rf_file {
	struct smb_handle handle;
	struct rf_info info;		/* what the open told */
	struct rf_file *next;
	struct rf_file *previous;
};

extern const struct rf_backend rf_smb_backend;

/* smb.c: the errno of an answer's status (or else error), with the status's name in call->detail. */
int rf_smb_status(struct rf_call *call, uint32_t status, int error);

/* smb-read.c: the table's read. */
int rf_smb_read(void *server, struct rf_call *call, struct rf_file *file, uint64_t offset, uint64_t length, int (*sink)(void *context, uint64_t offset, const void *bytes, size_t size), void *context, uint64_t *end);

/* smb-browse.c: the shares of the host, for the table's browse. */
int rf_smb_browse(void *server, struct rf_call *call, int (*each)(void *context, const char *name, const char *note), void *context);

#endif
