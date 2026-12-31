/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Connecting to an SMB server: the socket, the question for the password, the
 * sign-in, and the share and the folder that become the top (smb-link.h).
 */

#ifndef REMOTEFILES_SMB_CONNECT_H
#define REMOTEFILES_SMB_CONNECT_H

#include <stdint.h>

#include "userland/desktop/remotefiles/backend.h"
#include "userland/desktop/remotefiles/smb-link.h"

/* A signed-in SMB connection and where its top is. */
struct rf_smb_server {
	struct rf_smb *smb;
	uint32_t tree;
	int has_tree;		/* 0 when no share was named */
	uint32_t access;	/* the most the share gives this account; 0: not told */
	char host[256];
	char folder[1024];	/* "" or the folder under the share, without "/" at either end */
	struct rf_file *files;	/* the files the SMB backend (smb.c) holds open, under the connection's lock */
};

/*
 * Connects and signs in.  May ask through asker.  Returns 0 and the server,
 * or one of the errno values of backend.h's open, with the reason in
 * call->detail.
 */
int rf_smb_connect(const struct rf_target *target, const struct rf_asker *asker, struct rf_call *call, struct rf_smb_server **server);
void rf_smb_disconnect(struct rf_smb_server *server);	/* no request is under way; its session is ended by the next sign-in */

/*
 * The facts of a path in the server's tree.  A symbolic link or a junction
 * the server lets be opened is told as what it leads to.
 */
int rf_smb_look_path(struct rf_smb_server *server, struct rf_call *call, const char *path, struct smb_info *info);

#endif
