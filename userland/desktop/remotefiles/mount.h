/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * One server mounted in the home directory through userfs
 * (docs/architecture/remote-files.md, "The mount").  Without a directory for
 * what is not sent the mount is read-only.
 */

#ifndef REMOTEFILES_MOUNT_H
#define REMOTEFILES_MOUNT_H

#include <stddef.h>

#include "userland/desktop/remotefiles/change.h"
#include "userland/desktop/remotefiles/server.h"

#define RF_MOUNT_FOLDER		"Servers"	/* in the home directory; the only place that names it */

/* ~/Servers/<name>, made when it is missing.  0; EEXIST: something is there; or an errno.  kept: a mount an earlier daemon left is taken over. */
int rf_mount_place_make(const char *home, const char *name, int kept, char *path, size_t size);
int rf_mount_place_remove(const char *path);		/* only an empty directory */

/* What rf_mount_open mounts; the texts are copied. */
struct rf_mount_options {
	struct rf_server *server;	/* connected once already */
	const char *scheme;		/* with host: what the mount table shows */
	const char *host;
	const char *directory;		/* where to mount */
	const char *lists;		/* a directory on UFS for the files of the lists */
	const char *cache;		/* a directory on the disk for the copies of the files read, made when missing */
	const char *boot;		/* 32 digits that differ at each start of the machine */
	const char *edits;		/* a directory for what is not sent, on the file system of cache; NULL: the mount is read-only */
	unsigned wait_seconds;		/* for the mount an earlier daemon left; 15 */
	void (*gone)(void *context);	/* once, from a thread of the mount, when it was unmounted; must not call rf_mount_close */
	void (*troubled)(void *context, const struct rf_change_state *state);	/* from a thread of the mount; a change that is not on the server is stuck, or no more; may be NULL */
	void *context;
};

struct rf_mount;
int rf_mount_open(const struct rf_mount_options *options, struct rf_mount **mount);	/* 0 or an errno */
unsigned rf_mount_busy(struct rf_mount *mount);	/* how many files programs have open in it */
void rf_mount_unsent(struct rf_mount *mount, unsigned *waiting, unsigned *blocked);	/* the changes not on the server */
int rf_mount_unsent_list(struct rf_mount *mount, int (*each)(void *context, const struct rf_change_state *state), void *context);	/* rf_changes_list of them */

/*
 * Stops the server too; rf_server_close stays the caller's.  An asker the
 * server is waiting on is made to return ECANCELED by its owner first.
 */
void rf_mount_close(struct rf_mount *mount);

#endif
