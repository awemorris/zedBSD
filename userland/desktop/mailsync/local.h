/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The mail kept on this computer, below ~/Documents/Mail: a folder is a
 * directory and a message one file of the whole message (raw MIME).  The
 * file's name holds the message's date and whether it is unread or a draft,
 * so that no index is needed and a mark never rewrites the message.  The user
 * may add, rename and delete files and folders with other programs.
 *
 * Folders are named by their path below the root ("" is the root itself), and
 * nothing below the root is reached through a symbolic link.
 */

#ifndef MAILSYNC_LOCAL_H
#define MAILSYNC_LOCAL_H

#include <stddef.h>
#include <stdint.h>

/* The marks of a message kept on this computer; its file's name holds them. */
#define MB_LOCAL_UNREAD		1U
#define MB_LOCAL_DRAFT		2U

/* Limits. */
#define MB_LOCAL_BYTES_MAX	((int64_t)256 * 1024 * 1024)
#define MB_LOCAL_DEPTH_MAX	8U
#define MB_LOCAL_FOLDERS_MAX	1000U
#define MB_LOCAL_NAME_ROOM	256	/* of a file's name, with its end */
#define MB_LOCAL_PATH_ROOM	1024	/* of a folder's path below the root */

/* What deleted mail goes to, below the root. */
#define MB_LOCAL_TRASH		"Trash"

/*
 * Folders are named by their path below the root ("" is the root itself).
 * Functions return 0 or an errno value, EINVAL for a path or a name that is
 * not allowed.
 */
int mb_local_root(char *path, size_t room);				/* ~/Documents/Mail, made when missing */

/* Messages.  raw: a descriptor of the whole message, read from its start; when 0 is returned the message is on the disk. */
int mb_local_put(const char *folder, int raw, int64_t length, int64_t date, unsigned flags, char name[MB_LOCAL_NAME_ROOM]);
int mb_local_open(const char *folder, const char *name, int *descriptor);
int mb_local_mark(const char *folder, const char *name, unsigned flags, char renamed[MB_LOCAL_NAME_ROOM]);
int mb_local_move(const char *from, const char *name, const char *to, char renamed[MB_LOCAL_NAME_ROOM]);
int mb_local_remove(const char *folder, const char *name);		/* to Trash; in Trash: for good */
int mb_local_list(const char *folder, int (*each)(void *context, const char *name, int64_t size, int64_t date, unsigned flags), void *context);	/* a value other than 0 from each ends it and is returned */

/* A name for a message's file, for those who place it themselves. */
int mb_local_name(int64_t date, unsigned flags, char name[MB_LOCAL_NAME_ROOM]);

/* Folders. */
int mb_local_folder(const char *parent, const char *name);		/* makes one */
int mb_local_folder_rename(const char *folder, const char *name);
int mb_local_folder_remove(const char *folder);				/* ENOTEMPTY when it holds anything */
int mb_local_folders(int (*each)(void *context, const char *folder, unsigned depth), void *context);	/* by name, a folder before those in it, Trash last */

#endif
