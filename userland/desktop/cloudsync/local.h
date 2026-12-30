/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The files not synced, dealt with on this computer: their content moved into
 * a folder of the home and their waiting changes then given up, or the changes
 * given up alone.  The content is in the home, read back and the same, before
 * anything of the account's is let go.
 */

#ifndef CLOUDSYNC_LOCAL_H
#define CLOUDSYNC_LOCAL_H

#include <limits.h>
#include <stddef.h>
#include <stdint.h>

struct cl_run_view;
struct ol_cancel;

/* The newest content of one thing and where it goes from the top: the folders and the shown name. */
struct cl_local_content {
	char source[PATH_MAX];		/* the store's file; "" when it has none */
	char sha256[65];		/* of a payload; "" when not known */
	char folder[PATH_MAX];		/* "" at the top, else "/a/b" */
	char name[256];
	int64_t modified;		/* -1: the source's */
	int directory;			/* a folder the service has not */
};

/* Puts the bytes of source under folder (made with its parents) by a name that is free, whole or not at all. */
int cl_local_put(const char *folder, const char *name, int source, uint64_t size, const char *sha256, int64_t modified, struct ol_cancel *cancel, char *path, size_t room);
int cl_local_move(struct cl_run_view *run, const char *key, char *path, size_t room, unsigned *count);	/* MOVE_LOCAL; path: the folder moved to */
int cl_local_drop(struct cl_run_view *run, const char *key);						/* DROP */
int cl_local_content(struct cl_run_view *run, const char *object, struct cl_local_content *content);	/* with the account locked; EBUSY while written */

#endif
