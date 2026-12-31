/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * One request of the SFTP backend, sent alone and waited for, and what its
 * files share: the errno of a status, the attributes, the path below the top
 * and the handles (sftp-session.h).
 */

#ifndef REMOTEFILES_SFTP_REQUEST_H
#define REMOTEFILES_SFTP_REQUEST_H

#include <stddef.h>
#include <stdint.h>

#include "userland/desktop/remotefiles/backend.h"
#include "userland/desktop/remotefiles/sftp-connect.h"

/* The longest handle a server gives. */
#define RF_SFTP_HANDLE_MOST	256U

/* An open file: what the server calls it, and what it said of it. */
struct rf_file {
	uint8_t handle[RF_SFTP_HANDLE_MOST];
	size_t handle_size;
	struct rf_info info;		/* as the open told it */
	int writing;			/* opened to change it: the close's answer counts */
	struct rf_file *next;		/* of the place's files */
};

/* The kinds of request that are sent alone and waited for. */
enum rf_sftp_kind {
	RF_SFTP_LSTAT,			/* path */
	RF_SFTP_STAT,			/* path */
	RF_SFTP_READLINK,		/* path; told->text */
	RF_SFTP_OPEN,			/* path, flags (SSH_FXF_*), attrs; told->handle */
	RF_SFTP_OPENDIR,		/* path; told->handle */
	RF_SFTP_FSTAT,			/* file */
	RF_SFTP_STATVFS,		/* path; told->space */
	RF_SFTP_FSETSTAT,		/* file, attrs */
	RF_SFTP_FSYNC,			/* file */
	RF_SFTP_SETSTAT,		/* path, attrs */
	RF_SFTP_MKDIR,			/* path, attrs */
	RF_SFTP_REMOVE,			/* path */
	RF_SFTP_RMDIR,			/* path */
	RF_SFTP_RENAME,			/* path, to */
	RF_SFTP_POSIX_RENAME		/* path, to */
};

/* One request.  What its kind does not name above is 0. */
struct rf_sftp_request {
	enum rf_sftp_kind kind;
	const char *path;		/* relative to the top, as the backend was given it */
	const char *to;
	const struct rf_file *file;
	uint32_t flags;
	const struct ssh_sftp_attrs *attrs;
	int change;			/* it changes the server: call->unsure is set when no answer comes */
};

/* What the server answered, copied. */
struct rf_sftp_told {
	uint32_t code;			/* of a status */
	struct ssh_sftp_attrs attrs;
	struct sftp_client_space space;
	uint8_t handle[RF_SFTP_HANDLE_MOST];
	size_t handle_size;
	char text[SSH_SFTP_PATH_MAX + 1U];
};

/* Sends one request and waits.  0, or the errno of its status (told->code says which), with the server's words in call->detail. */
int rf_sftp_request(struct rf_sftp_place *place, struct rf_call *call, const struct rf_sftp_request *request, struct rf_sftp_told *told);
/*
 * Asks the attributes of an open file and closes it, both in one round trip.
 * The close is queued even when the call has ended.  Returns the close's
 * errno (0 when the server said it closed); *told_attrs says that told holds
 * the attributes.
 */
int rf_sftp_finish_file(struct rf_sftp_place *place, struct rf_call *call, const struct rf_file *file, struct rf_sftp_told *told, int *told_attrs);
/*
 * The files of a place are those a successful open gave and that were not
 * closed: the connection's end frees those still there (rf_sftp_disconnect).
 */
void rf_sftp_keep_file(struct rf_sftp_place *place, struct rf_file *file);	/* an open that succeeded; without the link's lock */
void rf_sftp_drop_file(struct rf_sftp_place *place, struct rf_file *file);	/* out of the place's files, and freed */
/* Queues the close of a handle without waiting for its answer.  With the link's lock held. */
void rf_sftp_forget_handle(struct rf_sftp *sftp, const uint8_t *handle, size_t size);
int rf_sftp_path(const struct rf_sftp_place *place, const char *path, char *out, size_t size);	/* 0 or ENAMETOOLONG */
void rf_sftp_info(const struct ssh_sftp_attrs *attrs, struct rf_info *info);
int rf_sftp_status(uint32_t code);	/* the errno of a status */
/* Copies a status's words as UTF-8 that fits, never splitting a character; other bytes are '?'. */
void rf_sftp_message(const struct sftp_client_reply *reply, char *out, size_t size);

#endif
