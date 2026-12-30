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

#include <stddef.h>
#include <stdint.h>

struct cl_run_view;
struct ol_cancel;

/* Puts the bytes of source under folder (made with its parents) by a name that is free, whole or not at all. */
int cl_local_put(const char *folder, const char *name, int source, uint64_t size, const char *sha256, int64_t modified, struct ol_cancel *cancel, char *path, size_t room);
int cl_local_move(struct cl_run_view *run, const char *key, char *path, size_t room, unsigned *count);	/* MOVE_LOCAL; path: the folder moved to */
int cl_local_drop(struct cl_run_view *run, const char *key);						/* DROP */

#endif
