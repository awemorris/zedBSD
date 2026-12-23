/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The directories a check of the file manager makes for one run, and their
 * removal once the run has passed.  Only a directory this run made with
 * mkdtemp is ever removed, only when it is below /dev/shm or the tree's
 * build/tmp, and without following a link or entering another file system.
 * The programs run from the top of the tree.
 */

#ifndef FILES_RUN_FOLDER_H
#define FILES_RUN_FOLDER_H

#include <sys/types.h>

#define RUN_FOLDER_PATH		4096

/*
 * One directory this run made: its path, and which directory that was, so
 * that another one put under the same path is not removed.
 */
struct run_folder {
	char path[RUN_FOLDER_PATH];
	dev_t device;
	ino_t inode;
};

/*
 * Makes a new directory `name`-XXXXXX in `parent` and keeps it in `folder`.
 * Returns 0, or an errno value and leaves `folder` with an empty path.
 */
int run_folder_make(struct run_folder *folder, const char *parent, const char *name);

/*
 * Removes the directories and everything in them.  Nothing is removed when
 * one of them may not be.  Returns 0, or -1 after telling what failed.
 */
int run_folders_remove(const struct run_folder *folders, int count);

/* Tells where the directories are, when they are kept. */
void run_folders_tell(const struct run_folder *folders, int count);

#endif
