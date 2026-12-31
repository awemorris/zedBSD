/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of storage/files.c over the host's file system, under the
 * queue: a write of IndexedDB flushes its directory (and once per open the
 * one above) before it succeeds, and fails when that flush fails; the other
 * spaces flush no directory; temporary files a crash left are removed before
 * the first write of their space, and nothing else is; the backend answers
 * the free space of its file system.
 *
 * fsync is wrapped at link time (-Wl,--wrap=fsync) to count the flushes of
 * directories and to make them fail.
 */

#include "storage/queue.h"
#include "base/os-file.h"
#include "userland/tests/browser-threads/threads-posix.h"

#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

/* The longest path the test builds. */
#define TEST_PATH_MAX		4096

/* The fsync of the C library, under the wrapper. */
extern int __real_fsync(int descriptor);

int __wrap_fsync(int descriptor);

/*
 * The wrapper's counters and faults.  Only the storage thread flushes while
 * the test waits for it, and the test changes them only between writes.
 */
static int directory_flushes;
static int file_flushes;
static int directory_fail;
static int directory_fail_skip;

/* Global count of failed checks. */
static int test_failures;

static void check(int condition, const char *detail, int line);
static void note(void *context, int error);
static int write_then(struct wb_storage_queue *queue, unsigned space, const char *key);
static int remove_then(struct wb_storage_queue *queue, unsigned space, const char *key);
static struct wb_storage_queue *open_files(const char *directory);
static void put_file(const char *directory, const char *name);
static int exists(const char *directory, const char *name);
static void test_flushes(const char *root);
static void test_sweep(const char *root);
static void test_space(const char *root);
static void test_one_process(const char *root);
static int open_child(const char *directory, int ready, int go);

/*
 * Runs the tests in the directory given as the argument.
 */
int
main(
	int argc,
	char **argv)
{
	int error;

	/* The work directory the script made. */
	if (argc < 2) {
		printf("FAIL setup: no directory\n");
		return 1;
	}

	/* Installs the POSIX thread table for the queue. */
	error = browser_threads_set(browser_threads_posix());
	if (error != 0) {
		printf("FAIL setup: browser_threads_set=%d\n", error);
		return 1;
	}

	/* Runs every case. */
	test_flushes(argv[1]);
	test_sweep(argv[1]);
	test_space(argv[1]);
	test_one_process(argv[1]);

	/* Reports the outcome on the last line. */
	if (test_failures != 0) {
		printf("browser-storage-files-host-test: FAIL (%d failures)\n", test_failures);
		return 1;
	}

	/* Succeeded: every check held. */
	printf("browser-storage-files-host-test: PASS\n");
	return 0;
}

/*
 * One process writes a directory: a second open of it, in this process or in
 * another, is EBUSY, and one after the first is closed succeeds.
 */
static void
test_one_process(
	const char *root)
{
	const struct browser_storage_calls *calls;
	const struct browser_storage_calls *second;
	char directory[TEST_PATH_MAX];
	void *context;
	void *other;
	pid_t child;
	int ready[2];
	int go[2];
	int status;
	int error;
	char byte;

	snprintf(directory, sizeof(directory), "%s/one", root);

	/* The child is made before the lock is held, so that it has no note of it in its own memory. */
	if (pipe(ready) != 0 || pipe(go) != 0) {
		printf("FAIL setup: pipe\n");
		exit(1);
	}
	child = fork();
	if (child < 0) {
		printf("FAIL setup: fork\n");
		exit(1);
	}
	if (child == 0)
		_exit(open_child(directory, ready[0], go[1]));

	/* The first open holds it. */
	error = browser_storage_files_open(directory, &calls, &context);
	check(error == 0, "first open of a directory", __LINE__);
	second = NULL;
	other = NULL;
	error = browser_storage_files_open(directory, &second, &other);
	check(error == EBUSY, "a second open in the same process: EBUSY", __LINE__);

	/* The other process is refused while it is held. */
	byte = 'r';
	check(write(ready[1], &byte, 1) == 1, "tell the child", __LINE__);
	check(read(go[0], &byte, 1) == 1 && byte == 'b', "another process: EBUSY", __LINE__);

	/* After the close the other process gets it. */
	calls->close(context);
	byte = 'c';
	check(write(ready[1], &byte, 1) == 1, "tell the child again", __LINE__);
	status = 0;
	check(waitpid(child, &status, 0) == child && WIFEXITED(status) && WEXITSTATUS(status) == 0, "another process opens it after the close", __LINE__);
	close(ready[0]);
	close(ready[1]);
	close(go[0]);
	close(go[1]);
}

/* The other process of test_one_process: refused while the first holds the directory, then not.  Returns 0 when so. */
static int
open_child(
	const char *directory,
	int ready,
	int go)
{
	const struct browser_storage_calls *calls;
	void *context;
	char byte;
	int error;

	/* Held by the first. */
	if (read(ready, &byte, 1) != 1)
		return 1;
	error = browser_storage_files_open(directory, &calls, &context);
	byte = 'n';
	if (error == EBUSY)
		byte = 'b';
	if (write(go, &byte, 1) != 1)
		return 1;

	/* Free again. */
	if (read(ready, &byte, 1) != 1)
		return 1;
	error = browser_storage_files_open(directory, &calls, &context);
	if (error != 0)
		return 1;
	calls->close(context);
	return 0;
}

/*
 * Counts a flush of a directory or a file, and fails directory flushes when
 * the test asks.
 */
int
__wrap_fsync(
	int descriptor)
{
	struct stat status;
	int result;

	/* Says which kind of thing is flushed. */
	result = fstat(descriptor, &status);
	if (result == 0 && (status.st_mode & S_IFMT) == S_IFDIR) {
		directory_flushes++;
		if (directory_fail != 0 && directory_fail_skip == 0) {
			errno = directory_fail;
			return -1;
		}
		if (directory_fail_skip > 0)
			directory_fail_skip--;
	} else {
		file_flushes++;
	}

	/* Flushes for real. */
	return __real_fsync(descriptor);
}

/* Records a failed check. */
static void
check(
	int condition,
	const char *detail,
	int line)
{
	/* Nothing to record when it holds. */
	if (condition != 0)
		return;

	/* Counts and reports the failure. */
	test_failures++;
	printf("  FAIL [line %d]: %s\n", line, detail);
}

/* The done function: keeps the error (read after a flush). */
static void
note(
	void *context,
	int error)
{
	/* The test waits with a flush, so no lock is needed. */
	*(int *)context = error;
}

/* Writes a record and waits for its outcome. */
static int
write_then(
	struct wb_storage_queue *queue,
	unsigned space,
	const char *key)
{
	int outcome;
	int error;

	/* Queues it and waits until it ran. */
	outcome = -1;
	error = wb_storage_queue_write_then(queue, space, key, "v", 1, note, &outcome);
	if (error != 0)
		return error;
	wb_storage_queue_flush(queue);
	return outcome;
}

/* Removes a record and waits for its outcome. */
static int
remove_then(
	struct wb_storage_queue *queue,
	unsigned space,
	const char *key)
{
	int outcome;
	int error;

	/* Queues it and waits until it ran. */
	outcome = -1;
	error = wb_storage_queue_remove_then(queue, space, key, note, &outcome);
	if (error != 0)
		return error;
	wb_storage_queue_flush(queue);
	return outcome;
}

/* Opens a queue over the files backend of a directory. */
static struct wb_storage_queue *
open_files(
	const char *directory)
{
	const struct browser_storage_calls *calls;
	struct wb_storage_queue *queue;
	void *context;
	int error;

	/* Both must work for any test to mean something. */
	error = browser_storage_files_open(directory, &calls, &context);
	if (error == 0)
		error = wb_storage_queue_open(calls, context, &queue);
	if (error != 0) {
		printf("FAIL setup: open %s: %d\n", directory, error);
		exit(1);
	}
	return queue;
}

/* Makes a small file in a directory, making the directory when it is missing. */
static void
put_file(
	const char *directory,
	const char *name)
{
	char path[TEST_PATH_MAX];
	FILE *file;

	/* The directory may not be there yet. */
	(void)mkdir(directory, 0700);
	snprintf(path, sizeof(path), "%s/%s", directory, name);
	file = fopen(path, "w");
	if (file == NULL) {
		printf("FAIL setup: create %s\n", path);
		exit(1);
	}
	fputs("left", file);
	fclose(file);
}

/* Reports whether a name is in a directory. */
static int
exists(
	const char *directory,
	const char *name)
{
	char path[TEST_PATH_MAX];
	struct stat status;
	int result;

	/* Looks at the name itself. */
	snprintf(path, sizeof(path), "%s/%s", directory, name);
	result = lstat(path, &status);
	return result == 0;
}

/* Only IndexedDB's writes flush directories, and their outcome includes the flush. */
static void
test_flushes(
	const char *root)
{
	char directory[TEST_PATH_MAX];
	struct wb_storage_queue *queue;
	unsigned long ignored;
	int error;

	/* A fresh profile. */
	snprintf(directory, sizeof(directory), "%s/flushes", root);
	queue = open_files(directory);

	/* Cookies, the cache and localStorage flush their files and no directory. */
	directory_flushes = 0;
	file_flushes = 0;
	error = write_then(queue, BROWSER_STORAGE_COOKIES, "a1");
	error |= write_then(queue, BROWSER_STORAGE_CACHE, "a2");
	error |= write_then(queue, BROWSER_STORAGE_LOCAL, "a3");
	check(error == 0, "other spaces written", __LINE__);
	check(file_flushes == 3 && directory_flushes == 0, "other spaces flush no directory", __LINE__);

	/* IndexedDB's first write flushes its new directory and the one above; a later one only its own. */
	directory_flushes = 0;
	error = write_then(queue, BROWSER_STORAGE_INDEXED, "b1");
	check(error == 0 && directory_flushes == 2, "first IndexedDB write: two directory flushes", __LINE__);
	directory_flushes = 0;
	error = write_then(queue, BROWSER_STORAGE_INDEXED, "b1");
	check(error == 0 && directory_flushes == 1, "second IndexedDB write: one directory flush", __LINE__);
	directory_flushes = 0;
	error = remove_then(queue, BROWSER_STORAGE_INDEXED, "b1");
	error |= remove_then(queue, BROWSER_STORAGE_COOKIES, "a1");
	check(error == 0 && directory_flushes == 0, "removes flush no directory", __LINE__);
	ignored = wb_os_directory_sync_ignored();
	check(ignored == 0, "this file system flushes directories", __LINE__);

	/* A flush that fails fails the write; the file itself was replaced. */
	directory_fail = EIO;
	error = write_then(queue, BROWSER_STORAGE_INDEXED, "b2");
	check(error == EIO, "failed directory flush fails the write", __LINE__);
	snprintf(directory, sizeof(directory), "%s/flushes/space-4", root);
	check(exists(directory, "b2"), "the record is in place", __LINE__);

	/* A file system that cannot flush a directory is taken as flushed, and counted. */
	directory_fail = EINVAL;
	error = write_then(queue, BROWSER_STORAGE_INDEXED, "b3");
	check(error == 0, "EINVAL is taken as flushed", __LINE__);
	ignored = wb_os_directory_sync_ignored();
	check(ignored == 1, "and counted", __LINE__);
	directory_fail = 0;
	wb_storage_queue_close(queue);

	/* The flush of the directory above is tried again until it succeeds. */
	snprintf(directory, sizeof(directory), "%s/flushes", root);
	queue = open_files(directory);
	directory_fail = EIO;
	directory_fail_skip = 1;
	directory_flushes = 0;
	error = write_then(queue, BROWSER_STORAGE_INDEXED, "b4");
	check(error == EIO && directory_flushes == 2, "failed flush above fails the write", __LINE__);
	directory_fail = 0;
	directory_flushes = 0;
	error = write_then(queue, BROWSER_STORAGE_INDEXED, "b5");
	check(error == 0 && directory_flushes == 2, "and is tried again", __LINE__);
	directory_flushes = 0;
	error = write_then(queue, BROWSER_STORAGE_INDEXED, "b6");
	check(error == 0 && directory_flushes == 1, "then no more", __LINE__);
	wb_storage_queue_close(queue);
	printf("flushes: checked\n");
}

/* Temporary files of the exact form are removed before the first write of their space. */
static void
test_sweep(
	const char *root)
{
	static const char *const kept[] = {
		"a1.tmp", "a1.tmpx.1", "a1.tmp1.2.bak", "g1.tmp1.2", "a1.tmp1", "a1.tmp.2",
		"a1.tmp1.", ".tmp1.2", "a1.tmp1.2x", "a1.ls.tmp1.2", "A1.tmp1.2", "a1"
	};
	char directory[TEST_PATH_MAX];
	char indexed[TEST_PATH_MAX];
	char local[TEST_PATH_MAX];
	char cookies[TEST_PATH_MAX];
	char sub[TEST_PATH_MAX];
	struct wb_storage_queue *queue;
	unsigned i;
	int error;

	/* Leftovers in three spaces, and names that only look like them. */
	snprintf(directory, sizeof(directory), "%s/sweep", root);
	snprintf(indexed, sizeof(indexed), "%s/sweep/space-4", root);
	snprintf(local, sizeof(local), "%s/sweep/local-storage", root);
	snprintf(cookies, sizeof(cookies), "%s/sweep/cookies", root);
	(void)mkdir(directory, 0700);
	for (i = 0; i < sizeof(kept) / sizeof(kept[0]); i++)
		put_file(indexed, kept[i]);
	put_file(indexed, "a1-f.tmp10.20");
	put_file(local, "b2.ls.tmp3.4");
	put_file(local, "b2.tmp3.4");
	put_file(local, "b2.ls");
	put_file(cookies, "c3.tmp7.800");
	snprintf(sub, sizeof(sub), "%s/d4.tmp1.2", indexed);
	(void)mkdir(sub, 0700);

	/* Opening and writing another space leaves them. */
	queue = open_files(directory);
	error = write_then(queue, BROWSER_STORAGE_CACHE, "e1");
	check(error == 0, "cache write", __LINE__);
	check(exists(indexed, "a1-f.tmp10.20") && exists(local, "b2.ls.tmp3.4") && exists(cookies, "c3.tmp7.800"),
	    "nothing is swept before a write of its space", __LINE__);

	/* The first write of each space sweeps it. */
	error = write_then(queue, BROWSER_STORAGE_INDEXED, "f1");
	error |= write_then(queue, BROWSER_STORAGE_LOCAL, "f2");
	error |= write_then(queue, BROWSER_STORAGE_COOKIES, "f3");
	check(error == 0, "writes", __LINE__);
	check(!exists(indexed, "a1-f.tmp10.20"), "IndexedDB leftover removed", __LINE__);
	check(!exists(local, "b2.ls.tmp3.4"), "localStorage leftover removed", __LINE__);
	check(!exists(cookies, "c3.tmp7.800"), "cookie leftover removed", __LINE__);
	for (i = 0; i < sizeof(kept) / sizeof(kept[0]); i++)
		check(exists(indexed, kept[i]), kept[i], __LINE__);
	check(exists(local, "b2.tmp3.4") && exists(local, "b2.ls"), "localStorage names kept", __LINE__);
	check(exists(indexed, "d4.tmp1.2"), "a directory is left alone", __LINE__);

	/* A file made later stays until the next open. */
	put_file(indexed, "a9.tmp1.1");
	error = write_then(queue, BROWSER_STORAGE_INDEXED, "f4");
	check(error == 0 && exists(indexed, "a9.tmp1.1"), "swept once per open", __LINE__);
	wb_storage_queue_close(queue);
	printf("sweep: checked\n");
}

/* The files backend answers what its file system has free. */
static void
test_space(
	const char *root)
{
	char directory[TEST_PATH_MAX];
	struct wb_storage_queue *queue;
	struct statvfs status;
	uint64_t free_bytes;
	uint64_t expected;
	uint64_t apart;
	int error;

	/* Compares with the system's own answer; other programs may write in between. */
	snprintf(directory, sizeof(directory), "%s/space", root);
	queue = open_files(directory);
	error = wb_storage_queue_space(queue, &free_bytes);
	check(error == 0, "space is answered", __LINE__);
	error = statvfs(directory, &status);
	check(error == 0, "statvfs", __LINE__);
	expected = (uint64_t)status.f_bavail * (uint64_t)status.f_frsize;
	apart = expected > free_bytes ? expected - free_bytes : free_bytes - expected;
	check(free_bytes > 0 && apart < UINT64_C(1) << 30, "about the file system's free bytes", __LINE__);
	wb_storage_queue_close(queue);
	printf("space: checked\n");
}
