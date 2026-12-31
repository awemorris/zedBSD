/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The files programs have open in one mount (docs/architecture/remote-files.md,
 * "Reading" and "Writing").  Each content of the kernel is a local copy
 * (cache.h) that the framework fills from the server as the kernel asks for its
 * bytes and a little ahead of it.  With changes (change.h) a content may be
 * written: its bytes then are the change's, and an open of a node with a change
 * is answered from them without asking the server.
 *
 * The lock order is the lock of the contents, then the names' lock (folder.h),
 * then the keeper's and the workers' locks.  Nothing of a backend, of userfs
 * or of the cache, and no rf_folders_fresh, is called with the contents' lock
 * held.
 */

#ifndef REMOTEFILES_CONTENT_H
#define REMOTEFILES_CONTENT_H

#include <stdint.h>

#include "userland/base/libuserfs/userfs.h"
#include "userland/desktop/remotefiles/cache.h"
#include "userland/desktop/remotefiles/change.h"
#include "userland/desktop/remotefiles/folder.h"
#include "userland/desktop/remotefiles/server.h"
#include "userland/desktop/remotefiles/work.h"

/* What the contents work with; all of it outlives them. */
struct rf_contents_options {
	struct rf_server *server;
	struct rf_work *work;
	struct rf_folders *folders;
	struct rf_cache *cache;
	struct userfs_session *session;
	uint64_t top;			/* the number the kernel knows as USERFS_ROOT_NODE */
	int64_t stall_ms;		/* 45000 */
	int64_t patience_ms;		/* of one read of the backend; 20000 */
	struct rf_changes *changes;	/* NULL: nothing is written */
};

struct rf_contents;
void rf_contents_defaults(struct rf_contents_options *options);	/* the times above; the rest zero */
int rf_contents_open(const struct rf_contents_options *options, struct rf_contents **contents);
void rf_contents_halt(struct rf_contents *contents);	/* everybody who waits is answered with ECANCELED, transfers are given up */
void rf_contents_close(struct rf_contents *contents);	/* after rf_contents_halt, rf_server_stop and rf_work_close */

/* userfs's operations; each answers the call later or returns an errno. */
int rf_contents_start(struct rf_contents *contents, struct userfs_call *call, uint64_t number, uint64_t content, uint32_t flags);
int rf_contents_fetch(struct rf_contents *contents, struct userfs_call *call, uint64_t content, uint64_t offset, uint64_t length);
void rf_contents_release(struct rf_contents *contents, uint64_t content, uint32_t flags, const struct userfs_attr *attr);
int rf_contents_modify(struct rf_contents *contents, struct userfs_call *call, uint64_t content);
int rf_contents_sync(struct rf_contents *contents, struct userfs_call *call, uint64_t content);
void rf_contents_let(struct rf_contents *contents, uint64_t number);	/* the change of the node is gone */
int rf_contents_shown(struct rf_contents *contents, uint64_t number, struct rf_shown *shown);	/* 1: the node is open or has a change, and this is what it looks like */
unsigned rf_contents_busy(struct rf_contents *contents);	/* how many files programs have open */

/* What the server told of a node, in the kernel's words; node is the kernel's number. */
void rf_contents_attributes(const struct rf_shown *shown, uint64_t node, struct userfs_attr *attr);

#endif
