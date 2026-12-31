/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The changes of remote files that the server may not have, kept on the disk
 * (docs/architecture/remote-files.md).  Each is a number with its bytes in
 * the file "<number>" and its record in "<number>.edit" of one directory, so
 * that what a program wrote outlives the daemon and a restart of the machine
 * until the server has it.  It knows nothing of the mount or the network.
 *
 * The bytes move from the cache into the directory, and back once the server
 * has them.  They are never deleted before a record on the disk says that the
 * server has all of them, or that nobody wants them.
 *
 * Every function waits for the disk.
 */

#ifndef REMOTEFILES_EDIT_H
#define REMOTEFILES_EDIT_H

#include <stdint.h>
#include <time.h>

#include "userland/desktop/remotefiles/cache.h"

/* How far one change has come, as its record on the disk says. */
enum rf_edit_phase {
	RF_EDIT_OPEN,			/* programs may still change it: after a power failure its bytes may be torn */
	RF_EDIT_CLOSED,			/* whole, and on the disk */
	RF_EDIT_SENT			/* the server has all of it, or nobody wants it: only the files are left to go */
};

/* One change of a remote file that the server may not have.  Used by one thread at a time. */
struct rf_edit {
	uint64_t number;
	char *path;			/* of the remote file */
	enum rf_edit_phase phase;
	int truncated;			/* it began as an empty file */
	int sending;			/* a write was sent since seen: the server may hold a part of it */
	int same_boot;			/* the machine has not started again since the record was written */
	struct rf_version seen;		/* the server's file when it was last known whole */
	struct timespec modified;	/* the times the programs saw last */
	struct timespec changed;
	struct rf_edit *next;		/* of rf_edits_left */
};

/* Where the changes are kept and which run of the machine this is. */
struct rf_edits_options {
	const char *directory;		/* made when missing, 0700; on the file system of the cache */
	const char *boot;		/* 32 digits that differ at each start of the machine */
	struct rf_cache *cache;		/* outlives the edits */
};
struct rf_edits;

/* After the mount stands.  Finishes what was only to be put away; everything else stays and is told by rf_edits_left. */
int rf_edits_open(const struct rf_edits_options *options, struct rf_edits **edits);
void rf_edits_close(struct rf_edits *edits);			/* every rf_edit is gone with it; the files stay */
const char *rf_edits_directory(const struct rf_edits *edits);	/* where the files are; the edits' own */
struct rf_edit *rf_edits_left(struct rf_edits *edits);		/* what an earlier run left, the oldest first; the edits' own */
unsigned rf_edits_broken(const struct rf_edits *edits);		/* files that cannot be understood; they are never deleted */

/* Before the first change of a copy in use: durable when it returns 0.  The file is the edit's then, the struct stays the caller's. */
int rf_edits_take(struct rf_edits *edits, struct rf_copy *copy, struct rf_edit **edit);
/* An empty file in place of the one of version seen; *descriptor: O_RDWR, the caller's. */
int rf_edits_make(struct rf_edits *edits, const char *path, const struct rf_version *seen, struct rf_edit **edit, int *descriptor);
int rf_edits_descriptor(struct rf_edits *edits, const struct rf_edit *edit, int *descriptor);	/* another O_RDWR one */
int rf_edits_sync(int descriptor);	/* the bytes of a change, through a descriptor open since it began: a failure another one was told is still seen */
int rf_edits_save(struct rf_edits *edits, const struct rf_edit *edit);	/* its record, whole or as it was before */
/* The server has it in this version, and the file becomes a copy of the cache; version NULL: nobody wants it.  Frees the edit. */
int rf_edits_end(struct rf_edits *edits, struct rf_edit *edit, const struct rf_version *version);

#endif
