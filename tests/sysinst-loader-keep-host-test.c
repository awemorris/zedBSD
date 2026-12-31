/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the copy of the boot loader that an upgrade keeps.  Each case
 * makes a scratch tree with an ESP and a staged loader, calls the step that
 * puts the loader in place, and compares what is in the ESP and what is told
 * with what the rules say.  The free space of the ESP, and a failure to write
 * a file, are made by putting test functions in the place of fstatvfs and
 * fsync for base.c.
 *
 * The sizes are counted in clusters of 4096 bytes: the current loader of 40000
 * bytes is 10, the new one of 41000 bytes 11, and the older copy of 30000
 * bytes 8.
 *
 *   sh tests/sysinst-loader-keep-host-test.sh
 *
 * It prints "sysinst-loader-keep-host-test: PASS" at the end.
 */

#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/time.h>
#include <unistd.h>

int test_fstatvfs(int fd, struct statvfs *volume);
int test_fsync(int fd);

#define fstatvfs test_fstatvfs
#define fsync test_fsync
#include "../userland/base/sysinst/base.c"
#undef fstatvfs
#undef fsync

/* The bytes of a cluster the fake volume has, and the sizes of the fake loaders. */
#define TEST_CLUSTER		4096
#define TEST_OLDER_BYTES	30000U
#define TEST_CURRENT_BYTES	40000U
#define TEST_WIDE_BYTES		45000U
#define TEST_NEW_BYTES		41000U

/* The longest path and text of a check. */
#define TEST_PATH_MAX		1024
#define TEST_TEXT_MAX		2048

/* How the flush of the file the test names goes. */
enum test_flush {
	TEST_FLUSH_WORKS,
	TEST_FLUSH_FAILS,
	TEST_FLUSH_DAMAGES
};

/* The free clusters the fake volume tells, or -1 to tell those of the host. */
static long test_free_clusters = -1;

/* What fsync does to one file, the error it gives, and the path that tells which file it is. */
static enum test_flush test_flush = TEST_FLUSH_WORKS;
static int test_flush_error;
static char test_flush_path[TEST_PATH_MAX + 64];

/* The directory the scratch trees are made in, the one of the running case, and its number. */
static const char *test_base;
static char test_root[TEST_PATH_MAX];
static unsigned test_number;

/* The number of checks that did not hold. */
static int failures;

static uint8_t *make_loader(unsigned version, size_t length, int mark);
static void make_tree(void);
static void make_own_directory(void);
static void fail_flush(const char *relative, enum test_flush how, int error);
static void put_loader(const char *relative, unsigned version, size_t length, int mark);
static void expect_loader(const char *what, const char *relative, unsigned version, size_t length, int mark);
static void expect_absent(const char *what, const char *relative);
static void place(const char *what, int expected_status, const char *expected_output);
static void check_normal(void);
static void check_older_copy_replaced(void);
static void check_release_already(void);
static void check_copy_already(void);
static void check_no_mark(void);
static void check_foreign_copy(void);
static void check_unfinished_copy(void);
static void check_room(void);
static void check_write_failures(void);
static void check_replacement_fails(void);
static void check_beside_other(void);
static void check_removal(void);
static void check_no_room_at_all(void);
static void check_left_new_file(void);
static void check_removal_then_failure(void);
static void make_directory(const char *relative);
static void check_spelling(void);
static void check_spelling_leftovers(void);
static void check_spelling_other(void);
static void check_spelling_two(void);

#define TEST_EFI	"boot/efi/EFI/BOOT/BOOTX64.EFI"
#define TEST_OLD	"boot/efi/EFI/BOOT/BOOTX64.OLD"
#define TEST_TMP	"boot/efi/EFI/BOOT/BOOTX64.TMP"
#define TEST_NEW	"boot/efi/EFI/BOOT/BOOTX64.NEW"
#define TEST_OWN_EFI	"boot/efi/EFI/ZEDBSD/BOOTX64.EFI"
#define TEST_OWN_OLD	"boot/efi/EFI/ZEDBSD/BOOTX64.OLD"
#define TEST_OWN_NEW	"boot/efi/EFI/ZEDBSD/BOOTX64.NEW"
#define TEST_STAGED	"var/db/sysinst/work/stage/BOOTX64.EFI"
#define TEST_UPDATED	"Updated the boot loader (EFI/BOOT/BOOTX64.EFI).\n"
#define TEST_OWN_UPDATED	"Updated the boot loader (EFI/ZEDBSD/BOOTX64.EFI).\n"
#define TEST_NOT_KEPT	"The previous boot loader was not kept: "
#define TEST_NO_ROOM	TEST_NOT_KEPT "not enough room in the ESP.\n"
#define TEST_BROKEN	TEST_NOT_KEPT "the loader is not a whole one.\n"
#define TEST_FOREIGN	TEST_NOT_KEPT "BOOTX64.OLD is not zedBSD's.\n"
#define TEST_FOREIGN_FULL	TEST_NOT_KEPT "not enough room in the ESP, and BOOTX64.OLD is not zedBSD's.\n"
#define TEST_OTHER	"The boot loader was not updated: the loader in the ESP is not zedBSD's.\n"
#define TEST_HINT	"Free some space in /boot/efi and run the upgrade again.\n"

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

	check_normal();
	check_older_copy_replaced();
	check_release_already();
	check_copy_already();
	check_no_mark();
	check_foreign_copy();
	check_unfinished_copy();
	check_room();
	check_write_failures();
	check_replacement_fails();
	check_beside_other();
	check_removal();
	check_no_room_at_all();
	check_left_new_file();
	check_removal_then_failure();
	check_spelling();
	check_spelling_leftovers();
	check_spelling_other();
	check_spelling_two();

	/* Reports how the checks ended. */
	if (failures != 0) {
		printf("sysinst-loader-keep-host-test: FAIL (%d)\n", failures);
		return 1;
	}
	printf("sysinst-loader-keep-host-test: PASS\n");
	return 0;
}

/* Tells the free clusters the test chose, in clusters of TEST_CLUSTER bytes. */
int
test_fstatvfs(
	int fd,
	struct statvfs *volume)
{
	int error;

	/* The host's volume, unless the test chose the free space. */
	error = fstatvfs(fd, volume);
	if (error == 0 && test_free_clusters >= 0) {
		volume->f_bsize = TEST_CLUSTER;
		volume->f_frsize = TEST_CLUSTER;
		volume->f_bfree = (fsblkcnt_t)test_free_clusters;
		volume->f_bavail = (fsblkcnt_t)test_free_clusters;
	}
	return error;
}

/* Flushes, but fails or damages the file the test names. */
int
test_fsync(
	int fd)
{
	struct stat of_fd;
	struct stat of_path;

	/* Only the named file is failed. */
	if (test_flush != TEST_FLUSH_WORKS && fstat(fd, &of_fd) == 0 && stat(test_flush_path, &of_path) == 0 &&
	    of_fd.st_dev == of_path.st_dev && of_fd.st_ino == of_path.st_ino) {
		if (test_flush == TEST_FLUSH_FAILS) {
			errno = test_flush_error;
			return -1;
		}

		/* The bytes on the volume are not those that were written. */
		if (pwrite(fd, "!", 1, 0) != 1)
			return -1;
	}
	return fsync(fd);
}

/* A loader of one version: its bytes differ with the version, and it holds the mark when told. */
static uint8_t *
make_loader(
	unsigned version,
	size_t length,
	int mark)
{
	static const char text[] = "\\ZEDBSD.CFG";
	uint8_t *content;
	size_t at;

	content = malloc(length + 1U);
	if (content == NULL) {
		perror("malloc");
		exit(1);
	}
	for (at = 0; at < length; at++)
		content[at] = (uint8_t)(at * 7U + version * 13U + 1U);

	/* The mark in UTF-16LE, away from the start. */
	for (at = 0; mark && length > 200U && at < sizeof(text) - 1U; at++) {
		content[100U + 2U * at] = (uint8_t)text[at];
		content[101U + 2U * at] = 0;
	}
	return content;
}

/* Makes the scratch tree of the next case. */
static void
make_tree(
	void)
{
	static const char *const directories[] = {
		"", "/boot", "/boot/efi", "/boot/efi/EFI", "/boot/efi/EFI/BOOT", "/var", "/var/db", "/var/db/sysinst",
		"/var/db/sysinst/work", "/var/db/sysinst/work/stage"
	};
	char path[TEST_PATH_MAX + 64];
	size_t at;

	test_number++;
	snprintf(test_root, sizeof(test_root), "%s/case-%u", test_base, test_number);
	for (at = 0; at < sizeof(directories) / sizeof(directories[0]); at++) {
		snprintf(path, sizeof(path), "%s%s", test_root, directories[at]);
		if (mkdir(path, 0755) != 0) {
			perror(path);
			exit(1);
		}
	}
	test_free_clusters = -1;
	test_flush = TEST_FLUSH_WORKS;
}

/* Makes EFI/ZEDBSD in the scratch tree. */
static void
make_own_directory(
	void)
{
	char path[TEST_PATH_MAX + 64];

	snprintf(path, sizeof(path), "%s/boot/efi/EFI/ZEDBSD", test_root);
	if (mkdir(path, 0755) != 0) {
		perror(path);
		exit(1);
	}
}

/* Makes the flush of one file of the scratch tree fail or damage it. */
static void
fail_flush(
	const char *relative,
	enum test_flush how,
	int error)
{
	snprintf(test_flush_path, sizeof(test_flush_path), "%s/%s", test_root, relative);
	test_flush = how;
	test_flush_error = error;
}

/* Writes a fake loader into the scratch tree. */
static void
put_loader(
	const char *relative,
	unsigned version,
	size_t length,
	int mark)
{
	char path[TEST_PATH_MAX + 64];
	uint8_t *content;
	FILE *file;

	content = make_loader(version, length, mark);
	snprintf(path, sizeof(path), "%s/%s", test_root, relative);
	file = fopen(path, "wb");
	if (file == NULL || fwrite(content, 1, length, file) != length || fclose(file) != 0) {
		perror(path);
		exit(1);
	}
	free(content);
}

/* Checks that a file holds exactly the fake loader of a version. */
static void
expect_loader(
	const char *what,
	const char *relative,
	unsigned version,
	size_t length,
	int mark)
{
	char path[TEST_PATH_MAX + 64];
	uint8_t *expected;
	uint8_t *found;
	size_t count;
	FILE *file;

	snprintf(path, sizeof(path), "%s/%s", test_root, relative);
	(void)chmod(path, 0644);
	file = fopen(path, "rb");
	if (file == NULL) {
		printf("FAIL %s: %s is not there\n", what, relative);
		failures++;
		return;
	}
	expected = make_loader(version, length, mark);
	found = malloc(length + 1U);
	if (found == NULL) {
		perror("malloc");
		exit(1);
	}
	count = fread(found, 1, length + 1U, file);
	fclose(file);
	if (count != length || memcmp(found, expected, length) != 0) {
		printf("FAIL %s: %s is not version %u of %zu bytes (read %zu)\n", what, relative, version, length, count);
		failures++;
	}
	free(found);
	free(expected);
}

/* Checks that a file is not there. */
static void
expect_absent(
	const char *what,
	const char *relative)
{
	char path[TEST_PATH_MAX + 64];
	struct stat status;

	snprintf(path, sizeof(path), "%s/%s", test_root, relative);
	if (lstat(path, &status) == 0) {
		printf("FAIL %s: %s is there\n", what, relative);
		failures++;
	}
}

/*
 * Puts the staged loader in place and compares the status and what was told.
 * The line that asks for room is written with the errors, only when the write
 * of the new loader found none.
 */
static void
place(
	const char *what,
	int expected_status,
	const char *expected_output)
{
	char written[TEST_TEXT_MAX];
	char errors[TEST_TEXT_MAX];
	FILE *captured;
	FILE *captured_errors;
	ssize_t length;
	int root_fd;
	int saved;
	int saved_errors;
	int status;
	int asked;
	enum base_loader_outcome outcome;

	root_fd = open(test_root, O_RDONLY | O_DIRECTORY);
	captured = tmpfile();
	captured_errors = tmpfile();
	if (root_fd < 0 || captured == NULL || captured_errors == NULL) {
		perror(test_root);
		exit(1);
	}

	/* The standard streams go to files while the step runs. */
	fflush(stdout);
	fflush(stderr);
	saved = dup(1);
	saved_errors = dup(2);
	if (saved < 0 || saved_errors < 0 || dup2(fileno(captured), 1) < 0 || dup2(fileno(captured_errors), 2) < 0) {
		exit(1);
	}
	status = base_place_efi_loader(root_fd, &outcome);
	fflush(stdout);
	fflush(stderr);
	dup2(saved, 1);
	dup2(saved_errors, 2);
	close(saved);
	close(saved_errors);
	close(root_fd);

	length = pread(fileno(captured), written, sizeof(written) - 1U, 0);
	if (length < 0)
		length = 0;
	written[length] = '\0';
	length = pread(fileno(captured_errors), errors, sizeof(errors) - 1U, 0);
	if (length < 0)
		length = 0;
	errors[length] = '\0';
	fclose(captured);
	fclose(captured_errors);

	if (status != expected_status) {
		printf("FAIL %s: status %d, wanted %d\n", what, status, expected_status);
		failures++;
	}
	if (strcmp(written, expected_output) != 0) {
		printf("FAIL %s: told [%s], wanted [%s]\n", what, written, expected_output);
		failures++;
	}
	asked = strstr(errors, TEST_HINT) != NULL;
	if (asked != (expected_status == ENOSPC)) {
		printf("FAIL %s: errors [%s]\n", what, errors);
		failures++;
	}
}

/* The usual upgrade: the loader that was there is kept. */
static void
check_normal(
	void)
{
	make_tree();
	put_loader(TEST_EFI, 1, TEST_CURRENT_BYTES, 1);
	put_loader(TEST_STAGED, 2, TEST_NEW_BYTES, 1);
	place("normal", 0, TEST_UPDATED);
	expect_loader("normal", TEST_EFI, 2, TEST_NEW_BYTES, 1);
	expect_loader("normal", TEST_OLD, 1, TEST_CURRENT_BYTES, 1);
	expect_absent("normal", TEST_TMP);
}

/* A copy from before is replaced, and nothing of a longer one is left. */
static void
check_older_copy_replaced(
	void)
{
	make_tree();
	put_loader(TEST_EFI, 1, TEST_CURRENT_BYTES, 1);
	put_loader(TEST_OLD, 0, TEST_WIDE_BYTES, 1);
	put_loader(TEST_STAGED, 2, TEST_NEW_BYTES, 1);
	place("older copy", 0, TEST_UPDATED);
	expect_loader("older copy", TEST_EFI, 2, TEST_NEW_BYTES, 1);
	expect_loader("older copy", TEST_OLD, 1, TEST_CURRENT_BYTES, 1);
	expect_absent("older copy", TEST_TMP);
}

/* The loader is the release's already: nothing is touched. */
static void
check_release_already(
	void)
{
	make_tree();
	put_loader(TEST_EFI, 2, TEST_NEW_BYTES, 1);
	put_loader(TEST_OLD, 0, TEST_OLDER_BYTES, 1);
	put_loader(TEST_STAGED, 2, TEST_NEW_BYTES, 1);
	place("release already", 0, "");
	expect_loader("release already", TEST_EFI, 2, TEST_NEW_BYTES, 1);
	expect_loader("release already", TEST_OLD, 0, TEST_OLDER_BYTES, 1);
}

/* The copy is the loader already: it is not written again. */
static void
check_copy_already(
	void)
{
	char path[TEST_PATH_MAX + 64];
	struct timeval times[2];
	struct stat status;

	make_tree();
	put_loader(TEST_EFI, 1, TEST_CURRENT_BYTES, 1);
	put_loader(TEST_OLD, 1, TEST_CURRENT_BYTES, 1);
	put_loader(TEST_STAGED, 2, TEST_NEW_BYTES, 1);
	snprintf(path, sizeof(path), "%s/%s", test_root, TEST_OLD);
	memset(times, 0, sizeof(times));
	times[0].tv_sec = 1000000;
	times[1].tv_sec = 1000000;
	if (utimes(path, times) != 0) {
		perror(path);
		exit(1);
	}
	test_free_clusters = 11;
	place("copy already", 0, TEST_UPDATED);
	expect_loader("copy already", TEST_EFI, 2, TEST_NEW_BYTES, 1);
	expect_loader("copy already", TEST_OLD, 1, TEST_CURRENT_BYTES, 1);
	if (stat(path, &status) != 0 || status.st_mtime != 1000000) {
		printf("FAIL copy already: the copy was written again\n");
		failures++;
	}
}

/* A loader without the mark is not copied over the good copy; in EFI/ZEDBSD it is still replaced. */
static void
check_no_mark(
	void)
{
	make_tree();
	make_own_directory();
	put_loader(TEST_OWN_EFI, 1, TEST_CURRENT_BYTES, 0);
	put_loader(TEST_OWN_OLD, 0, TEST_OLDER_BYTES, 1);
	put_loader(TEST_STAGED, 2, TEST_NEW_BYTES, 1);
	place("no mark", 0, TEST_BROKEN TEST_OWN_UPDATED);
	expect_loader("no mark", TEST_OWN_EFI, 2, TEST_NEW_BYTES, 1);
	expect_loader("no mark", TEST_OWN_OLD, 0, TEST_OLDER_BYTES, 1);
}

/*
 * A BOOTX64.OLD without the mark is not zedBSD's and is not written over, even
 * of one byte or one that cannot be read; an empty one may be.
 */
static void
check_foreign_copy(
	void)
{
	static const struct {
		const char *what;
		size_t older;
		int unreadable;
		int kept;
	} cases[] = {
		{ "a foreign copy", TEST_OLDER_BYTES, 0, 0 },
		{ "one byte", 1, 0, 0 },
		{ "a copy that cannot be read", TEST_OLDER_BYTES, 1, 0 },
		{ "an empty copy", 0, 0, 1 }
	};
	char path[TEST_PATH_MAX + 64];
	int mark;
	size_t at;

	for (at = 0; at < sizeof(cases) / sizeof(cases[0]); at++) {
		/* Root reads a file whatever its mode. */
		if (cases[at].unreadable && geteuid() == 0)
			continue;

		/* The one that cannot be read holds the mark, so only the failed read keeps it. */
		mark = cases[at].unreadable;
		make_tree();
		put_loader(TEST_EFI, 1, TEST_CURRENT_BYTES, 1);
		put_loader(TEST_OLD, 0, cases[at].older, mark);
		put_loader(TEST_STAGED, 2, TEST_NEW_BYTES, 1);
		snprintf(path, sizeof(path), "%s/%s", test_root, TEST_OLD);
		if (cases[at].unreadable && chmod(path, 0) != 0) {
			perror(path);
			exit(1);
		}
		place(cases[at].what, 0, cases[at].kept ? TEST_UPDATED : TEST_FOREIGN TEST_UPDATED);
		expect_loader(cases[at].what, TEST_EFI, 2, TEST_NEW_BYTES, 1);
		if (cases[at].kept)
			expect_loader(cases[at].what, TEST_OLD, 1, TEST_CURRENT_BYTES, 1);
		else
			expect_loader(cases[at].what, TEST_OLD, 0, cases[at].older, mark);
	}
}

/* A copy that was left unfinished under its first name is cleared away. */
static void
check_unfinished_copy(
	void)
{
	make_tree();
	put_loader(TEST_EFI, 1, TEST_CURRENT_BYTES, 1);
	put_loader(TEST_OLD, 0, TEST_OLDER_BYTES, 1);
	put_loader(TEST_TMP, 4, 500, 0);
	put_loader(TEST_STAGED, 2, TEST_NEW_BYTES, 1);
	place("unfinished copy", 0, TEST_UPDATED);
	expect_loader("unfinished copy", TEST_OLD, 1, TEST_CURRENT_BYTES, 1);
	expect_absent("unfinished copy", TEST_TMP);

	/* Also when no copy is made. */
	make_tree();
	put_loader(TEST_EFI, 1, TEST_CURRENT_BYTES, 1);
	put_loader(TEST_OLD, 0, TEST_OLDER_BYTES, 1);
	put_loader(TEST_TMP, 4, 500, 0);
	put_loader(TEST_STAGED, 2, TEST_NEW_BYTES, 1);
	test_free_clusters = 11;
	place("unfinished copy, no room", 0, TEST_NO_ROOM TEST_UPDATED);
	expect_loader("unfinished copy, no room", TEST_OLD, 0, TEST_OLDER_BYTES, 1);
	expect_absent("unfinished copy, no room", TEST_TMP);
}

/*
 * Both the copy and the new loader fit when free + the old copy >= the loader +
 * the new one (13 free clusters with the old copy, 21 without it).  When only
 * the new one fits (11), the old copy stays.  Below that the old copy is removed
 * (check_removal()).  The copy is written beside the old one, so it needs the
 * loader's 10 clusters free however large the old one is.
 */
static void
check_room(
	void)
{
	static const struct {
		long free_clusters;
		size_t older;
		int kept;
	} cases[] = {
		{ 13, TEST_OLDER_BYTES, 1 },
		{ 12, TEST_OLDER_BYTES, 0 },
		{ 11, TEST_OLDER_BYTES, 0 },
		{ 21, 0, 1 },
		{ 20, 0, 0 },
		{ 11, 0, 0 },
		{ 11, 100000, 1 }
	};
	char what[64];
	size_t at;

	for (at = 0; at < sizeof(cases) / sizeof(cases[0]); at++) {
		snprintf(what, sizeof(what), "room %ld, old %zu", cases[at].free_clusters, cases[at].older);
		make_tree();
		put_loader(TEST_EFI, 1, TEST_CURRENT_BYTES, 1);
		if (cases[at].older != 0)
			put_loader(TEST_OLD, 0, cases[at].older, 1);
		put_loader(TEST_STAGED, 2, TEST_NEW_BYTES, 1);
		test_free_clusters = cases[at].free_clusters;
		place(what, 0, cases[at].kept ? TEST_UPDATED : TEST_NO_ROOM TEST_UPDATED);
		expect_loader(what, TEST_EFI, 2, TEST_NEW_BYTES, 1);
		if (cases[at].kept)
			expect_loader(what, TEST_OLD, 1, TEST_CURRENT_BYTES, 1);
		else if (cases[at].older != 0)
			expect_loader(what, TEST_OLD, 0, cases[at].older, 1);
		else
			expect_absent(what, TEST_OLD);
	}

	/* The copy needs the loader's clusters free: nine are not enough even with a large old one. */
	make_tree();
	put_loader(TEST_EFI, 1, TEST_CURRENT_BYTES, 1);
	put_loader(TEST_OLD, 0, 100000, 1);
	put_loader(TEST_STAGED, 2, 36000, 1);
	test_free_clusters = 9;
	place("room 9 for the copy", 0, TEST_NO_ROOM TEST_UPDATED);
	expect_loader("room 9 for the copy", TEST_OLD, 0, 100000, 1);
}

/* A copy that cannot be written whole, or reads back wrong, is removed; the old copy stays. */
static void
check_write_failures(
	void)
{
	static const struct {
		const char *what;
		enum test_flush how;
		int reason;
		int older;
	} cases[] = {
		{ "flush fails", TEST_FLUSH_FAILS, EIO, 1 },
		{ "reads back wrong", TEST_FLUSH_DAMAGES, EBADMSG, 1 },
		{ "flush fails, no old copy", TEST_FLUSH_FAILS, EIO, 0 }
	};
	char output[TEST_TEXT_MAX];
	size_t at;

	for (at = 0; at < sizeof(cases) / sizeof(cases[0]); at++) {
		make_tree();
		put_loader(TEST_EFI, 1, TEST_CURRENT_BYTES, 1);
		if (cases[at].older)
			put_loader(TEST_OLD, 0, TEST_OLDER_BYTES, 1);
		put_loader(TEST_STAGED, 2, TEST_NEW_BYTES, 1);
		fail_flush(TEST_TMP, cases[at].how, EIO);
		snprintf(output, sizeof(output), TEST_NOT_KEPT "%s.\n" TEST_UPDATED, strerror(cases[at].reason));
		place(cases[at].what, 0, output);
		expect_loader(cases[at].what, TEST_EFI, 2, TEST_NEW_BYTES, 1);
		if (cases[at].older)
			expect_loader(cases[at].what, TEST_OLD, 0, TEST_OLDER_BYTES, 1);
		else
			expect_absent(cases[at].what, TEST_OLD);
		expect_absent(cases[at].what, TEST_TMP);
	}
}

/* The replacement fails after the copy: the copy stays and the loader is as it was. */
static void
check_replacement_fails(
	void)
{
	char path[TEST_PATH_MAX + 64];

	make_tree();
	put_loader(TEST_EFI, 1, TEST_CURRENT_BYTES, 1);
	put_loader(TEST_STAGED, 2, TEST_NEW_BYTES, 1);
	snprintf(path, sizeof(path), "%s/%s", test_root, TEST_NEW);
	if (mkdir(path, 0755) != 0) {
		perror(path);
		exit(1);
	}
	place("replacement fails", EISDIR, "");
	expect_loader("replacement fails", TEST_EFI, 1, TEST_CURRENT_BYTES, 1);
	expect_loader("replacement fails", TEST_OLD, 1, TEST_CURRENT_BYTES, 1);
}

/* Beside another system's loader, the copy is in EFI/ZEDBSD; another system's alone is never copied. */
static void
check_beside_other(
	void)
{
	make_tree();
	make_own_directory();
	put_loader(TEST_EFI, 3, TEST_WIDE_BYTES, 0);
	put_loader(TEST_OWN_EFI, 1, TEST_CURRENT_BYTES, 1);
	put_loader(TEST_STAGED, 2, TEST_NEW_BYTES, 1);
	place("beside another", 0, TEST_OWN_UPDATED);
	expect_loader("beside another", TEST_EFI, 3, TEST_WIDE_BYTES, 0);
	expect_absent("beside another", TEST_OLD);
	expect_loader("beside another", TEST_OWN_EFI, 2, TEST_NEW_BYTES, 1);
	expect_loader("beside another", TEST_OWN_OLD, 1, TEST_CURRENT_BYTES, 1);

	make_tree();
	put_loader(TEST_EFI, 3, TEST_WIDE_BYTES, 0);
	put_loader(TEST_STAGED, 2, TEST_NEW_BYTES, 1);
	place("another alone", 0, "The boot loader was not updated: the loader in the ESP is not zedBSD's.\n");
	expect_loader("another alone", TEST_EFI, 3, TEST_WIDE_BYTES, 0);
	expect_absent("another alone", TEST_OLD);
}

/*
 * The new loader does not fit (fewer than 11 free clusters) but would without
 * the old copy: the copy is removed if both it and the loader hold the mark.
 * Each bound is moved by one cluster or one byte.  A copy that stays leaves the
 * write to find no room.
 */
static void
check_removal(
	void)
{
	static const struct {
		const char *what;
		long free_clusters;
		size_t older;
		size_t wanted;
		int older_mark;
		int current_mark;
		int own;
		int removed;
	} cases[] = {
		{ "removal at 10 free", 10, TEST_OLDER_BYTES, TEST_NEW_BYTES, 1, 1, 0, 1 },
		{ "removal at 3 free", 3, TEST_OLDER_BYTES, TEST_NEW_BYTES, 1, 1, 0, 1 },
		{ "old 32769 bytes is enough", 2, 32769U, TEST_NEW_BYTES, 1, 1, 0, 1 },
		{ "new 40961 bytes does not fit", 10, TEST_OLDER_BYTES, 40961U, 1, 1, 0, 1 },
		{ "marked copy in EFI/ZEDBSD", 10, TEST_OLDER_BYTES, TEST_NEW_BYTES, 1, 1, 1, 1 },
		{ "foreign copy in EFI/BOOT", 10, TEST_OLDER_BYTES, TEST_NEW_BYTES, 0, 1, 0, 0 },
		{ "foreign copy in EFI/ZEDBSD", 10, TEST_OLDER_BYTES, TEST_NEW_BYTES, 0, 1, 1, 0 },
		{ "the loader is not a whole one", 10, TEST_OLDER_BYTES, TEST_NEW_BYTES, 1, 0, 1, 0 }
	};
	const char *efi;
	const char *old;
	const char *next;
	const char *told;
	char output[TEST_TEXT_MAX];
	size_t at;

	for (at = 0; at < sizeof(cases) / sizeof(cases[0]); at++) {
		make_tree();
		if (cases[at].own)
			make_own_directory();
		efi = cases[at].own ? TEST_OWN_EFI : TEST_EFI;
		old = cases[at].own ? TEST_OWN_OLD : TEST_OLD;
		next = cases[at].own ? TEST_OWN_NEW : TEST_NEW;
		put_loader(efi, 1, TEST_CURRENT_BYTES, cases[at].current_mark);
		put_loader(old, 0, cases[at].older, cases[at].older_mark);
		put_loader(TEST_STAGED, 2, cases[at].wanted, 1);
		test_free_clusters = cases[at].free_clusters;
		if (cases[at].removed) {
			snprintf(output, sizeof(output), "%s%s", TEST_NO_ROOM, cases[at].own ? TEST_OWN_UPDATED : TEST_UPDATED);
			place(cases[at].what, 0, output);
			expect_loader(cases[at].what, efi, 2, cases[at].wanted, 1);
			expect_absent(cases[at].what, old);
		} else {
			fail_flush(next, TEST_FLUSH_FAILS, ENOSPC);
			told = cases[at].older_mark ? TEST_NO_ROOM : TEST_FOREIGN_FULL;
			place(cases[at].what, ENOSPC, told);
			expect_loader(cases[at].what, efi, 1, TEST_CURRENT_BYTES, cases[at].current_mark);
			expect_loader(cases[at].what, old, 0, cases[at].older, cases[at].older_mark);
		}
		expect_absent(cases[at].what, next);
	}

	/* A new loader of 40960 bytes is 10 clusters and fits in 10: the old copy stays. */
	make_tree();
	put_loader(TEST_EFI, 1, TEST_CURRENT_BYTES, 1);
	put_loader(TEST_OLD, 0, TEST_OLDER_BYTES, 1);
	put_loader(TEST_STAGED, 2, 40960U, 1);
	test_free_clusters = 10;
	place("new 40960 bytes fits", 0, TEST_NO_ROOM TEST_UPDATED);
	expect_loader("new 40960 bytes fits", TEST_EFI, 2, 40960U, 1);
	expect_loader("new 40960 bytes fits", TEST_OLD, 0, TEST_OLDER_BYTES, 1);

	/* The copy that is the loader already is removed by the same rule. */
	make_tree();
	put_loader(TEST_EFI, 1, TEST_CURRENT_BYTES, 1);
	put_loader(TEST_OLD, 1, TEST_CURRENT_BYTES, 1);
	put_loader(TEST_STAGED, 2, TEST_NEW_BYTES, 1);
	test_free_clusters = 10;
	place("same copy removed", 0, TEST_NO_ROOM TEST_UPDATED);
	expect_loader("same copy removed", TEST_EFI, 2, TEST_NEW_BYTES, 1);
	expect_absent("same copy removed", TEST_OLD);
}

/* The new loader does not fit even without the old copy: nothing is removed. */
static void
check_no_room_at_all(
	void)
{
	static const struct {
		const char *what;
		long free_clusters;
		size_t older;
	} cases[] = {
		{ "2 free", 2, TEST_OLDER_BYTES },
		{ "old 32768 bytes", 2, 32768U },
		{ "no copy", 10, 0 }
	};
	size_t at;

	for (at = 0; at < sizeof(cases) / sizeof(cases[0]); at++) {
		make_tree();
		put_loader(TEST_EFI, 1, TEST_CURRENT_BYTES, 1);
		if (cases[at].older != 0)
			put_loader(TEST_OLD, 0, cases[at].older, 1);
		put_loader(TEST_STAGED, 2, TEST_NEW_BYTES, 1);
		test_free_clusters = cases[at].free_clusters;
		fail_flush(TEST_NEW, TEST_FLUSH_FAILS, ENOSPC);
		place(cases[at].what, ENOSPC, TEST_NO_ROOM);
		expect_loader(cases[at].what, TEST_EFI, 1, TEST_CURRENT_BYTES, 1);
		if (cases[at].older != 0)
			expect_loader(cases[at].what, TEST_OLD, 0, cases[at].older, 1);
		else
			expect_absent(cases[at].what, TEST_OLD);
		expect_absent(cases[at].what, TEST_NEW);
	}
}

/* A new file that was left before is emptied by the write, so its room counts as free. */
static void
check_left_new_file(
	void)
{
	make_tree();
	put_loader(TEST_EFI, 1, TEST_CURRENT_BYTES, 1);
	put_loader(TEST_OLD, 0, TEST_OLDER_BYTES, 1);
	put_loader(TEST_NEW, 4, TEST_CLUSTER, 0);
	put_loader(TEST_STAGED, 2, TEST_NEW_BYTES, 1);
	test_free_clusters = 10;
	place("left new file", 0, TEST_NO_ROOM TEST_UPDATED);
	expect_loader("left new file", TEST_EFI, 2, TEST_NEW_BYTES, 1);
	expect_loader("left new file", TEST_OLD, 0, TEST_OLDER_BYTES, 1);
}

/* After the copy was removed, the write of the new loader fails: the loader that starts the machine is as it was. */
static void
check_removal_then_failure(
	void)
{
	make_tree();
	put_loader(TEST_EFI, 1, TEST_CURRENT_BYTES, 1);
	put_loader(TEST_OLD, 0, TEST_OLDER_BYTES, 1);
	put_loader(TEST_STAGED, 2, TEST_NEW_BYTES, 1);
	test_free_clusters = 10;
	fail_flush(TEST_NEW, TEST_FLUSH_FAILS, EIO);
	place("removal then failure", EIO, TEST_NO_ROOM);
	expect_loader("removal then failure", TEST_EFI, 1, TEST_CURRENT_BYTES, 1);
	expect_absent("removal then failure", TEST_OLD);
	expect_absent("removal then failure", TEST_NEW);
}

/* Makes one directory of the scratch tree. */
static void
make_directory(
	const char *relative)
{
	char path[TEST_PATH_MAX + 64];

	snprintf(path, sizeof(path), "%s/%s", test_root, relative);
	if (mkdir(path, 0755) != 0) {
		perror(path);
		exit(1);
	}
}

/*
 * The names in an ESP have no case, but the file system finds them only as
 * they were written: the loader is found however its path is written, stays
 * under those names, and nothing is made beside it under others.
 */
static void
check_spelling(
	void)
{
	static const struct {
		const char *what;
		const char *top;
		const char *directory;
		const char *name;
	} cases[] = {
		{ "own directory in lower case", "EFI", "EFI/zedbsd", "BOOTX64.EFI" },
		{ "own directory in mixed case", "EFI", "EFI/zedBSD", "bootx64.efi" },
		{ "default directory in mixed case", "EFI", "EFI/Boot", "bootx64.efi" },
		{ "everything in lower case", "efi", "efi/zedbsd", "bootx64.efi" }
	};
	char loader[TEST_PATH_MAX + 64];
	char older[TEST_PATH_MAX + 64];
	char output[TEST_TEXT_MAX];
	size_t at;

	for (at = 0; at < sizeof(cases) / sizeof(cases[0]); at++) {
		/* The loader under the case's names, and no other directory in the ESP. */
		make_tree();
		snprintf(loader, sizeof(loader), "%s/boot/efi", test_root);
		snprintf(older, sizeof(older), "%s/boot/efi-%zu", test_root, at);
		if (rename(loader, older) != 0) {
			perror(loader);
			exit(1);
		}
		make_directory("boot/efi");
		snprintf(loader, sizeof(loader), "boot/efi/%s", cases[at].top);
		make_directory(loader);
		snprintf(loader, sizeof(loader), "boot/efi/%s", cases[at].directory);
		make_directory(loader);
		snprintf(loader, sizeof(loader), "boot/efi/%s/%s", cases[at].directory, cases[at].name);
		snprintf(older, sizeof(older), "boot/efi/%s/BOOTX64.OLD", cases[at].directory);
		put_loader(loader, 1, TEST_CURRENT_BYTES, 1);
		put_loader(TEST_STAGED, 2, TEST_NEW_BYTES, 1);

		/* It is replaced and kept, and told by the names it has. */
		snprintf(output, sizeof(output), "Updated the boot loader (%s/%s).\n", cases[at].directory, cases[at].name);
		place(cases[at].what, 0, output);
		expect_loader(cases[at].what, loader, 2, TEST_NEW_BYTES, 1);
		expect_loader(cases[at].what, older, 1, TEST_CURRENT_BYTES, 1);
		expect_absent(cases[at].what, TEST_OWN_EFI);
	}
}

/* The copy and the files left over are found however they are written, since none can be made beside them. */
static void
check_spelling_leftovers(
	void)
{
	static const char what[] = "files left in lower case";

	make_tree();
	make_directory("boot/efi/EFI/zedbsd");
	put_loader("boot/efi/EFI/zedbsd/bootx64.efi", 1, TEST_CURRENT_BYTES, 1);
	put_loader("boot/efi/EFI/zedbsd/bootx64.old", 0, TEST_OLDER_BYTES, 1);
	put_loader("boot/efi/EFI/zedbsd/bootx64.new", 4, 500, 0);
	put_loader("boot/efi/EFI/zedbsd/bootx64.tmp", 4, 500, 0);
	put_loader(TEST_STAGED, 2, TEST_NEW_BYTES, 1);
	place(what, 0, "Updated the boot loader (EFI/zedbsd/bootx64.efi).\n");
	expect_loader(what, "boot/efi/EFI/zedbsd/bootx64.efi", 2, TEST_NEW_BYTES, 1);
	expect_loader(what, "boot/efi/EFI/zedbsd/bootx64.old", 1, TEST_CURRENT_BYTES, 1);
	expect_absent(what, "boot/efi/EFI/zedbsd/bootx64.new");
	expect_absent(what, "boot/efi/EFI/zedbsd/bootx64.tmp");
	expect_absent(what, "boot/efi/EFI/zedbsd/BOOTX64.OLD");
	expect_absent(what, "boot/efi/EFI/zedbsd/BOOTX64.EFI");
}

/* Another system's loader in the default place is left alone however its path is written. */
static void
check_spelling_other(
	void)
{
	static const char what[] = "another's in mixed case";

	make_tree();
	make_directory("boot/efi/EFI/Boot");
	put_loader("boot/efi/EFI/Boot/bootx64.efi", 3, TEST_WIDE_BYTES, 0);
	put_loader(TEST_STAGED, 2, TEST_NEW_BYTES, 1);
	place(what, 0, TEST_OTHER);
	expect_loader(what, "boot/efi/EFI/Boot/bootx64.efi", 3, TEST_WIDE_BYTES, 0);
	expect_absent(what, "boot/efi/EFI/Boot/BOOTX64.OLD");
}

/* Of two directories whose names differ only in case, the one that holds the loader is taken. */
static void
check_spelling_two(
	void)
{
	static const char what[] = "two directories";

	make_tree();
	make_own_directory();
	make_directory("boot/efi/EFI/zedbsd");
	put_loader("boot/efi/EFI/zedbsd/BOOTX64.EFI", 1, TEST_CURRENT_BYTES, 1);
	put_loader(TEST_STAGED, 2, TEST_NEW_BYTES, 1);
	place(what, 0, "Updated the boot loader (EFI/zedbsd/BOOTX64.EFI).\n");
	expect_loader(what, "boot/efi/EFI/zedbsd/BOOTX64.EFI", 2, TEST_NEW_BYTES, 1);
	expect_absent(what, TEST_OWN_EFI);
}
