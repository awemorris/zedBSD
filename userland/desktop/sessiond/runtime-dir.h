/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The runtime directories of login sessions (runtime-dir.c).
 *
 * sessiond makes /run/user/UID for the session at the display, and rdpd for
 * a remote one.  Both do it here, so that one rule says what is accepted:
 * a program that runs as root changes the owner and the mode only of a
 * directory it has open and has looked at, never of a path.
 */

#ifndef SESSIOND_RUNTIME_DIR_H
#define SESSIOND_RUNTIME_DIR_H

#include <stddef.h>
#include <sys/types.h>

/* Where the users' runtime directories are. */
#define SESSION_RUNTIME_ROOT	"/run/user"

/*
 * Makes a user's runtime directory, ROOT/UID: mode 0700, the user's.
 *
 * It runs as root, and returns 0 with the path in directory, or an errno
 * value with the step that failed in step.
 */
int session_runtime_prepare(const char *root, uid_t uid, gid_t gid, char *directory, size_t size, const char **step);

/*
 * Makes a new directory, mode 0700, in the user's runtime directory, for one
 * session that must not share it with another.
 *
 * It runs as the user, after the privileges are dropped: everything in the
 * runtime directory is the user's to change at any time, so root makes and
 * changes nothing there.  It returns 0 with the path in path, or an errno
 * value.
 */
int session_runtime_private(const char *directory, const char *name, char *path, size_t size);

#endif
