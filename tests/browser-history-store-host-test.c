/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The files of the browser's library (library-file.c) and the history on disk
 * (history-store.c): the folder, the lock, appending, reading, replacing,
 * pruning and erasing, with two processes writing at once.  The argument is an
 * empty folder the test works in.
 */

#include "shell/history-store.h"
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
static void write_raw(const char *folder, const char *text);
static char *read_raw(const char *folder, size_t *length);
static void test_store_new(void);
static void test_store_cut(void);
static void test_store_writers(void);
static void test_store_busy(void);
static void test_store_version(void);
static void test_store_prune(void);
static void test_store_erase(void);
static void test_store_failures(void);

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

/* Puts a history file's bytes in a folder, making the folder. */
static void
write_raw(
	const char *folder,
	const char *text)
{
	int error;

	error = library_folder_make(folder);
	if (error == 0)
		error = library_file_replace(folder, "history", text, strlen(text));
	if (error != 0)
		exit(1);
}

/* Reads the history file of a folder, ended with a NUL. */
static char *
read_raw(
	const char *folder,
	size_t *length)
{
	char *data;
	int error;

	error = library_file_read(folder, "history", (size_t)1 << 26, &data, length);
	if (error != 0)
		exit(1);
	return data;
}

/* The moment the store's cases are at, and a day. */
#define TEST_NOW	1767052800000LL
#define TEST_DAY	(24LL * 60LL * 60LL * 1000LL)

/* Cases 1 and 11: a history is made from nothing. */
static void
test_store_new(void)
{
	struct history_list list;
	struct stat information;
	char folder[640];
	char path[700];
	char *raw;
	size_t length;
	size_t removed;
	struct history_erase erase;
	int status;
	int error;

	in_root(folder, sizeof(folder), "store-new/library");
	error = history_store_load(folder, &list);
	check(error == 0 && list.count == 0U, "11 no folder is an empty history");
	erase.from_ms = INT64_MIN;
	erase.to_ms = INT64_MAX;
	erase.url = NULL;
	erase.host = NULL;
	removed = 9U;
	error = history_store_erase(folder, &erase, &removed);
	check(error == 0 && removed == 0U, "11 erasing no folder takes out nothing");

	error = history_store_append(folder, "V\t10\thttps://e.org/\tA\n", strlen("V\t10\thttps://e.org/\tA\n"), TEST_NOW);
	check(error == 0, "1 the first append makes the folder and the file");
	status = stat(folder, &information);
	check(status == 0 && (information.st_mode & 0777) == 0700, "1 the folder is the user's alone");
	snprintf(path, sizeof(path), "%s/history", folder);
	status = stat(path, &information);
	check(status == 0 && (information.st_mode & 0777) == 0600, "1 the file is the user's alone");
	raw = read_raw(folder, &length);
	check(strcmp(raw, "keiland-history 1 1 1767052800000\nV\t10\thttps://e.org/\tA\n") == 0, "1 a header of generation 1 and the line");
	free(raw);

	write_raw(folder, "");
	error = history_store_append(folder, "V\t10\thttps://e.org/\tA\n", strlen("V\t10\thttps://e.org/\tA\n"), TEST_NOW);
	raw = read_raw(folder, &length);
	check(error == 0 && strncmp(raw, "keiland-history 1 1 ", 20U) == 0, "1 an empty file gets the header");
	free(raw);

	write_raw(folder, "something else\n");
	error = history_store_append(folder, "V\t10\thttps://e.org/\tA\n", strlen("V\t10\thttps://e.org/\tA\n"), TEST_NOW);
	check(error == 0, "9 a file that is no history is started anew");
	error = history_store_load(folder, &list);
	check(error == 0 && list.count == 1U, "9 and the line can be read");
	history_release(&list);

	in_root(folder, sizeof(folder), "store-empty");
	error = library_folder_make(folder);
	error = history_store_load(folder, &list);
	check(error == 0 && list.count == 0U, "11 no file is an empty history");
}

/* Case 2: a cut line is ended before the next lines. */
static void
test_store_cut(void)
{
	struct history_list list;
	char folder[640];
	int error;

	in_root(folder, sizeof(folder), "store-cut");
	write_raw(folder, "keiland-history 1 1 1767052800000\nV\t1\thttps://e.org/1\tA\nV\t2\thttps://e.o");
	error = history_store_append(folder, "V\t3\thttps://e.org/3\tC\n", strlen("V\t3\thttps://e.org/3\tC\n"), TEST_NOW);
	check(error == 0, "2 appending after a cut line");
	error = history_store_load(folder, &list);
	check(error == 0 && list.count == 2U && list.skipped == 1U, "2 only the cut line is lost");
	check(list.count == 2U && strcmp(list.visits[1].url, "https://e.org/3") == 0, "2 the appended line is read");
	history_release(&list);
}

/* Case 3: two processes append at once through the store. */
static void
test_store_writers(void)
{
	struct history_list list;
	char folder[640];
	char line[96];
	pid_t children[2];
	int status;
	int good;
	int writer;
	int i;
	int error;
	int number;

	in_root(folder, sizeof(folder), "store-writers/library");
	for (writer = 0; writer < 2; writer++) {
		children[writer] = fork();
		if (children[writer] != 0)
			continue;
		for (i = 0; i < TEST_LINES; i++) {
			number = snprintf(line, sizeof(line), "V\t%d\thttps://e.org/%d/%d\t\n", i + 1, writer, i);
			error = history_store_append(folder, line, (size_t)number, TEST_NOW);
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
	check(good, "3 both writers of the store finish");
	error = history_store_load(folder, &list);
	check(error == 0 && list.count == 2U * TEST_LINES && list.skipped == 0U, "3 all 2,000 visits are read");
	history_release(&list);
}

/* Case 4: a lock held by another is EBUSY for every call. */
static void
test_store_busy(void)
{
	struct history_list list;
	struct history_erase erase;
	char folder[640];
	size_t removed;
	int held;
	int error;

	in_root(folder, sizeof(folder), "store-busy");
	write_raw(folder, "keiland-history 1 1 1767052800000\n");
	error = library_lock(folder, &held);
	check(error == 0, "4 the lock is held");
	error = history_store_append(folder, "V\t1\thttps://e.org/\t\n", strlen("V\t1\thttps://e.org/\t\n"), TEST_NOW);
	check(error == EBUSY, "4 appending is EBUSY");
	error = history_store_load(folder, &list);
	check(error == EBUSY, "4 reading is EBUSY");
	erase.from_ms = INT64_MIN;
	erase.to_ms = INT64_MAX;
	erase.url = NULL;
	erase.host = NULL;
	error = history_store_erase(folder, &erase, &removed);
	check(error == EBUSY, "4 erasing is EBUSY");
	library_unlock(held);
}

/* Case 5: a history of another version is neither written nor erased. */
static void
test_store_version(void)
{
	static const char newer[] = "keiland-history 2 5 0\nV\t1\thttps://e.org/\tA\n";
	struct history_list list;
	struct history_erase erase;
	char folder[640];
	char *raw;
	size_t length;
	size_t removed;
	int error;

	in_root(folder, sizeof(folder), "store-version");
	write_raw(folder, newer);
	error = history_store_append(folder, "V\t1\thttps://e.org/\t\n", strlen("V\t1\thttps://e.org/\t\n"), TEST_NOW);
	check(error == ENOTSUP, "5 appending is ENOTSUP");
	erase.from_ms = INT64_MIN;
	erase.to_ms = INT64_MAX;
	erase.url = NULL;
	erase.host = NULL;
	error = history_store_erase(folder, &erase, &removed);
	check(error == ENOTSUP, "5 erasing is ENOTSUP");
	error = history_store_load(folder, &list);
	check(error == ENOTSUP && list.count == 0U, "5 reading is ENOTSUP");
	raw = read_raw(folder, &length);
	check(strcmp(raw, newer) == 0, "5 the file's bytes are as they were");
	free(raw);
}

/* Case 6: pruning after a day or beyond 16 MiB. */
static void
test_store_prune(void)
{
	struct history_list list;
	char folder[640];
	char text[512];
	char *large;
	char url[2100];
	size_t used;
	size_t length;
	int written;
	int error;
	int i;
	char *raw;

	/* A day since the last pruning: the old visit goes. */
	in_root(folder, sizeof(folder), "store-day");
	written = snprintf(text, sizeof(text), "keiland-history 1 3 %lld\nV\t%lld\thttps://e.org/old\t\nV\t%lld\thttps://e.org/new\t\n",
			   TEST_NOW - TEST_DAY, TEST_NOW - HISTORY_KEPT_MS - 1, TEST_NOW - 1);
	check(written > 0, "6 the file is built");
	write_raw(folder, text);
	error = history_store_append(folder, "V\t9\thttps://e.org/\t\n", strlen("V\t9\thttps://e.org/\t\n"), TEST_NOW);
	check(error == 0, "6 appending a day later");
	error = history_store_load(folder, &list);
	check(error == 0 && list.generation == 4U && list.pruned_ms == TEST_NOW, "6 it is written anew");
	check(list.count == 1U && strcmp(list.visits[0].url, "https://e.org/new") == 0, "6 what is too old goes, an appended old visit too");
	history_release(&list);

	/* Less than a day since: nothing is rewritten. */
	in_root(folder, sizeof(folder), "store-soon");
	written = snprintf(text, sizeof(text), "keiland-history 1 3 %lld\nV\t%lld\thttps://e.org/old\t\n",
			   TEST_NOW - TEST_DAY + 1, TEST_NOW - HISTORY_KEPT_MS - 1);
	write_raw(folder, text);
	error = history_store_append(folder, "V\t9\thttps://e.org/\t\n", strlen("V\t9\thttps://e.org/\t\n"), TEST_NOW);
	check(error == 0, "6 appending within a day");
	error = history_store_load(folder, &list);
	check(error == 0 && list.generation == 3U && list.count == 2U, "6 nothing is pruned within a day");
	history_release(&list);

	/* Beyond 16 MiB: written anew though pruned a moment ago. */
	in_root(folder, sizeof(folder), "store-large");
	memset(url, 'a', sizeof(url));
	url[sizeof(url) - 1U] = '\0';
	large = malloc((size_t)9000 * 2200U + 128U);
	if (large == NULL)
		exit(1);
	written = sprintf(large, "keiland-history 1 3 %lld\n", TEST_NOW);
	used = (size_t)written;
	for (i = 0; i < 9000; i++) {
		written = sprintf(large + used, "V\t%lld\thttps://e.org/%s\t\n", TEST_NOW, url);
		used += (size_t)written;
	}
	check(used > (size_t)16 * 1024 * 1024, "6 the file is over 16 MiB");
	write_raw(folder, large);
	free(large);
	error = history_store_append(folder, "V\t1767052800000\thttps://e.org/\t\n", strlen("V\t1767052800000\thttps://e.org/\t\n"), TEST_NOW);
	check(error == 0, "6 appending to a large file");
	raw = read_raw(folder, &length);
	check(strncmp(raw, "keiland-history 1 4 ", 20U) == 0, "6 a file over 16 MiB is written anew");
	free(raw);

	/* Leaves no large file behind. */
	write_raw(folder, "");
}

/* Cases 7 and 8: erasing. */
static void
test_store_erase(void)
{
	static const char lines[] =
		"keiland-history 1 2 1767052800000\n"
		"V\t10\thttps://secret.example/page\tSecret\n"
		"V\t20\thttps://e.org/\tA\n";
	struct history_list list;
	struct history_erase erase;
	char folder[640];
	char *raw;
	size_t length;
	size_t removed;
	int error;

	in_root(folder, sizeof(folder), "store-erase");
	write_raw(folder, lines);
	erase.from_ms = INT64_MIN;
	erase.to_ms = INT64_MAX;
	erase.url = "https://nothing.example/";
	erase.host = NULL;
	removed = 9U;
	error = history_store_erase(folder, &erase, &removed);
	raw = read_raw(folder, &length);
	check(error == 0 && removed == 0U && strcmp(raw, lines) == 0, "7 nothing to take out writes nothing");
	free(raw);

	erase.url = "https://e.org/";
	error = history_store_erase(folder, &erase, &removed);
	raw = read_raw(folder, &length);
	check(error == 0 && removed == 1U, "7 one visit goes");
	check(strcmp(raw, "keiland-history 1 3 1767052800000\nV\t10\thttps://secret.example/page\tSecret\n") == 0, "7 the file is written with the next generation");
	free(raw);

	erase.url = NULL;
	error = history_store_erase(folder, &erase, &removed);
	raw = read_raw(folder, &length);
	check(error == 0 && removed == 1U && strcmp(raw, "keiland-history 1 4 1767052800000\n") == 0, "8 erasing everything leaves the header alone");
	check(strstr(raw, "secret") == NULL, "8 no byte of the old URL stays");
	free(raw);

	/* A line that cannot be read goes too when everything is erased. */
	write_raw(folder, "keiland-history 1 4 0\nV\t1\thttps://secret.example/cut");
	error = history_store_erase(folder, &erase, &removed);
	raw = read_raw(folder, &length);
	check(error == 0 && removed == 0U && strstr(raw, "secret") == NULL, "8 a cut line goes with everything");
	free(raw);
	error = history_store_load(folder, &list);
	check(error == 0 && list.count == 0U, "8 the history is empty");
	history_release(&list);
}

/* Cases 9, 10 and 12: what cannot be done leaves things as they were. */
static void
test_store_failures(void)
{
	static const char lines[] = "keiland-history 1 1 0\nV\t10\thttps://e.org/\tA\n";
	struct history_list list;
	struct history_erase erase;
	char folder[640];
	char blocked[700];
	char file[640];
	char path[700];
	char *raw;
	size_t length;
	size_t removed;
	int descriptor;
	int status;
	int error;

	in_root(folder, sizeof(folder), "store-blocked");
	write_raw(folder, lines);
	snprintf(blocked, sizeof(blocked), "%s/history.new", folder);
	status = mkdir(blocked, 0700);
	check(status == 0, "9 a folder stands in the way of the new file");
	erase.from_ms = INT64_MIN;
	erase.to_ms = INT64_MAX;
	erase.url = NULL;
	erase.host = NULL;
	removed = 9U;
	error = history_store_erase(folder, &erase, &removed);
	raw = read_raw(folder, &length);
	check(error != 0 && removed == 0U && strcmp(raw, lines) == 0, "9 a rewrite that fails leaves the file");
	free(raw);

	in_root(file, sizeof(file), "store-file");
	descriptor = open(file, O_WRONLY | O_CREAT, 0600);
	check(descriptor >= 0, "10 a file is made");
	close(descriptor);
	snprintf(path, sizeof(path), "%s/library", file);
	error = history_store_append(path, "V\t1\thttps://e.org/\t\n", strlen("V\t1\thttps://e.org/\t\n"), TEST_NOW);
	check(error != 0, "10 a folder that cannot be made is an error");

	/* A sparse file of one byte beyond 256 MiB. */
	in_root(folder, sizeof(folder), "store-huge");
	write_raw(folder, "keiland-history 1 1 0\n");
	snprintf(path, sizeof(path), "%s/history", folder);
	status = truncate(path, (off_t)256 * 1024 * 1024 + 1);
	check(status == 0, "12 the large file is made");
	error = history_store_load(folder, &list);
	check(error == EFBIG && list.count == 0U, "12 more than 256 MiB is EFBIG");
	status = truncate(path, 0);
	check(status == 0, "12 the large file is emptied");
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
	test_store_new();
	test_store_cut();
	test_store_writers();
	test_store_busy();
	test_store_version();
	test_store_prune();
	test_store_erase();
	test_store_failures();
	if (failures != 0) {
		printf("browser-history-store-host-test: FAIL (%d)\n", failures);
		return 1;
	}
	printf("browser-history-store-host-test: PASS\n");
	return 0;
}
