/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The adding up of what a folder holds (Get Info, userland/desktop/files/
 * info.c), on trees made under the directory given: the totals, links that
 * are not followed, a folder that cannot be read, a walk taken one small
 * round at a time, one stopped half way, and a deep tree with one file
 * descriptor to spare.
 *
 *   files-folder-size-host-test WORK_DIR
 */

#include "files.h"

#include <sys/resource.h>

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <sha2.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

/* How many rounds a walk of a test tree may take before it is stuck. */
#define ROUNDS_MAX	100000

/* How deep the deep tree goes. */
#define DEEP		300

static int failures;
static const char *work;
static char log_line[2048];

/* Reports one expectation. */
static void
check(
	int held,
	const char *what)
{
	/* A failure is counted and named. */
	printf("%s: %s\n", held ? "ok  " : "FAIL", what);
	if (!held)
		failures++;
}

/* The log: the last line of the walk is kept for the checks. */
void
fm_log(
	const char *format,
	...)
{
	va_list arguments;

	/* The line as it would be written. */
	va_start(arguments, format);
	(void)vsnprintf(log_line, sizeof(log_line), format, arguments);
	va_end(arguments);
}

/* The clock the walk looks at. */
uint64_t
fm_ops_clock(void)
{
	struct timespec now;

	/* Milliseconds of the monotonic clock. */
	(void)clock_gettime(CLOCK_MONOTONIC, &now);
	return (uint64_t)now.tv_sec * 1000U + (uint64_t)(now.tv_nsec / 1000000);
}

/* The rest of info.c's neighbours, which the walk does not use. */
int
fm_path_copy(
	char *destination,
	size_t size,
	const char *source)
{
	/* The path, when it fits. */
	if (strlen(source) >= size)
		return ENAMETOOLONG;
	(void)strcpy(destination, source);
	return 0;
}

const struct fm_mime *
fm_mime_guess(
	const char *name,
	mode_t mode)
{
	/* No types here. */
	(void)name;
	(void)mode;
	return NULL;
}

const struct fm_mime *
fm_mime_sniff(
	const char *path,
	const struct fm_mime *guess)
{
	/* No types here. */
	(void)path;
	return guess;
}

int
fm_dir_count(
	const char *path,
	int hidden)
{
	/* Not needed. */
	(void)path;
	(void)hidden;
	return 0;
}

int
fm_apps_for(
	const char *path,
	const struct fm_mime *mime,
	mode_t mode,
	struct fm_opener *openers,
	int capacity)
{
	/* No ways to open here. */
	(void)path;
	(void)mime;
	(void)mode;
	(void)openers;
	(void)capacity;
	return 0;
}

void
SHA256Init(
	SHA2_CTX *context)
{
	/* No checksum is computed here. */
	(void)context;
}

void
SHA256Update(
	SHA2_CTX *context,
	const uint8_t *data,
	size_t length)
{
	/* No checksum is computed here. */
	(void)context;
	(void)data;
	(void)length;
}

void
SHA256Final(
	uint8_t digest[SHA256_DIGEST_LENGTH],
	SHA2_CTX *context)
{
	/* No checksum is computed here. */
	(void)context;
	memset(digest, 0, SHA256_DIGEST_LENGTH);
}

/* A path under the work directory. */
static const char *
under(
	const char *name)
{
	static char paths[8][4096];
	static int next;
	char *path;

	/* A few can be held at once. */
	path = paths[next % 8];
	next++;
	(void)snprintf(path, 4096, "%s/%s", work, name);
	return path;
}

/* Makes a folder under the work directory. */
static void
folder(
	const char *name)
{
	/* The test cannot go on without it. */
	if (mkdir(under(name), 0755) != 0) {
		printf("FAIL: mkdir %s: %s\n", name, strerror(errno));
		exit(2);
	}
}

/* Makes a file of size bytes under the work directory. */
static void
file(
	const char *name,
	size_t size)
{
	static char bytes[65536];
	FILE *stream;
	size_t chunk;

	/* The test cannot go on without it. */
	stream = fopen(under(name), "wb");
	if (stream == NULL) {
		printf("FAIL: create %s: %s\n", name, strerror(errno));
		exit(2);
	}

	/* The bytes, in pieces. */
	while (size > 0) {
		chunk = size < sizeof(bytes) ? size : sizeof(bytes);
		(void)fwrite(bytes, 1, chunk, stream);
		size -= chunk;
	}
	(void)fclose(stream);
}

/* How many descriptors are open, the one that reads the list aside. */
static int
descriptors(void)
{
	DIR *directory;
	int count;

	/* The entries of the process's descriptor table. */
	directory = opendir("/proc/self/fd");
	if (directory == NULL)
		return -1;
	count = 0;
	while (readdir(directory) != NULL)
		count++;
	(void)closedir(directory);
	return count - 3;
}

/*
 * Walks a folder to its end, a round of budget_ms at a time; totals must
 * never go down.  Returns the number of rounds.
 */
static int
walk(
	struct fm_info *info,
	const char *path,
	uint64_t budget_ms)
{
	uint64_t total;
	uint64_t files;
	int rounds;
	int down;
	int moved;

	/* The card of that folder, then its files added up. */
	fm_info_release(info);
	(void)fm_path_copy(info->path, sizeof(info->path), path);
	check(fm_info_size_add(info, path) == 0, "a folder is taken");
	total = 0;
	files = 0;
	down = 0;
	for (rounds = 0; rounds < ROUNDS_MAX; rounds++) {
		moved = fm_info_size_step(info, budget_ms);
		if (moved == 0)
			break;
		if (info->size_total < total || info->size_files < files)
			down = 1;
		total = info->size_total;
		files = info->size_files;
	}
	check(down == 0, "the totals only grow");
	check(info->size_state == FM_SIZE_DONE, "the walk ends");
	return rounds;
}

int
main(
	int argc,
	char **argv)
{
	static struct fm_info info;
	struct rlimit limit;
	struct rlimit narrow;
	char name[1024];
	char expected[256];
	int before;
	int rounds;
	int index;
	int descriptor;

	/* Where the trees are made. */
	if (argc != 2)
		return 2;
	work = argv[1];
	before = descriptors();

	/* 1. Files at three depths, a hidden one, an empty folder and a second name of a file. */
	folder("plain");
	folder("plain/sub");
	folder("plain/sub/deeper");
	folder("plain/empty");
	file("plain/a", 10);
	file("plain/b", 20);
	file("plain/.hidden", 5);
	file("plain/sub/c", 30);
	file("plain/sub/deeper/d", 40);
	check(link(under("plain/a"), under("plain/sub/a-again")) == 0, "a second name is made");
	(void)walk(&info, under("plain"), 1000);
	check(info.size_files == 6 && info.size_total == 115, "every file of the tree, each name once");
	check(info.size_unread == 0, "nothing was left out");
	(void)snprintf(expected, sizeof(expected), "files=6 bytes=115 unread=0");
	check(strstr(log_line, expected) != NULL, "the log says the totals");

	/* An empty folder counts nothing. */
	(void)walk(&info, under("plain/empty"), 1000);
	check(info.size_files == 0 && info.size_total == 0, "an empty folder is empty");

	/* 2. Links to the folder's own parent and to a large file are not followed. */
	folder("links");
	file("large", 1024 * 1024);
	file("links/small", 7);
	check(symlink("..", under("links/self")) == 0, "a link to the parent is made");
	check(symlink("../large", under("links/large")) == 0, "a link to a large file is made");
	(void)walk(&info, under("links"), 1000);
	check(info.size_files == 1 && info.size_total == 7, "links count for nothing");

	/* A link to a folder, or a file, is not walked at all. */
	check(symlink("plain", under("to-plain")) == 0, "a link to a folder is made");
	fm_info_release(&info);
	check(fm_info_size_add(&info, under("to-plain")) == EINVAL, "a link to a folder is refused");
	check(fm_info_size_add(&info, under("large")) == EINVAL, "a file is refused");
	check(info.size_state == FM_SIZE_NONE, "refusals change nothing");

	/* 3. A folder that cannot be read is noted and the others are counted. */
	folder("locked");
	folder("locked/shut");
	file("locked/shut/inside", 100);
	file("locked/open", 3);
	check(chmod(under("locked/shut"), 0) == 0, "a folder is shut");
	if (geteuid() == 0) {
		printf("skip: the shut folder (running as root)\n");
	} else {
		(void)walk(&info, under("locked"), 1000);
		check(info.size_unread == 1, "the shut folder is noted");
		check(info.size_files == 1 && info.size_total == 3, "the rest is counted");
	}
	(void)chmod(under("locked/shut"), 0755);

	/* 4. Rounds with no time to spare give the same totals. */
	folder("many");
	for (index = 0; index < 500; index++) {
		(void)snprintf(name, sizeof(name), "many/f%03d", index);
		file(name, 2);
	}
	folder("many/sub");
	file("many/sub/g", 9);
	rounds = walk(&info, under("many"), 0);
	check(info.size_files == 501 && info.size_total == 1009, "small rounds add up the same");
	check(rounds > 5, "it took several rounds");

	/* 5. A walk stopped half way gives back its folder and its list. */
	fm_info_release(&info);
	check(fm_info_size_add(&info, under("many")) == 0, "the walk starts");
	(void)fm_info_size_step(&info, 0);
	check(info.size_state == FM_SIZE_RUNNING, "it is half way");
	check(descriptors() == before + 1, "one folder is open");
	fm_info_release(&info);
	check(descriptors() == before, "releasing closes it");

	/* 6. A deep tree is walked with one descriptor to spare. */
	(void)snprintf(name, sizeof(name), "deep");
	folder(name);
	for (index = 0; index < DEEP; index++) {
		(void)strcat(name, "/d");
		folder(name);
	}
	(void)strcat(name, "/bottom");
	file(name, 11);
	descriptor = open("/dev/null", O_RDONLY);
	(void)close(descriptor);
	check(getrlimit(RLIMIT_NOFILE, &limit) == 0, "the limit is read");
	narrow = limit;
	narrow.rlim_cur = (rlim_t)descriptor + 1;
	check(setrlimit(RLIMIT_NOFILE, &narrow) == 0, "one descriptor is left");
	fm_info_release(&info);
	check(fm_info_size_add(&info, under("deep")) == 0, "the deep walk starts");
	for (rounds = 0; rounds < ROUNDS_MAX; rounds++) {
		if (fm_info_size_step(&info, 0) == 0)
			break;
	}
	(void)setrlimit(RLIMIT_NOFILE, &limit);
	check(info.size_state == FM_SIZE_DONE, "the deep walk ends");
	check(info.size_files == 1 && info.size_total == 11 && info.size_unread == 0, "the bottom is reached with one descriptor");
	check(rounds > DEEP, "it took a round a folder");
	fm_info_release(&info);
	check(descriptors() == before, "no descriptor is left open");

	/* The verdict. */
	if (failures != 0) {
		printf("files-folder-size-host-test: FAIL (%d)\n", failures);
		return 1;
	}
	printf("files-folder-size-host-test: PASS\n");
	return 0;
}
