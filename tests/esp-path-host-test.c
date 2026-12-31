/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the search of a path without the case of its names
 * (userland/base/common/esp-path.c).  The trees are made in the directory the
 * test is given, whose file system tells the case of names apart, so that two
 * names that differ only in case can be there at once.
 *
 *   sh tests/esp-path-host-test.sh
 *
 * It prints "esp-path-host-test: PASS" at the end.
 */

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "../userland/base/common/esp-path.h"

/* The longest path of a case. */
#define TEST_PATH_MAX		1024

/* The directory the trees are made in, the one of the running case, and its number. */
static const char *test_base;
static char test_root[TEST_PATH_MAX];
static unsigned test_number;

/* The number of checks that did not hold. */
static int failures;

static void make_tree(void);
static void make_directory(const char *relative);
static void make_file(const char *relative);
static void expect_found(const char *what, int root_fd, const char *path, size_t size, const char *wanted);
static void expect_error(const char *what, int root_fd, const char *path, size_t size, int wanted);
static int open_tree(void);
static void check_exact(void);
static void check_case(void);
static void check_missing(void);
static void check_two_directories(void);
static void check_lengths(void);
static void check_size(void);
static void check_twice(void);
static void check_unreadable(void);

/*
 * Runs every case and reports the result.
 */
int
main(
	int argc,
	char **argv)
{
	/* The directory the trees are made in. */
	if (argc != 2) {
		fprintf(stderr, "usage: test directory\n");
		return 1;
	}
	test_base = argv[1];

	/* Runs the cases. */
	check_exact();
	check_case();
	check_missing();
	check_two_directories();
	check_lengths();
	check_size();
	check_twice();
	check_unreadable();

	/* Reports how the checks ended. */
	if (failures != 0) {
		printf("esp-path-host-test: FAIL (%d)\n", failures);
		return 1;
	}
	printf("esp-path-host-test: PASS\n");

	/* Succeeded: every check held. */
	return 0;
}

/* Makes the directory of the next case. */
static void
make_tree(
	void)
{
	int error;

	/* A directory of its own for each case. */
	test_number++;
	snprintf(test_root, sizeof(test_root), "%s/case-%u", test_base, test_number);
	error = mkdir(test_root, 0755);
	if (error != 0) {
		perror(test_root);
		exit(1);
	}
}

/* Makes a directory in the tree of the case. */
static void
make_directory(
	const char *relative)
{
	char path[TEST_PATH_MAX + 64];
	int error;

	/* Under the root of the case. */
	snprintf(path, sizeof(path), "%s/%s", test_root, relative);
	error = mkdir(path, 0755);
	if (error != 0) {
		perror(path);
		exit(1);
	}
}

/* Makes an empty file in the tree of the case. */
static void
make_file(
	const char *relative)
{
	char path[TEST_PATH_MAX + 64];
	int fd;

	/* Under the root of the case. */
	snprintf(path, sizeof(path), "%s/%s", test_root, relative);
	fd = open(path, O_WRONLY | O_CREAT | O_EXCL, 0644);
	if (fd < 0) {
		perror(path);
		exit(1);
	}
	close(fd);
}

/* Checks that a search finds the path as it is on the disk. */
static void
expect_found(
	const char *what,
	int root_fd,
	const char *path,
	size_t size,
	const char *wanted)
{
	char found[TEST_PATH_MAX];
	int error;
	int difference;

	/* Searches into a buffer of the size the case gives. */
	memset(found, 'x', sizeof(found));
	error = esp_path_find(root_fd, path, found, size);
	if (error != 0) {
		printf("FAIL %s: %s is error %d, wanted %s\n", what, path, error, wanted);
		failures++;
		return;
	}
	difference = strcmp(found, wanted);
	if (difference != 0) {
		printf("FAIL %s: %s is %s, wanted %s\n", what, path, found, wanted);
		failures++;
	}
}

/* Checks that a search fails as it should. */
static void
expect_error(
	const char *what,
	int root_fd,
	const char *path,
	size_t size,
	int wanted)
{
	char found[TEST_PATH_MAX];
	int error;

	/* Searches into a buffer of the size the case gives. */
	error = esp_path_find(root_fd, path, found, size);
	if (error != wanted) {
		printf("FAIL %s: %s is error %d, wanted %d\n", what, path, error, wanted);
		failures++;
	}
}

/* Opens the directory of the case. */
static int
open_tree(
	void)
{
	int root_fd;

	/* The descriptor the searches start from. */
	root_fd = open(test_root, O_RDONLY | O_DIRECTORY);
	if (root_fd < 0) {
		perror(test_root);
		exit(1);
	}

	/* Succeeded. */
	return root_fd;
}

/* A path that is there as it is written. */
static void
check_exact(
	void)
{
	int root_fd;

	make_tree();
	make_directory("EFI");
	make_directory("EFI/BOOT");
	make_file("EFI/BOOT/BOOTX64.EFI");
	root_fd = open_tree();
	expect_found("exact", root_fd, "EFI/BOOT/BOOTX64.EFI", TEST_PATH_MAX, "EFI/BOOT/BOOTX64.EFI");
	expect_found("exact directory", root_fd, "EFI/BOOT", TEST_PATH_MAX, "EFI/BOOT");
	expect_found("one name", root_fd, "EFI", TEST_PATH_MAX, "EFI");
	close(root_fd);
}

/* Each name written in another case is found, and given as it is. */
static void
check_case(
	void)
{
	int root_fd;

	make_tree();
	make_directory("Efi");
	make_directory("Efi/zedbsd");
	make_file("Efi/zedbsd/bootx64.Efi");
	root_fd = open_tree();
	expect_found("case", root_fd, "EFI/ZEDBSD/BOOTX64.EFI", TEST_PATH_MAX, "Efi/zedbsd/bootx64.Efi");
	close(root_fd);
}

/* Names that are not there, and a name that is a file where a directory is needed. */
static void
check_missing(
	void)
{
	int root_fd;

	make_tree();
	make_directory("EFI");
	make_file("EFI/BOOT");
	root_fd = open_tree();
	expect_error("no file", root_fd, "EFI/BOOTX64.EFI", TEST_PATH_MAX, ENOENT);
	expect_error("no directory", root_fd, "EFI/ZEDBSD/BOOTX64.EFI", TEST_PATH_MAX, ENOENT);
	expect_error("a file on the way", root_fd, "EFI/BOOT/BOOTX64.EFI", TEST_PATH_MAX, ENOENT);
	close(root_fd);
}

/* Of two directories of one name in another case, the one that leads to the file is taken. */
static void
check_two_directories(
	void)
{
	int root_fd;

	make_tree();
	make_directory("EFI");
	make_directory("EFI/ZEDBSD");
	make_directory("EFI/zedbsd");
	make_file("EFI/zedbsd/BOOTX64.EFI");
	root_fd = open_tree();
	expect_found("two directories", root_fd, "EFI/ZEDBSD/BOOTX64.EFI", TEST_PATH_MAX, "EFI/zedbsd/BOOTX64.EFI");
	close(root_fd);
}

/* A name that only starts as the one looked for, or ends before it, is not it. */
static void
check_lengths(
	void)
{
	int root_fd;

	make_tree();
	make_directory("ZEDBSDX");
	make_directory("ZEDBS");
	make_file("ZEDBSDX/file");
	make_file("ZEDBS/file");
	root_fd = open_tree();
	expect_error("other lengths", root_fd, "ZEDBSD/file", TEST_PATH_MAX, ENOENT);
	close(root_fd);
}

/* The result fits in a buffer of just its size, and not in one a byte smaller. */
static void
check_size(
	void)
{
	static const char path[] = "EFI/BOOT/BOOTX64.EFI";
	int root_fd;

	make_tree();
	make_directory("EFI");
	make_directory("EFI/BOOT");
	make_file("EFI/BOOT/BOOTX64.EFI");
	root_fd = open_tree();
	expect_found("just the size", root_fd, path, sizeof(path), path);
	expect_error("one byte less", root_fd, path, sizeof(path) - 1U, ENAMETOOLONG);
	expect_error("no room for a directory", root_fd, path, 3U, ENAMETOOLONG);
	close(root_fd);
}

/* The directory the search starts from can be used again. */
static void
check_twice(
	void)
{
	int root_fd;

	make_tree();
	make_directory("EFI");
	make_file("EFI/first");
	make_file("EFI/second");
	root_fd = open_tree();
	expect_found("first search", root_fd, "efi/FIRST", TEST_PATH_MAX, "EFI/first");
	expect_found("second search", root_fd, "efi/SECOND", TEST_PATH_MAX, "EFI/second");
	expect_found("the same again", root_fd, "efi/FIRST", TEST_PATH_MAX, "EFI/first");
	close(root_fd);
}

/* A directory that cannot be read is an error of its own; root reads every one. */
static void
check_unreadable(
	void)
{
	char path[TEST_PATH_MAX + 64];
	uid_t user;
	int root_fd;
	int error;

	/* Root passes every permission. */
	user = geteuid();
	if (user == 0) {
		printf("skip unreadable directory: run as root\n");
		return;
	}

	make_tree();
	make_directory("EFI");
	make_file("EFI/file");
	snprintf(path, sizeof(path), "%s/EFI", test_root);
	error = chmod(path, 0);
	if (error != 0) {
		perror(path);
		exit(1);
	}
	root_fd = open_tree();
	expect_error("unreadable directory", root_fd, "EFI/file", TEST_PATH_MAX, EACCES);
	close(root_fd);

	/* Readable again, so that the tree can be cleared away later. */
	error = chmod(path, 0755);
	if (error != 0) {
		perror(path);
		exit(1);
	}
}
