/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the directories sysinst's upgrade must have whatever their
 * class (BUG-790: /var/tmp was missing from an installed system, and a path
 * under var is the upgrade's "preserve" class, so it was never made).  The
 * test checks su_required_directory_mode(), that the class rule still
 * preserves var as a whole, and that su_required_dirs_make() makes the
 * directory in a temporary root (missing, again, wrong mode, not a
 * directory; var/tmp, var/mail and shm).  That su_base_after() calls it is checked by
 * tests/sysinst-after-required-dirs-host-test.sh.
 *
 *   mkdir -p build/tmp/sysinst-include
 *   ln -sfn $PWD/include/libc/compat build/tmp/sysinst-include/compat
 *   cc -std=gnu99 -Wall -Wextra -Werror -D_GNU_SOURCE -I. \
 *      -Ibuild/tmp/sysinst-include -Iuserland/base/sysinst \
 *      tests/sysinst-required-dirs-host-test.c -o build/tmp/sysinst-required-dirs-host-test
 *   build/tmp/sysinst-required-dirs-host-test
 *
 * It prints "sysinst-required-dirs-host-test: PASS" at the end.
 */

#include "../userland/base/sysinst/classify.c"

#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>

int
su_records_sha256_file(int dir_fd, const char *rel_path, uint8_t out[32])
{
	(void)dir_fd;
	(void)rel_path;
	(void)out;
	return -1;
}

static int failures;

static void
expect_mode(const char *path, uint32_t want)
{
	uint32_t got;

	got = su_required_directory_mode(path);
	if (got != want) {
		printf("FAIL %s: mode %o, want %o\n", path == NULL ? "(null)" : path, got, want);
		failures++;
	}
}

/* Tells the mode of a path (not following a link), or -1 when it is missing; kind gets its file-type bits. */
static int
path_mode(int root_fd, const char *path, mode_t *kind)
{
	struct stat status;

	if (fstatat(root_fd, path, &status, AT_SYMLINK_NOFOLLOW) != 0)
		return -1;
	*kind = status.st_mode & S_IFMT;
	return (int)(status.st_mode & 07777U);
}

static void
expect_dir(int root_fd, const char *what, const char *path)
{
	mode_t kind;
	int mode;

	kind = 0;
	mode = path_mode(root_fd, path, &kind);
	if (mode < 0 || kind != S_IFDIR || mode != 01777) {
		printf("FAIL %s: %s kind %o mode %o, want directory 1777\n", what, path, (unsigned)kind, mode);
		failures++;
	}
}

/* var/tmp, var/mail and shm are all made with the mode. */
static void
expect_made(int root_fd, const char *what)
{
	expect_dir(root_fd, what, "var/tmp");
	expect_dir(root_fd, what, "var/mail");
	expect_dir(root_fd, what, "shm");
}

static void
test_make(void)
{
	char root[] = "build/tmp/sysinst-required-dirs-XXXXXX";
	mode_t kind;
	int root_fd;
	int mode;
	int fd;

	if (mkdir("build", 0755) != 0 && errno != EEXIST) {
		printf("FAIL mkdir build: %s\n", strerror(errno));
		failures++;
		return;
	}
	if (mkdir("build/tmp", 0755) != 0 && errno != EEXIST) {
		printf("FAIL mkdir build/tmp: %s\n", strerror(errno));
		failures++;
		return;
	}
	if (mkdtemp(root) == NULL) {
		printf("FAIL mkdtemp: %s\n", strerror(errno));
		failures++;
		return;
	}
	root_fd = open(root, O_RDONLY | O_DIRECTORY);
	if (root_fd < 0) {
		printf("FAIL open %s: %s\n", root, strerror(errno));
		failures++;
		return;
	}
	(void)umask(022);
	if (mkdirat(root_fd, "var", 0755) != 0) {
		printf("FAIL mkdir var: %s\n", strerror(errno));
		failures++;
		close(root_fd);
		return;
	}

	/* (a) Missing: made, with the mode whatever the umask. */
	if (su_required_dirs_make(root_fd) != 0) {
		printf("FAIL (a) su_required_dirs_make failed\n");
		failures++;
	}
	expect_made(root_fd, "(a) missing");

	/* (b) Again: still fine, and the mode is not changed. */
	if (su_required_dirs_make(root_fd) != 0) {
		printf("FAIL (b) su_required_dirs_make failed\n");
		failures++;
	}
	expect_made(root_fd, "(b) again");

	/* (c) Wrong mode: given the mode. */
	if (fchmodat(root_fd, "var/tmp", 0755, 0) != 0 || fchmodat(root_fd, "var/mail", 0755, 0) != 0 ||
	    fchmodat(root_fd, "shm", 0755, 0) != 0) {
		printf("FAIL (c) chmod: %s\n", strerror(errno));
		failures++;
	}
	if (su_required_dirs_make(root_fd) != 0) {
		printf("FAIL (c) su_required_dirs_make failed\n");
		failures++;
	}
	expect_made(root_fd, "(c) mode 0755");

	/* (d) A regular file: left as it is, and no failure. */
	if (unlinkat(root_fd, "var/tmp", AT_REMOVEDIR) != 0) {
		printf("FAIL (d) rmdir: %s\n", strerror(errno));
		failures++;
	}
	fd = openat(root_fd, "var/tmp", O_WRONLY | O_CREAT | O_EXCL, 0640);
	if (fd < 0) {
		printf("FAIL (d) create file: %s\n", strerror(errno));
		failures++;
	} else {
		close(fd);
	}
	if (su_required_dirs_make(root_fd) != 0) {
		printf("FAIL (d) su_required_dirs_make failed\n");
		failures++;
	}
	mode = path_mode(root_fd, "var/tmp", &kind);
	if (mode != 0640 || kind != S_IFREG) {
		printf("FAIL (d) var/tmp kind %o mode %o, want a file 0640\n", (unsigned)kind, mode);
		failures++;
	}

	/* A link is left as it is too, and what it points at is not touched. */
	(void)unlinkat(root_fd, "var/tmp", 0);
	if (symlinkat("..", root_fd, "var/tmp") != 0) {
		printf("FAIL (e) symlink: %s\n", strerror(errno));
		failures++;
	}
	(void)fchmodat(root_fd, ".", 0755, 0);
	if (su_required_dirs_make(root_fd) != 0) {
		printf("FAIL (e) su_required_dirs_make failed\n");
		failures++;
	}
	mode = path_mode(root_fd, "var/tmp", &kind);
	if (kind != S_IFLNK) {
		printf("FAIL (e) var/tmp kind %o, want a link\n", (unsigned)kind);
		failures++;
	}
	mode = path_mode(root_fd, ".", &kind);
	if (mode != 0755) {
		printf("FAIL (e) the root's mode %o changed through the link\n", mode);
		failures++;
	}

	/* Cleans up what the test made. */
	(void)unlinkat(root_fd, "var/tmp", 0);
	(void)unlinkat(root_fd, "var/mail", AT_REMOVEDIR);
	(void)unlinkat(root_fd, "shm", AT_REMOVEDIR);
	(void)unlinkat(root_fd, "var", AT_REMOVEDIR);
	close(root_fd);
	(void)rmdir(root);
}

int
main(void)
{
	expect_mode("var/tmp", 01777U);
	expect_mode("/var/tmp", 01777U);
	expect_mode("var", 0U);
	expect_mode("var/tmpx", 0U);
	expect_mode("var/tmp/x", 0U);
	expect_mode("var/mail", 01777U);
	expect_mode("/var/mail", 01777U);
	expect_mode("var/mail/x", 0U);
	expect_mode("var/mailx", 0U);
	expect_mode("shm", 01777U);
	expect_mode("/shm", 01777U);
	expect_mode("shm/x", 0U);
	expect_mode("shmx", 0U);
	expect_mode("tmp", 0U);
	expect_mode("", 0U);
	expect_mode(NULL, 0U);
	if (su_classify_path("var/tmp") != SU_CLASS_PRESERVE) {
		printf("FAIL var/tmp is no longer preserved\n");
		failures++;
	}
	if (su_classify_path("var/mail") != SU_CLASS_PRESERVE) {
		printf("FAIL var/mail is no longer preserved\n");
		failures++;
	}
	test_make();
	if (failures != 0) {
		printf("sysinst-required-dirs-host-test: FAIL (%d)\n", failures);
		return 1;
	}
	printf("sysinst-required-dirs-host-test: PASS\n");
	return 0;
}
