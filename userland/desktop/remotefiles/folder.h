/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The names of one mount as programs see them (docs/architecture/remote-files.md,
 * "Names" and "Lists and their age"): what is asked about a name or a folder is
 * answered from the lists and attributes told before while they are fresh, else
 * the server is asked on a worker.  Everybody who waits is answered once: with
 * the answer, or with ETIMEDOUT, ECANCELED or why the server cannot be reached.
 */

#ifndef REMOTEFILES_FOLDER_H
#define REMOTEFILES_FOLDER_H

#include <stddef.h>
#include <stdint.h>

#include "userland/desktop/remotefiles/backend.h"
#include "userland/desktop/remotefiles/cache.h"
#include "userland/desktop/remotefiles/server.h"
#include "userland/desktop/remotefiles/work.h"

/* A name as programs see it: a file or a folder, a link as what it leads to. */
struct rf_shown {
	uint64_t number;
	struct rf_info info;		/* kind RF_KIND_FILE or RF_KIND_FOLDER */
};
struct rf_shown_name {
	uint64_t number;
	enum rf_kind kind;
	const char *name;
};

/* Each is called once, without a lock, maybe before the function that was given it returns. */
typedef void rf_look_done(void *context, int error, const struct rf_shown *shown);
/* On a worker, or on another thread with an error.  The names stay until it returns; count 0 and error 0: an empty folder. */
typedef void rf_list_done(void *context, int error, const struct rf_shown_name *names, size_t count);

/* What the folders work with and how long they trust what was told. */
struct rf_folders_options {
	struct rf_server *server;
	struct rf_work *work;
	uint64_t boot_seconds;		/* for the numbers */
	size_t most;			/* nodes; 200000 */
	int64_t life_ms;		/* attributes; 3000 */
	int64_t fresh_ms;		/* a list for OPENDIR; 1000 */
	int64_t look_ms;		/* how long a LOOKUP or GETATTR waits; 10000 */
	int64_t list_ms;		/* how long an OPENDIR waits; 25000 */
};

struct rf_folders;
void rf_folders_defaults(struct rf_folders_options *options);	/* the numbers above; the rest zero */
int rf_folders_open(const struct rf_folders_options *options, struct rf_folders **folders);	/* 0 or an errno */
void rf_folders_halt(struct rf_folders *folders);	/* answers everybody who waits with ECANCELED, and from now on everybody who asks */
void rf_folders_close(struct rf_folders *folders);	/* after rf_folders_halt, rf_server_stop and rf_work_close */

uint64_t rf_folders_top(const struct rf_folders *folders);
void rf_folders_look(struct rf_folders *folders, uint64_t folder, const char *name, rf_look_done *done, void *context);	/* name may be ".." */
void rf_folders_attr(struct rf_folders *folders, uint64_t number, rf_look_done *done, void *context);
void rf_folders_list(struct rf_folders *folders, uint64_t number, rf_list_done *done, void *context);

/* As rf_folders_attr, told by the server at most fresh_ms ago: for an open. */
void rf_folders_fresh(struct rf_folders *folders, uint64_t number, rf_look_done *done, void *context);
/*
 * An open file: its node stays, and a name whose version differs from this one
 * gets a new node.  0 (*path: the file's path, the caller's), ESTALE, or EIO
 * on no memory.  Each hold is given back with rf_folders_let.
 */
int rf_folders_hold(struct rf_folders *folders, uint64_t number, const struct rf_version *version, char **path);
void rf_folders_let(struct rf_folders *folders, uint64_t number);

/*
 * What is not sent yet holds the node: a name that tells another version does
 * not renew it, and while the server cannot be asked, or says that they are
 * not there, the node and the folders above it are still answered.  0, ESTALE,
 * or EIO on no memory.  Each pin is given back with rf_folders_unpin.
 */
int rf_folders_pin(struct rf_folders *folders, uint64_t number);
void rf_folders_unpin(struct rf_folders *folders, uint64_t number);
/*
 * Our own writing made the server's file info; these times are shown for it as
 * long as the server tells that version.
 */
void rf_folders_wrote(struct rf_folders *folders, uint64_t number, const struct rf_info *info, const struct timespec *modified, const struct timespec *changed);
/* Puts the times kept by rf_folders_wrote into info, when it is of that version. */
void rf_folders_show_times(struct rf_folders *folders, uint64_t number, struct rf_info *info);
/* What is known of a node without asking the server: 0, or ESTALE. */
int rf_folders_kept(struct rf_folders *folders, uint64_t number, struct rf_info *info);

#endif
