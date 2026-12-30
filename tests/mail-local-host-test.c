/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the mail kept on this computer (mailsync/local.c): the root,
 * the putting of a message with every step failing or the process stopped,
 * the names and the marks, moving and deleting, and the folders.  HOME is a
 * directory of this test.  Every expected value is worked out from what the
 * part is asked to do.
 */

#include "userland/desktop/mailsync/local.h"

#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define CHECK(condition) test_check((condition) != 0, __LINE__, #condition)

/* A listing of a folder. */
#define SEEN_MAX	16U

struct seen {
	char name[MB_LOCAL_NAME_ROOM];
	int64_t size;
	int64_t date;
	unsigned flags;
};

static struct seen seen[SEEN_MAX];
static size_t seen_count;
static size_t seen_total;

/* The folders listed. */
static char folders[1100][64];
static unsigned folder_depths[1100];
static size_t folder_total;

static int failures;
static const char *out_directory;
static const char *fail_point;
static int fail_error;
static const char *kill_point;
static int same_random;
static int corrupt_temporary;
static char home[PATH_MAX];

int mb_local_test_point(const char *point);

static void test_check(int ok, int line, const char *text);
static void test_home(const char *name);
static void test_path(char *path, size_t room, const char *folder, const char *name);
static int test_source(const unsigned char *bytes, size_t length);
static int test_put_text(const char *folder, const char *text, unsigned flags, char name[MB_LOCAL_NAME_ROOM]);
static int test_same(const char *folder, const char *name, const unsigned char *bytes, size_t length);
static int test_exists(const char *folder, const char *name);
static size_t test_count(const char *folder, const char *prefix);
static int test_each(void *context, const char *name, int64_t size, int64_t date, unsigned flags);
static int test_folder_each(void *context, const char *folder, unsigned depth);
static void test_list(const char *folder);
static void test_corrupt(void);
static void test_root(void);
static void test_put(void);
static void test_paths(void);
static void test_failures(void);
static void test_killed(void);
static void test_marks(void);
static void test_moves(void);
static void test_removals(void);
static void test_folders(void);
static void test_many(void);

/* Runs every part and tells how many checks failed. */
int
main(
	int argc,
	char **argv)
{
	if (argc != 2) {
		printf("mail-local: FAIL (usage)\n");
		return 2;
	}
	out_directory = argv[1];

	test_root();
	test_put();
	test_paths();
	test_failures();
	test_killed();
	test_marks();
	test_moves();
	test_removals();
	test_folders();
	test_many();

	/* Reports the failures. */
	if (failures != 0) {
		printf("mail-local: FAIL (%d)\n", failures);
		return 1;
	}

	/* Succeeded: every check held. */
	printf("mail-local: PASS\n");
	return 0;
}

/* The steps the test stops at, or makes fail. */
int
mb_local_test_point(
	const char *point)
{
	int differs;

	differs = strcmp(point, "random");
	if (differs == 0)
		return same_random;
	if (kill_point != NULL) {
		differs = strcmp(point, kill_point);
		if (differs == 0)
			_exit(7);
	}
	differs = strcmp(point, "reopen");
	if (differs == 0 && corrupt_temporary)
		test_corrupt();
	if (fail_point != NULL) {
		differs = strcmp(point, fail_point);
		if (differs == 0)
			return fail_error;
	}
	return 0;
}

/* Counts a check that did not hold. */
static void
test_check(
	int ok,
	int line,
	const char *text)
{
	if (ok)
		return;
	failures++;
	printf("FAIL line %d: %s\n", line, text);
}

/* Points HOME at a new directory of this test. */
static void
test_home(
	const char *name)
{
	int made;

	(void)snprintf(home, sizeof(home), "%s/%s-%ld", out_directory, name, (long)getpid());
	made = mkdir(home, 0700);
	CHECK(made == 0);
	(void)setenv("HOME", home, 1);
}

/* The path of a folder or of a file in it. */
static void
test_path(
	char *path,
	size_t room,
	const char *folder,
	const char *name)
{
	(void)snprintf(path, room, "%s/Documents/Mail%s%s%s%s", home,
		       folder[0] != '\0' ? "/" : "", folder, name != NULL ? "/" : "", name != NULL ? name : "");
}

/* A file holding the bytes, opened for reading. */
static int
test_source(
	const unsigned char *bytes,
	size_t length)
{
	char path[PATH_MAX];
	ssize_t put;
	size_t done;
	int descriptor;

	(void)snprintf(path, sizeof(path), "%s/source-%ld", out_directory, (long)getpid());
	descriptor = open(path, O_RDWR | O_CREAT | O_TRUNC, 0600);
	CHECK(descriptor >= 0);
	for (done = 0U; done < length; done += (size_t)put) {
		put = write(descriptor, bytes + done, length - done);
		if (put <= 0)
			break;
	}
	CHECK(done == length);
	return descriptor;
}

/* Puts a short message into a folder. */
static int
test_put_text(
	const char *folder,
	const char *text,
	unsigned flags,
	char name[MB_LOCAL_NAME_ROOM])
{
	int source;
	int error;

	source = test_source((const unsigned char *)text, strlen(text));
	error = mb_local_put(folder, source, (int64_t)strlen(text), 1000000000, flags, name);
	(void)close(source);
	return error;
}

/* Whether a message opened holds exactly the bytes. */
static int
test_same(
	const char *folder,
	const char *name,
	const unsigned char *bytes,
	size_t length)
{
	unsigned char *read_back;
	ssize_t got;
	size_t done;
	int descriptor;
	int error;
	int same;

	error = mb_local_open(folder, name, &descriptor);
	if (error != 0)
		return 0;
	read_back = malloc(length + 2U);
	done = 0U;
	for (;;) {
		got = read(descriptor, read_back + done, length + 1U - done);
		if (got <= 0)
			break;
		done += (size_t)got;
	}
	(void)close(descriptor);
	same = done == length && memcmp(read_back, bytes, length) == 0;
	free(read_back);
	return same;
}

/* Whether a file (or a folder) is there. */
static int
test_exists(
	const char *folder,
	const char *name)
{
	struct stat status;
	char path[PATH_MAX];
	int failed;

	test_path(path, sizeof(path), folder, name);
	failed = lstat(path, &status);
	return failed == 0;
}

/* How many entries of a folder begin with prefix. */
static size_t
test_count(
	const char *folder,
	const char *prefix)
{
	const struct dirent *entry;
	char path[PATH_MAX];
	DIR *stream;
	size_t count;
	int differs;

	test_path(path, sizeof(path), folder, NULL);
	stream = opendir(path);
	CHECK(stream != NULL);
	if (stream == NULL)
		return 0U;
	count = 0U;
	for (;;) {
		entry = readdir(stream);
		if (entry == NULL)
			break;
		differs = strcmp(entry->d_name, ".");
		if (differs != 0)
			differs = strcmp(entry->d_name, "..");
		if (differs == 0)
			continue;
		differs = strncmp(entry->d_name, prefix, strlen(prefix));
		if (differs == 0)
			count++;
	}
	(void)closedir(stream);
	return count;
}

/* Keeps a message listed. */
static int
test_each(
	void *context,
	const char *name,
	int64_t size,
	int64_t date,
	unsigned flags)
{
	(void)context;
	seen_total++;
	if (seen_count == SEEN_MAX)
		return 0;
	(void)snprintf(seen[seen_count].name, sizeof(seen[seen_count].name), "%s", name);
	seen[seen_count].size = size;
	seen[seen_count].date = date;
	seen[seen_count].flags = flags;
	seen_count++;
	return 0;
}

/* Keeps a folder listed. */
static int
test_folder_each(
	void *context,
	const char *folder,
	unsigned depth)
{
	(void)context;
	if (folder_total < 1100U) {
		(void)snprintf(folders[folder_total], sizeof(folders[0]), "%s", folder);
		folder_depths[folder_total] = depth;
	}
	folder_total++;
	return 0;
}

/* Lists a folder's messages into seen. */
static void
test_list(
	const char *folder)
{
	int error;

	seen_count = 0U;
	seen_total = 0U;
	error = mb_local_list(folder, test_each, NULL);
	CHECK(error == 0);
}

/* Changes a byte of the temporary file in the root. */
static void
test_corrupt(
	void)
{
	const struct dirent *entry;
	char path[PATH_MAX];
	char file[PATH_MAX + 260];
	DIR *stream;
	int descriptor;
	int differs;
	ssize_t put;

	test_path(path, sizeof(path), "", NULL);
	stream = opendir(path);
	CHECK(stream != NULL);
	for (;;) {
		entry = readdir(stream);
		if (entry == NULL)
			break;
		differs = strncmp(entry->d_name, ".tmp-", 5U);
		if (differs != 0)
			continue;
		(void)snprintf(file, sizeof(file), "%s/%s", path, entry->d_name);
		descriptor = open(file, O_WRONLY);
		CHECK(descriptor >= 0);
		put = pwrite(descriptor, "X", 1U, 0);
		CHECK(put == 1);
		(void)close(descriptor);
	}
	(void)closedir(stream);
}

/* The root is made with its trash, once; a trash the user removed stays removed. */
static void
test_root(
	void)
{
	struct stat status;
	char path[MB_LOCAL_PATH_ROOM];
	char expected[PATH_MAX];
	int error;
	int removed;
	int failed;

	test_home("p1");
	error = mb_local_root(path, sizeof(path));
	CHECK(error == 0);
	(void)snprintf(expected, sizeof(expected), "%s/Documents/Mail", home);
	CHECK(strcmp(path, expected) == 0);
	failed = stat(path, &status);
	CHECK(failed == 0 && S_ISDIR(status.st_mode) && (status.st_mode & 0777) == 0700);
	CHECK(test_exists("", MB_LOCAL_TRASH));

	error = mb_local_root(path, sizeof(path));
	CHECK(error == 0);
	test_path(expected, sizeof(expected), MB_LOCAL_TRASH, NULL);
	removed = rmdir(expected);
	CHECK(removed == 0);
	error = mb_local_root(path, sizeof(path));
	CHECK(error == 0);
	CHECK(!test_exists("", MB_LOCAL_TRASH));
}

/* Messages of several sizes come back byte for byte, named by date and marks. */
static void
test_put(
	void)
{
	static const unsigned flag_sets[4] = { 0U, MB_LOCAL_UNREAD, MB_LOCAL_DRAFT, MB_LOCAL_UNREAD | MB_LOCAL_DRAFT };
	static const char *const ends[4] = { ".eml", "-u.eml", "-d.eml", "-u-d.eml" };
	unsigned char *big;
	size_t big_length;
	size_t at;
	size_t sizes[3];
	char name[MB_LOCAL_NAME_ROOM];
	char now_date[16];
	struct tm parts;
	time_t now;
	int source;
	int error;
	unsigned index;
	size_t length;

	test_home("p2");
	big_length = 12U * 1024U * 1024U;
	big = malloc(big_length);
	for (at = 0; at < big_length; at++)
		big[at] = (unsigned char)(at * 31U + (at >> 13));
	sizes[0] = 0U;
	sizes[1] = 1U;
	sizes[2] = big_length;
	for (index = 0; index < 3U; index++) {
		source = test_source(big, sizes[index]);
		name[0] = 'x';
		error = mb_local_put("", source, (int64_t)sizes[index], 1000000000, 0U, name);
		CHECK(error == 0);
		(void)close(source);
		CHECK(test_same("", name, big, sizes[index]));

		/* 1,000,000,000 s is 2001-09-09 01:46:40 UTC. */
		length = strlen(name);
		CHECK(length == 36U && strncmp(name, "20010909-014640-", 16U) == 0);
		CHECK(strcmp(name + length - 4U, ".eml") == 0);
		CHECK(strspn(name + 16, "0123456789abcdef") == 16U);
	}

	/* Marks, and a date of now. */
	now = time(NULL);
	(void)gmtime_r(&now, &parts);
	(void)strftime(now_date, sizeof(now_date), "%Y%m%d-%H", &parts);
	for (index = 0; index < 4U; index++) {
		source = test_source(big, 10U);
		error = mb_local_put("", source, 10, 0, flag_sets[index], name);
		CHECK(error == 0);
		(void)close(source);
		length = strlen(name);
		CHECK(strcmp(name + 32, ends[index]) == 0);
		CHECK(strncmp(name, now_date, 11U) == 0);
	}

	/* The date and marks are listed as the name holds them. */
	test_list("");
	CHECK(seen_total == 7U);

	/* A raw shorter or longer than told. */
	source = test_source(big, 10U);
	error = mb_local_put("", source, 11, 0, 0U, name);
	CHECK(error == EIO && name[0] == '\0');
	error = mb_local_put("", source, 9, 0, 0U, name);
	CHECK(error == EIO);
	error = mb_local_put("", source, MB_LOCAL_BYTES_MAX + 1, 0, 0U, name);
	CHECK(error == EFBIG);
	(void)close(source);
	CHECK(test_count("", ".tmp-") == 0U);
	free(big);
}

/* Paths that leave the root, or reach through a link, are refused. */
static void
test_paths(
	void)
{
	static const char *const refused[] = { "..", "a/../b", "/a", "a/", "a//b", ".x", "a\nb", "a/b/c/d/e/f/g/h/i" };
	char long_segment[257];
	char name[MB_LOCAL_NAME_ROOM];
	char outside[PATH_MAX];
	char link_path[PATH_MAX];
	int source;
	int error;
	int made;
	unsigned index;
	const struct dirent *entry;
	DIR *stream;
	size_t entries;

	test_home("p3");
	source = test_source((const unsigned char *)"x", 1U);
	for (index = 0; index < sizeof(refused) / sizeof(refused[0]); index++) {
		error = mb_local_put(refused[index], source, 1, 0, 0U, name);
		CHECK(error == EINVAL);
		error = mb_local_list(refused[index], test_each, NULL);
		CHECK(error == EINVAL);
	}
	memset(long_segment, 'a', 256U);
	long_segment[256] = '\0';
	error = mb_local_put(long_segment, source, 1, 0, 0U, name);
	CHECK(error == EINVAL);
	error = mb_local_open("", "../x.eml", &made);
	CHECK(error == EINVAL);
	error = mb_local_open("", ".x.eml", &made);
	CHECK(error == EINVAL);

	/* A folder that is a link to a directory outside. */
	(void)snprintf(outside, sizeof(outside), "%s/outside", home);
	made = mkdir(outside, 0700);
	CHECK(made == 0);
	error = mb_local_folder("", "real");
	CHECK(error == 0);
	test_path(link_path, sizeof(link_path), "link", NULL);
	made = symlink(outside, link_path);
	CHECK(made == 0);
	error = mb_local_put("link", source, 1, 0, 0U, name);
	CHECK(error == ELOOP || error == ENOTDIR);
	(void)close(source);
	stream = opendir(outside);
	entries = 0U;
	for (;;) {
		entry = readdir(stream);
		if (entry == NULL)
			break;
		entries++;
	}
	(void)closedir(stream);
	CHECK(entries == 2U);

	/* The link is not listed as a folder. */
	folder_total = 0U;
	error = mb_local_folders(test_folder_each, NULL);
	CHECK(error == 0);
	CHECK(folder_total == 2U);
}

/*
 * Each step failing gives its error, leaves no temporary file and nothing
 * else changed; only a failed flush of the directory leaves the new file.
 */
static void
test_failures(
	void)
{
	static const char *const points[] = { "open", "write", "sync", "close", "reopen", "read", "rename", "dirsync" };
	static const int errors[] = { ENOSPC, EIO };
	static const unsigned char kept[] = "kept before";
	char first[MB_LOCAL_NAME_ROOM];
	char name[MB_LOCAL_NAME_ROOM];
	unsigned point;
	unsigned which;
	size_t before;
	size_t after;
	int source;
	int error;

	test_home("p4");
	error = test_put_text("", (const char *)kept, 0U, first);
	CHECK(error == 0);
	for (point = 0; point < sizeof(points) / sizeof(points[0]); point++) {
		for (which = 0; which < 2U; which++) {
			test_list("");
			before = seen_total;
			source = test_source(kept, sizeof(kept));
			fail_point = points[point];
			fail_error = errors[which];
			error = mb_local_put("", source, (int64_t)sizeof(kept), 0, 0U, name);
			fail_point = NULL;
			(void)close(source);
			CHECK(error == errors[which] && name[0] == '\0');
			CHECK(test_count("", ".tmp-") == 0U);
			test_list("");
			after = seen_total;
			if (strcmp(points[point], "dirsync") == 0)
				CHECK(after == before + 1U);
			else
				CHECK(after == before);
			CHECK(test_same("", first, kept, sizeof(kept) - 1U));
		}
	}

	/* The bytes read back differ from those written. */
	test_list("");
	before = seen_total;
	corrupt_temporary = 1;
	error = test_put_text("", "another message", 0U, name);
	corrupt_temporary = 0;
	CHECK(error == EIO);
	CHECK(test_count("", ".tmp-") == 0U);
	test_list("");
	CHECK(seen_total == before);
}

/*
 * A process stopped at any step leaves the whole message or none; a later put
 * removes only the temporary files of this part older than a day.
 */
static void
test_killed(
	void)
{
	static const char *const points[] = { "open", "write", "sync", "close", "reopen", "read", "rename", "dirsync" };
	static const unsigned char message[] = "stopped somewhere";
	char name[MB_LOCAL_NAME_ROOM];
	char path[PATH_MAX];
	struct timespec times[2];
	unsigned point;
	size_t index;
	size_t before;
	pid_t child;
	pid_t waited;
	int status;
	int error;
	int descriptor;
	int set;
	static const char *const left[] = { ".tmp-0123456789abcdef", ".tmp-fedcba9876543210", ".tmp-x" };

	test_home("p5");
	for (point = 0; point < sizeof(points) / sizeof(points[0]); point++) {
		test_list("");
		before = seen_total;
		(void)fflush(stdout);
		child = fork();
		CHECK(child >= 0);
		if (child == 0) {
			kill_point = points[point];
			(void)test_put_text("", (const char *)message, 0U, name);
			_exit(1);
		}
		status = 0;
		waited = waitpid(child, &status, 0);
		CHECK(waited == child && WIFEXITED(status) && WEXITSTATUS(status) == 7);
		test_list("");
		CHECK(seen_total == before || seen_total == before + 1U);
		if (strcmp(points[point], "dirsync") == 0)
			CHECK(seen_total == before + 1U);
		for (index = 0; index < seen_count; index++)
			CHECK(test_same("", seen[index].name, message, sizeof(message) - 1U));
	}

	/* An old temporary file, a new one, and the user's own. */
	for (index = 0; index < 3U; index++) {
		test_path(path, sizeof(path), "", left[index]);
		descriptor = open(path, O_WRONLY | O_CREAT, 0600);
		CHECK(descriptor >= 0);
		(void)close(descriptor);
		if (index == 1U)
			continue;
		memset(times, 0, sizeof(times));
		times[0].tv_sec = time(NULL) - 2 * 86400;
		times[1].tv_sec = times[0].tv_sec;
		set = utimensat(AT_FDCWD, path, times, 0);
		CHECK(set == 0);
	}
	error = test_put_text("", "after", 0U, name);
	CHECK(error == 0);
	CHECK(!test_exists("", left[0]));
	CHECK(test_exists("", left[1]));
	CHECK(test_exists("", left[2]));
}

/* Marks rename the file, its bytes and time unchanged; a file of the user's gets a name of this form. */
static void
test_marks(
	void)
{
	static const unsigned char message[] = "marked message";
	char name[MB_LOCAL_NAME_ROOM];
	char read_name[MB_LOCAL_NAME_ROOM];
	char draft_name[MB_LOCAL_NAME_ROOM];
	char path[PATH_MAX];
	struct stat before;
	struct stat after;
	struct timespec times[2];
	int descriptor;
	int error;
	int set;
	ssize_t put;

	test_home("p6");
	error = test_put_text("", (const char *)message, MB_LOCAL_UNREAD, name);
	CHECK(error == 0);
	test_path(path, sizeof(path), "", name);
	set = stat(path, &before);
	CHECK(set == 0);
	error = mb_local_mark("", name, 0U, read_name);
	CHECK(error == 0);
	CHECK(strncmp(read_name, name, 32U) == 0 && strcmp(read_name + 32, ".eml") == 0);
	error = mb_local_mark("", read_name, MB_LOCAL_DRAFT, draft_name);
	CHECK(error == 0 && strcmp(draft_name + 32, "-d.eml") == 0);
	test_path(path, sizeof(path), "", draft_name);
	set = stat(path, &after);
	CHECK(set == 0 && after.st_mtime == before.st_mtime && after.st_ino == before.st_ino);
	CHECK(test_same("", draft_name, message, sizeof(message) - 1U));
	CHECK(!test_exists("", name) && !test_exists("", read_name));

	/* The same marks change nothing. */
	error = mb_local_mark("", draft_name, MB_LOCAL_DRAFT, read_name);
	CHECK(error == 0 && strcmp(read_name, draft_name) == 0);

	/* A file the user put there: read, and dated by the file. */
	test_path(path, sizeof(path), "", "hello.eml");
	descriptor = open(path, O_WRONLY | O_CREAT, 0600);
	put = write(descriptor, "hi", 2U);
	CHECK(put == 2);
	(void)close(descriptor);
	memset(times, 0, sizeof(times));
	times[0].tv_sec = 1000000000;
	times[1].tv_sec = 1000000000;
	set = utimensat(AT_FDCWD, path, times, 0);
	CHECK(set == 0);
	test_list("");
	CHECK(seen_total == 2U);
	for (set = 0; (size_t)set < seen_count; set++) {
		if (strcmp(seen[set].name, "hello.eml") == 0)
			CHECK(seen[set].flags == 0U && seen[set].date == 1000000000 && seen[set].size == 2);
		else
			CHECK(seen[set].flags == MB_LOCAL_DRAFT && seen[set].date == 1000000000);
	}
	error = mb_local_mark("", "hello.eml", MB_LOCAL_UNREAD, read_name);
	CHECK(error == 0);
	CHECK(strncmp(read_name, "20010909-014640-", 16U) == 0 && strcmp(read_name + 32, "-u.eml") == 0);

	/* What is not a message is not marked. */
	error = mb_local_mark("", MB_LOCAL_TRASH, 0U, read_name);
	CHECK(error == EINVAL);
	error = mb_local_mark("", "gone.eml", 0U, read_name);
	CHECK(error == ENOENT);
}

/* A move replaces nothing, and gives up after eight names that are all taken. */
static void
test_moves(
	void)
{
	static const unsigned char mine[] = "mine";
	static const unsigned char other[] = "other";
	char name[MB_LOCAL_NAME_ROOM];
	char renamed[MB_LOCAL_NAME_ROOM];
	char path[PATH_MAX];
	int descriptor;
	int error;
	ssize_t put;

	test_home("p7");
	error = mb_local_folder("", "box");
	CHECK(error == 0);
	same_random = 1;
	error = test_put_text("", (const char *)mine, 0U, name);
	CHECK(error == 0);
	CHECK(strcmp(name, "20010909-014640-0000000000000000.eml") == 0);
	test_path(path, sizeof(path), "box", name);
	descriptor = open(path, O_WRONLY | O_CREAT, 0600);
	put = write(descriptor, other, sizeof(other) - 1U);
	CHECK(put == (ssize_t)sizeof(other) - 1);
	(void)close(descriptor);

	/* Every new name is the taken one. */
	error = mb_local_move("", name, "box", renamed);
	CHECK(error == EEXIST && renamed[0] == '\0');
	CHECK(test_same("", name, mine, sizeof(mine) - 1U));
	CHECK(test_same("box", name, other, sizeof(other) - 1U));
	same_random = 0;

	/* A new name, and both are there. */
	error = mb_local_move("", name, "box", renamed);
	CHECK(error == 0 && strcmp(renamed, name) != 0);
	CHECK(!test_exists("", name));
	CHECK(test_same("box", renamed, mine, sizeof(mine) - 1U));
	CHECK(test_same("box", name, other, sizeof(other) - 1U));

	/* To where it is: nothing changes. */
	error = mb_local_move("box", renamed, "box", name);
	CHECK(error == 0 && strcmp(name, renamed) == 0);
	CHECK(test_same("box", renamed, mine, sizeof(mine) - 1U));

	/* To a folder not there. */
	error = mb_local_move("box", renamed, "nowhere", name);
	CHECK(error == ENOENT);
}

/* Delete moves to the trash, made when gone; in the trash it is for good. */
static void
test_removals(
	void)
{
	static const unsigned char message[] = "to be deleted";
	char name[MB_LOCAL_NAME_ROOM];
	char path[PATH_MAX];
	int error;
	int removed;

	test_home("p8");
	error = test_put_text("", (const char *)message, 0U, name);
	CHECK(error == 0);
	error = mb_local_remove("", name);
	CHECK(error == 0);
	CHECK(!test_exists("", name) && test_exists(MB_LOCAL_TRASH, name));
	error = mb_local_remove(MB_LOCAL_TRASH, name);
	CHECK(error == 0);
	CHECK(!test_exists(MB_LOCAL_TRASH, name));

	/* The trash removed by the user is made again. */
	test_path(path, sizeof(path), MB_LOCAL_TRASH, NULL);
	removed = rmdir(path);
	CHECK(removed == 0);
	error = test_put_text("", (const char *)message, 0U, name);
	CHECK(error == 0);
	error = mb_local_remove("", name);
	CHECK(error == 0 && test_exists(MB_LOCAL_TRASH, name));

	/* A move to the trash that fails leaves the message. */
	error = test_put_text("", (const char *)message, 0U, name);
	CHECK(error == 0);
	fail_point = "move_rename";
	fail_error = ENOSPC;
	error = mb_local_remove("", name);
	fail_point = NULL;
	CHECK(error == ENOSPC);
	CHECK(test_same("", name, message, sizeof(message) - 1U));
}

/* Folders: made, renamed, removed when empty, and listed by name with the trash last. */
static void
test_folders(
	void)
{
	static const char *const listed[] = { "a", "a/c", "b", "Trash", "Trash/x" };
	static const unsigned depths[] = { 1U, 2U, 1U, 1U, 2U };
	char name[MB_LOCAL_NAME_ROOM];
	char folder[32];
	char path[PATH_MAX];
	int descriptor;
	int error;
	unsigned index;

	test_home("p9");
	error = mb_local_folder("", "b");
	CHECK(error == 0);
	error = mb_local_folder("", "a");
	CHECK(error == 0);
	error = mb_local_folder("a", "c");
	CHECK(error == 0);
	error = mb_local_folder(MB_LOCAL_TRASH, "x");
	CHECK(error == 0);
	error = mb_local_folder("", "a");
	CHECK(error == EEXIST);
	error = mb_local_folder("", "d/e");
	CHECK(error == EINVAL);
	error = mb_local_folder("", ".hidden");
	CHECK(error == EINVAL);

	folder_total = 0U;
	error = mb_local_folders(test_folder_each, NULL);
	CHECK(error == 0 && folder_total == 5U);
	for (index = 0; index < 5U && index < folder_total; index++) {
		CHECK(strcmp(folders[index], listed[index]) == 0);
		CHECK(folder_depths[index] == depths[index]);
	}

	/* Renaming: not over another, not the trash, not into the trash. */
	error = mb_local_folder_rename("b", "a");
	CHECK(error == EEXIST);
	error = mb_local_folder_rename(MB_LOCAL_TRASH, "Bin");
	CHECK(error == EPERM);
	error = mb_local_folder_rename("", "Bin");
	CHECK(error == EPERM);
	error = mb_local_folder_rename("b", "Trash");
	CHECK(error == EPERM);
	error = mb_local_folder_rename("a/c", "d");
	CHECK(error == 0 && test_exists("a", "d") && !test_exists("a", "c"));
	error = mb_local_folder_rename("b", "b2");
	CHECK(error == 0 && test_exists("", "b2"));

	/* Removing: only the empty, temporary files apart. */
	error = mb_local_folder_remove("a");
	CHECK(error == ENOTEMPTY);
	error = test_put_text("b2", "in b2", 0U, name);
	CHECK(error == 0);
	error = mb_local_folder_remove("b2");
	CHECK(error == ENOTEMPTY && test_exists("b2", name));
	test_path(path, sizeof(path), "a/d", ".tmp-0123456789abcdef");
	descriptor = open(path, O_WRONLY | O_CREAT, 0600);
	CHECK(descriptor >= 0);
	(void)close(descriptor);
	error = mb_local_folder_remove("a/d");
	CHECK(error == 0 && !test_exists("a", "d"));
	error = mb_local_folder_remove(MB_LOCAL_TRASH);
	CHECK(error == EPERM);
	error = mb_local_folder_remove("");
	CHECK(error == EPERM);
	error = mb_local_folder_remove("Trash/x");
	CHECK(error == 0);

	/* At most 1,000 folders are listed. */
	test_home("p9many");
	for (index = 0; index < 1001U; index++) {
		(void)snprintf(folder, sizeof(folder), "f%04u", index);
		error = mb_local_folder("", folder);
		CHECK(error == 0);
	}
	folder_total = 0U;
	error = mb_local_folders(test_folder_each, NULL);
	CHECK(error == 0 && folder_total == 1000U);
}

/* How long listing 10,000 messages takes (told, not judged). */
static void
test_many(
	void)
{
	char path[PATH_MAX];
	char root[MB_LOCAL_PATH_ROOM];
	struct timespec start;
	struct timespec end;
	unsigned index;
	int descriptor;
	int error;
	long milliseconds;

	test_home("p10");
	error = mb_local_root(root, sizeof(root));
	CHECK(error == 0);
	for (index = 0; index < 10000U; index++) {
		(void)snprintf(path, sizeof(path), "%s/20010909-014640-%016x.eml", root, index);
		descriptor = open(path, O_WRONLY | O_CREAT, 0600);
		CHECK(descriptor >= 0);
		(void)close(descriptor);
	}
	(void)clock_gettime(CLOCK_MONOTONIC, &start);
	test_list("");
	(void)clock_gettime(CLOCK_MONOTONIC, &end);
	CHECK(seen_total == 10000U);
	milliseconds = (long)(end.tv_sec - start.tv_sec) * 1000 + (end.tv_nsec - start.tv_nsec) / 1000000;
	printf("P10: 10000 messages listed in %ld ms\n", milliseconds);
}
