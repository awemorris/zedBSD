/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Checks the record of the units (units.c) and the copies on the disk
 * (cache.c, cache-map.c).  The free space of the disk is answered by a wrapper
 * of statvfs (linked with --wrap=statvfs) that counts the sizes of the copies,
 * so that making room does not depend on the host's disk.
 *
 * remote-cache-host-test DIR        every check, in new directories under DIR
 * remote-cache-host-test DIR many   times the opening of 20,000 copies
 *
 * Run through tests/remote-cache-host-test.sh.
 */

#include "userland/desktop/remotefiles/cache.h"

#include <sys/stat.h>
#include <sys/statvfs.h>

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

/* The boot marks of two runs of the machine. */
#define BOOT_ONE	"0123456789abcdef0123456789abcdef"
#define BOOT_TWO	"fedcba9876543210fedcba9876543210"

#define MIB		(UINT64_C(1) << 20)
#define GIB		(UINT64_C(1) << 30)

#define CHECK(condition)	check((condition), #condition, __LINE__)

/* The failures of this program. */
static int test_failures;

/* The directory the checks make their directories in. */
static const char *test_top;

/*
 * What the wrapper of statvfs answers while fake_disk is set: a disk of
 * fake_total bytes of which fake_free less the copies of fake_directory are
 * free.
 */
static int fake_disk;
static uint64_t fake_total;
static uint64_t fake_free;
static const char *fake_directory;

int __real_statvfs(const char *path, struct statvfs *status);
int __wrap_statvfs(const char *path, struct statvfs *status);

static void check(int condition, const char *text, int line);
static void directory_new(char *out, size_t size, const char *name);
static struct rf_cache *cache_new(const char *directory, const char *boot, size_t most, uint64_t floor);
static struct rf_version version_old(uint64_t size);
static uint64_t take_give(struct rf_cache *cache, const char *path, const struct rf_version *version, uint64_t units);
static int count_files(const char *directory, const char *tail);
static int file_there(const char *directory, uint64_t number, const char *tail);
static size_t file_read(const char *path, char *buffer, size_t size);
static void file_write(const char *path, const char *buffer, size_t length);
static void file_data(const char *path, uint64_t size);
static void test_units(void);
static void test_reuse(void);
static void test_versions(void);
static void test_fresh(void);
static void test_boot(void);
static void test_age(void);
static void test_broken(void);
static void test_same_path(void);
static void test_most(void);
static void test_room(void);
static void test_left(void);
static void test_paths(void);
static void test_threads(void);
static void test_lend(void);
static void test_put(void);
static void test_whole(void);
static void test_many(void);
static void *thread_run(void *argument);

/*
 * Runs the checks.
 */
int
main(
	int argc,
	char **argv)
{
	int compared;

	/* The directory is given by the script. */
	if (argc < 2) {
		fprintf(stderr, "usage: remote-cache-host-test DIR [many]\n");
		return 2;
	}
	test_top = argv[1];

	/* The timing of many copies is run apart, without sanitizers. */
	if (argc > 2) {
		compared = strcmp(argv[2], "many");
		if (compared == 0) {
			test_many();
			return test_failures != 0;
		}
	}

	/* Every check. */
	test_units();
	test_reuse();
	test_versions();
	test_fresh();
	test_boot();
	test_age();
	test_broken();
	test_same_path();
	test_most();
	test_room();
	test_left();
	test_paths();
	test_threads();
	test_lend();
	test_put();
	test_whole();

	/* The script reads the exit status. */
	printf("remote-cache-host-test: %d failures\n", test_failures);
	return test_failures != 0;
}

/* Answers the free space of the fake disk, or the real one. */
int
__wrap_statvfs(
	const char *path,
	struct statvfs *status)
{
	DIR *directory;
	struct dirent *item;
	struct stat data;
	char name[1400];
	uint64_t used;
	uint64_t left;
	size_t length;
	int result;

	/* Without a fake disk the host answers. */
	if (!fake_disk) {
		result = __real_statvfs(path, status);
		return result;
	}

	/* Adds up the sizes of the bytes of the copies. */
	used = 0;
	directory = opendir(fake_directory);
	if (directory != NULL) {
		while ((item = readdir(directory)) != NULL) {
			length = strlen(item->d_name);
			if (length != 16)
				continue;
			snprintf(name, sizeof(name), "%s/%s", fake_directory, item->d_name);
			if (stat(name, &data) == 0)
				used += (uint64_t)data.st_size;
		}
		closedir(directory);
	}

	/* Answers what is left of the disk, in blocks of one byte. */
	left = 0;
	if (fake_free > used)
		left = fake_free - used;
	memset(status, 0, sizeof(*status));
	status->f_frsize = 1;
	status->f_bsize = 1;
	status->f_blocks = fake_total;
	status->f_bavail = left;
	return 0;
}

/* Notes a failed check. */
static void
check(
	int condition,
	const char *text,
	int line)
{
	if (condition)
		return;
	test_failures++;
	fprintf(stderr, "FAIL line %d: %s\n", line, text);
}

/* Makes a directory of its own for one check. */
static void
directory_new(
	char *out,
	size_t size,
	const char *name)
{
	char *made;

	snprintf(out, size, "%s/%s-XXXXXX", test_top, name);
	made = mkdtemp(out);
	if (made == NULL) {
		perror("mkdtemp");
		exit(2);
	}
}

/* Opens a cache, ending the program when that fails. */
static struct rf_cache *
cache_new(
	const char *directory,
	const char *boot,
	size_t most,
	uint64_t floor)
{
	struct rf_cache_options options;
	struct rf_cache *cache;
	int error;

	memset(&options, 0, sizeof(options));
	options.directory = directory;
	options.boot = boot;
	options.most = most;
	options.floor = floor;
	error = rf_cache_open(&options, &cache);
	if (error != 0) {
		fprintf(stderr, "rf_cache_open: %s\n", strerror(error));
		exit(2);
	}
	return cache;
}

/* A version of a file changed an hour ago, so that its copy may be used again. */
static struct rf_version
version_old(
	uint64_t size)
{
	struct rf_info info;
	struct rf_version version;

	memset(&info, 0, sizeof(info));
	info.kind = RF_KIND_FILE;
	info.known = RF_INFO_MODE | RF_INFO_MODIFIED | RF_INFO_CHANGED | RF_INFO_ID | RF_INFO_CHANGE;
	info.size = size;
	info.modified.tv_sec = time(NULL) - 3600;
	info.modified.tv_nsec = 123456789;
	info.changed.tv_sec = info.modified.tv_sec;
	info.changed.tv_nsec = 5;
	info.id = 77;
	info.change = 99;
	rf_version_of(&info, &version);
	return version;
}

/* Takes a copy, marks units units from the start as there, gives it back and tells its number. */
static uint64_t
take_give(
	struct rf_cache *cache,
	const char *path,
	const struct rf_version *version,
	uint64_t units)
{
	struct rf_copy *copy;
	uint64_t number;
	int descriptor;
	int error;

	error = rf_cache_take(cache, path, version, &copy, &descriptor);
	CHECK(error == 0);
	if (error != 0)
		return 0;
	CHECK(descriptor >= 0);
	close(descriptor);
	rf_units_add(&copy->units, 0, units);
	number = copy->number;
	rf_cache_give(cache, copy, 1, 0);
	return number;
}

/* How many files of the copies end in tail; "" counts the bytes. */
static int
count_files(
	const char *directory,
	const char *tail)
{
	DIR *opened;
	struct dirent *item;
	size_t length;
	size_t tail_length;
	int count;

	opened = opendir(directory);
	if (opened == NULL)
		return -1;
	count = 0;
	tail_length = strlen(tail);
	while ((item = readdir(opened)) != NULL) {
		length = strlen(item->d_name);
		if (length == 16 + tail_length && strcmp(item->d_name + 16, tail) == 0)
			count++;
	}
	closedir(opened);
	return count;
}

/* Tells whether a copy's file of tail is on the disk. */
static int
file_there(
	const char *directory,
	uint64_t number,
	const char *tail)
{
	struct stat status;
	char name[1100];

	snprintf(name, sizeof(name), "%s/%016llx%s", directory, (unsigned long long)number, tail);
	return stat(name, &status) == 0;
}

/* Reads a whole small file. */
static size_t
file_read(
	const char *path,
	char *buffer,
	size_t size)
{
	ssize_t got;
	int opened;

	opened = open(path, O_RDONLY);
	CHECK(opened >= 0);
	got = read(opened, buffer, size);
	CHECK(got >= 0);
	close(opened);
	return got < 0 ? 0 : (size_t)got;
}

/* Writes a file anew. */
static void
file_write(
	const char *path,
	const char *buffer,
	size_t length)
{
	ssize_t wrote;
	int opened;

	opened = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
	CHECK(opened >= 0);
	wrote = write(opened, buffer, length);
	CHECK(wrote == (ssize_t)length);
	close(opened);
}

/* Writes the bytes of a copy anew: a file of size bytes of holes. */
static void
file_data(
	const char *path,
	uint64_t size)
{
	file_write(path, "", 0);
	CHECK(truncate(path, (off_t)size) == 0);
}

/* The record of the units against an array of one byte for each unit, 100,000 times. */
static void
test_units(void)
{
	static unsigned char model[600];
	struct rf_units units;
	uint64_t size;
	uint64_t count;
	uint64_t present;
	uint64_t first;
	uint64_t last;
	uint64_t clipped;
	uint64_t unit;
	uint64_t start;
	uint64_t end;
	uint64_t expect_start;
	uint64_t expect_end;
	int absent;
	int round;
	int error;

	srand(1);
	error = rf_units_open(&units, 0);
	CHECK(error == 0);
	CHECK(units.count == 0);
	CHECK(rf_units_there(&units, 0, 5) == 1);
	count = 0;
	present = 0;

	for (round = 0; round < 100000; round++) {
		/* A new file now and then, with a last unit of any length. */
		if (round % 500 == 0) {
			rf_units_close(&units);
			size = (uint64_t)(rand() % 500) * RF_UNIT + (uint64_t)(rand() % 2) * (uint64_t)(rand() % RF_UNIT);
			error = rf_units_open(&units, size);
			CHECK(error == 0);
			count = (size + RF_UNIT - 1) / RF_UNIT;
			CHECK(units.count == count);
			memset(model, 0, sizeof(model));
			present = 0;
		}

		/* A range that may pass the end. */
		first = (uint64_t)(rand() % 520);
		last = first + (uint64_t)(rand() % 40);
		clipped = last > count ? count : last;

		/* Adds, or asks. */
		if (rand() % 3 == 0) {
			rf_units_add(&units, first, last);
			for (unit = first; unit < clipped; unit++) {
				if (!model[unit])
					present++;
				model[unit] = 1;
			}
			CHECK(units.present == present);
			continue;
		}
		expect_start = first;
		while (expect_start < clipped && model[expect_start])
			expect_start++;
		expect_end = expect_start;
		while (expect_end < clipped && !model[expect_end])
			expect_end++;
		start = 0;
		end = 0;
		absent = rf_units_absent(&units, first, last, &start, &end);
		CHECK(absent == (expect_start < clipped));
		if (absent && expect_start < clipped)
			CHECK(start == expect_start && end == expect_end);
		CHECK(rf_units_there(&units, first, last) == !(expect_start < clipped));
		if (test_failures != 0)
			break;
	}
	rf_units_close(&units);
}

/* A copy given back is the one the next run gives, with its units. */
static void
test_reuse(void)
{
	char directory[1024];
	struct rf_cache_options options;
	struct rf_cache *cache;
	struct rf_cache *refused;
	struct rf_version version;
	struct rf_copy *copy;
	struct stat status;
	uint64_t number;
	int descriptor;
	int error;

	directory_new(directory, sizeof(directory), "reuse");
	cache = cache_new(directory, BOOT_ONE, 0, 0);
	version = version_old(10 * MIB + 7);

	error = rf_cache_take(cache, "a/film", &version, &copy, &descriptor);
	CHECK(error == 0);
	CHECK(fstat(descriptor, &status) == 0 && status.st_size == (off_t)(10 * MIB + 7));
	CHECK((status.st_mode & 0777) == 0600);
	CHECK(copy->units.count == 161 && copy->units.present == 0);
	CHECK(strcmp(copy->path, "a/film") == 0);
	number = copy->number;
	close(descriptor);
	rf_units_add(&copy->units, 3, 5);
	rf_units_add(&copy->units, 160, 161);
	rf_cache_give(cache, copy, 1, 0);
	rf_cache_close(cache);

	cache = cache_new(directory, BOOT_ONE, 0, 0);
	error = rf_cache_take(cache, "a/film", &version, &copy, &descriptor);
	CHECK(error == 0);
	CHECK(copy->number == number);
	CHECK(copy->units.present == 3);
	CHECK(rf_units_there(&copy->units, 3, 5) && rf_units_there(&copy->units, 160, 161));
	CHECK(!rf_units_there(&copy->units, 5, 6) && !rf_units_there(&copy->units, 2, 3));
	CHECK((fcntl(descriptor, F_GETFL) & O_ACCMODE) == O_RDWR);
	close(descriptor);
	rf_cache_give(cache, copy, 1, 0);

	/* A copy given without keep goes; so does one with no unit, and an empty file's. */
	error = rf_cache_take(cache, "a/film", &version, &copy, &descriptor);
	CHECK(error == 0 && copy->number == number);
	close(descriptor);
	rf_cache_give(cache, copy, 0, 0);
	CHECK(count_files(directory, "") == 0 && count_files(directory, ".map") == 0);
	take_give(cache, "none", &version, 0);
	CHECK(count_files(directory, "") == 0);
	version = version_old(0);
	error = rf_cache_take(cache, "empty", &version, &copy, &descriptor);
	CHECK(error == 0 && copy->units.count == 0);
	close(descriptor);
	rf_cache_give(cache, copy, 1, 0);
	CHECK(count_files(directory, "") == 0 && count_files(directory, ".map") == 0);

	/* What no copy is made of. */
	version = version_old((UINT64_C(1) << 40) + 1);
	CHECK(rf_cache_take(cache, "huge", &version, &copy, &descriptor) == EFBIG);
	rf_cache_close(cache);

	/* A boot mark is 32 digits. */
	memset(&options, 0, sizeof(options));
	options.directory = directory;
	options.boot = "short";
	CHECK(rf_cache_open(&options, &refused) == EINVAL);
}

/* Every field of a version tells a new content; a field only one side knows does not. */
static void
test_versions(void)
{
	char directory[1024];
	struct rf_cache *cache;
	struct rf_version old;
	struct rf_version other;
	uint64_t number;
	uint64_t next;
	int field;

	directory_new(directory, sizeof(directory), "versions");
	cache = cache_new(directory, BOOT_ONE, 0, 0);
	old = version_old(2 * MIB);
	CHECK(old.known == (RF_INFO_MODIFIED | RF_INFO_CHANGED | RF_INFO_ID | RF_INFO_CHANGE));

	for (field = 0; field < 7; field++) {
		number = take_give(cache, "f", &old, 1);
		other = old;
		switch (field) {
		case 0:
			other.size++;
			break;
		case 1:
			other.modified.tv_sec++;
			break;
		case 2:
			other.modified.tv_nsec++;
			break;
		case 3:
			other.changed.tv_sec++;
			break;
		case 4:
			other.changed.tv_nsec++;
			break;
		case 5:
			other.change++;
			break;
		default:
			other.id++;
			break;
		}
		CHECK(!rf_version_same(&old, &other));
		next = take_give(cache, "f", &other, 1);
		CHECK(next != number);
		CHECK(!file_there(directory, number, "") && !file_there(directory, number, ".map"));
		CHECK(count_files(directory, "") == 1);
	}

	/* A side that was not told of the change count or the identity still matches. */
	number = take_give(cache, "g", &old, 1);
	other = old;
	other.known = RF_INFO_MODIFIED;
	other.id = 0;
	other.change = 0;
	CHECK(rf_version_same(&old, &other));
	CHECK(take_give(cache, "g", &other, 1) == number);
	rf_cache_close(cache);
}

/* A file changed within two seconds of its copy, or of unknown time, is copied anew. */
static void
test_fresh(void)
{
	char directory[1024];
	struct rf_cache *cache;
	struct rf_version version;
	uint64_t number;

	directory_new(directory, sizeof(directory), "fresh");
	cache = cache_new(directory, BOOT_ONE, 0, 0);
	version = version_old(MIB);
	version.modified.tv_sec = time(NULL);
	number = take_give(cache, "new", &version, 1);
	CHECK(take_give(cache, "new", &version, 1) != number);
	version.modified.tv_sec = time(NULL) - 1;
	number = take_give(cache, "edge", &version, 1);
	CHECK(take_give(cache, "edge", &version, 1) != number);
	version.modified.tv_sec = time(NULL) - 10;
	number = take_give(cache, "older", &version, 1);
	CHECK(take_give(cache, "older", &version, 1) == number);
	version.known &= ~RF_INFO_MODIFIED;
	number = take_give(cache, "unknown", &version, 1);
	CHECK(take_give(cache, "unknown", &version, 1) != number);
	rf_cache_close(cache);
}

/* After a power cut only the copies made durable are used. */
static void
test_boot(void)
{
	char directory[1024];
	struct rf_cache *cache;
	struct rf_version small;
	struct rf_version large;
	uint64_t small_number;
	uint64_t large_number;

	directory_new(directory, sizeof(directory), "boot");
	cache = cache_new(directory, BOOT_ONE, 0, 0);
	small = version_old(16 * MIB - 1);
	large = version_old(16 * MIB);
	small_number = take_give(cache, "small", &small, 2);
	large_number = take_give(cache, "large", &large, 2);
	rf_cache_close(cache);

	/* The same run of the machine keeps both. */
	cache = cache_new(directory, BOOT_ONE, 0, 0);
	rf_cache_close(cache);
	CHECK(count_files(directory, ".map") == 2);

	cache = cache_new(directory, BOOT_TWO, 0, 0);
	CHECK(!file_there(directory, small_number, "") && !file_there(directory, small_number, ".map"));
	CHECK(file_there(directory, large_number, ""));
	CHECK(take_give(cache, "large", &large, 2) == large_number);
	rf_cache_close(cache);
}

/* A copy not used for 30 days, a half written record and a stray file go at the open; other names stay. */
static void
test_age(void)
{
	char directory[1024];
	char name[1100];
	char text[4096];
	char edited[4200];
	struct rf_cache *cache;
	struct rf_version version;
	uint64_t number;
	size_t length;
	size_t rest;
	char *used;
	char *after;
	int made;

	directory_new(directory, sizeof(directory), "age");
	cache = cache_new(directory, BOOT_ONE, 0, 0);
	version = version_old(MIB);
	number = take_give(cache, "old", &version, 1);
	rf_cache_close(cache);

	/* Turns the time of the last use back by 31 days. */
	snprintf(name, sizeof(name), "%s/%016llx.map", directory, (unsigned long long)number);
	length = file_read(name, text, sizeof(text) - 1);
	text[length] = '\0';
	used = strstr(text, "\nused ");
	CHECK(used != NULL);
	if (used != NULL) {
		after = strchr(used + 1, '\n');
		made = snprintf(edited, sizeof(edited), "%.*s\nused %lld", (int)(used - text), text, (long long)time(NULL) - 31 * 24 * 3600);
		rest = length - (size_t)(after - text);
		memcpy(edited + made, after, rest);
		file_write(name, edited, (size_t)made + rest);
	}

	snprintf(name, sizeof(name), "%s/00000000000000aa", directory);
	file_write(name, "x", 1);
	snprintf(name, sizeof(name), "%s/00000000000000ab.map.new", directory);
	file_write(name, "x", 1);
	snprintf(name, sizeof(name), "%s/00000000000000ac.map", directory);
	file_write(name, "x", 1);
	snprintf(name, sizeof(name), "%s/notes", directory);
	file_write(name, "x", 1);
	cache = cache_new(directory, BOOT_ONE, 0, 0);
	rf_cache_close(cache);
	CHECK(count_files(directory, "") == 0);
	CHECK(count_files(directory, ".map") == 0);
	CHECK(count_files(directory, ".map.new") == 0);
	CHECK(access(name, F_OK) == 0);
}

/* A record that lacks a line, is cut short or has random bytes does no harm and is deleted. */
static void
test_broken(void)
{
	char directory[1024];
	char map_name[1100];
	char data_name[1100];
	char good[4096];
	char bad[4200];
	struct rf_cache *cache;
	struct rf_version version;
	struct rf_copy *copy;
	uint64_t number;
	size_t length;
	size_t header;
	size_t at;
	size_t line_end;
	size_t cut;
	size_t bad_length;
	int descriptor;
	int round;
	int index;
	int changes;
	int map_there;
	int data_there;

	directory_new(directory, sizeof(directory), "broken");
	cache = cache_new(directory, BOOT_ONE, 0, 0);
	/* 49 units, so that the last byte of the bits has some to spare. */
	version = version_old(3 * MIB + 100);
	number = take_give(cache, "dir/file name", &version, 9);
	rf_cache_close(cache);
	snprintf(map_name, sizeof(map_name), "%s/%016llx.map", directory, (unsigned long long)number);
	snprintf(data_name, sizeof(data_name), "%s/%016llx", directory, (unsigned long long)number);
	length = file_read(map_name, good, sizeof(good));
	header = length - 7;
	CHECK(memcmp(good + header - 2, "\n\n", 2) == 0);

	/* Each line of the header left out in turn. */
	for (at = 0; at < header; at = line_end) {
		line_end = at;
		while (good[line_end] != '\n')
			line_end++;
		line_end++;
		memcpy(bad, good, at);
		memcpy(bad + at, good + line_end, length - line_end);
		file_write(map_name, bad, length - (line_end - at));
		file_data(data_name, 3 * MIB + 100);
		cache = cache_new(directory, BOOT_ONE, 0, 0);
		rf_cache_close(cache);
		CHECK(access(map_name, F_OK) != 0);
		CHECK(access(data_name, F_OK) != 0);
	}

	/* Cut short at every length, and one byte too long. */
	for (cut = 0; cut <= length + 1; cut++) {
		if (cut == length)
			continue;
		memcpy(bad, good, length);
		bad[length] = 0;
		file_write(map_name, bad, cut);
		file_data(data_name, 3 * MIB + 100);
		cache = cache_new(directory, BOOT_ONE, 0, 0);
		rf_cache_close(cache);
		CHECK(access(map_name, F_OK) != 0 && access(data_name, F_OK) != 0);
	}

	/* Bytes of another size than the record's are refused. */
	file_write(map_name, good, length);
	file_data(data_name, 3 * MIB + 99);
	cache = cache_new(directory, BOOT_ONE, 0, 0);
	rf_cache_close(cache);
	CHECK(access(map_name, F_OK) != 0 && access(data_name, F_OK) != 0);

	/* Bits past the last unit are refused when the copy is taken. */
	memcpy(bad, good, length);
	bad[length - 1] = (char)0xff;
	file_write(map_name, bad, length);
	file_data(data_name, 3 * MIB + 100);
	cache = cache_new(directory, BOOT_ONE, 0, 0);
	CHECK(rf_cache_take(cache, "dir/file name", &version, &copy, &descriptor) == 0);
	CHECK(copy->units.present == 0);
	close(descriptor);
	rf_cache_give(cache, copy, 0, 0);
	rf_cache_close(cache);
	CHECK(access(map_name, F_OK) != 0 && access(data_name, F_OK) != 0);

	/* Random bytes, 10,000 times: whatever is read, a record and its bytes stay or go together. */
	srand(2);
	for (round = 0; round < 10000; round++) {
		memcpy(bad, good, length);
		bad_length = length;
		changes = 1 + rand() % 4;
		for (index = 0; index < changes; index++) {
			at = (size_t)rand() % bad_length;
			switch (rand() % 3) {
			case 0:
				bad[at] = (char)(rand() % 256);
				break;
			case 1:
				bad[at] = "0123456789%. -\n"[rand() % 15];
				break;
			default:
				memmove(bad + at + 1, bad + at, bad_length - at);
				bad_length++;
				break;
			}
		}
		file_write(map_name, bad, bad_length);
		file_data(data_name, 3 * MIB + 100);
		cache = cache_new(directory, BOOT_ONE, 0, 0);
		map_there = access(map_name, F_OK) == 0;
		data_there = access(data_name, F_OK) == 0;
		CHECK(map_there == data_there);
		if (round % 10 == 0) {
			CHECK(rf_cache_take(cache, "dir/file name", &version, &copy, &descriptor) == 0);
			close(descriptor);
			rf_cache_give(cache, copy, 0, 0);
		}
		rf_cache_close(cache);
		if (test_failures != 0)
			break;
	}
}

/* A path in use gets a second copy; the one given back last is kept. */
static void
test_same_path(void)
{
	char directory[1024];
	struct rf_cache *cache;
	struct rf_version version;
	struct rf_copy *first;
	struct rf_copy *second;
	uint64_t first_number;
	uint64_t second_number;
	int descriptor;
	int other;
	struct stat one;
	struct stat two;

	directory_new(directory, sizeof(directory), "same");
	cache = cache_new(directory, BOOT_ONE, 0, 0);
	version = version_old(MIB);
	CHECK(rf_cache_take(cache, "p", &version, &first, &descriptor) == 0);
	CHECK(rf_cache_take(cache, "p", &version, &second, &other) == 0);
	CHECK(first->number != second->number);
	CHECK(fstat(descriptor, &one) == 0 && fstat(other, &two) == 0 && one.st_ino != two.st_ino);
	close(descriptor);
	close(other);
	first_number = first->number;
	second_number = second->number;
	rf_units_add(&first->units, 0, 1);
	rf_units_add(&second->units, 0, 2);
	rf_cache_give(cache, second, 1, 0);
	rf_cache_give(cache, first, 1, 0);
	CHECK(file_there(directory, first_number, ".map"));
	CHECK(!file_there(directory, second_number, "") && !file_there(directory, second_number, ".map"));
	CHECK(take_give(cache, "p", &version, 1) == first_number);
	rf_cache_close(cache);

	/* Two records of one path on the disk: the one used last stays. */
	cache = cache_new(directory, BOOT_ONE, 0, 0);
	CHECK(rf_cache_take(cache, "p", &version, &first, &descriptor) == 0);
	CHECK(rf_cache_take(cache, "p", &version, &second, &other) == 0);
	close(descriptor);
	close(other);
	rf_units_add(&second->units, 0, 1);
	second_number = second->number;
	rf_cache_give(cache, second, 1, 1);
	rf_units_add(&first->units, 0, 1);
	first_number = first->number;
	sleep(1);
	rf_cache_give(cache, first, 1, 1);
	rf_cache_close(cache);
	CHECK(count_files(directory, ".map") == 2);
	cache = cache_new(directory, BOOT_ONE, 0, 0);
	CHECK(count_files(directory, ".map") == 1 && count_files(directory, "") == 1);
	CHECK(file_there(directory, first_number, ".map"));
	CHECK(!file_there(directory, second_number, ".map"));
	rf_cache_close(cache);
}

/* A copy with every unit leaves the cache under another name and is no file of it afterwards. */
static void
test_lend(void)
{
	char directory[1024];
	char place[1024];
	char to[1100];
	char bytes[16];
	struct rf_cache *cache;
	struct rf_version version;
	struct rf_copy *copy;
	uint64_t number;
	int descriptor;
	int error;

	directory_new(directory, sizeof(directory), "lend");
	directory_new(place, sizeof(place), "lent");
	cache = cache_new(directory, BOOT_ONE, 0, 0);
	version = version_old(10);

	/* A copy with a unit missing is not lent. */
	CHECK(rf_cache_take(cache, "p", &version, &copy, &descriptor) == 0);
	number = copy->number;
	CHECK(pwrite(descriptor, "0123456789", 10, 0) == 10);
	close(descriptor);
	snprintf(to, sizeof(to), "%s/a", place);
	error = rf_cache_lend(cache, copy, to);
	CHECK(error == EINVAL && copy->number == number);
	rf_units_add(&copy->units, 0, copy->units.count);

	/* A name that is taken is not written over, and a move that fails leaves the copy. */
	file_write(to, "other", 5);
	error = rf_cache_lend(cache, copy, to);
	CHECK(error == EEXIST && copy->number == number);
	CHECK(file_read(to, bytes, sizeof(bytes)) == 5 && memcmp(bytes, "other", 5) == 0);
	snprintf(to, sizeof(to), "%s/no-such-folder/a", place);
	error = rf_cache_lend(cache, copy, to);
	CHECK(error == ENOENT && copy->number == number);
	CHECK(file_there(directory, number, ""));

	/* The move takes the file and leaves no record behind. */
	rf_cache_give(cache, copy, 1, 0);
	CHECK(rf_cache_take(cache, "p", &version, &copy, &descriptor) == 0);
	CHECK(copy->number == number);
	close(descriptor);
	snprintf(to, sizeof(to), "%s/b", place);
	error = rf_cache_lend(cache, copy, to);
	CHECK(error == 0 && copy->number == 0);
	CHECK(!file_there(directory, number, "") && !file_there(directory, number, ".map"));
	CHECK(file_read(to, bytes, sizeof(bytes)) == 10 && memcmp(bytes, "0123456789", 10) == 0);
	error = rf_cache_lend(cache, copy, to);
	CHECK(error == EINVAL);

	/* Giving it back deletes and writes nothing, and the next take is a new copy. */
	rf_cache_give(cache, copy, 1, 0);
	CHECK(count_files(directory, ".map") == 0 && count_files(directory, "") == 0);
	CHECK(file_read(to, bytes, sizeof(bytes)) == 10);
	CHECK(rf_cache_take(cache, "p", &version, &copy, &descriptor) == 0);
	CHECK(copy->number != number && copy->units.present == 0);
	close(descriptor);
	rf_cache_give(cache, copy, 0, 0);
	rf_cache_close(cache);
}

/* A whole file becomes the idle copy of its path, or stays where it was. */
static void
test_put(void)
{
	char directory[1024];
	char place[1024];
	char from[1100];
	char bytes[16];
	struct rf_cache *cache;
	struct rf_version version;
	struct rf_version other;
	struct rf_copy *copy;
	struct stat status;
	uint64_t older;
	int descriptor;
	int error;

	directory_new(directory, sizeof(directory), "put");
	directory_new(place, sizeof(place), "from");
	cache = cache_new(directory, BOOT_ONE, 0, 0);
	version = version_old(10);
	snprintf(from, sizeof(from), "%s/edit", place);

	/* A file of another size, a missing one and a path too long stay out. */
	file_write(from, "123456789", 9);
	error = rf_cache_put(cache, from, "p", &version);
	CHECK(error == EINVAL && stat(from, &status) == 0);
	error = rf_cache_put(cache, "/no/such/file", "p", &version);
	CHECK(error == ENOENT);

	/* It replaces an idle copy of its path, and is read as that version after the cache opens again. */
	older = take_give(cache, "p", &version, 1);
	file_write(from, "0123456789", 10);
	error = rf_cache_put(cache, from, "p", &version);
	CHECK(error == 0);
	CHECK(stat(from, &status) != 0 && errno == ENOENT);
	CHECK(!file_there(directory, older, "") && !file_there(directory, older, ".map"));
	CHECK(count_files(directory, "") == 1 && count_files(directory, ".map") == 1);
	rf_cache_close(cache);
	cache = cache_new(directory, BOOT_ONE, 0, 0);
	CHECK(rf_cache_take(cache, "p", &version, &copy, &descriptor) == 0);
	CHECK(copy->units.present == 1);
	CHECK(pread(descriptor, bytes, 10, 0) == 10 && memcmp(bytes, "0123456789", 10) == 0);
	close(descriptor);
	rf_cache_give(cache, copy, 0, 0);

	/* An empty file is only deleted. */
	other = version_old(0);
	file_write(from, "", 0);
	error = rf_cache_put(cache, from, "empty", &other);
	CHECK(error == 0 && stat(from, &status) != 0);
	CHECK(count_files(directory, "") == 0);
	rf_cache_close(cache);

	/* The limit on the copies holds. */
	cache = cache_new(directory, BOOT_ONE, 2, 0);
	version = version_old(3);
	file_write(from, "abc", 3);
	CHECK(rf_cache_put(cache, from, "1", &version) == 0);
	file_write(from, "abc", 3);
	CHECK(rf_cache_put(cache, from, "2", &version) == 0);
	file_write(from, "abc", 3);
	CHECK(rf_cache_put(cache, from, "3", &version) == 0);
	CHECK(count_files(directory, "") == 2 && count_files(directory, ".map") == 2);
	rf_cache_close(cache);
}

/* A copy of no file of the cache has every unit and number 0. */
static void
test_whole(void)
{
	char directory[1024];
	struct rf_cache *cache;
	struct rf_version version;
	struct rf_copy *copy;

	directory_new(directory, sizeof(directory), "whole");
	cache = cache_new(directory, BOOT_ONE, 0, 0);
	version = version_old(3 * RF_UNIT + 1);
	CHECK(rf_copy_whole("a/b", &version, &copy) == 0);
	CHECK(copy->number == 0 && copy->units.count == 4 && copy->units.present == 4);
	CHECK(strcmp(copy->path, "a/b") == 0 && rf_version_same(&copy->version, &version));
	rf_cache_give(cache, copy, 1, 0);
	CHECK(count_files(directory, "") == 0 && count_files(directory, ".map") == 0);
	CHECK(rf_copy_whole("a/b", &version, &copy) == 0);
	rf_copy_free(copy);
	version = version_old(0);
	CHECK(rf_copy_whole("empty", &version, &copy) == 0);
	CHECK(copy->units.count == 0 && copy->units.present == 0);
	rf_copy_free(copy);
	rf_cache_close(cache);
}

/* Over the limit the least recently used copies go, at once and at the open. */
static void
test_most(void)
{
	char directory[1024];
	struct rf_cache *cache;
	struct rf_version version;
	uint64_t numbers[6];
	char path[16];
	int index;

	directory_new(directory, sizeof(directory), "most");
	cache = cache_new(directory, BOOT_ONE, 4, 0);
	version = version_old(MIB);
	for (index = 0; index < 4; index++) {
		snprintf(path, sizeof(path), "%d", index);
		numbers[index] = take_give(cache, path, &version, 1);
	}

	/* Using the first again makes the second the oldest. */
	CHECK(take_give(cache, "0", &version, 1) == numbers[0]);
	numbers[4] = take_give(cache, "4", &version, 1);
	CHECK(count_files(directory, "") == 4);
	CHECK(!file_there(directory, numbers[1], ""));
	CHECK(file_there(directory, numbers[0], "") && file_there(directory, numbers[4], ""));
	rf_cache_close(cache);

	cache = cache_new(directory, BOOT_ONE, 2, 0);
	CHECK(count_files(directory, "") == 2 && count_files(directory, ".map") == 2);
	rf_cache_close(cache);
}

/* Room is made by deleting the copies nobody uses, the oldest first. */
static void
test_room(void)
{
	char directory[1024];
	struct rf_cache *cache;
	struct rf_version version;
	struct rf_copy *held;
	uint64_t numbers[40];
	uint64_t held_number;
	char path[16];
	int descriptor;
	int index;

	directory_new(directory, sizeof(directory), "room");
	fake_directory = directory;
	fake_total = 100 * GIB;
	fake_free = 100 * GIB;
	fake_disk = 1;

	/* The floor is 100 MiB; a copy in use is the oldest, and 40 idle ones follow. */
	cache = cache_new(directory, BOOT_ONE, 0, 100 * MIB);
	version = version_old(MIB);
	CHECK(rf_cache_take(cache, "held", &version, &held, &descriptor) == 0);
	close(descriptor);
	held_number = held->number;
	for (index = 0; index < 40; index++) {
		snprintf(path, sizeof(path), "%d", index);
		numbers[index] = take_give(cache, path, &version, 1);
	}
	fake_free = 164 * MIB;

	/* 41 MiB are used; 20 MiB fit without a deletion. */
	CHECK(rf_cache_room(cache, 20 * MIB) == 0);
	CHECK(count_files(directory, "") == 41);

	/* 30 MiB do not: one batch of the oldest goes, but the one in use. */
	CHECK(rf_cache_room(cache, 30 * MIB) == 0);
	CHECK(count_files(directory, "") == 25);
	CHECK(file_there(directory, held_number, ""));
	for (index = 0; index < 40; index++)
		CHECK(file_there(directory, numbers[index], "") == (index >= 16));

	/* More than fits even without the idle ones: all go, and the spare does not fit. */
	CHECK(rf_cache_room(cache, 200 * MIB) == ENOSPC);
	CHECK(count_files(directory, "") == 1 && file_there(directory, held_number, ""));

	/* Below the floor, what still fits with the spare is allowed. */
	fake_free = 90 * MIB;
	CHECK(rf_cache_room(cache, 20 * MIB) == 0);
	CHECK(rf_cache_room(cache, 30 * MIB) == ENOSPC);
	rf_cache_give(cache, held, 0, 0);
	rf_cache_close(cache);

	/* The usual rule: a tenth of the disk, between 2 and 20 GiB. */
	cache = cache_new(directory, BOOT_ONE, 0, UINT64_MAX);
	fake_total = 100 * GIB;
	fake_free = 10 * GIB + MIB;
	take_give(cache, "a", &version, 1);
	CHECK(rf_cache_room(cache, 0) == 0 && count_files(directory, "") == 1);
	fake_free = 10 * GIB;
	CHECK(rf_cache_room(cache, 0) == 0 && count_files(directory, "") == 0);
	fake_total = 8 * GIB;
	fake_free = 2 * GIB + 2 * MIB;
	take_give(cache, "b", &version, 1);
	CHECK(rf_cache_room(cache, 0) == 0 && count_files(directory, "") == 1);
	fake_total = 1024 * GIB;
	fake_free = 20 * GIB + 2 * MIB;
	CHECK(rf_cache_room(cache, 0) == 0 && count_files(directory, "") == 1);
	fake_free = 20 * GIB;
	CHECK(rf_cache_room(cache, 0) == 0 && count_files(directory, "") == 0);
	rf_cache_close(cache);
	fake_disk = 0;
}

/* While the kernel may still use a file, its bytes are not deleted; the next open deletes them. */
static void
test_left(void)
{
	char directory[1024];
	struct rf_cache *cache;
	struct rf_version version;
	struct rf_copy *copy;
	uint64_t number;
	int descriptor;

	directory_new(directory, sizeof(directory), "left");
	cache = cache_new(directory, BOOT_ONE, 0, 0);
	version = version_old(MIB);

	/* One with a record from before and given without keep loses its record, not its bytes. */
	number = take_give(cache, "a", &version, 1);
	CHECK(rf_cache_take(cache, "a", &version, &copy, &descriptor) == 0);
	close(descriptor);
	rf_cache_give(cache, copy, 0, 1);
	CHECK(file_there(directory, number, "") && !file_there(directory, number, ".map"));

	/* Kept and left: the record stays, and the next run uses the copy. */
	CHECK(rf_cache_take(cache, "b", &version, &copy, &descriptor) == 0);
	close(descriptor);
	rf_units_add(&copy->units, 0, 3);
	rf_cache_give(cache, copy, 1, 1);
	CHECK(rf_cache_room(cache, UINT64_MAX / 2) == ENOSPC);
	CHECK(count_files(directory, "") == 2);
	rf_cache_close(cache);

	cache = cache_new(directory, BOOT_ONE, 0, 0);
	CHECK(!file_there(directory, number, ""));
	CHECK(count_files(directory, "") == 1);
	CHECK(rf_cache_take(cache, "b", &version, &copy, &descriptor) == 0);
	CHECK(copy->units.present == 3);
	close(descriptor);
	rf_cache_give(cache, copy, 1, 0);
	rf_cache_close(cache);
}

/* Paths of any bytes come back from the record. */
static void
test_paths(void)
{
	static const char *const paths[] = {
		"100%", "a b", "line\nbreak", "\xe6\x97\xa5\xe6\x9c\xac/\xe8\xaa\x9e", "\xff\xfe/\x01\x7f", "%41", "~!"
	};
	char directory[1024];
	char longest[4096];
	struct rf_cache *cache;
	struct rf_version version;
	uint64_t numbers[8];
	size_t index;

	directory_new(directory, sizeof(directory), "paths");
	cache = cache_new(directory, BOOT_ONE, 0, 0);
	version = version_old(MIB);
	for (index = 0; index < 7; index++)
		numbers[index] = take_give(cache, paths[index], &version, 1);

	/* The longest path, nearly every byte of which is escaped. */
	memset(longest, 0x80, sizeof(longest));
	for (index = 200; index < 4095; index += 201)
		longest[index] = '/';
	longest[4095] = '\0';
	numbers[7] = take_give(cache, longest, &version, 1);
	rf_cache_close(cache);

	cache = cache_new(directory, BOOT_ONE, 0, 0);
	for (index = 0; index < 7; index++)
		CHECK(take_give(cache, paths[index], &version, 1) == numbers[index]);
	CHECK(take_give(cache, longest, &version, 1) == numbers[7]);
	rf_cache_close(cache);
}

/* What one of eight threads does. */
static void *
thread_run(
	void *argument)
{
	struct rf_cache *cache;
	struct rf_copy *copy;
	struct rf_version version;
	unsigned seed;
	char path[16];
	int descriptor;
	int round;
	int error;

	cache = argument;
	seed = (unsigned)(uintptr_t)pthread_self();
	for (round = 0; round < 200; round++) {
		snprintf(path, sizeof(path), "%d", rand_r(&seed) % 12);
		version = version_old(MIB + (uint64_t)(rand_r(&seed) % 2));
		version.modified.tv_sec = 1000;
		version.changed.tv_sec = 1000;
		error = rf_cache_take(cache, path, &version, &copy, &descriptor);
		if (error != 0) {
			CHECK(error == 0);
			break;
		}
		if (pwrite(descriptor, path, 1, 0) != 1)
			CHECK(0);
		close(descriptor);
		rf_units_add(&copy->units, (uint64_t)(rand_r(&seed) % 17), 17);
		if (round % 16 == 0)
			(void)rf_cache_room(cache, UINT64_MAX / 2);
		rf_cache_give(cache, copy, rand_r(&seed) % 4 != 0, 0);
	}
	return NULL;
}

/* Eight threads on twelve paths; afterwards every record has its bytes and each path one copy. */
static void
test_threads(void)
{
	char directory[1024];
	struct rf_cache *cache;
	pthread_t threads[8];
	int index;

	directory_new(directory, sizeof(directory), "threads");
	cache = cache_new(directory, BOOT_ONE, 8, 0);
	for (index = 0; index < 8; index++)
		CHECK(pthread_create(&threads[index], NULL, thread_run, cache) == 0);
	for (index = 0; index < 8; index++)
		pthread_join(threads[index], NULL);
	CHECK(count_files(directory, "") == count_files(directory, ".map"));
	CHECK(count_files(directory, "") <= 8);
	rf_cache_close(cache);
	cache = cache_new(directory, BOOT_ONE, 0, 0);
	CHECK(count_files(directory, "") == count_files(directory, ".map"));
	CHECK(count_files(directory, ".map.new") == 0);
	rf_cache_close(cache);
}

/* Times the opening of a directory of 20,000 copies. */
static void
test_many(void)
{
	char directory[1024];
	struct rf_cache *cache;
	struct rf_version version;
	struct timespec before;
	struct timespec after;
	char path[64];
	double seconds;
	int index;

	directory_new(directory, sizeof(directory), "many");
	cache = cache_new(directory, BOOT_ONE, 0, 0);
	version = version_old(MIB);
	for (index = 0; index < 20000; index++) {
		snprintf(path, sizeof(path), "folder/of/some/depth/file number %d", index);
		take_give(cache, path, &version, 1);
	}
	rf_cache_close(cache);
	clock_gettime(CLOCK_MONOTONIC, &before);
	cache = cache_new(directory, BOOT_ONE, 0, 0);
	clock_gettime(CLOCK_MONOTONIC, &after);
	seconds = (double)(after.tv_sec - before.tv_sec) + (double)(after.tv_nsec - before.tv_nsec) / 1e9;
	CHECK(count_files(directory, ".map") == 20000);
	printf("remote-cache-host-test: opening 20000 copies took %.3f s\n", seconds);
	rf_cache_close(cache);
}
