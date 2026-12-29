/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Checks a userfs mount on a running system, through userfs-sample.
 *
 *   userfs-hw-test [-k] [-s daemon -S source -c cache] directory [item...]
 *   userfs-hw-test exec-child
 *
 * The items are names, contents, mmap, exec, dirs, speed, journal, restart,
 * fetch-kill and reader-kill; with none named, every one that can run.  With
 * -s the program starts userfs-sample itself, mounting source on directory
 * with its local files in cache, and kills and restarts it for the last three
 * items.  Without -s, directory may be any directory: the items that need a
 * daemon are skipped, and the rest check the test itself.  With -k nothing is
 * removed, and the checks of removal are skipped.
 *
 * Every check counts; the last line says PASS or FAIL.  The program makes its
 * own new directories and touches nothing else.
 */

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "../userland/base/userfs-sample/journal.h"

#define UNIT			65536U
#define BIG_SIZE		(4U * 1024U * 1024U)
#define SPEED_SIZE		(8U * 1024U * 1024U)
#define NAME_COUNT		50U
#define DIRECTORY_COUNT		1000U
#define MOUNT_WAIT_MS		20000U
#define EXEC_STATUS		42

#define CHECK(expr)		check_cond((expr) != 0, #expr, __LINE__)
#define CHECK_EQ(a, b)		check_eq((long long)(a), (long long)(b), #a " == " #b, __LINE__)

/* The daemon the program started, and how to start it again. */
struct daemon {
	const char *program;
	const char *source;
	const char *cache;
	const char *mount_point;
	pid_t pid;
};

struct item {
	const char *name;
	int needs_daemon;
	void (*run)(const char *directory);
};

static unsigned test_checks;
static unsigned test_failures;
static unsigned test_skipped;
static int keep;
static const char *program_path;
static struct daemon daemon_state;
static unsigned char expected[BIG_SIZE];
static unsigned char actual[BIG_SIZE];

static void check_cond(int cond, const char *expr, int line);
static void check_eq(long long got, long long want, const char *expr, int line);
static void item_names(const char *directory);
static void item_contents(const char *directory);
static void item_mmap(const char *directory);
static void item_exec(const char *directory);
static void item_dirs(const char *directory);
static void item_speed(const char *directory);
static void item_journal(const char *directory);
static void item_restart(const char *directory);
static void item_fetch_kill(const char *directory);
static void item_reader_kill(const char *directory);

static const struct item items[] = {
	{ "names", 0, item_names },
	{ "contents", 0, item_contents },
	{ "mmap", 0, item_mmap },
	{ "exec", 0, item_exec },
	{ "dirs", 0, item_dirs },
	{ "speed", 0, item_speed },
	{ "journal", 0, item_journal },
	{ "restart", 1, item_restart },
	{ "fetch-kill", 1, item_fetch_kill },
	{ "reader-kill", 1, item_reader_kill }
};

static void
check_cond(
	int cond,
	const char *expr,
	int line)
{
	test_checks++;
	if (cond == 0) {
		test_failures++;
		printf("FAIL userfs-hw-test.c:%d: %s (errno %d %s)\n", line, expr, errno, strerror(errno));
	}
}

static void
check_eq(
	long long got,
	long long want,
	const char *expr,
	int line)
{
	test_checks++;
	if (got != want) {
		test_failures++;
		printf("FAIL userfs-hw-test.c:%d: %s (got %lld, want %lld)\n", line, expr, got, want);
	}
}

/* Stops the whole program when it cannot go on. */
static void
give_up(
	const char *why)
{
	printf("FAIL: %s: %s\n", why, strerror(errno));
	printf("userfs-hw-test: FAIL\n");
	exit(1);
}

/* Joins a directory and a name in a static ring of buffers. */
static const char *
join(
	const char *directory,
	const char *name)
{
	static char paths[4][PATH_MAX];
	static unsigned next;
	char *path;

	path = paths[next++ % 4U];
	(void)snprintf(path, PATH_MAX, "%s/%s", directory, name);
	return path;
}

/* Makes a new directory of the program's own inside another. */
static void
make_area(
	const char *directory,
	const char *name,
	char *area,
	size_t room)
{
	(void)snprintf(area, room, "%s/userfs-hw-%s.XXXXXX", directory, name);
	if (mkdtemp(area) == NULL)
		give_up(area);
}

static void
fill_pattern(
	unsigned char *bytes,
	size_t length,
	unsigned seed)
{
	uint32_t state;
	size_t i;

	state = seed * 2654435761U + 1U;
	for (i = 0U; i < length; i++) {
		state = state * 1103515245U + 12345U;
		bytes[i] = (unsigned char)(state >> 16);
	}
}

static uint64_t
checksum(
	const unsigned char *bytes,
	size_t length)
{
	uint64_t sum;
	size_t i;

	sum = 14695981039346656037ULL;
	for (i = 0U; i < length; i++)
		sum = (sum ^ bytes[i]) * 1099511628211ULL;
	return sum;
}

/* Reads a whole file into actual; -1 when it cannot be read. */
static long long
read_file(
	const char *path,
	unsigned char *bytes,
	size_t room)
{
	size_t done;
	ssize_t got;
	int descriptor;

	descriptor = open(path, O_RDONLY);
	if (descriptor < 0)
		return -1;
	done = 0U;
	while (done < room) {
		got = read(descriptor, bytes + done, room - done);
		if (got < 0 && errno == EINTR)
			continue;
		if (got < 0) {
			(void)close(descriptor);
			return -1;
		}
		if (got == 0)
			break;
		done += (size_t)got;
	}
	(void)close(descriptor);
	return (long long)done;
}

static int
write_bytes(
	int descriptor,
	const unsigned char *bytes,
	size_t length)
{
	size_t done;
	ssize_t written;

	for (done = 0U; done < length; done += (size_t)written) {
		written = write(descriptor, bytes + done, length - done);
		if (written < 0 && errno == EINTR) {
			written = 0;
			continue;
		}
		if (written <= 0)
			return -1;
	}
	return 0;
}

static void
write_file(
	const char *path,
	const unsigned char *bytes,
	size_t length)
{
	int descriptor;

	descriptor = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
	CHECK(descriptor >= 0);
	if (descriptor < 0)
		return;
	CHECK_EQ(write_bytes(descriptor, bytes, length), 0);
	CHECK_EQ(close(descriptor), 0);
}

/* The file holds exactly length bytes of bytes. */
static void
check_file(
	const char *path,
	const unsigned char *bytes,
	size_t length)
{
	struct stat status;
	long long got;

	CHECK_EQ(stat(path, &status), 0);
	CHECK_EQ(status.st_size, length);
	got = read_file(path, actual, BIG_SIZE);
	CHECK_EQ(got, length);
	if (got == (long long)length)
		CHECK_EQ(checksum(actual, length), checksum(bytes, length));
}

static long long
now_ms(void)
{
	struct timespec now;

	(void)clock_gettime(CLOCK_MONOTONIC, &now);
	return (long long)now.tv_sec * 1000LL + now.tv_nsec / 1000000L;
}

static void
sleep_ms(
	unsigned milliseconds)
{
	struct timespec pause;

	pause.tv_sec = (time_t)(milliseconds / 1000U);
	pause.tv_nsec = (long)(milliseconds % 1000U) * 1000000L;
	(void)nanosleep(&pause, NULL);
}

/* Whether a file system is mounted on a directory: its device differs from its parent's. */
static int
mounted(
	const char *directory)
{
	struct stat inside;
	struct stat outside;

	if (stat(directory, &inside) != 0 || stat(join(directory, ".."), &outside) != 0)
		return 0;
	return inside.st_dev != outside.st_dev;
}

/*
 * Whether a daemon answers a mount: a name that is not there is looked up.
 * A mount left by a daemon that is gone counts as mounted but does not answer.
 */
static int
answering(
	const char *directory)
{
	struct stat status;

	return stat(join(directory, ".userfs-hw-probe"), &status) != 0 && errno == ENOENT;
}

/* Starts userfs-sample and waits until it has mounted; delay is -d, or NULL. */
static void
daemon_start(
	const char *delay)
{
	const char *arguments[12];
	const char *boot;
	long long end;
	unsigned n;
	pid_t pid;

	boot = join(daemon_state.cache, "boot");
	n = 0U;
	arguments[n++] = daemon_state.program;
	arguments[n++] = "-c";
	arguments[n++] = daemon_state.cache;
	arguments[n++] = "-b";
	arguments[n++] = boot;
	if (delay != NULL) {
		arguments[n++] = "-d";
		arguments[n++] = delay;
	}
	arguments[n++] = daemon_state.source;
	arguments[n++] = daemon_state.mount_point;
	arguments[n] = NULL;

	pid = fork();
	if (pid < 0)
		give_up("fork");
	if (pid == 0) {
		(void)execv(daemon_state.program, (char *const *)arguments);
		_exit(127);
	}
	daemon_state.pid = pid;

	end = now_ms() + MOUNT_WAIT_MS;
	while (mounted(daemon_state.mount_point) == 0 || answering(daemon_state.mount_point) == 0) {
		if (waitpid(pid, NULL, WNOHANG) == pid || now_ms() > end) {
			errno = ETIMEDOUT;
			give_up("the daemon did not mount");
		}
		sleep_ms(50U);
	}
}

static void
daemon_kill(
	int signal_number)
{
	if (daemon_state.pid <= 0)
		return;
	(void)kill(daemon_state.pid, signal_number);
	(void)waitpid(daemon_state.pid, NULL, 0);
	daemon_state.pid = 0;
}

/* Names, types and attributes, and the errnos of changes of names. */
static void
item_names(
	const char *directory)
{
	char area[PATH_MAX];
	char name[32];
	struct stat status;
	struct timespec times[2];
	struct dirent *entry;
	DIR *stream;
	unsigned seen[NAME_COUNT];
	unsigned i;
	unsigned extra;
	int descriptor;

	make_area(directory, "names", area, sizeof(area));
	CHECK_EQ(mkdir(join(area, "a"), 0755), 0);
	CHECK(mkdir(join(area, "a"), 0755) != 0 && errno == EEXIST);
	CHECK_EQ(stat(join(area, "a"), &status), 0);
	CHECK(S_ISDIR(status.st_mode));

	for (i = 0U; i < NAME_COUNT; i++) {
		(void)snprintf(name, sizeof(name), "f%u", i);
		descriptor = open(join(area, name), O_WRONLY | O_CREAT | O_EXCL, 0644);
		CHECK(descriptor >= 0);
		CHECK_EQ(close(descriptor), 0);
		CHECK(open(join(area, name), O_WRONLY | O_CREAT | O_EXCL, 0644) < 0 && errno == EEXIST);
		CHECK_EQ(stat(join(area, name), &status), 0);
		CHECK_EQ(status.st_size, 0);
		CHECK(S_ISREG(status.st_mode));
	}

	/* The list holds each name once. */
	memset(seen, 0, sizeof(seen));
	extra = 0U;
	stream = opendir(area);
	CHECK(stream != NULL);
	while (stream != NULL && (entry = readdir(stream)) != NULL) {
		if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0 ||
		    strcmp(entry->d_name, "a") == 0)
			continue;
		for (i = 0U; i < NAME_COUNT; i++) {
			(void)snprintf(name, sizeof(name), "f%u", i);
			if (strcmp(entry->d_name, name) == 0)
				break;
		}
		if (i < NAME_COUNT)
			seen[i]++;
		else
			extra++;
	}
	if (stream != NULL)
		(void)closedir(stream);
	for (i = 0U; i < NAME_COUNT; i++)
		CHECK_EQ(seen[i], 1U);
	CHECK_EQ(extra, 0U);

	CHECK_EQ(rename(join(area, "f0"), join(area, "g0")), 0);
	CHECK(stat(join(area, "f0"), &status) != 0 && errno == ENOENT);
	write_file(join(area, "g0"), (const unsigned char *)"moved", 5U);
	CHECK_EQ(rename(join(area, "g0"), join(area, "f1")), 0);
	CHECK(stat(join(area, "g0"), &status) != 0 && errno == ENOENT);
	check_file(join(area, "f1"), (const unsigned char *)"moved", 5U);

	CHECK_EQ(mkdir(join(area, "d"), 0755), 0);
	CHECK(rename(join(area, "d"), join(area, "d/x")) != 0 && errno == EINVAL);
	CHECK(rename(join(area, "f2"), join(area, "d")) != 0 && errno == EISDIR);
	CHECK(rename(join(area, "d"), join(area, "f2")) != 0 && errno == ENOTDIR);
	write_file(join(area, "d/inside"), (const unsigned char *)"x", 1U);
	CHECK(rename(join(area, "a"), join(area, "d")) != 0 && (errno == ENOTEMPTY || errno == EEXIST));

	/* A directory's rename carries what is below it. */
	CHECK_EQ(rename(join(area, "d"), join(area, "e")), 0);
	check_file(join(area, "e/inside"), (const unsigned char *)"x", 1U);

	CHECK_EQ(chmod(join(area, "f2"), 0600), 0);
	CHECK_EQ(stat(join(area, "f2"), &status), 0);
	CHECK_EQ(status.st_mode & 0777, 0600);
	times[0].tv_sec = 1000;
	times[0].tv_nsec = 0;
	times[1].tv_sec = 2000;
	times[1].tv_nsec = 0;
	CHECK_EQ(utimensat(AT_FDCWD, join(area, "f2"), times, 0), 0);
	CHECK_EQ(stat(join(area, "f2"), &status), 0);
	CHECK_EQ(status.st_mtime, 2000);

	CHECK(stat(join(area, "F2"), &status) != 0 && errno == ENOENT);

	if (keep != 0) {
		test_skipped++;
		return;
	}
	CHECK_EQ(unlink(join(area, "f3")), 0);
	CHECK(stat(join(area, "f3"), &status) != 0 && errno == ENOENT);
	CHECK(rmdir(join(area, "e")) != 0 && (errno == ENOTEMPTY || errno == EEXIST));
	CHECK_EQ(rmdir(join(area, "a")), 0);
	CHECK(stat(join(area, "a"), &status) != 0 && errno == ENOENT);

	/* A removed file stays readable through its descriptor. */
	write_file(join(area, "f4"), (const unsigned char *)"still", 5U);
	descriptor = open(join(area, "f4"), O_RDONLY);
	CHECK(descriptor >= 0);
	CHECK_EQ(unlink(join(area, "f4")), 0);
	CHECK_EQ(read(descriptor, name, sizeof(name)), 5);
	CHECK_EQ(memcmp(name, "still", 5U), 0);
	CHECK_EQ(fstat(descriptor, &status), 0);
	CHECK_EQ(status.st_size, 5);
	CHECK_EQ(close(descriptor), 0);
}

/* Writes, reads, truncations and appends, compared with what was written. */
static void
item_contents(
	const char *directory)
{
	static const size_t sizes[] = { 0U, 1U, 4095U, UNIT - 1U, UNIT, UNIT + 1U, 3U * UNIT + 100U, 1048583U };
	char area[PATH_MAX];
	char name[32];
	struct stat status;
	size_t size;
	size_t offset;
	size_t length;
	unsigned i;
	unsigned j;
	int descriptor;

	make_area(directory, "contents", area, sizeof(area));
	for (i = 0U; i < sizeof(sizes) / sizeof(sizes[0]); i++) {
		size = sizes[i];
		(void)snprintf(name, sizeof(name), "s%u", i);
		fill_pattern(expected, size, i + 1U);
		write_file(join(area, name), expected, size);
		check_file(join(area, name), expected, size);

		/* Parts read at places, then written over. */
		descriptor = open(join(area, name), O_RDWR);
		CHECK(descriptor >= 0);
		for (j = 0U; j < 5U && size > 0U; j++) {
			offset = (size_t)(j * 7919U) % size;
			length = size - offset < 100U ? size - offset : 100U;
			CHECK_EQ(pread(descriptor, actual, length, (off_t)offset), length);
			CHECK_EQ(memcmp(actual, expected + offset, length), 0);
		}
		if (size > 10U) {
			offset = size / 2U;
			length = size - offset < 300U ? size - offset : 300U;
			fill_pattern(expected + offset, length, 100U + i);
			CHECK_EQ(pwrite(descriptor, expected + offset, length, (off_t)offset), length);
		}
		CHECK_EQ(fsync(descriptor), 0);
		CHECK_EQ(close(descriptor), 0);
		check_file(join(area, name), expected, size);
	}

	/* A shrink, a growth over zeros, and an append. */
	fill_pattern(expected, 2U * UNIT, 50U);
	write_file(join(area, "t"), expected, 2U * UNIT);
	CHECK_EQ(truncate(join(area, "t"), 100), 0);
	check_file(join(area, "t"), expected, 100U);
	descriptor = open(join(area, "t"), O_WRONLY);
	CHECK(descriptor >= 0);
	CHECK_EQ(ftruncate(descriptor, (off_t)(UNIT + 5U)), 0);
	CHECK_EQ(close(descriptor), 0);
	memset(expected + 100U, 0, UNIT + 5U - 100U);
	check_file(join(area, "t"), expected, UNIT + 5U);
	descriptor = open(join(area, "t"), O_WRONLY | O_APPEND);
	CHECK(descriptor >= 0);
	fill_pattern(expected + UNIT + 5U, 1000U, 51U);
	CHECK_EQ(write_bytes(descriptor, expected + UNIT + 5U, 1000U), 0);
	CHECK_EQ(close(descriptor), 0);
	check_file(join(area, "t"), expected, UNIT + 1005U);

	/* O_TRUNC gives an empty file, and only the new bytes stay. */
	write_file(join(area, "t"), (const unsigned char *)"head", 4U);
	check_file(join(area, "t"), (const unsigned char *)"head", 4U);
	CHECK_EQ(stat(join(area, "t"), &status), 0);
	CHECK_EQ(status.st_size, 4);
}

/* Shared and private mappings. */
static void
item_mmap(
	const char *directory)
{
	char area[PATH_MAX];
	unsigned char *map;
	size_t size;
	size_t i;
	int descriptor;

	size = 3U * UNIT;
	make_area(directory, "mmap", area, sizeof(area));
	fill_pattern(expected, size, 7U);
	write_file(join(area, "m"), expected, size);

	descriptor = open(join(area, "m"), O_RDWR);
	CHECK(descriptor >= 0);
	map = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, descriptor, 0);
	CHECK(map != MAP_FAILED);
	if (map != MAP_FAILED) {
		CHECK_EQ(memcmp(map, expected, size), 0);
		for (i = 0U; i < size; i += UNIT / 2U) {
			map[i] = (unsigned char)i;
			expected[i] = (unsigned char)i;
		}
		CHECK_EQ(msync(map, size, MS_SYNC), 0);
		CHECK_EQ(munmap(map, size), 0);
	}
	CHECK_EQ(close(descriptor), 0);
	check_file(join(area, "m"), expected, size);

	descriptor = open(join(area, "m"), O_RDONLY);
	CHECK(descriptor >= 0);
	map = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_PRIVATE, descriptor, 0);
	CHECK(map != MAP_FAILED);
	if (map != MAP_FAILED) {
		CHECK_EQ(memcmp(map, expected, size), 0);
		map[0] ^= 0xffU;
		map[size - 1U] ^= 0xffU;
		CHECK_EQ(munmap(map, size), 0);
	}
	CHECK_EQ(close(descriptor), 0);
	check_file(join(area, "m"), expected, size);
}

/* Runs a program copied into the directory. */
static void
item_exec(
	const char *directory)
{
	char area[PATH_MAX];
	const char *program;
	long long size;
	pid_t pid;
	int status;

	if (strchr(program_path, '/') == NULL) {
		test_skipped++;
		return;
	}
	make_area(directory, "exec", area, sizeof(area));
	size = read_file(program_path, expected, BIG_SIZE);
	CHECK(size > 0 && size < (long long)BIG_SIZE);
	if (size <= 0 || size >= (long long)BIG_SIZE)
		return;
	write_file(join(area, "program"), expected, (size_t)size);
	CHECK_EQ(chmod(join(area, "program"), 0755), 0);

	program = join(area, "program");
	pid = fork();
	if (pid == 0) {
		(void)execl(program, "program", "exec-child", (char *)NULL);
		_exit(127);
	}
	CHECK(pid > 0);
	CHECK_EQ(waitpid(pid, &status, 0), pid);
	CHECK(WIFEXITED(status) && WEXITSTATUS(status) == EXEC_STATUS);
}

/* Many directories, listed and walked, with the times taken. */
static void
item_dirs(
	const char *directory)
{
	char area[PATH_MAX];
	char name[64];
	struct stat status;
	struct dirent *entry;
	DIR *stream;
	long long start;
	unsigned count;
	unsigned i;

	make_area(directory, "dirs", area, sizeof(area));
	for (i = 0U; i < DIRECTORY_COUNT; i++) {
		(void)snprintf(name, sizeof(name), "d%u", i);
		CHECK_EQ(mkdir(join(area, name), 0755), 0);
		(void)snprintf(name, sizeof(name), "d%u/f", i);
		write_file(join(area, name), (const unsigned char *)"1", 1U);
	}

	start = now_ms();
	count = 0U;
	stream = opendir(area);
	CHECK(stream != NULL);
	while (stream != NULL && (entry = readdir(stream)) != NULL) {
		if (entry->d_name[0] == '.')
			continue;
		if (lstat(join(area, entry->d_name), &status) == 0 && S_ISDIR(status.st_mode))
			count++;
	}
	if (stream != NULL)
		(void)closedir(stream);
	CHECK_EQ(count, DIRECTORY_COUNT);
	printf("dirs: listing %u directories with lstat: %lld ms\n", DIRECTORY_COUNT, now_ms() - start);

	start = now_ms();
	for (i = 0U; i < DIRECTORY_COUNT; i++) {
		(void)snprintf(name, sizeof(name), "d%u/f", i);
		CHECK_EQ(lstat(join(area, name), &status), 0);
	}
	printf("dirs: %u lstat two levels down: %lld ms\n", DIRECTORY_COUNT, now_ms() - start);
}

/* The time to read a file that is all present, against a plain copy; reported, not judged. */
static void
item_speed(
	const char *directory)
{
	char area[PATH_MAX];
	char plain[PATH_MAX];
	const char *temporary;
	static unsigned char bytes[SPEED_SIZE];
	static unsigned char back[SPEED_SIZE];
	long long start;
	long long mounted_ms;
	long long plain_ms;
	unsigned round;

	temporary = getenv("TMPDIR");
	if (temporary == NULL)
		temporary = directory;
	make_area(directory, "speed", area, sizeof(area));
	make_area(temporary, "plain", plain, sizeof(plain));
	fill_pattern(bytes, SPEED_SIZE, 9U);
	write_file(join(area, "big"), bytes, SPEED_SIZE);
	write_file(join(plain, "big"), bytes, SPEED_SIZE);
	CHECK_EQ(read_file(join(area, "big"), back, SPEED_SIZE), SPEED_SIZE);
	CHECK_EQ(memcmp(back, bytes, SPEED_SIZE), 0);
	CHECK_EQ(read_file(join(plain, "big"), back, SPEED_SIZE), SPEED_SIZE);

	start = now_ms();
	for (round = 0U; round < 10U; round++)
		CHECK_EQ(read_file(join(area, "big"), back, SPEED_SIZE), SPEED_SIZE);
	mounted_ms = now_ms() - start;
	start = now_ms();
	for (round = 0U; round < 10U; round++)
		CHECK_EQ(read_file(join(plain, "big"), back, SPEED_SIZE), SPEED_SIZE);
	plain_ms = now_ms() - start;
	printf("speed: ten reads of %u MiB: here %lld ms, plain %lld ms\n", SPEED_SIZE >> 20, mounted_ms, plain_ms);
}

/* Appends one line of a change to a record. */
static void
record_line(
	struct journal *journal,
	const char *cache,
	const char *path,
	int modifying,
	const char *boot)
{
	struct journal_record record;

	memset(&record, 0, sizeof(record));
	record.node = 2U;
	record.path = (char *)path;
	record.cache = (char *)cache;
	record.modifying = modifying;
	(void)snprintf(record.boot, sizeof(record.boot), "%s", boot);
	CHECK_EQ(journal_append(journal, &record), 0);
}

/* A source with two files, and a cache with their changes recorded as by boot. */
static void
record_case(
	const char *area,
	const char *boot,
	char *source,
	char *cache,
	size_t room)
{
	struct journal *journal;

	make_area(area, "source", source, room);
	make_area(area, "cache", cache, room);
	write_file(join(source, "a.txt"), (const unsigned char *)"old-a", 5U);
	CHECK_EQ(mkdir(join(source, "d"), 0755), 0);
	write_file(join(source, "d/b c.txt"), (const unsigned char *)"old-b", 5U);
	write_file(join(cache, "c-000001"), (const unsigned char *)"new-a", 5U);
	write_file(join(cache, "c-000002"), (const unsigned char *)"x", 1U);
	write_file(join(cache, "c-000003"), (const unsigned char *)"new-b", 5U);
	CHECK_EQ(journal_open(cache, &journal), 0);
	record_line(journal, "c-000001", "a.txt", 1, boot);
	record_line(journal, "c-000002", "a.txt", 1, boot);
	record_line(journal, "c-000002", ".", 0, boot);
	record_line(journal, "c-000003", "d/b c.txt", 1, boot);
	journal_close(journal);
}

/* Recovers a case as the daemon of boot would, and tells how many changes stay. */
static size_t
recover_case(
	const char *source,
	const char *cache,
	const char *boot)
{
	struct journal *journal;
	struct journal_record *records;
	size_t count;
	int descriptor;

	descriptor = open(source, O_RDONLY | O_DIRECTORY);
	CHECK(descriptor >= 0);
	CHECK_EQ(journal_open(cache, &journal), 0);
	CHECK_EQ(journal_recover(journal, descriptor, cache, boot), 0);
	journal_close(journal);
	CHECK_EQ(close(descriptor), 0);
	CHECK_EQ(journal_read(cache, &records, &count), 0);
	journal_records_free(records, count);
	return count;
}

/*
 * The reading of a record whose last line was cut at every length, and the
 * recovery of a change of this boot, of another boot and with no boot file.
 */
static void
item_journal(
	const char *directory)
{
	static const size_t pending[] = { 0U, 1U, 2U, 1U, 2U };
	static const char boot_a[] = "0123456789abcdef0123456789abcdef";
	static const char boot_b[] = "fedcba9876543210fedcba9876543210";
	static unsigned char record[4096];
	struct journal_record *records;
	struct journal *journal;
	struct stat status;
	const char *temporary;
	char area[PATH_MAX];
	char source[PATH_MAX];
	char cache[PATH_MAX];
	char torn[PATH_MAX];
	char boot[JOURNAL_BOOT_LENGTH + 1U];
	char again[JOURNAL_BOOT_LENGTH + 1U];
	long long size;
	size_t length;
	size_t lines;
	size_t count;
	size_t i;

	temporary = getenv("TMPDIR");
	if (temporary == NULL)
		temporary = directory;
	make_area(temporary, "journal", area, sizeof(area));

	/* Every length of a record: only its whole lines count. */
	record_case(area, boot_a, source, cache, sizeof(source));
	size = read_file(join(cache, "journal"), record, sizeof(record));
	CHECK(size > 0);
	make_area(area, "torn", torn, sizeof(torn));
	for (length = 0U; length <= (size_t)(size > 0 ? size : 0); length++) {
		write_file(join(torn, "journal"), record, length);
		lines = 0U;
		for (i = 0U; i < length; i++)
			lines += record[i] == '\n';
		CHECK_EQ(journal_read(torn, &records, &count), 0);
		CHECK_EQ(count, pending[lines]);
		journal_records_free(records, count);
	}

	/* A line appended after a torn one stands alone. */
	write_file(join(torn, "journal"), record, (size_t)size - 3U);
	CHECK_EQ(journal_open(torn, &journal), 0);
	record_line(journal, "c-000009", "z", 1, boot_a);
	journal_close(journal);
	CHECK_EQ(journal_read(torn, &records, &count), 0);
	CHECK_EQ(count, 2U);
	if (count == 2U) {
		CHECK_EQ(strcmp(records[0].cache, "c-000001"), 0);
		CHECK_EQ(strcmp(records[1].cache, "c-000009"), 0);
	}
	journal_records_free(records, count);

	/* The same boot: each change is copied over its source. */
	CHECK_EQ(recover_case(source, cache, boot_a), 0U);
	check_file(join(source, "a.txt"), (const unsigned char *)"new-a", 5U);
	check_file(join(source, "d/b c.txt"), (const unsigned char *)"new-b", 5U);
	CHECK(stat(join(source, "a.txt.recovered-1"), &status) != 0);
	CHECK(stat(join(cache, "c-000001"), &status) != 0);
	CHECK(stat(join(cache, "c-000002"), &status) != 0);

	/* Another boot: the source stays, byte for byte, and the change lies beside it. */
	record_case(area, boot_a, source, cache, sizeof(source));
	CHECK_EQ(recover_case(source, cache, boot_b), 0U);
	check_file(join(source, "a.txt"), (const unsigned char *)"old-a", 5U);
	check_file(join(source, "d/b c.txt"), (const unsigned char *)"old-b", 5U);
	check_file(join(source, "a.txt.recovered-1"), (const unsigned char *)"new-a", 5U);
	check_file(join(source, "d/b c.txt.recovered-1"), (const unsigned char *)"new-b", 5U);
	write_file(join(cache, "c-000004"), (const unsigned char *)"newer", 5U);
	CHECK_EQ(journal_open(cache, &journal), 0);
	record_line(journal, "c-000004", "a.txt", 1, boot_a);
	journal_close(journal);
	CHECK_EQ(recover_case(source, cache, boot_b), 0U);
	check_file(join(source, "a.txt"), (const unsigned char *)"old-a", 5U);
	check_file(join(source, "a.txt.recovered-2"), (const unsigned char *)"newer", 5U);

	/* No boot file: a new value, kept for the next time, so the machine is taken to have stopped. */
	(void)snprintf(torn, sizeof(torn), "%s", join(area, "boot-none"));
	CHECK_EQ(journal_boot(torn, boot), 0);
	CHECK(strcmp(boot, boot_a) != 0);
	CHECK_EQ(strlen(boot), JOURNAL_BOOT_LENGTH);
	CHECK_EQ(journal_boot(torn, again), 0);
	CHECK_EQ(strcmp(boot, again), 0);
	record_case(area, boot_a, source, cache, sizeof(source));
	CHECK_EQ(recover_case(source, cache, boot), 0U);
	check_file(join(source, "a.txt"), (const unsigned char *)"old-a", 5U);
	check_file(join(source, "a.txt.recovered-1"), (const unsigned char *)"new-a", 5U);
}

/* The daemon is killed while files are written; what was written is all there afterwards. */
static void
item_restart(
	const char *directory)
{
	static unsigned char head[200];
	char area[PATH_MAX];
	char in_source[PATH_MAX];
	int first;
	int second;

	make_area(directory, "restart", area, sizeof(area));
	(void)snprintf(in_source, sizeof(in_source), "%s%s", daemon_state.source, area + strlen(directory));

	fill_pattern(expected, 1048576U, 11U);
	fill_pattern(head, sizeof(head), 12U);
	write_file(join(area, "second"), expected, 1048576U);

	/* The first file is half written; the second is truncated and its head written. */
	first = open(join(area, "first"), O_WRONLY | O_CREAT, 0644);
	CHECK(first >= 0);
	CHECK_EQ(write_bytes(first, expected, 524288U), 0);
	second = open(join(area, "second"), O_WRONLY | O_TRUNC);
	CHECK(second >= 0);
	CHECK_EQ(write_bytes(second, head, 100U), 0);

	daemon_kill(SIGKILL);

	CHECK_EQ(write_bytes(first, expected + 524288U, 524288U), 0);
	CHECK_EQ(write_bytes(second, head + 100U, 100U), 0);
	CHECK_EQ(close(first), 0);
	CHECK_EQ(close(second), 0);

	daemon_start(NULL);
	check_file(join(area, "first"), expected, 1048576U);
	check_file(join(area, "second"), head, sizeof(head));
	check_file(join(in_source, "first"), expected, 1048576U);
	check_file(join(in_source, "second"), head, sizeof(head));
}

/* Makes a file in the source of BIG_SIZE bytes and gives its path through the mount. */
static const char *
big_file(
	const char *directory,
	const char *kind)
{
	static char path[PATH_MAX];
	char area[PATH_MAX];
	char in_source[PATH_MAX];

	make_area(directory, kind, area, sizeof(area));
	(void)snprintf(in_source, sizeof(in_source), "%s%s/big", daemon_state.source, area + strlen(directory));
	fill_pattern(expected, BIG_SIZE, 13U);
	write_file(in_source, expected, BIG_SIZE);
	(void)snprintf(path, sizeof(path), "%s", join(area, "big"));
	return path;
}

/* A child that reads the file, and exits 0 when the read fails with EIO. */
static pid_t
reader(
	const char *path)
{
	static unsigned char bytes[UNIT];
	ssize_t got;
	pid_t pid;
	int descriptor;

	pid = fork();
	if (pid != 0)
		return pid;
	descriptor = open(path, O_RDONLY);
	if (descriptor < 0)
		_exit(errno == EIO ? 0 : 2);
	do {
		got = read(descriptor, bytes, sizeof(bytes));
	} while (got > 0);
	_exit(got < 0 && errno == EIO ? 0 : 1);
}

/* Waits for a child for at most limit ms; tells whether it ended. */
static int
wait_within(
	pid_t pid,
	unsigned limit,
	int *status)
{
	long long end;

	end = now_ms() + limit;
	while (waitpid(pid, status, WNOHANG) != pid) {
		if (now_ms() > end)
			return 0;
		sleep_ms(10U);
	}
	return 1;
}

/* The daemon is killed during a FETCH: the reader gets EIO and other work goes on. */
static void
item_fetch_kill(
	const char *directory)
{
	const char *path;
	char other[PATH_MAX];
	long long start;
	pid_t child;
	int status;

	daemon_kill(SIGTERM);
	daemon_start("200000");
	path = big_file(directory, "fetch-kill");

	child = reader(path);
	CHECK(child > 0);
	sleep_ms(1000U);
	daemon_kill(SIGKILL);

	start = now_ms();
	make_area(daemon_state.cache, "other", other, sizeof(other));
	write_file(join(other, "one"), (const unsigned char *)"1", 1U);
	CHECK_EQ(rename(join(other, "one"), join(other, "two")), 0);
	CHECK(now_ms() - start < 1000LL);

	CHECK(wait_within(child, 5000U, &status));
	CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0);
	daemon_start(NULL);
}

/* A reader waiting for bytes ends at once when killed. */
static void
item_reader_kill(
	const char *directory)
{
	const char *path;
	pid_t child;
	int status;

	daemon_kill(SIGTERM);
	daemon_start("200000");
	path = big_file(directory, "reader-kill");

	child = reader(path);
	CHECK(child > 0);
	sleep_ms(1000U);
	CHECK_EQ(kill(child, SIGKILL), 0);
	CHECK(wait_within(child, 1000U, &status));
	CHECK(WIFSIGNALED(status));
	daemon_kill(SIGTERM);
	daemon_start(NULL);
}

static void
usage(void)
{
	fprintf(stderr, "usage: userfs-hw-test [-k] [-s daemon -S source -c cache] directory [item...]\n");
	exit(2);
}

int
main(
	int argc,
	char **argv)
{
	const char *directory;
	unsigned i;
	int named;
	int option;
	int argument;

	if (argc == 2 && strcmp(argv[1], "exec-child") == 0)
		return EXEC_STATUS;

	program_path = argv[0];
	while ((option = getopt(argc, argv, "ks:S:c:")) != -1) {
		switch (option) {
		case 'k':
			keep = 1;
			break;
		case 's':
			daemon_state.program = optarg;
			break;
		case 'S':
			daemon_state.source = optarg;
			break;
		case 'c':
			daemon_state.cache = optarg;
			break;
		default:
			usage();
		}
	}
	if (argc - optind < 1)
		usage();
	directory = argv[optind];
	if (daemon_state.program != NULL && (daemon_state.source == NULL || daemon_state.cache == NULL))
		usage();

	/* The test's own files are new ones, so every check starts from nothing. */
	(void)umask(022);
	daemon_state.mount_point = directory;
	if (daemon_state.program != NULL)
		daemon_start(NULL);

	named = argc - optind > 1;
	for (i = 0U; i < sizeof(items) / sizeof(items[0]); i++) {
		for (argument = optind + 1; argument < argc; argument++) {
			if (strcmp(argv[argument], items[i].name) == 0)
				break;
		}
		if (named != 0 && argument == argc)
			continue;
		if (items[i].needs_daemon != 0 && daemon_state.program == NULL) {
			printf("%s: skipped (needs -s)\n", items[i].name);
			test_skipped++;
			continue;
		}
		printf("%s\n", items[i].name);
		fflush(stdout);
		items[i].run(directory);
		fflush(stdout);
	}

	daemon_kill(SIGTERM);

	printf("checks: %u\n", test_checks);
	printf("userfs-hw-test: %s (failures %u, skipped %u)\n", test_failures == 0U && test_checks != 0U ? "PASS" : "FAIL",
	    test_failures, test_skipped);
	return test_failures == 0U && test_checks != 0U ? 0 : 1;
}
