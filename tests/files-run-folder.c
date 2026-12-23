/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The directories of one run of a check of the file manager (see
 * files-run-folder.h).  The removal walks by descriptors: each name is
 * looked at without following a link (a link is removed, not what it names),
 * a directory is opened with O_NOFOLLOW and must be the one looked at, and
 * nothing on another file system is entered or removed.
 */

#include "tests/files-run-folder.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* The two places a run's directories may be. */
#define RUN_PLACE_SHARED	"/dev/shm"
#define RUN_PLACE_BUILD		"build/tmp"

static int may_remove(const struct run_folder *folder);
static int is_below(const char *path, const char *place);
static int remove_folder(const struct run_folder *folder);
static int empty_directory(int descriptor, dev_t device);
static int remove_entry(int descriptor, const char *name, dev_t device);

/*
 * Makes a new directory for this run.
 *
 * The parent is resolved first, so the path kept names no link.
 */
int
run_folder_make(
	struct run_folder *folder,
	const char *parent,
	const char *name)
{
	char pattern[RUN_FOLDER_PATH];
	struct stat status;
	char *resolved;
	char *made;
	int written;
	int result;

	/* Nothing is kept until the directory exists. */
	folder->path[0] = '\0';
	folder->device = 0;
	folder->inode = 0;

	/* The parent without any link in it. */
	resolved = realpath(parent, NULL);
	if (resolved == NULL)
		return errno;
	written = snprintf(pattern, sizeof(pattern), "%s/%s-XXXXXX", resolved, name);
	free(resolved);
	if (written < 0 || (size_t)written >= sizeof(pattern))
		return ENAMETOOLONG;

	/* The directory itself. */
	made = mkdtemp(pattern);
	if (made == NULL)
		return errno;

	/* Which directory that was. */
	result = lstat(made, &status);
	if (result != 0)
		return errno;
	strcpy(folder->path, made);
	folder->device = status.st_dev;
	folder->inode = status.st_ino;

	/* Succeeded. */
	return 0;
}

/*
 * Removes the directories of a run that passed.
 *
 * Every one is checked before the first is touched.
 */
int
run_folders_remove(
	const struct run_folder *folders,
	int count)
{
	int index;
	int allowed;
	int error;
	int failed;

	/* None is removed when one of them is not a place a run makes. */
	failed = 0;
	for (index = 0; index < count; index++) {
		allowed = may_remove(&folders[index]);
		if (allowed == 0) {
			printf("not removed (not below %s or %s): '%s'\n", RUN_PLACE_SHARED, RUN_PLACE_BUILD, folders[index].path);
			failed = 1;
		}
	}

	if (failed != 0)
		return -1;

	/* Each one with what is in it. */
	for (index = 0; index < count; index++) {
		error = remove_folder(&folders[index]);
		if (error != 0) {
			printf("cannot remove %s: %s\n", folders[index].path, strerror(error));
			return -1;
		}

		printf("removed %s\n", folders[index].path);
	}

	/* Succeeded. */
	return 0;
}

/* Tells where the directories are, when they are kept. */
void
run_folders_tell(
	const struct run_folder *folders,
	int count)
{
	int index;

	/* One line for each that was made. */
	for (index = 0; index < count; index++) {
		if (folders[index].path[0] != '\0')
			printf("directory of this run: %s\n", folders[index].path);
	}

	/* The lines are read even when the run is cut off. */
	fflush(stdout);
}

/* Tells whether a path is one that a run may remove. */
static int
may_remove(
	const struct run_folder *folder)
{
	char *resolved;
	int difference;
	int below;

	/* Neither nothing nor the root. */
	if (folder->path[0] == '\0')
		return 0;
	difference = strcmp(folder->path, "/");
	if (difference == 0)
		return 0;

	/* The path still names no link. */
	resolved = realpath(folder->path, NULL);
	if (resolved == NULL)
		return 0;
	difference = strcmp(resolved, folder->path);
	free(resolved);
	if (difference != 0)
		return 0;

	/* In the shared memory or the tree's scratch place. */
	below = is_below(folder->path, RUN_PLACE_SHARED);
	if (below != 0)
		return 1;
	below = is_below(folder->path, RUN_PLACE_BUILD);
	if (below != 0)
		return 1;

	/* Anywhere else. */
	return 0;
}

/* Tells whether a path without links is inside a place, not the place itself. */
static int
is_below(
	const char *path,
	const char *place)
{
	char *resolved;
	size_t length;
	int difference;
	int below;

	resolved = realpath(place, NULL);
	if (resolved == NULL)
		return 0;

	/* The place, a slash, and at least one character more. */
	length = strlen(resolved);
	difference = strncmp(path, resolved, length);
	free(resolved);
	below = 0;
	if (difference == 0 && path[length] == '/' && path[length + 1U] != '\0')
		below = 1;

	/* Reports whether it is inside. */
	return below;
}

/* Removes one directory of a run, the one this run made and no other. */
static int
remove_folder(
	const struct run_folder *folder)
{
	char parent[RUN_FOLDER_PATH];
	struct stat status;
	char *name;
	int outer;
	int inner;
	int result;
	int error;

	/* The directory above and the name in it. */
	strcpy(parent, folder->path);
	name = strrchr(parent, '/');
	if (name == NULL || name == parent || name[1] == '\0')
		return EINVAL;
	*name = '\0';
	name++;

	/* Both opened without following a link. */
	outer = open(parent, O_RDONLY | O_DIRECTORY | O_NOFOLLOW);
	if (outer < 0)
		return errno;
	inner = openat(outer, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW);
	if (inner < 0) {
		error = errno;
		close(outer);
		return error;
	}

	/* It must be the very directory that was made. */
	result = fstat(inner, &status);
	if (result != 0 || status.st_dev != folder->device || status.st_ino != folder->inode) {
		close(inner);
		close(outer);
		return ESTALE;
	}

	/* What is in it, then itself. */
	error = empty_directory(inner, folder->device);
	if (error == 0) {
		result = unlinkat(outer, name, AT_REMOVEDIR);
		if (result != 0)
			error = errno;
	}

	close(outer);

	/* Reports how it went. */
	return error;
}

/* Removes everything in an open directory; the descriptor is closed. */
static int
empty_directory(
	int descriptor,
	dev_t device)
{
	DIR *directory;
	struct dirent *entry;
	int difference;
	int error;

	directory = fdopendir(descriptor);
	if (directory == NULL) {
		error = errno;
		close(descriptor);
		return error;
	}

	/* One entry at a time, until the end or a failure. */
	error = 0;
	while (error == 0) {
		errno = 0;
		entry = readdir(directory);
		if (entry == NULL) {
			error = errno;
			break;
		}

		/* The directory itself and the one above are not its contents. */
		difference = strcmp(entry->d_name, ".");
		if (difference == 0)
			continue;
		difference = strcmp(entry->d_name, "..");
		if (difference == 0)
			continue;
		error = remove_entry(dirfd(directory), entry->d_name, device);
	}

	closedir(directory);

	/* Reports how it went. */
	return error;
}

/* Removes one name in a directory, and what a directory of that name holds. */
static int
remove_entry(
	int descriptor,
	const char *name,
	dev_t device)
{
	struct stat status;
	struct stat opened;
	int child;
	int result;
	int error;

	/* What the name is itself, not what a link names. */
	result = fstatat(descriptor, name, &status, AT_SYMLINK_NOFOLLOW);
	if (result != 0)
		return errno;
	if (status.st_dev != device)
		return EXDEV;

	/* Anything but a directory goes by its name alone. */
	if (!S_ISDIR(status.st_mode)) {
		result = unlinkat(descriptor, name, 0);
		if (result != 0)
			return errno;
		return 0;
	}

	/* A directory is emptied first, the one looked at and on this file system. */
	child = openat(descriptor, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW);
	if (child < 0)
		return errno;
	result = fstat(child, &opened);
	if (result != 0 || opened.st_dev != device || opened.st_ino != status.st_ino) {
		close(child);
		return EXDEV;
	}

	error = empty_directory(child, device);
	if (error != 0)
		return error;

	/* Then the directory's own name. */
	result = unlinkat(descriptor, name, AT_REMOVEDIR);
	if (result != 0)
		return errno;

	/* Succeeded. */
	return 0;
}
