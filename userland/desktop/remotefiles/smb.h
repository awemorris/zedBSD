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

/* The room of a path under the share, with its NUL. */
#define RF_SMB_PATH_ROOM	4096U

/* The reparse tags of a symbolic link and of a junction. */
#define RF_SMB_TAG_SYMLINK	0xa000000cU
#define RF_SMB_TAG_JUNCTION	0xa0000003U

/*
 * One open file.  It is in the server's list, so that a close of the server
 * frees it.
 */
struct rf_file {
	struct smb_handle handle;
	struct rf_info info;		/* what the open told; the size moves on with the writes */
	int writing;			/* opened to write */
	struct rf_file *next;
	struct rf_file *previous;
};

/* Which request a struct rf_smb_request carries. */
enum rf_smb_request_kind {
	RF_SMB_LIST,		/* path: opens a folder and reads its first names */
	RF_SMB_LIST_NEXT,	/* handle: reads the next names */
	RF_SMB_OPEN,		/* path, open: SMB_OPEN_* */
	RF_SMB_CLOSE,		/* handle */
	RF_SMB_SPACE,
	RF_SMB_FLUSH,		/* handle */
	RF_SMB_SET,		/* handle, change */
	RF_SMB_SET_PATH,	/* path, change: of a link the link itself */
	RF_SMB_LOOK,		/* path: the name itself; a link is not followed */
	RF_SMB_REMOVE,		/* path, folder: the name itself */
	RF_SMB_RENAME,		/* path, to, replace: the name itself */
	RF_SMB_LOOK_FILE	/* handle: the open file, also when its name is gone */
};

/* One request other than a READ or a WRITE: what to ask, and whether it went. */
struct rf_smb_request {
	enum rf_smb_request_kind kind;
	const char *path;		/* under the share */
	const char *to;			/* under the share */
	const struct smb_handle *handle;
	const struct smb_change *change;
	unsigned open;			/* SMB_OPEN_* */
	int folder;			/* what is removed must be a folder; else it must not */
	int replace;			/* a file or an empty folder at to goes away */
	int changes;			/* it changes the server: without an answer call->unsure is set */
	int queued;			/* out: it went to the client, which answers or gives it up */
};

extern const struct rf_backend rf_smb_backend;

/* smb.c: the errno of an answer's status (or else error), with the status's name in call->detail. */
int rf_smb_status(struct rf_call *call, uint32_t status, int error);

/*
 * smb.c: asks and waits.  Returns why there is no answer; the answer's own
 * status is in reply.  data takes a list's names, which the caller frees; it
 * is NULL for the others.
 */
int rf_smb_request(struct rf_smb_server *server, struct rf_call *call, struct rf_smb_request *request, struct smb_client_reply *reply, uint8_t **data);
/* smb.c: what the open file is now, for the table's look_file. */
int rf_smb_look_file(void *server, struct rf_call *call, struct rf_file *file, struct rf_info *info);
/* smb.c: ENOTCONN once the connection has ended, else 0; without the lock. */
int rf_smb_dead(struct rf_smb_server *server);
/* smb.c: the errno of a request that could not be queued: one the client gave up for is ENOTCONN. */
int rf_smb_queue_error(int error);
/* smb.c: puts the folder of the top in front of a path; ENOENT without a share. */
int rf_smb_path(const struct rf_smb_server *server, struct rf_call *call, const char *path, char *full, size_t size);
/* smb.c: says that the connection was lost, when nothing said why. */
void rf_smb_lost_words(struct rf_call *call);

/* smb-write.c: the table's functions that change the server. */
int rf_smb_write(void *server, struct rf_call *call, struct rf_file *file, uint64_t offset, const void *bytes, size_t size);
int rf_smb_resize(void *server, struct rf_call *call, struct rf_file *file, uint64_t size);
int rf_smb_flush(void *server, struct rf_call *call, struct rf_file *file);
int rf_smb_set_file(void *server, struct rf_call *call, struct rf_file *file, unsigned which, const struct rf_info *info);
int rf_smb_set(void *server, struct rf_call *call, const char *path, unsigned which, const struct rf_info *info);
int rf_smb_make_folder(void *server, struct rf_call *call, const char *path, unsigned mode);
int rf_smb_remove_file(void *server, struct rf_call *call, const char *path);
int rf_smb_remove_folder(void *server, struct rf_call *call, const char *path);
int rf_smb_rename(void *server, struct rf_call *call, const char *from, const char *to, unsigned flags);

/* smb-read.c: the table's read. */
int rf_smb_read(void *server, struct rf_call *call, struct rf_file *file, uint64_t offset, uint64_t length, int (*sink)(void *context, uint64_t offset, const void *bytes, size_t size), void *context, uint64_t *end);

/* smb-browse.c: the shares of the host, for the table's browse. */
int rf_smb_browse(void *server, struct rf_call *call, int (*each)(void *context, const char *name, const char *note), void *context);

#endif
