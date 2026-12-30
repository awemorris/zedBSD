/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The files of the browser's library (library-file.c): the folder, the lock,
 * appending, reading and replacing, with two processes writing at once.  The
 * argument is an empty folder the test works in.
 */

#include "shell/library-file.h"

#include <sys/stat.h>
#include <sys/wait.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

/* The lines each of the two writing processes appends. */
#define TEST_LINES	1000

/* The number of failed checks, and the folder the test works in. */
static int failures;
static char root[512];

static void check(int ok, const char *what);
static void in_root(char *out, size_t size, const char *name);
static int holds(const char *folder, const char *name, const char *expected);
static void test_folder(void);
static void test_append(void);
static void test_two_writers(void);
static void test_lock(void);
static void test_replace(void);
static void test_read(void);

/* Records one check's outcome and says it. */
static void
check(
	int ok,
	const char *what)
{
	if (ok) {
		printf("ok   %s\n", what);
		return;
	}
	printf("FAIL %s\n", what);
	failures++;
}

/* The path of a name within the test's folder. */
static void
in_root(
	char *out,
	size_t size,
	const char *name)
{
	int written;

	written = snprintf(out, size, "%s/%s", root, name);
	if (written < 0 || (size_t)written >= size)
		exit(1);
}

/* Tells whether a file of a folder holds exactly the expected text. */
static int
holds(
	const char *folder,
	const char *name,
	const char *expected)
{
	char *data;
	size_t length;
	int error;
	int same;

	data = NULL;
	length = 0U;
	error = library_file_read(folder, name, 1U << 20, &data, &length);
	same = 0;
	if (error == 0 && length == strlen(expected) && memcmp(data, expected, length) == 0 && data[length] == '\0')
		same = 1;
	free(data);
	return same;
}

/* Cases 1 and 10: the folder. */
static void
test_folder(void)
{
	char folder[640];
	char file[640];
	char inside[700];
	struct stat information;
	int descriptor;
	int error;
	int status;

	in_root(folder, sizeof(folder), "a/b/library");
	error = library_folder_make(folder);
	check(error == 0, "1 the folder and the ones above it are made");
	status = stat(folder, &information);
	check(status == 0 && (information.st_mode & 0777) == 0700, "1 the folder is the user's alone");
	error = library_folder_make(folder);
	check(error == 0, "1 a folder already there is fine");

	/* A file where a folder should be. */
	in_root(file, sizeof(file), "file");
	descriptor = open(file, O_WRONLY | O_CREAT, 0600);
	check(descriptor >= 0, "10 a file is made");
	close(descriptor);
	error = library_folder_make(file);
	check(error == ENOTDIR, "10 a file is not a folder");
	snprintf(inside, sizeof(inside), "%s/library", file);
	error = library_folder_make(inside);
	check(error != 0, "10 no folder within a file");
}

/* Case 2: a last line with no newline is ended first. */
static void
test_append(void)
{
	char folder[640];
	char path[700];
	struct stat information;
	int status;
	int error;

	in_root(folder, sizeof(folder), "append");
	error = library_folder_make(folder);
	check(error == 0, "2 the folder");

	error = library_file_append(folder, "history", "one\n", 4U);
	check(error == 0 && holds(folder, "history", "one\n"), "2 the first append makes the file");
	snprintf(path, sizeof(path), "%s/history", folder);
	status = stat(path, &information);
	check(status == 0 && (information.st_mode & 0777) == 0600, "2 the file is the user's alone");

	error = library_file_append(folder, "history", "cut", 3U);
	check(error == 0 && holds(folder, "history", "one\ncut"), "2 a part of a line is written");
	error = library_file_append(folder, "history", "two\n", 4U);
	check(error == 0 && holds(folder, "history", "one\ncut\ntwo\n"), "2 a newline is added after a cut line");
}

/* Case 3: two processes append at once and no line is lost. */
static void
test_two_writers(void)
{
	char folder[640];
	char line[64];
	char *data;
	char *scan;
	char *end;
	pid_t children[2];
	size_t length;
	int seen[2];
	int lock;
	int status;
	int good;
	int writer;
	int i;
	int error;
	int number;

	in_root(folder, sizeof(folder), "writers");
	error = library_folder_make(folder);
	check(error == 0, "3 the folder");

	for (writer = 0; writer < 2; writer++) {
		children[writer] = fork();
		if (children[writer] != 0)
			continue;
		for (i = 0; i < TEST_LINES; i++) {
			error = library_lock(folder, &lock);
			if (error != 0)
				_exit(1);
			number = snprintf(line, sizeof(line), "writer%d %d\n", writer, i);
			error = library_file_append(folder, "history", line, (size_t)number);
			library_unlock(lock);
			if (error != 0)
				_exit(1);
		}
		_exit(0);
	}
	good = 1;
	for (writer = 0; writer < 2; writer++) {
		if (children[writer] < 0 || waitpid(children[writer], &status, 0) < 0 || !WIFEXITED(status) || WEXITSTATUS(status) != 0)
			good = 0;
	}
	check(good, "3 both writers finish");

	data = NULL;
	error = library_file_read(folder, "history", 1U << 20, &data, &length);
	check(error == 0, "3 the file is read");
	if (error != 0)
		return;
	seen[0] = 0;
	seen[1] = 0;
	good = 1;
	for (scan = data; scan < data + length; scan = end + 1) {
		end = strchr(scan, '\n');
		if (end == NULL || sscanf(scan, "writer%d %d\n", &writer, &i) != 2 || writer < 0 || writer > 1 || i != seen[writer]) {
			good = 0;
			break;
		}
		seen[writer]++;
	}
	check(good && seen[0] == TEST_LINES && seen[1] == TEST_LINES, "3 all 2,000 lines are whole and in order");
	free(data);
}

/* Case 4: a lock another holds is waited for two seconds. */
static void
test_lock(void)
{
	char folder[640];
	struct timespec before;
	struct timespec after;
	long long waited;
	int held;
	int second;
	int error;

	in_root(folder, sizeof(folder), "lock");
	error = library_folder_make(folder);
	check(error == 0, "4 the folder");
	error = library_lock(folder, &held);
	check(error == 0, "4 the lock is taken");

	clock_gettime(CLOCK_MONOTONIC, &before);
	error = library_lock(folder, &second);
	clock_gettime(CLOCK_MONOTONIC, &after);
	waited = (after.tv_sec - before.tv_sec) * 1000LL + (after.tv_nsec - before.tv_nsec) / 1000000LL;
	check(error == EBUSY, "4 a held lock is EBUSY");
	check(waited >= 1900 && waited < 10000, "4 after about two seconds");

	library_unlock(held);
	error = library_lock(folder, &second);
	check(error == 0, "4 the lock given up is taken again");
	if (error == 0)
		library_unlock(second);
}

/* Case 9: a replacement that cannot be written leaves the file as it was. */
static void
test_replace(void)
{
	char folder[640];
	char blocked[700];
	char path[700];
	struct stat information;
	int status;
	int error;

	in_root(folder, sizeof(folder), "replace");
	error = library_folder_make(folder);
	check(error == 0, "9 the folder");
	error = library_file_replace(folder, "history", "old\n", 4U);
	check(error == 0 && holds(folder, "history", "old\n"), "9 a file is made by replacing");
	error = library_file_replace(folder, "history", "new\n", 4U);
	check(error == 0 && holds(folder, "history", "new\n"), "9 and replaced");
	snprintf(path, sizeof(path), "%s/history", folder);
	status = stat(path, &information);
	check(status == 0 && (information.st_mode & 0777) == 0600, "9 the new file is the user's alone");

	snprintf(blocked, sizeof(blocked), "%s/history.new", folder);
	status = mkdir(blocked, 0700);
	check(status == 0, "9 a folder stands in the way of the new file");
	error = library_file_replace(folder, "history", "lost\n", 5U);
	check(error != 0, "9 the replacement fails");
	check(holds(folder, "history", "new\n"), "9 the file is as it was");
}

/* Cases 10 and 12: reading. */
static void
test_read(void)
{
	char folder[640];
	char *data;
	size_t length;
	int error;

	in_root(folder, sizeof(folder), "read");
	error = library_folder_make(folder);
	check(error == 0, "12 the folder");

	data = NULL;
	error = library_file_read(folder, "history", 100U, &data, &length);
	check(error == ENOENT && data == NULL, "11 no file is ENOENT");

	error = library_file_append(folder, "history", "0123456789\n", 11U);
	check(error == 0, "12 a file of 11 bytes");
	error = library_file_read(folder, "history", 10U, &data, &length);
	check(error == EFBIG && data == NULL, "12 more than the most is EFBIG");
	error = library_file_read(folder, "history", 11U, &data, &length);
	check(error == 0 && length == 11U, "12 the most itself is read");
	free(data);

	in_root(folder, sizeof(folder), "no-such-folder");
	error = library_file_append(folder, "history", "x\n", 2U);
	check(error == ENOENT, "10 appending without the folder fails");
}

int
main(
	int argc,
	char **argv)
{
	if (argc != 2)
		return 2;
	if (strlen(argv[1]) >= sizeof(root))
		return 2;
	strcpy(root, argv[1]);

	test_folder();
	test_append();
	test_two_writers();
	test_lock();
	test_replace();
	test_read();
	if (failures != 0) {
		printf("browser-history-store-host-test: FAIL (%d)\n", failures);
		return 1;
	}
	printf("browser-history-store-host-test: PASS\n");
	return 0;
}
