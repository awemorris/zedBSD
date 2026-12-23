/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test for the runtime directories of login sessions
 * (userland/desktop/sessiond/runtime-dir.c), which sessiond and rdpd make.
 *
 * The source is included, and runs on real directories below the one the
 * test is given.  Only the owners are kept by the test, because an ordinary
 * user cannot give a file away: what the test makes counts as root's, the
 * source runs as root, and each change of an owner is written down with the
 * file it reached.
 *
 * It checks what is there after each call: a directory that is accepted is
 * the user's and 0700; a link, a file, a directory of someone else, and a
 * parent that others may change are refused, and what a link leads to keeps
 * its owner and its mode.
 *
 * Build and run: sh tests/session-runtime-host-test.sh
 */

#include "runtime-dir.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* The user the directories are made for, and someone else. */
#define USER_UID	1000U
#define USER_GID	2000U
#define OTHER_UID	1001U

/* The most files whose owner the test keeps. */
#define OWNERS_MAX	32U

/* A file that is not root's: which one, and whose. */
struct owner {
	dev_t device;
	ino_t inode;
	uid_t uid;
	gid_t gid;
};

/* The owners written down, for the whole run. */
static struct owner owners[OWNERS_MAX];
static unsigned owner_count;

/* The directory every case makes its own in. */
static const char *base;

static unsigned checks;
static unsigned failures;

/* Finds a file's owner; NULL when it is still root's. */
static struct owner *
owner_find(const struct stat *status)
{
	unsigned index;

	for (index = 0; index < owner_count; index++) {
		if (owners[index].device == status->st_dev && owners[index].inode == status->st_ino)
			return &owners[index];
	}
	return NULL;
}

/* Writes down whose a file is now. */
static void
owner_set(const struct stat *status, uid_t uid, gid_t gid)
{
	struct owner *owner;

	owner = owner_find(status);
	if (owner == NULL) {
		if (owner_count == OWNERS_MAX) {
			printf("FAIL: too many owners\n");
			exit(2);
		}
		owner = &owners[owner_count];
		owner_count++;
	}
	owner->device = status->st_dev;
	owner->inode = status->st_ino;
	owner->uid = uid;
	owner->gid = gid;
}

/* Puts the kept owner in a file's attributes. */
static int
owner_show(int result, struct stat *status)
{
	struct owner *owner;

	if (result != 0)
		return result;
	owner = owner_find(status);
	status->st_uid = 0;
	status->st_gid = 0;
	if (owner != NULL) {
		status->st_uid = owner->uid;
		status->st_gid = owner->gid;
	}
	return 0;
}

static int
test_fstat(int descriptor, struct stat *status)
{
	return owner_show(fstat(descriptor, status), status);
}

static int
test_lstat(const char *path, struct stat *status)
{
	return owner_show(lstat(path, status), status);
}

static int
test_fchown(int descriptor, uid_t uid, gid_t gid)
{
	struct stat status;

	if (fstat(descriptor, &status) != 0)
		return -1;
	owner_set(&status, uid, gid);
	return 0;
}

/* chown() follows a link, as the system's does. */
static int
test_chown(const char *path, uid_t uid, gid_t gid)
{
	struct stat status;

	if (stat(path, &status) != 0)
		return -1;
	owner_set(&status, uid, gid);
	return 0;
}

static uid_t
test_geteuid(void)
{
	return 0;
}

#define fstat	test_fstat
#define lstat	test_lstat
#define fchown	test_fchown
#define chown	test_chown
#define geteuid	test_geteuid
#include RUNTIME_SOURCE
#undef fstat
#undef lstat
#undef fchown
#undef chown
#undef geteuid

/* Counts one check and says where a failed one is. */
static void
check(const char *name, int condition, int line)
{
	checks++;
	if (!condition) {
		failures++;
		printf("FAIL line %d: %s\n", line, name);
	}
}

#define CHECK(condition) check(#condition, (condition) != 0, __LINE__)

/* Makes a new directory for a case, and the path of its "user" directory. */
static void
new_case(char *top, size_t top_size, char *root, size_t root_size)
{
	(void)snprintf(top, top_size, "%s/case.XXXXXX", base);
	if (mkdtemp(top) == NULL) {
		perror("mkdtemp");
		exit(2);
	}
	(void)snprintf(root, root_size, "%s/user", top);
}

/* Joins a directory and a name. */
static void
join(char *path, size_t size, const char *directory, const char *name)
{
	int length;

	length = snprintf(path, size, "%s/%s", directory, name);
	if (length < 0 || (size_t)length >= size) {
		printf("FAIL: a path is too long\n");
		exit(2);
	}
}

/* Tells whether a path is itself a directory (not a link to one) of this owner and mode. */
static int
is_directory(const char *path, uid_t uid, mode_t mode)
{
	struct stat status;

	if (test_lstat(path, &status) != 0)
		return 0;
	return S_ISDIR(status.st_mode) && status.st_uid == uid && (status.st_mode & 07777) == mode;
}

/* Tells whether a path is of this group. */
static int
is_group(const char *path, gid_t gid)
{
	struct stat status;

	if (test_lstat(path, &status) != 0)
		return 0;
	return status.st_gid == gid;
}

/* Tells whether a path names nothing. */
static int
is_absent(const char *path)
{
	struct stat status;

	return lstat(path, &status) != 0 && errno == ENOENT;
}

/* The first session after a boot, and the next one of the same user. */
static void
test_made(void)
{
	char top[400];
	char root[512];
	char path[600];
	char expected[600];
	const char *step;
	int error;

	new_case(top, sizeof(top), root, sizeof(root));
	join(expected, sizeof(expected), root, "1000");
	error = session_runtime_prepare(root, USER_UID, USER_GID, path, sizeof(path), &step);
	CHECK(error == 0);
	CHECK(strcmp(path, expected) == 0);
	CHECK(is_directory(root, 0, 0755));
	CHECK(is_group(root, 0));
	CHECK(is_directory(expected, USER_UID, 0700));
	CHECK(is_group(expected, USER_GID));

	/* The same directory again, whose mode the user had opened. */
	CHECK(chmod(expected, 0777) == 0);
	error = session_runtime_prepare(root, USER_UID, USER_GID, path, sizeof(path), &step);
	CHECK(error == 0);
	CHECK(is_directory(expected, USER_UID, 0700));

	/* A path that does not fit is refused. */
	error = session_runtime_prepare(root, USER_UID, USER_GID, path, 8U, &step);
	CHECK(error == ENAMETOOLONG);
}

/* A link in the place of the user's directory. */
static void
test_link(void)
{
	char top[400];
	char root[512];
	char place[600];
	char target[600];
	char path[600];
	const char *step;
	int error;

	new_case(top, sizeof(top), root, sizeof(root));
	join(place, sizeof(place), root, "1000");
	join(target, sizeof(target), top, "target");
	CHECK(mkdir(root, 0755) == 0);
	CHECK(mkdir(target, 0755) == 0);
	CHECK(symlink("../target", place) == 0);
	error = session_runtime_prepare(root, USER_UID, USER_GID, path, sizeof(path), &step);
	CHECK(error != 0);
	CHECK(is_directory(target, 0, 0755));
}

/* A file, and a directory of someone else, in the place of the user's directory. */
static void
test_foreign(void)
{
	char top[400];
	char root[512];
	char place[600];
	char path[600];
	struct stat status;
	const char *step;
	int descriptor;
	int error;

	/* A file stays as it is. */
	new_case(top, sizeof(top), root, sizeof(root));
	join(place, sizeof(place), root, "1000");
	CHECK(mkdir(root, 0755) == 0);
	descriptor = open(place, O_WRONLY | O_CREAT | O_EXCL, 0644);
	CHECK(descriptor >= 0);
	(void)close(descriptor);
	error = session_runtime_prepare(root, USER_UID, USER_GID, path, sizeof(path), &step);
	CHECK(error == ENOTDIR);
	CHECK(test_lstat(place, &status) == 0);
	CHECK(S_ISREG(status.st_mode) && status.st_uid == 0 && (status.st_mode & 07777) == 0644);

	/* So does the directory of another user. */
	new_case(top, sizeof(top), root, sizeof(root));
	join(place, sizeof(place), root, "1000");
	CHECK(mkdir(root, 0755) == 0);
	CHECK(mkdir(place, 0755) == 0);
	CHECK(test_chown(place, OTHER_UID, OTHER_UID) == 0);
	error = session_runtime_prepare(root, USER_UID, USER_GID, path, sizeof(path), &step);
	CHECK(error == EPERM);
	CHECK(is_directory(place, OTHER_UID, 0755));
}

/* A parent whose names someone else could change. */
static void
test_parent(void)
{
	static const mode_t open_modes[] = { 0777, 01777, 0775 };
	char top[400];
	char root[512];
	char target[600];
	char place[600];
	char path[600];
	const char *step;
	unsigned index;
	int error;

	/* One that others may write. */
	for (index = 0; index < sizeof(open_modes) / sizeof(open_modes[0]); index++) {
		new_case(top, sizeof(top), root, sizeof(root));
		join(place, sizeof(place), root, "1000");
		CHECK(mkdir(root, 0755) == 0);
		CHECK(chmod(root, open_modes[index]) == 0);
		error = session_runtime_prepare(root, USER_UID, USER_GID, path, sizeof(path), &step);
		CHECK(error == EPERM);
		CHECK(is_absent(place));
	}

	/* One that belongs to someone else. */
	new_case(top, sizeof(top), root, sizeof(root));
	join(place, sizeof(place), root, "1000");
	CHECK(mkdir(root, 0755) == 0);
	CHECK(test_chown(root, OTHER_UID, OTHER_UID) == 0);
	error = session_runtime_prepare(root, USER_UID, USER_GID, path, sizeof(path), &step);
	CHECK(error == EPERM);
	CHECK(is_absent(place));

	/* One that is a link. */
	new_case(top, sizeof(top), root, sizeof(root));
	join(target, sizeof(target), top, "target");
	join(place, sizeof(place), target, "1000");
	CHECK(mkdir(target, 0755) == 0);
	CHECK(symlink("target", root) == 0);
	error = session_runtime_prepare(root, USER_UID, USER_GID, path, sizeof(path), &step);
	CHECK(error != 0);
	CHECK(is_absent(place));
}

/* The directory of one remote session, made in the user's. */
static void
test_private(void)
{
	char top[400];
	char root[512];
	char target[600];
	char other[600];
	char place[600];
	char first[700];
	char second[700];
	struct stat status;
	struct stat again;
	int error;

	/* A link and another session's directory are there under the name already. */
	new_case(top, sizeof(top), root, sizeof(root));
	CHECK(mkdir(root, 0700) == 0);
	join(target, sizeof(target), top, "target");
	join(place, sizeof(place), root, "rdp-7");
	CHECK(mkdir(target, 0755) == 0);
	CHECK(symlink("../target", place) == 0);
	join(other, sizeof(other), root, "rdp-8");
	CHECK(mkdir(other, 0755) == 0);

	/* The session gets one that is new, and leaves those alone. */
	error = session_runtime_private(root, "rdp-7", first, sizeof(first));
	CHECK(error == 0);
	CHECK(lstat(first, &status) == 0);
	CHECK(S_ISDIR(status.st_mode) && (status.st_mode & 07777) == 0700);
	CHECK(is_directory(target, 0, 0755));

	/* Two sessions never share one. */
	error = session_runtime_private(root, "rdp-8", second, sizeof(second));
	CHECK(error == 0);
	CHECK(lstat(second, &status) == 0);
	CHECK(lstat(other, &again) == 0);
	CHECK(status.st_ino != again.st_ino);
	CHECK(is_directory(other, 0, 0755));

	/* A directory that is not there, or a path that does not fit, gives none. */
	join(place, sizeof(place), top, "missing");
	error = session_runtime_private(place, "rdp-7", first, sizeof(first));
	CHECK(error == ENOENT);
	error = session_runtime_private(root, "rdp-7", first, 8U);
	CHECK(error == ENAMETOOLONG);
}

int
main(int argc, char **argv)
{
	/* The directory to work in; the modes are the ones the source asks for. */
	if (argc != 2) {
		printf("usage: %s DIRECTORY\n", argv[0]);
		return 2;
	}
	base = argv[1];
	(void)umask(022);

	test_made();
	test_link();
	test_foreign();
	test_parent();
	test_private();

	printf("session-runtime-host-test: %u checks, %u failures\n", checks, failures);
	if (failures != 0U) {
		printf("session-runtime-host-test: FAIL\n");
		return 1;
	}
	printf("session-runtime-host-test: PASS\n");
	return 0;
}
