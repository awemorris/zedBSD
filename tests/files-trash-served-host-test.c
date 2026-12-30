/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of which trash an item of another volume goes into
 * (userland/desktop/files/trash.c, unchanged): what is thrown away must be
 * in a trash that the list of trashes holds.
 *
 * The argument is a directory below build/tmp.  Each case has a home and a
 * volume in a directory of its own; stat and lstat are wrapped to give the
 * volume a device of its own, and statvfs is this program's, to name its
 * type.
 */

#include "userland/desktop/files/ops.h"
#include "userland/desktop/files/mounts.h"

#include <keiland/keiland.h>

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>

#define PATH_SIZE 4096

/* The number of failed checks, the case's volume, its type, and how often a path on it was looked at. */
static int failures;
static char volume[PATH_SIZE];
static const char *volume_type;
static unsigned volume_looks;

int __real_stat(const char *path, struct stat *status);
int __wrap_stat(const char *path, struct stat *status);
int __real_lstat(const char *path, struct stat *status);
int __wrap_lstat(const char *path, struct stat *status);

static int on_volume(const char *path);
static void expect(int condition, const char *name, const char *what);
static void check_volume(const char *base, const char *type, int known, int own_trash);

/* Runs the cases; the last line is PASS or FAIL. */
int
main(
	int argc,
	char **argv)
{
	/* The directory for the cases. */
	if (argc != 2)
		return 2;
	unsetenv("XDG_DATA_HOME");

	/* A disk keeps a trash of its own; a served one does not, whether the desktop has told of it or not. */
	check_volume(argv[1], "ufs", 1, 1);
	check_volume(argv[1], "userfs", 1, 0);
	check_volume(argv[1], "userfs", 0, 0);

	/* Tells how it went. */
	if (failures != 0) {
		printf("FAIL %d\n", failures);
		return 1;
	}

	/* Succeeded. */
	printf("PASS\n");
	return 0;
}

/* Throws one file of a volume away and looks for its trash among those listed. */
static void
check_volume(
	const char *base,
	const char *type,
	int known,
	int own_trash)
{
	struct kl_machine_mount mount;
	char root[PATH_SIZE];
	char home[PATH_SIZE + 64];
	char item[PATH_SIZE + 64];
	char trash[FM_OPS_PATH_MAX];
	char **trashes;
	size_t count;
	size_t index;
	int listed;
	int error;
	int match;

	/* The case's home and volume. */
	volume[0] = '\0';
	snprintf(root, sizeof(root), "%s/%s-XXXXXX", base, type);
	if (mkdtemp(root) == NULL) {
		printf("FAIL cannot make %s\n", root);
		exit(1);
	}
	snprintf(home, sizeof(home), "%s/home", root);
	mkdir(home, 0755);
	setenv("HOME", home, 1);
	snprintf(item, sizeof(item), "%s/v", root);
	mkdir(item, 0755);
	snprintf(volume, sizeof(volume), "%s", item);
	volume_type = type;
	snprintf(item, sizeof(item), "%s/v/item", root);
	fclose(fopen(item, "w"));

	/* The mounts as the desktop told them. */
	memset(&mount, 0, sizeof(mount));
	snprintf(mount.path, sizeof(mount.path), "%s", volume);
	snprintf(mount.type, sizeof(mount.type), "%s", type);
	fm_mounts_set(&mount, known != 0 ? 1U : 0U);

	/* The item's trash. */
	error = fm_trash_for(item, trash, sizeof(trash));
	expect(error == 0, type, "there is a trash");
	match = on_volume(trash);
	expect(match == own_trash, type, own_trash != 0 ? "it is the volume's" : "it is the home trash");

	/* It is listed, and a served volume is not looked into for it. */
	volume_looks = 0U;
	error = fm_trash_list(&trashes, &count);
	expect(error == 0, type, "the trashes are listed");
	listed = 0;
	for (index = 0U; index < count; index++) {
		match = strcmp(trashes[index], trash);
		if (match == 0)
			listed = 1;
		free(trashes[index]);
	}
	free(trashes);
	expect(listed != 0, type, "its trash is among them");
	if (own_trash == 0)
		expect(volume_looks == 0U, type, "the list does not touch the volume");
}

/* Tells whether a path is the case's volume or below it. */
static int
on_volume(
	const char *path)
{
	size_t length;

	/* No volume yet. */
	length = strlen(volume);
	if (length == 0U)
		return 0;

	/* The volume, or a path below it. */
	if (strncmp(path, volume, length) != 0)
		return 0;
	return path[length] == '\0' || path[length] == '/';
}

/* Counts a check that did not hold. */
static void
expect(
	int condition,
	const char *name,
	const char *what)
{
	/* A check that held says nothing. */
	if (condition != 0)
		return;

	/* Told with the volume's type. */
	printf("not held on %s: %s\n", name, what);
	failures++;
}

/* Gives the volume a device of its own. */
int
__wrap_stat(
	const char *path,
	struct stat *status)
{
	int result;

	/* The real answer, with another device on the volume. */
	result = __real_stat(path, status);
	if (on_volume(path) != 0) {
		volume_looks++;
		status->st_dev += 1000U;
	}
	return result;
}

/* As stat, for a link itself. */
int
__wrap_lstat(
	const char *path,
	struct stat *status)
{
	int result;

	/* The real answer, with another device on the volume. */
	result = __real_lstat(path, status);
	if (on_volume(path) != 0) {
		volume_looks++;
		status->st_dev += 1000U;
	}
	return result;
}

/* Names the volume's type. */
int
statvfs(
	const char *path,
	struct statvfs *status)
{
	/* Only the volume is asked about. */
	if (on_volume(path) == 0) {
		errno = ENOENT;
		return -1;
	}

	/* The case's type. */
	snprintf(status->f_basetype, sizeof(status->f_basetype), "%s", volume_type);
	return 0;
}
