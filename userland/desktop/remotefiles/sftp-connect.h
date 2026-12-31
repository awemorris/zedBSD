/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Connecting to an SFTP server as the sftp command would: the user's and the
 * system's ssh configuration, the keys, known_hosts, the questions for the
 * user, and the folder that becomes the top (sftp-session.h).
 */

#ifndef REMOTEFILES_SFTP_CONNECT_H
#define REMOTEFILES_SFTP_CONNECT_H

#include <stdint.h>

#include "userland/desktop/remotefiles/backend.h"
#include "userland/desktop/remotefiles/sftp-session.h"

/* A signed-in SFTP session and where its top is. */
struct rf_sftp_place {
	struct rf_sftp *sftp;
	char *top;			/* absolute, without a trailing "/" ("" for the root) */
	struct rf_abilities abilities;
	uint32_t read_size;		/* of one READ and one WRITE request */
	uint32_t write_size;
	struct rf_file *files;		/* open now; the link's lock guards it */
};

/*
 * Connects and signs in.  May ask through asker.  Returns 0 and the place, or
 * one of the errno values of backend.h's open, with the reason in
 * call->detail.
 */
int rf_sftp_connect(const struct rf_target *target, const struct rf_asker *asker, struct rf_call *call, struct rf_sftp_place **place);
void rf_sftp_disconnect(struct rf_sftp_place *place);	/* no request is under way */

#endif
