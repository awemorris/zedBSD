/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The writing of the desktop folder's lines in the user's directories' file
 * (user-dirs.h names the file and reads the folder).
 *
 * While the desktop shows a folder of an online account, the file has three
 * lines: XDG_DESKTOP_DIR with that folder, KEILAND_DESKTOP_ACCOUNT with the
 * account, and KEILAND_DESKTOP_LOCAL with the value the desktop folder had
 * on this computer, which turning the account's folder off puts back.  Every
 * other line stays as it is, byte for byte.
 *
 * Several programs write the file, so each change reads, decides and writes
 * under a lock (keiland/desktop-dir.lock of the configuration directory),
 * and the new file is written beside the old one and renamed over it.
 */

#ifndef KEILAND_USER_DIRS_WRITE_H
#define KEILAND_USER_DIRS_WRITE_H

#include "userland/desktop/user-dirs.h"

/* The room of an account's id, its end included. */
#define USER_DIRS_ACCOUNT	64U

/* What the user's directories' file says of the desktop's folder. */
struct user_dirs_cloud {
	int on;					/* 1: a folder of an online account; the other two are then set */
	char account[USER_DIRS_ACCOUNT];
	char folder[USER_DIRS_ROOM];		/* the desktop's folder, as user_dirs_desktop gives it */
	char local[USER_DIRS_ROOM];		/* this computer's: what off goes back to (the same as folder when on is 0) */
};

/* Each returns 0 or an errno value. */
int user_dirs_cloud_read(const char *home, struct user_dirs_cloud *cloud);
int user_dirs_cloud_on(const char *home, const char *account, const char *folder);
int user_dirs_cloud_move(const char *home, const char *account, const char *folder);
int user_dirs_cloud_off(const char *home, const char *account);

#endif
