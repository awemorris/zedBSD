/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Makes the runtime directories of login sessions.
 *
 * /run is root's, and only root writes in it, so /run/user is a directory
 * root made and its names are root's.  That is checked and not assumed: a
 * /run/user that someone else owns or may write is refused, because its
 * names could be exchanged while root works on them.
 */

#include "runtime-dir.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>

/* The longest name of a user's directory: a uid in decimal, and its end. */
#define RUNTIME_NAME_MAX	24U

static int runtime_open_root(const char *root, int *descriptor, const char **step);
static int runtime_give(int descriptor, uid_t uid, gid_t gid, const char **step);

/*
 * Makes a user's runtime directory, or takes the one that is there.
 *
 * What is there is accepted only when it is a directory, not a link, and
 * belongs to the user or to root.
 */
int
session_runtime_prepare(
	const char *root,
	uid_t uid,
	gid_t gid,
	char *directory,
	size_t size,
	const char **step)
{
	char name[RUNTIME_NAME_MAX];
	int root_descriptor;
	int descriptor;
	int length;
	int error;

	/* The directory's name and its path. */
	*step = "name";
	(void)snprintf(name, sizeof(name), "%lu", (unsigned long)uid);
	length = snprintf(directory, size, "%s/%s", root, name);
	if (length < 0 || (size_t)length >= size)
		return ENAMETOOLONG;

	/* The directory it goes in, which only root may change. */
	error = runtime_open_root(root, &root_descriptor, step);
	if (error != 0)
		return error;

	/* Made, or already there from an earlier session. */
	*step = "make";
	error = mkdirat(root_descriptor, name, 0700);
	if (error != 0 && errno != EEXIST) {
		error = errno;
		(void)close(root_descriptor);
		return error;
	}

	/* Opened by its name in that directory, and never through a link. */
	*step = "open";
	descriptor = openat(root_descriptor, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
	if (descriptor < 0) {
		error = errno;
		(void)close(root_descriptor);
		return error;
	}

	/* The user's, and no one else's. */
	error = runtime_give(descriptor, uid, gid, step);
	(void)close(descriptor);
	(void)close(root_descriptor);
	if (error != 0)
		return error;

	/* Succeeded: the directory is the user's. */
	*step = "done";
	return 0;
}

/*
 * Makes a new private directory in the user's runtime directory.
 *
 * The name ends in characters chosen until it is new, so a directory or a
 * link left there earlier is neither used nor followed.
 */
int
session_runtime_private(
	const char *directory,
	const char *name,
	char *path,
	size_t size)
{
	char *made;
	int length;

	/* The name, and the places mkdtemp() fills. */
	length = snprintf(path, size, "%s/%s.XXXXXX", directory, name);
	if (length < 0 || (size_t)length >= size)
		return ENAMETOOLONG;

	/* A directory that was not there before, mode 0700. */
	made = mkdtemp(path);
	if (made == NULL)
		return errno;

	/* Succeeded: the path names the new directory. */
	return 0;
}

/* Opens the directory of the runtime directories, made when it is missing, when only this user (root) may change it. */
static int
runtime_open_root(
	const char *root,
	int *descriptor,
	const char **step)
{
	struct stat status;
	uid_t self;
	int opened;
	int error;

	/* Made by the first session after a boot; the open tells what is there. */
	(void)mkdir(root, 0755);
	*step = "open the parent";
	opened = open(root, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
	if (opened < 0)
		return errno;

	/* What was opened. */
	error = fstat(opened, &status);
	if (error != 0) {
		error = errno;
		(void)close(opened);
		return error;
	}

	/* Refuses one whose names someone else could exchange. */
	*step = "check the parent";
	self = geteuid();
	if (status.st_uid != self || (status.st_mode & (S_IWGRP | S_IWOTH)) != 0) {
		(void)close(opened);
		return EPERM;
	}

	/* Succeeded: the caller closes the descriptor. */
	*descriptor = opened;
	return 0;
}

/* Gives an open directory to the user, when it is the user's already or this user's (root's) own. */
static int
runtime_give(
	int descriptor,
	uid_t uid,
	gid_t gid,
	const char **step)
{
	struct stat status;
	uid_t self;
	int error;

	/* Whose it is now. */
	*step = "check";
	error = fstat(descriptor, &status);
	if (error != 0)
		return errno;

	/* Refuses a directory of anyone else. */
	self = geteuid();
	if (status.st_uid != uid && status.st_uid != self)
		return EPERM;

	/* The user's from here on. */
	*step = "set the owner";
	error = fchown(descriptor, uid, gid);
	if (error != 0)
		return errno;

	/* Closed to everyone else. */
	*step = "set the mode";
	error = fchmod(descriptor, 0700);
	if (error != 0)
		return errno;

	/* Succeeded: only the user enters it. */
	return 0;
}
