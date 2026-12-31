/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Checks the unsent changes on the disk (userland/desktop/remotefiles/edit.c)
 * with the cache (cache.c, cache-map.c) that gives them their bytes.
 *
 * The calls that change the disk (open, write, fsync, rename, unlink,
 * ftruncate) are wrapped (--wrap).  In the death checks a child process stops
 * before the n-th of them, for every n, in rf_edits_take, rf_edits_make,
 * rf_edits_save, rf_edits_end and rf_edits_open; the parent then opens the
 * directories again and checks that what a program wrote is still there.  In
 * the failure checks the n-th write, fsync or rename fails instead, for every
 * n and for EIO and ENOSPC.
 *
 * The parent's count of unsent changes (rf_requests_unsent) is read after
 * each state, so that the names of the files stay as it counts them.
 *
 *   remote-edit-host-test DIR
 *
 * Run through tests/remote-edit-host-test.sh.
 */

#include "userland/desktop/remotefiles/edit.h"
#include "userland/desktop/remotefiles/edit-hash.h"
#include "userland/desktop/remotefiles/names.h"
#include "userland/desktop/remotefiles/requests.h"

#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

/* The boot marks of two runs of the machine. */
#define BOOT_ONE	"0123456789abcdef0123456789abcdef"
#define BOOT_TWO	"fedcba9876543210fedcba9876543210"

/* The size of the file of the checks: two units, the second short. */
#define SIZE		(100U * 1024U)

/* The bytes of the file before a change, and after a program wrote. */
#define SEED_A		1U
#define SEED_B		2U

/* The exit status of a child that stopped before a call. */
#define DIED		99

/* What the wrappers do. */
#define FAULT_NONE	0
#define FAULT_DIE	1
#define FAULT_FAIL	2

/* The wrapped calls. */
#define CALL_OPEN	0x01U
#define CALL_WRITE	0x02U
#define CALL_FSYNC	0x04U
#define CALL_RENAME	0x08U
#define CALL_UNLINK	0x10U
#define CALL_FTRUNCATE	0x20U

/* Every wrapped call, and those that may be made to fail. */
#define CALL_ALL	(CALL_OPEN | CALL_WRITE | CALL_FSYNC | CALL_RENAME | CALL_UNLINK | CALL_FTRUNCATE)
#define CALL_FAILING	(CALL_WRITE | CALL_FSYNC | CALL_RENAME)

#define CHECK(condition)	check((condition), #condition, __LINE__)

/* One root directory with a cache, the changes and the parent's view of them. */
struct world {
	char root[1024];
	char cache[1100];
	char edit[1100];
	struct rf_cache *store;
	struct rf_edits *edits;
};

/* What each thread of test_threads works on. */
struct thread_work {
	struct world *world;
	unsigned index;
};

/* The failures of this program. */
static int test_failures;

/* The directory the checks make their directories in. */
static const char *test_top;

/*
 * What the wrappers do: at the fault_at-th call of fault_calls they stop the
 * process (FAULT_DIE) or fail with fault_errno (FAULT_FAIL).  fault_seen counts
 * those calls since the fault was armed; fault_hit and fault_directory say
 * that it was reached and that it was a flush of a directory.
 */
static int fault_mode;
static unsigned fault_calls;
static unsigned fault_at;
static unsigned fault_seen;
static int fault_errno;
static int fault_hit;
static int fault_directory;

/* The copy, the change, the version and whether to use it, for the children of the death checks; set before the fork. */
static struct rf_copy *death_copy;
static struct rf_edit *death_edit;
static struct rf_version death_version;
static int death_with_version;

int __real_open(const char *path, int flags, ...);
int __wrap_open(const char *path, int flags, ...);
ssize_t __real_write(int descriptor, const void *bytes, size_t size);
ssize_t __wrap_write(int descriptor, const void *bytes, size_t size);
int __real_fsync(int descriptor);
int __wrap_fsync(int descriptor);
int __real_rename(const char *from, const char *to);
int __wrap_rename(const char *from, const char *to);
int __real_unlink(const char *path);
int __wrap_unlink(const char *path);
int __real_ftruncate(int descriptor, off_t length);
int __wrap_ftruncate(int descriptor, off_t length);

static void check(int condition, const char *text, int line);
static int fault(unsigned call);
static void fault_arm(int mode, unsigned calls, unsigned at, int error);
static void fault_disarm(void);
static struct rf_cache *cache_new(const char *directory, const char *boot);
static struct rf_edits *edits_new(const char *directory, const char *boot, struct rf_cache *store);
static void world_new(struct world *world, const char *name);
static void world_again(struct world *world, const char *boot);
static void world_close(struct world *world);
static struct rf_version version_of(uint64_t size, long second);
static void pattern_fill(unsigned char *bytes, size_t size, unsigned seed);
static void pattern_write(int descriptor, size_t size, unsigned seed);
static int file_is(const char *path, size_t size, unsigned seed);
static int bytes_somewhere(const char *directory, size_t size, unsigned seed);
static int names_in(const char *directory);
static void name_path(char *out, size_t size, const char *directory, uint64_t number, const char *tail);
static int name_there(const char *directory, uint64_t number, const char *tail);
static void name_write(const char *directory, uint64_t number, const char *tail, const char *text, size_t length);
static size_t name_read(const char *directory, uint64_t number, const char *tail, char *text, size_t size);
static int record_says(const char *directory, uint64_t number, const char *word);
static struct rf_copy *copy_taken(struct world *world, const char *path, size_t size, unsigned seed);
static struct rf_edit *edit_taken(struct world *world, const char *path);
static struct rf_edit *edit_written(struct world *world, const char *path);
static int cache_holds(struct world *world, const char *path, const struct rf_version *version);
static unsigned left_count(struct rf_edits *edits);
static unsigned unsent(struct world *world);
static int edit_has(struct world *world, const struct rf_edit *edit, size_t size, unsigned seed);
static void tell(int pipe_end);
static int die_at(struct world *world, unsigned at, void (*act)(struct world *world, int pipe_end), int *told);
static void act_take(struct world *world, int pipe_end);
static void act_make(struct world *world, int pipe_end);
static void act_save(struct world *world, int pipe_end);
static void act_end(struct world *world, int pipe_end);
static void act_open(struct world *world, int pipe_end);
static void state_make(struct world *world);
static void state_check(struct world *world);
static void record_try(struct world *world, const char *text, size_t length, int must_break);
static void record_sum(char *text);
static uint32_t random_next(uint32_t *state);
static void *thread_run(void *argument);
static void test_take_death(void);
static void test_make_death(void);
static void test_save_death(void);
static void test_end_death(int with_version);
static void test_open_death(void);
static void test_take_failures(int error);
static void test_make_failures(int error);
static void test_save_failures(int error);
static void test_end_failures(int error);
static void test_rows(void);
static void test_broken(void);
static void test_boot(void);
static void test_numbers(void);
static void test_paths(void);
static void test_longest_record(void);
static void test_basics(void);
static void test_sync_failure(int error);
static void test_new_directory(void);
static void test_two_of_one_path(void);
static void test_threads(void);
static void test_marks(void);

/*
 * Runs the checks.
 */
int
main(
	int argc,
	char **argv)
{
	/* The directory is given by the script. */
	if (argc < 2) {
		fprintf(stderr, "usage: remote-edit-host-test DIR\n");
		return 2;
	}
	test_top = argv[1];
	setvbuf(stdout, NULL, _IOLBF, 0);

	/* Death before every call of each operation. */
	test_take_death();
	test_make_death();
	test_save_death();
	test_end_death(1);
	test_end_death(0);
	test_open_death();

	/* Failures of every write, flush and rename. */
	test_take_failures(EIO);
	test_take_failures(ENOSPC);
	test_make_failures(EIO);
	test_make_failures(ENOSPC);
	test_save_failures(EIO);
	test_save_failures(ENOSPC);
	test_end_failures(EIO);
	test_end_failures(ENOSPC);

	/* The rules of the directory. */
	test_rows();
	test_broken();
	test_boot();
	test_numbers();
	test_paths();
	test_longest_record();
	test_basics();
	test_sync_failure(EIO);
	test_new_directory();
	test_two_of_one_path();
	test_threads();
	test_marks();

	/* The script reads the exit status. */
	printf("remote-edit-host-test: %d failures\n", test_failures);
	return test_failures != 0;
}

/*
 * The hashes beside a change: what is written is read back, also by a later
 * opening; a damaged or missing entry is not known, but for a unit past the
 * size, where nothing was; a damaged header is refused; the hashes go with
 * their change, and those of no change go when the directory is opened.
 */
static void
test_marks(void)
{
	struct world world;
	struct rf_edit *edit;
	struct rf_marks *marks;
	struct rf_version seen;
	struct rf_unit_marks units[4];
	struct rf_unit_marks got[4];
	uint8_t bytes[RF_UNIT];
	char path[1400];
	uint64_t number;
	size_t index;
	int descriptor;
	int opened;

	world_new(&world, "marks");
	CHECK(rf_edits_directory(world.edits) != NULL && strcmp(rf_edits_directory(world.edits), world.edit) == 0);
	for (index = 0; index < sizeof(bytes); index++)
		bytes[index] = (uint8_t)(index * 13U + index / 251U);

	/* A hash has one value for each piece begun, and the rest are zero. */
	memset(units, 0, sizeof(units));
	rf_unit_hash_take(bytes, RF_UNIT, &units[0].before);
	rf_unit_hash_take(bytes, 100, &units[0].after);
	CHECK(units[0].before.length == RF_UNIT && units[0].after.length == 100U);
	CHECK(memcmp(units[0].before.pieces[0], units[0].after.pieces[0], RF_HASH_SIZE) != 0);
	for (index = 0; index < RF_HASH_SIZE; index++)
		CHECK(units[0].after.pieces[1][index] == 0);
	rf_unit_hash_take(bytes, RF_PIECE + 5U, &units[1].before);
	CHECK(memcmp(units[1].before.pieces[0], units[0].before.pieces[0], RF_HASH_SIZE) == 0);
	CHECK(memcmp(units[1].before.pieces[1], units[0].before.pieces[1], RF_HASH_SIZE) != 0);
	units[1].after.length = RF_HASH_UNKNOWN;

	/* Made for a server's file of 2 units and a bit: entries written are read back, and by a later opening. */
	seen = version_of(SIZE, 1000);
	CHECK(rf_edits_make(world.edits, "m", &seen, &edit, &descriptor) == 0);
	close(descriptor);
	number = edit->number;
	CHECK(rf_marks_open(world.edit, number, &marks) == ENOENT);
	CHECK(rf_marks_make(world.edit, number, 2U * RF_UNIT + 10U, &marks) == 0);
	CHECK(rf_marks_size(marks) == 2U * RF_UNIT + 10U);
	CHECK(rf_marks_write(marks, 0, 2, units) == 0);
	CHECK(rf_marks_sync(marks) == 0);
	rf_marks_close(marks);
	CHECK(rf_marks_open(world.edit, number, &marks) == 0);
	CHECK(rf_marks_size(marks) == 2U * RF_UNIT + 10U);
	CHECK(rf_marks_read(marks, 0, 4, got) == 0);
	CHECK(memcmp(&got[0], &units[0], sizeof(got[0])) == 0);
	CHECK(memcmp(&got[1], &units[1], sizeof(got[1])) == 0);

	/* Units never written: below the size not known, past it nothing was there. */
	CHECK(got[2].before.length == RF_HASH_UNKNOWN && got[2].after.length == RF_HASH_UNKNOWN);
	CHECK(got[3].before.length == 0U && got[3].after.length == RF_HASH_UNKNOWN);
	CHECK(rf_marks_target(marks) == 2U * RF_UNIT + 10U);
	rf_marks_close(marks);

	/* The base moves as the server's file is cut: a unit that begins past it held nothing, whatever its entry says. */
	CHECK(rf_marks_open(world.edit, number, &marks) == 0);
	CHECK(rf_marks_base(marks, 10, 5U * RF_UNIT) == 0);
	CHECK(rf_marks_sync(marks) == 0);
	rf_marks_close(marks);
	CHECK(rf_marks_open(world.edit, number, &marks) == 0);
	CHECK(rf_marks_size(marks) == 10U && rf_marks_target(marks) == 5U * RF_UNIT);
	CHECK(rf_marks_read(marks, 0, 2, got) == 0);
	CHECK(memcmp(&got[0], &units[0], sizeof(got[0])) == 0);
	CHECK(got[1].before.length == 0U);
	CHECK(memcmp(&got[1].after, &units[1].after, sizeof(got[1].after)) == 0);
	CHECK(rf_marks_base(marks, 2U * RF_UNIT + 10U, 2U * RF_UNIT + 10U) == 0);
	rf_marks_close(marks);

	/* One damaged byte of an entry makes it not known, and leaves the others. */
	name_path(path, sizeof(path), world.edit, number, ".hash");
	opened = __real_open(path, O_RDWR);
	CHECK(opened >= 0);
	CHECK(pwrite(opened, "!", 1, 64 + 80 + 9) == 1);
	close(opened);
	CHECK(rf_marks_open(world.edit, number, &marks) == 0);
	CHECK(rf_marks_read(marks, 0, 2, got) == 0);
	CHECK(memcmp(&got[0], &units[0], sizeof(got[0])) == 0);
	CHECK(got[1].before.length == RF_HASH_UNKNOWN && got[1].after.length == RF_HASH_UNKNOWN);
	rf_marks_close(marks);

	/* A damaged header is not understood, nor is a file cut short. */
	opened = __real_open(path, O_RDWR);
	CHECK(opened >= 0);
	CHECK(pwrite(opened, "!", 1, 25) == 1);
	close(opened);
	CHECK(rf_marks_open(world.edit, number, &marks) == EINVAL);
	name_write(world.edit, number, ".hash", "RFMARKS1", 8);
	CHECK(rf_marks_open(world.edit, number, &marks) == EINVAL);

	/* A new making replaces the older file. */
	CHECK(rf_marks_make(world.edit, number, 5, &marks) == 0);
	rf_marks_close(marks);
	CHECK(rf_marks_open(world.edit, number, &marks) == 0);
	CHECK(rf_marks_size(marks) == 5U);
	rf_marks_close(marks);

	/* The hashes of a change that is left stay, and they go with it. */
	world_again(&world, BOOT_ONE);
	CHECK(name_there(world.edit, number, ".hash"));
	edit = rf_edits_left(world.edits);
	CHECK(edit != NULL && edit->number == number);
	CHECK(edit != NULL && rf_edits_end(world.edits, edit, NULL) == 0);
	CHECK(!name_there(world.edit, number, ".hash"));
	CHECK(names_in(world.edit) == 0);

	/* The hashes of no record and no bytes are cleared when the directory is opened. */
	name_write(world.edit, 0x99, ".hash", "RFMARKS1", 8);
	world_again(&world, BOOT_ONE);
	CHECK(!name_there(world.edit, 0x99, ".hash"));
	CHECK(names_in(world.edit) == 0);
	world_close(&world);
	printf("marks: written and read, doubt not known, gone with their change\n");
}

/* Opens through the fault. */
int
__wrap_open(
	const char *path,
	int flags,
	...)
{
	va_list arguments;
	mode_t mode;
	int failed;
	int opened;

	mode = 0;
	if ((flags & O_CREAT) != 0) {
		va_start(arguments, flags);
		mode = (mode_t)va_arg(arguments, int);
		va_end(arguments);
	}
	failed = fault(CALL_OPEN);
	if (failed != 0)
		return -1;
	opened = __real_open(path, flags, mode);
	return opened;
}

/* Writes through the fault. */
ssize_t
__wrap_write(
	int descriptor,
	const void *bytes,
	size_t size)
{
	int failed;
	ssize_t wrote;

	failed = fault(CALL_WRITE);
	if (failed != 0)
		return -1;
	wrote = __real_write(descriptor, bytes, size);
	return wrote;
}

/* Flushes through the fault, noting whether what failed was a directory. */
int
__wrap_fsync(
	int descriptor)
{
	struct stat status;
	int failed;
	int flushed;

	failed = fault(CALL_FSYNC);
	if (failed != 0) {
		if (fstat(descriptor, &status) == 0 && S_ISDIR(status.st_mode))
			fault_directory = 1;
		errno = fault_errno;
		return -1;
	}
	flushed = __real_fsync(descriptor);
	return flushed;
}

/* Renames through the fault. */
int
__wrap_rename(
	const char *from,
	const char *to)
{
	int failed;
	int renamed;

	failed = fault(CALL_RENAME);
	if (failed != 0)
		return -1;
	renamed = __real_rename(from, to);
	return renamed;
}

/* Deletes through the fault. */
int
__wrap_unlink(
	const char *path)
{
	int failed;
	int unlinked;

	failed = fault(CALL_UNLINK);
	if (failed != 0)
		return -1;
	unlinked = __real_unlink(path);
	return unlinked;
}

/* Cuts a file through the fault. */
int
__wrap_ftruncate(
	int descriptor,
	off_t length)
{
	int failed;
	int cut;

	failed = fault(CALL_FTRUNCATE);
	if (failed != 0)
		return -1;
	cut = __real_ftruncate(descriptor, length);
	return cut;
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

/* Counts one call of the wrappers; 1 when it is to fail with errno set, and does not return when the process dies. */
static int
fault(
	unsigned call)
{
	if (fault_mode == FAULT_NONE || (fault_calls & call) == 0)
		return 0;
	fault_seen++;
	if (fault_seen != fault_at)
		return 0;
	if (fault_mode == FAULT_DIE)
		_exit(DIED);
	fault_hit = 1;
	errno = fault_errno;
	return 1;
}

/* Arms the wrappers. */
static void
fault_arm(
	int mode,
	unsigned calls,
	unsigned at,
	int error)
{
	fault_mode = mode;
	fault_calls = calls;
	fault_at = at;
	fault_seen = 0;
	fault_errno = error;
	fault_hit = 0;
	fault_directory = 0;
}

/* Leaves the calls alone. */
static void
fault_disarm(void)
{
	fault_mode = FAULT_NONE;
}

/* Opens a cache, ending the program when that fails. */
static struct rf_cache *
cache_new(
	const char *directory,
	const char *boot)
{
	struct rf_cache_options options;
	struct rf_cache *store;
	int error;

	memset(&options, 0, sizeof(options));
	options.directory = directory;
	options.boot = boot;
	error = rf_cache_open(&options, &store);
	if (error != 0) {
		fprintf(stderr, "rf_cache_open: %s\n", strerror(error));
		exit(2);
	}
	return store;
}

/* Opens the changes, ending the program when that fails. */
static struct rf_edits *
edits_new(
	const char *directory,
	const char *boot,
	struct rf_cache *store)
{
	struct rf_edits_options options;
	struct rf_edits *edits;
	int error;

	memset(&options, 0, sizeof(options));
	options.directory = directory;
	options.boot = boot;
	options.cache = store;
	error = rf_edits_open(&options, &edits);
	if (error != 0) {
		fprintf(stderr, "rf_edits_open: %s\n", strerror(error));
		exit(2);
	}
	return edits;
}

/* Makes new directories and opens a cache and the changes in them, as the daemon lays them out for one server. */
static void
world_new(
	struct world *world,
	const char *name)
{
	char server[1100];
	char *made;

	snprintf(world->root, sizeof(world->root), "%s/%s-XXXXXX", test_top, name);
	made = mkdtemp(world->root);
	if (made == NULL) {
		perror("mkdtemp");
		exit(2);
	}
	snprintf(server, sizeof(server), "%s/srv", world->root);
	if (mkdir(server, 0700) != 0) {
		perror("mkdir");
		exit(2);
	}
	snprintf(world->cache, sizeof(world->cache), "%s/cache", world->root);
	snprintf(world->edit, sizeof(world->edit), "%s/srv/edit", world->root);
	world->store = cache_new(world->cache, BOOT_ONE);
	world->edits = edits_new(world->edit, BOOT_ONE, world->store);
}

/* Starts again as a new run of the daemon would, on the given boot of the machine. */
static void
world_again(
	struct world *world,
	const char *boot)
{
	world_close(world);
	world->store = cache_new(world->cache, boot);
	world->edits = edits_new(world->edit, boot, world->store);
}

/* Lets go of the cache and the changes; the files stay. */
static void
world_close(
	struct world *world)
{
	rf_edits_close(world->edits);
	rf_cache_close(world->store);
}

/* A version of a file of a size, whose modification time is second. */
static struct rf_version
version_of(
	uint64_t size,
	long second)
{
	struct rf_info info;
	struct rf_version version;

	memset(&info, 0, sizeof(info));
	info.kind = RF_KIND_FILE;
	info.known = RF_INFO_MODIFIED | RF_INFO_CHANGED | RF_INFO_ID | RF_INFO_CHANGE;
	info.size = size;
	info.modified.tv_sec = second;
	info.modified.tv_nsec = 123456789;
	info.changed.tv_sec = second;
	info.changed.tv_nsec = 5;
	info.id = 77;
	info.change = 99;
	rf_version_of(&info, &version);
	return version;
}

/* The bytes of a seed. */
static void
pattern_fill(
	unsigned char *bytes,
	size_t size,
	unsigned seed)
{
	size_t index;

	for (index = 0; index < size; index++)
		bytes[index] = (unsigned char)((index * 7U + seed * 31U + index / 251U) & 0xffU);
}

/* Writes the bytes of a seed from the start, as the kernel would, past the wrappers. */
static void
pattern_write(
	int descriptor,
	size_t size,
	unsigned seed)
{
	unsigned char *bytes;
	ssize_t wrote;

	bytes = malloc(size + 1U);
	CHECK(bytes != NULL);
	pattern_fill(bytes, size, seed);
	wrote = pwrite(descriptor, bytes, size, 0);
	CHECK(wrote == (ssize_t)size);
	free(bytes);
}

/* 1 when the file is a plain one of exactly the bytes of the seed. */
static int
file_is(
	const char *path,
	size_t size,
	unsigned seed)
{
	struct stat status;
	unsigned char *wanted;
	unsigned char *got;
	ssize_t length;
	int opened;
	int same;

	if (lstat(path, &status) != 0 || !S_ISREG(status.st_mode) || (size_t)status.st_size != size)
		return 0;
	opened = __real_open(path, O_RDONLY);
	if (opened < 0)
		return 0;
	wanted = malloc(size + 1U);
	got = malloc(size + 1U);
	CHECK(wanted != NULL && got != NULL);
	pattern_fill(wanted, size, seed);
	length = pread(opened, got, size, 0);
	close(opened);
	same = length == (ssize_t)size && memcmp(wanted, got, size) == 0;
	free(wanted);
	free(got);
	return same;
}

/* 1 when some file of a directory holds exactly the bytes of the seed. */
static int
bytes_somewhere(
	const char *directory,
	size_t size,
	unsigned seed)
{
	DIR *opened;
	struct dirent *item;
	char path[1400];
	int found;

	opened = opendir(directory);
	if (opened == NULL)
		return 0;
	found = 0;
	while (found == 0) {
		item = readdir(opened);
		if (item == NULL)
			break;
		snprintf(path, sizeof(path), "%s/%s", directory, item->d_name);
		found = file_is(path, size, seed);
	}
	closedir(opened);
	return found;
}

/* The names of a directory but "." and "..". */
static int
names_in(
	const char *directory)
{
	DIR *opened;
	struct dirent *item;
	int count;

	opened = opendir(directory);
	if (opened == NULL)
		return -1;
	count = 0;
	while ((item = readdir(opened)) != NULL) {
		if (strcmp(item->d_name, ".") != 0 && strcmp(item->d_name, "..") != 0)
			count++;
	}
	closedir(opened);
	return count;
}

/* The path of a number and tail. */
static void
name_path(
	char *out,
	size_t size,
	const char *directory,
	uint64_t number,
	const char *tail)
{
	snprintf(out, size, "%s/%016llx%s", directory, (unsigned long long)number, tail);
}

/* 1 when the name of a number and tail is there. */
static int
name_there(
	const char *directory,
	uint64_t number,
	const char *tail)
{
	struct stat status;
	char path[1400];

	name_path(path, sizeof(path), directory, number, tail);
	return lstat(path, &status) == 0;
}

/* Writes a file of a number and tail anew, past the wrappers. */
static void
name_write(
	const char *directory,
	uint64_t number,
	const char *tail,
	const char *text,
	size_t length)
{
	char path[1400];
	int opened;
	ssize_t wrote;

	name_path(path, sizeof(path), directory, number, tail);
	opened = __real_open(path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
	CHECK(opened >= 0);
	wrote = __real_write(opened, text, length);
	CHECK(wrote == (ssize_t)length);
	close(opened);
}

/* Reads a small file of a number and tail; the length, with a NUL after it. */
static size_t
name_read(
	const char *directory,
	uint64_t number,
	const char *tail,
	char *text,
	size_t size)
{
	char path[1400];
	int opened;
	ssize_t got;

	name_path(path, sizeof(path), directory, number, tail);
	text[0] = '\0';
	opened = __real_open(path, O_RDONLY);
	if (opened < 0)
		return 0;
	got = read(opened, text, size - 1U);
	close(opened);
	if (got < 0)
		return 0;
	text[got] = '\0';
	return (size_t)got;
}

/* 1 when the record of a number has the phase of that word. */
static int
record_says(
	const char *directory,
	uint64_t number,
	const char *word)
{
	char text[16384];
	char line[64];

	if (name_read(directory, number, ".edit", text, sizeof(text)) == 0)
		return 0;
	snprintf(line, sizeof(line), "\nphase %s\n", word);
	return strstr(text, line) != NULL;
}

/* A copy of path in use with every unit there and the bytes of the seed. */
static struct rf_copy *
copy_taken(
	struct world *world,
	const char *path,
	size_t size,
	unsigned seed)
{
	struct rf_version version;
	struct rf_copy *copy;
	int descriptor;
	int error;

	version = version_of(size, 1000);
	error = rf_cache_take(world->store, path, &version, &copy, &descriptor);
	CHECK(error == 0);
	if (error != 0)
		exit(2);
	pattern_write(descriptor, size, seed);
	close(descriptor);
	rf_units_add(&copy->units, 0, copy->units.count);
	return copy;
}

/* A change made from a copy of the bytes SEED_A; the copy is freed. */
static struct rf_edit *
edit_taken(
	struct world *world,
	const char *path)
{
	struct rf_copy *copy;
	struct rf_edit *edit;
	int error;

	copy = copy_taken(world, path, SIZE, SEED_A);
	error = rf_edits_take(world->edits, copy, &edit);
	CHECK(error == 0);
	if (error != 0)
		exit(2);
	rf_copy_free(copy);
	return edit;
}

/* A change whose program wrote SEED_B, closed and on the disk. */
static struct rf_edit *
edit_written(
	struct world *world,
	const char *path)
{
	struct rf_edit *edit;
	int descriptor;

	edit = edit_taken(world, path);
	CHECK(rf_edits_descriptor(world->edits, edit, &descriptor) == 0);
	pattern_write(descriptor, SIZE, SEED_B);
	CHECK(rf_edits_sync(descriptor) == 0);
	close(descriptor);
	edit->phase = RF_EDIT_CLOSED;
	CHECK(rf_edits_save(world->edits, edit) == 0);
	return edit;
}

/* 1 when the cache holds SEED_B as the copy of path in version, which it gives back. */
static int
cache_holds(
	struct world *world,
	const char *path,
	const struct rf_version *version)
{
	struct rf_copy *copy;
	char name[1400];
	int descriptor;
	int holds;

	if (rf_cache_take(world->store, path, version, &copy, &descriptor) != 0)
		return 0;
	close(descriptor);
	name_path(name, sizeof(name), world->cache, copy->number, "");
	holds = copy->units.present == copy->units.count && file_is(name, SIZE, SEED_B);
	rf_cache_give(world->store, copy, 1, 0);
	return holds;
}

/* How many changes are left, checking that their numbers grow. */
static unsigned
left_count(
	struct rf_edits *edits)
{
	struct rf_edit *edit;
	unsigned count;
	uint64_t last;

	count = 0;
	last = 0;
	for (edit = rf_edits_left(edits); edit != NULL; edit = edit->next) {
		CHECK(count == 0 || edit->number > last);
		last = edit->number;
		count++;
	}
	return count;
}

/* What the parent counts as unsent. */
static unsigned
unsent(
	struct world *world)
{
	return rf_requests_unsent(world->root, "srv");
}

/* 1 when the bytes of a change are those of the seed. */
static int
edit_has(
	struct world *world,
	const struct rf_edit *edit,
	size_t size,
	unsigned seed)
{
	char path[1400];

	name_path(path, sizeof(path), world->edit, edit->number, "");
	return file_is(path, size, seed);
}

/* Says that the operation answered 0, past the wrappers. */
static void
tell(
	int pipe_end)
{
	ssize_t wrote;

	wrote = __real_write(pipe_end, "0", 1);
	if (wrote != 1)
		_exit(3);
}

/* Runs act in a child that stops before its at-th call; 1 when it stopped there.  *told: it said 0 first. */
static int
die_at(
	struct world *world,
	unsigned at,
	void (*act)(struct world *world, int pipe_end),
	int *told)
{
	int ends[2];
	pid_t child;
	pid_t waited;
	int status;
	ssize_t got;
	char byte;

	if (pipe(ends) != 0) {
		perror("pipe");
		exit(2);
	}
	fflush(stdout);
	child = fork();
	if (child < 0) {
		perror("fork");
		exit(2);
	}
	if (child == 0) {
		close(ends[0]);
		fault_arm(FAULT_DIE, CALL_ALL, at, 0);
		act(world, ends[1]);
		_exit(0);
	}
	close(ends[1]);
	got = read(ends[0], &byte, 1);
	*told = got == 1;
	close(ends[0]);
	waited = waitpid(child, &status, 0);
	if (waited != child) {
		perror("waitpid");
		exit(2);
	}
	CHECK(WIFEXITED(status) && (WEXITSTATUS(status) == 0 || WEXITSTATUS(status) == DIED));
	return WIFEXITED(status) && WEXITSTATUS(status) == DIED;
}

/* Takes the copy, then writes as a program would once the take answered 0. */
static void
act_take(
	struct world *world,
	int pipe_end)
{
	struct rf_edit *edit;
	int descriptor;

	if (rf_edits_take(world->edits, death_copy, &edit) != 0)
		_exit(4);
	tell(pipe_end);
	if (rf_edits_descriptor(world->edits, edit, &descriptor) != 0)
		_exit(4);
	pattern_write(descriptor, SIZE, SEED_B);
}

/* Makes a change as an empty file, then writes as a program would. */
static void
act_make(
	struct world *world,
	int pipe_end)
{
	struct rf_version seen;
	struct rf_edit *edit;
	int descriptor;

	seen = version_of(SIZE, 1000);
	if (rf_edits_make(world->edits, "x/new", &seen, &edit, &descriptor) != 0)
		_exit(4);
	tell(pipe_end);
	pattern_write(descriptor, SIZE, SEED_B);
}

/* Saves the change as CLOSED with a write sent and a new time. */
static void
act_save(
	struct world *world,
	int pipe_end)
{
	death_edit->phase = RF_EDIT_CLOSED;
	death_edit->sending = 1;
	death_edit->modified.tv_sec = 5000;
	if (rf_edits_save(world->edits, death_edit) != 0)
		_exit(4);
	tell(pipe_end);
}

/* Ends the change. */
static void
act_end(
	struct world *world,
	int pipe_end)
{
	const struct rf_version *version;

	version = death_with_version ? &death_version : NULL;
	if (rf_edits_end(world->edits, death_edit, version) != 0)
		_exit(4);
	tell(pipe_end);
}

/* Opens the changes again. */
static void
act_open(
	struct world *world,
	int pipe_end)
{
	struct rf_edits_options options;
	struct rf_edits *edits;

	memset(&options, 0, sizeof(options));
	options.directory = world->edit;
	options.boot = BOOT_ONE;
	options.cache = world->store;
	if (rf_edits_open(&options, &edits) != 0)
		_exit(4);
	tell(pipe_end);
}

/* Death before every call of rf_edits_take: the bytes are in the cache or the changes, and a take that answered 0 is kept. */
static void
test_take_death(void)
{
	struct world world;
	struct rf_edit *left;
	unsigned at;
	int died;
	int told;

	for (at = 1; at < 100U; at++) {
		world_new(&world, "die-take");
		death_copy = copy_taken(&world, "dir/notes.txt", SIZE, SEED_A);
		died = die_at(&world, at, act_take, &told);

		/* Before anything opens again the bytes are somewhere, unchanged or written by the program. */
		CHECK(bytes_somewhere(world.cache, SIZE, SEED_A) || bytes_somewhere(world.edit, SIZE, SEED_A) ||
		      bytes_somewhere(world.edit, SIZE, SEED_B));
		rf_copy_free(death_copy);
		world_again(&world, BOOT_ONE);
		CHECK(rf_edits_broken(world.edits) == 0);
		CHECK(!told || left_count(world.edits) == 1U);
		CHECK(left_count(world.edits) <= 1U);
		left = rf_edits_left(world.edits);
		if (left != NULL) {
			CHECK(left->phase == RF_EDIT_OPEN && left->truncated == 0 && left->sending == 0);
			CHECK(strcmp(left->path, "dir/notes.txt") == 0 && left->same_boot == 1);
			CHECK(left->seen.size == SIZE && left->seen.modified.tv_sec == 1000);
			CHECK(edit_has(&world, left, SIZE, SEED_A) || (told && edit_has(&world, left, SIZE, SEED_B)));
			CHECK(unsent(&world) == 1U);
		} else {
			CHECK(unsent(&world) == 0U && names_in(world.edit) == 0);
		}
		world_close(&world);
		if (died == 0)
			break;
	}
	CHECK(at > 3U && at < 100U);
	printf("take: death at %u points\n", at - 1U);
}

/* Death before every call of rf_edits_make: a make that answered 0 is kept, and no death leaves anything broken. */
static void
test_make_death(void)
{
	struct world world;
	struct rf_edit *left;
	struct stat status;
	char path[1400];
	unsigned at;
	int died;
	int told;

	for (at = 1; at < 100U; at++) {
		world_new(&world, "die-make");
		died = die_at(&world, at, act_make, &told);
		world_again(&world, BOOT_ONE);
		CHECK(rf_edits_broken(world.edits) == 0);
		CHECK(!told || left_count(world.edits) == 1U);
		left = rf_edits_left(world.edits);
		if (left != NULL) {
			CHECK(left->truncated == 1 && left->phase == RF_EDIT_OPEN && left->next == NULL);
			CHECK(strcmp(left->path, "x/new") == 0 && left->seen.size == SIZE);
			name_path(path, sizeof(path), world.edit, left->number, "");
			CHECK(lstat(path, &status) == 0 && (status.st_size == 0 || (told && file_is(path, SIZE, SEED_B))));
			CHECK(unsent(&world) == 1U);
		} else {
			CHECK(unsent(&world) == 0U && names_in(world.edit) == 0);
		}
		world_close(&world);
		if (died == 0)
			break;
	}
	CHECK(at > 3U && at < 100U);
	printf("make: death at %u points\n", at - 1U);
}

/* Death before every call of rf_edits_save: the record is the old one or the new one, whole. */
static void
test_save_death(void)
{
	struct world world;
	struct rf_edit *left;
	unsigned at;
	int died;
	int told;
	int new_one;

	for (at = 1; at < 100U; at++) {
		world_new(&world, "die-save");
		death_edit = edit_taken(&world, "a");
		died = die_at(&world, at, act_save, &told);
		world_again(&world, BOOT_ONE);
		CHECK(rf_edits_broken(world.edits) == 0 && left_count(world.edits) == 1U);
		left = rf_edits_left(world.edits);
		if (left != NULL) {
			new_one = left->phase == RF_EDIT_CLOSED;
			CHECK(!told || new_one);
			CHECK(left->sending == new_one && (left->modified.tv_sec == 5000) == new_one);
			CHECK(edit_has(&world, left, SIZE, SEED_A));
			CHECK(!name_there(world.edit, left->number, ".edit.new"));
			CHECK(unsent(&world) == 1U);
		}
		world_close(&world);
		if (died == 0)
			break;
	}
	CHECK(at > 3U && at < 100U);
	printf("save: death at %u points\n", at - 1U);
}

/* Death before every call of rf_edits_end: the bytes go only after the record says SENT. */
static void
test_end_death(
	int with_version)
{
	struct world world;
	struct rf_edit *left;
	uint64_t number;
	unsigned at;
	int died;
	int told;

	death_with_version = with_version;
	death_version = version_of(SIZE, 2000);
	for (at = 1; at < 100U; at++) {
		world_new(&world, "die-end");
		death_edit = edit_written(&world, "a");
		number = death_edit->number;
		died = die_at(&world, at, act_end, &told);

		/* While the record does not say SENT, the bytes are with it. */
		if (name_there(world.edit, number, ".edit") && !record_says(world.edit, number, "sent"))
			CHECK(bytes_somewhere(world.edit, SIZE, SEED_B));
		world_again(&world, BOOT_ONE);
		CHECK(rf_edits_broken(world.edits) == 0);
		CHECK(!told || left_count(world.edits) == 0U);
		left = rf_edits_left(world.edits);
		if (left != NULL) {
			CHECK(left->phase == RF_EDIT_CLOSED && left->next == NULL);
			CHECK(edit_has(&world, left, SIZE, SEED_B));
			CHECK(unsent(&world) == 1U);
		} else {
			CHECK(names_in(world.edit) == 0 && unsent(&world) == 0U);
		}
		if (told && with_version)
			CHECK(cache_holds(&world, "a", &death_version));
		world_close(&world);
		if (died == 0)
			break;
	}
	CHECK(at > 3U && at < 100U);
	printf("end %s: death at %u points\n", with_version ? "into the cache" : "to nothing", at - 1U);
}

/* Every kind of thing an earlier run can leave; the numbers are those of state_check. */
static void
state_make(
	struct world *world)
{
	struct rf_edit *edit;
	struct rf_version seen;
	char path[1400];
	int descriptor;
	int opened;
	int index;

	/* 1: SENT with bytes.  2: SENT without bytes. */
	for (index = 0; index < 2; index++) {
		edit = edit_written(world, index == 0 ? "one" : "two");
		edit->phase = RF_EDIT_SENT;
		CHECK(rf_edits_save(world->edits, edit) == 0);
	}
	name_path(path, sizeof(path), world->edit, 2, "");
	CHECK(__real_unlink(path) == 0);

	/* 3: OPEN without bytes.  4: CLOSED without bytes. */
	for (index = 0; index < 2; index++) {
		seen = version_of(SIZE, 1000);
		CHECK(rf_edits_make(world->edits, index == 0 ? "three" : "four", &seen, &edit, &descriptor) == 0);
		close(descriptor);
		edit->phase = index == 0 ? RF_EDIT_OPEN : RF_EDIT_CLOSED;
		CHECK(rf_edits_save(world->edits, edit) == 0);
		name_path(path, sizeof(path), world->edit, edit->number, "");
		CHECK(__real_unlink(path) == 0);
	}

	/* 5: OPEN with bytes.  6: CLOSED with bytes. */
	edit_taken(world, "five");
	edit_written(world, "six");

	/* 7: bytes and no record.  8: a record that cannot be understood.  9: the same without bytes. */
	name_write(world->edit, 7, "", "seven", 5);
	name_write(world->edit, 8, "", "eight", 5);
	name_write(world->edit, 8, ".edit", "not a record\n", 13);
	name_write(world->edit, 9, ".edit", "not a record\n", 13);

	/* 10: a record that was being written, of nothing else. */
	name_write(world->edit, 10, ".edit.new", "half", 4);

	/* Names that are not the changes'. */
	snprintf(path, sizeof(path), "%s/notes", world->edit);
	opened = __real_open(path, O_WRONLY | O_CREAT, 0600);
	CHECK(opened >= 0);
	close(opened);
	name_write(world->edit, 11, ".bak", "x", 1);
}

/* The state after an open of what state_make left. */
static void
state_check(
	struct world *world)
{
	struct rf_edit *left;

	/* 4 (closed, no bytes), 7 (bytes only), 8 and 9 (not records) are broken and kept. */
	CHECK(rf_edits_broken(world->edits) == 4U);
	CHECK(left_count(world->edits) == 2U);
	left = rf_edits_left(world->edits);
	CHECK(left != NULL && left->number == 5 && left->phase == RF_EDIT_OPEN);
	CHECK(left != NULL && left->next != NULL && left->next->number == 6 && left->next->phase == RF_EDIT_CLOSED);
	CHECK(left != NULL && edit_has(world, left, SIZE, SEED_A));
	CHECK(left != NULL && left->next != NULL && edit_has(world, left->next, SIZE, SEED_B));

	/* The finished ones and the half written record are gone. */
	CHECK(!name_there(world->edit, 1, "") && !name_there(world->edit, 1, ".edit"));
	CHECK(!name_there(world->edit, 2, ".edit"));
	CHECK(!name_there(world->edit, 3, ".edit"));
	CHECK(!name_there(world->edit, 10, ".edit.new"));

	/* The broken ones and the unknown names stay. */
	CHECK(name_there(world->edit, 4, ".edit"));
	CHECK(name_there(world->edit, 7, ""));
	CHECK(name_there(world->edit, 8, "") && name_there(world->edit, 8, ".edit"));
	CHECK(name_there(world->edit, 9, ".edit"));
	CHECK(name_there(world->edit, 11, ".bak"));
}

/* Each row of what an open does with what it finds, and what the parent counts before and after. */
static void
test_rows(void)
{
	struct world world;
	struct rf_edit *edit;
	struct stat status;

	world_new(&world, "rows");
	CHECK(stat(world.edit, &status) == 0 && (status.st_mode & 0777) == 0700);
	CHECK(unsent(&world) == 0U);
	state_make(&world);

	/*
	 * Before the open the parent counts every name that does not end in
	 * ".edit" or ".hash": the bytes 1, 5, 6, 7 and 8, the record being
	 * written 10.edit.new, "notes" and "11.bak".  A record being written
	 * only makes the number larger.
	 */
	CHECK(unsent(&world) == 8U);
	world_again(&world, BOOT_ONE);
	state_check(&world);

	/* After it: 5, 6, 7, 8, "notes" and "11.bak". */
	CHECK(unsent(&world) == 6U);

	/* The numbers go on after the highest there, the half written one too. */
	edit = edit_taken(&world, "after");
	CHECK(edit->number == 11);
	world_close(&world);
}

/* Death before every call of rf_edits_open: a later open reaches the same end. */
static void
test_open_death(void)
{
	struct world world;
	unsigned at;
	int died;
	int told;

	for (at = 1; at < 200U; at++) {
		world_new(&world, "die-open");
		state_make(&world);
		died = die_at(&world, at, act_open, &told);
		world_again(&world, BOOT_ONE);
		state_check(&world);
		world_close(&world);
		if (died == 0)
			break;
	}
	CHECK(at > 5U && at < 200U);
	printf("open: death at %u points\n", at - 1U);
}

/* The n-th write, flush or rename of a take fails: nothing is lost, and what moved stays with its record. */
static void
test_take_failures(
	int error)
{
	struct world world;
	struct rf_copy *copy;
	struct rf_edit *edit;
	unsigned at;
	unsigned count;
	unsigned moved;
	int result;
	int hit;

	count = 0;
	moved = 0;
	for (at = 1; at < 100U; at++) {
		world_new(&world, "fail-take");
		copy = copy_taken(&world, "a", SIZE, SEED_A);
		fault_arm(FAULT_FAIL, CALL_FAILING, at, error);
		result = rf_edits_take(world.edits, copy, &edit);
		hit = fault_hit;
		fault_disarm();
		if (hit != 0) {
			count++;
			CHECK(result == error);
			CHECK(bytes_somewhere(world.cache, SIZE, SEED_A) || bytes_somewhere(world.edit, SIZE, SEED_A));
			if (copy->number == 0) {
				moved++;
				CHECK(bytes_somewhere(world.edit, SIZE, SEED_A));
				CHECK(names_in(world.edit) == 2);
			} else {
				CHECK(names_in(world.edit) == 0);
				CHECK(bytes_somewhere(world.cache, SIZE, SEED_A));
			}

			/* The caller gives its copy back as after any open, which deletes nothing that moved. */
			rf_cache_give(world.store, copy, 1, 0);
		} else {
			CHECK(result == 0);
			rf_copy_free(copy);
		}
		world_again(&world, BOOT_ONE);
		CHECK(rf_edits_broken(world.edits) == 0);
		if (hit == 0)
			CHECK(left_count(world.edits) == 1U);
		if (rf_edits_left(world.edits) != NULL) {
			CHECK(rf_edits_left(world.edits)->phase == RF_EDIT_OPEN);
			CHECK(edit_has(&world, rf_edits_left(world.edits), SIZE, SEED_A));
		}
		world_close(&world);
		if (hit == 0)
			break;
	}
	CHECK(count >= 4U && moved >= 1U && at < 100U);
	printf("take: %s at %u points, %u after the bytes moved\n", strerror(error), count, moved);
}

/* The n-th write, flush or rename of a make fails: nothing is left. */
static void
test_make_failures(
	int error)
{
	struct world world;
	struct rf_version seen;
	struct rf_edit *edit;
	unsigned at;
	unsigned count;
	int descriptor;
	int result;
	int hit;

	count = 0;
	for (at = 1; at < 100U; at++) {
		world_new(&world, "fail-make");
		seen = version_of(SIZE, 1000);
		fault_arm(FAULT_FAIL, CALL_FAILING, at, error);
		result = rf_edits_make(world.edits, "a", &seen, &edit, &descriptor);
		hit = fault_hit;
		fault_disarm();
		if (hit != 0) {
			count++;
			CHECK(result == error);
			CHECK(names_in(world.edit) == 0);
		} else {
			CHECK(result == 0);
			close(descriptor);
		}
		world_again(&world, BOOT_ONE);
		CHECK(rf_edits_broken(world.edits) == 0);
		CHECK(left_count(world.edits) == (hit != 0 ? 0U : 1U));
		world_close(&world);
		if (hit == 0)
			break;
	}
	CHECK(count >= 4U && at < 100U);
	printf("make: %s at %u points\n", strerror(error), count);
}

/* The n-th write, flush or rename of a save fails: the record before stays, but after a failed flush of its name. */
static void
test_save_failures(
	int error)
{
	struct world world;
	struct rf_edit *edit;
	struct rf_edit *left;
	unsigned at;
	unsigned count;
	int result;
	int hit;
	int directory;

	count = 0;
	for (at = 1; at < 100U; at++) {
		world_new(&world, "fail-save");
		edit = edit_taken(&world, "a");
		edit->phase = RF_EDIT_CLOSED;
		edit->sending = 1;
		fault_arm(FAULT_FAIL, CALL_FAILING, at, error);
		result = rf_edits_save(world.edits, edit);
		hit = fault_hit;
		directory = fault_directory;
		fault_disarm();
		CHECK(result == (hit != 0 ? error : 0));
		if (hit != 0)
			count++;
		world_again(&world, BOOT_ONE);
		CHECK(rf_edits_broken(world.edits) == 0 && left_count(world.edits) == 1U);
		left = rf_edits_left(world.edits);
		if (left != NULL) {
			if (hit != 0 && directory == 0) {
				CHECK(left->phase == RF_EDIT_OPEN && left->sending == 0);
			} else {
				CHECK(left->phase == RF_EDIT_CLOSED && left->sending == 1);
			}
			CHECK(edit_has(&world, left, SIZE, SEED_A) && !name_there(world.edit, left->number, ".edit.new"));
		}
		world_close(&world);
		if (hit == 0)
			break;
	}
	CHECK(count >= 3U && at < 100U);
	printf("save: %s at %u points\n", strerror(error), count);
}

/* The n-th write, flush or rename of an end fails: an end that answers an errno touched nothing of the bytes. */
static void
test_end_failures(
	int error)
{
	struct world world;
	struct rf_version version;
	struct rf_edit *edit;
	uint64_t number;
	unsigned at;
	unsigned count;
	int result;
	int hit;
	int directory;
	int said_sent;

	version = version_of(SIZE, 2000);
	count = 0;
	for (at = 1; at < 100U; at++) {
		world_new(&world, "fail-end");
		edit = edit_written(&world, "a");
		number = edit->number;
		fault_arm(FAULT_FAIL, CALL_FAILING, at, error);
		result = rf_edits_end(world.edits, edit, &version);
		hit = fault_hit;
		directory = fault_directory;
		fault_disarm();
		if (hit != 0)
			count++;
		said_sent = 0;
		if (result != 0) {
			CHECK(hit != 0 && result == error);
			CHECK(edit->phase == RF_EDIT_CLOSED);
			CHECK(bytes_somewhere(world.edit, SIZE, SEED_B));
			said_sent = record_says(world.edit, number, "sent");
			CHECK(!said_sent || directory != 0);
		} else {
			CHECK(!name_there(world.edit, number, ""));
		}
		world_again(&world, BOOT_ONE);
		CHECK(rf_edits_broken(world.edits) == 0);
		CHECK(left_count(world.edits) == (result != 0 && said_sent == 0 ? 1U : 0U));
		if (result != 0 && said_sent == 0 && rf_edits_left(world.edits) != NULL)
			CHECK(edit_has(&world, rf_edits_left(world.edits), SIZE, SEED_B));
		if (hit == 0)
			CHECK(cache_holds(&world, "a", &version));
		world_close(&world);
		if (hit == 0)
			break;
	}
	CHECK(count >= 4U && at < 100U);
	printf("end: %s at %u points\n", strerror(error), count);
}

/* Opens the changes over a record of the given bytes and checks that no file is deleted. */
static void
record_try(
	struct world *world,
	const char *text,
	size_t length,
	int must_break)
{
	name_write(world->edit, 1, ".edit", text, length);
	world_again(world, BOOT_ONE);
	CHECK(name_there(world->edit, 1, "") && name_there(world->edit, 1, ".edit"));
	if (must_break) {
		CHECK(rf_edits_broken(world->edits) == 1U && left_count(world->edits) == 0U);
	} else {
		CHECK(rf_edits_broken(world->edits) + left_count(world->edits) == 1U);
	}
}

/* Puts the checksum of the lines above it into the "sum" line of a record, when it has one. */
static void
record_sum(
	char *text)
{
	char digits[17];
	char *line;
	uint64_t sum;
	const char *at;

	line = strstr(text, "\nsum ");
	if (line == NULL || strlen(line) < 22U)
		return;
	sum = UINT64_C(0xcbf29ce484222325);
	for (at = text; at <= line; at++) {
		sum ^= (unsigned char)*at;
		sum *= UINT64_C(0x100000001b3);
	}
	snprintf(digits, sizeof(digits), "%016llx", (unsigned long long)sum);
	memcpy(line + 5, digits, 16U);
}

/* A step of the random numbers, the same in every run. */
static uint32_t
random_next(
	uint32_t *state)
{
	*state ^= *state << 13;
	*state ^= *state >> 17;
	*state ^= *state << 5;
	return *state;
}

/* A broken record: a line missing, cut at every length, another number, more after "end", and 10,000 random changes. */
static void
test_broken(void)
{
	static const char *const replacements[][2] = {
		{ "remote-edit 1\n", "remote-edit 2\n" },
		{ "number 1\n", "number 2\n" },
		{ "phase closed\n", "phase done\n" },
		{ "truncated 0\n", "truncated 2\n" },
		{ "sending 0\n", "sending x\n" },
		{ "boot " BOOT_ONE "\n", "boot 0123\n" },
		{ "path a/b\n", "path a/../b\n" },
		{ "path a/b\n", "path \n" },
		{ "path a/b\n", "path %00\n" },
		{ "path a/b\n", "path /a\n" },
		{ "path a/b\n", "path a b\n" },
		{ "path a/b\n", "path a/b\nextra 1\n" },
		{ "end\n", "end\nend\n" },
		{ "end\n", "end" },
		{ "end\n", "" },
		{ "known ", "nknow " }
	};
	struct world world;
	struct rf_edit *edit;
	char good[8192];
	char bad[16384];
	const char *line;
	const char *newline;
	const char *place;
	size_t length;
	size_t changed_length;
	size_t at;
	size_t before;
	uint32_t state;
	unsigned index;
	unsigned change;
	unsigned changes;
	int lines;

	world_new(&world, "broken");
	edit = edit_written(&world, "a/b");
	CHECK(edit->number == 1);
	length = name_read(world.edit, 1, ".edit", good, sizeof(good));
	CHECK(length > 0);
	record_try(&world, good, length, 0);

	/* Every line left out. */
	lines = 0;
	for (line = good; *line != '\0'; line = newline + 1) {
		newline = strchr(line, '\n');
		before = (size_t)(line - good);
		memcpy(bad, good, before);
		strcpy(bad + before, newline + 1);
		record_sum(bad);
		record_try(&world, bad, strlen(bad), 1);
		lines++;
	}
	CHECK(lines == 17);

	/* Cut at every length. */
	for (at = 0; at < length; at++)
		record_try(&world, good, at, 1);

	/* Lines of other words. */
	for (index = 0; index < sizeof(replacements) / sizeof(replacements[0]); index++) {
		place = strstr(good, replacements[index][0]);
		CHECK(place != NULL);
		if (place == NULL)
			continue;
		before = (size_t)(place - good);
		memcpy(bad, good, before);
		snprintf(bad + before, sizeof(bad) - before, "%s%s", replacements[index][1], place + strlen(replacements[index][0]));
		record_sum(bad);
		record_try(&world, bad, strlen(bad), 1);
	}

	/* One letter of the path changed on the disk: every line still reads, and the checksum does not. */
	place = strstr(good, "path a/b\n");
	CHECK(place != NULL);
	if (place != NULL) {
		memcpy(bad, good, length + 1U);
		bad[(size_t)(place - good) + 7U] = 'c';
		record_try(&world, bad, length, 1);
		record_sum(bad);
		record_try(&world, bad, length, 0);
		CHECK(left_count(world.edits) == 1U);
	}

	/* A record longer than any, and an empty one. */
	memset(bad, 'x', sizeof(bad));
	record_try(&world, bad, sizeof(bad), 1);
	record_try(&world, "", 0, 1);

	/* Random changes of bytes, insertions and removals. */
	state = 20260101U;
	printf("broken: random seed %u, 10000 records\n", state);
	for (index = 0; index < 10000U; index++) {
		memcpy(bad, good, length);
		changed_length = length;
		changes = 1U + random_next(&state) % 4U;
		for (change = 0; change < changes && changed_length > 1U; change++) {
			at = random_next(&state) % changed_length;
			switch (random_next(&state) % 4U) {
			case 0:
				bad[at] = (char)(random_next(&state) & 0xffU);
				break;
			case 1:
				bad[at] = "0123456789.- %\n"[random_next(&state) % 15U];
				break;
			case 2:
				memmove(bad + at, bad + at + 1, changed_length - at - 1U);
				changed_length--;
				break;
			default:
				memmove(bad + at + 1, bad + at, changed_length - at);
				changed_length++;
				break;
			}
		}
		record_try(&world, bad, changed_length, 0);
	}

	/* The bytes are untouched by all of it. */
	record_try(&world, good, length, 0);
	CHECK(left_count(world.edits) == 1U && edit_has(&world, rf_edits_left(world.edits), SIZE, SEED_B));
	world_close(&world);
}

/* A change another boot left open keeps that boot while it stays open. */
static void
test_boot(void)
{
	struct world world;
	struct rf_edit *left;

	world_new(&world, "boot");
	edit_taken(&world, "a");
	world_again(&world, BOOT_TWO);
	left = rf_edits_left(world.edits);
	CHECK(left != NULL && left->same_boot == 0);
	if (left != NULL) {
		CHECK(rf_edits_save(world.edits, left) == 0);
		CHECK(record_says(world.edit, left->number, "open"));
	}
	world_again(&world, BOOT_TWO);
	left = rf_edits_left(world.edits);
	CHECK(left != NULL && left->same_boot == 0);
	if (left != NULL) {
		left->phase = RF_EDIT_CLOSED;
		CHECK(rf_edits_save(world.edits, left) == 0);
	}
	world_again(&world, BOOT_TWO);
	left = rf_edits_left(world.edits);
	CHECK(left != NULL && left->same_boot == 1 && left->phase == RF_EDIT_CLOSED);
	world_close(&world);
}

/* The numbers of the changes are their own, and nothing of an earlier run is written over. */
static void
test_numbers(void)
{
	struct world world;
	struct rf_edit *edit;
	struct rf_copy *copy;

	/* A later run goes on from the highest number on the disk, whatever the cache numbers its copies. */
	world_new(&world, "numbers");
	edit = edit_written(&world, "old");
	CHECK(edit->number == 1);
	world_again(&world, BOOT_ONE);
	CHECK(left_count(world.edits) == 1U);
	edit = edit_taken(&world, "new");
	CHECK(edit->number == 2);
	CHECK(name_there(world.edit, 1, "") && edit_has(&world, rf_edits_left(world.edits), SIZE, SEED_B));

	/* A name that appears after the open is passed over, whichever of the three it is. */
	name_write(world.edit, 3, "", "kept", 4);
	name_write(world.edit, 4, ".edit", "kept", 4);
	name_write(world.edit, 5, ".edit.new", "kept", 4);
	edit = edit_taken(&world, "next");
	CHECK(edit->number == 6);
	CHECK(name_there(world.edit, 3, "") && name_there(world.edit, 4, ".edit"));

	/* A copy of the cache deleted afterwards does not reach the changes' files. */
	copy = copy_taken(&world, "cache", SIZE, SEED_A);
	rf_cache_give(world.store, copy, 0, 0);
	CHECK(name_there(world.edit, 1, "") && name_there(world.edit, 2, "") && name_there(world.edit, 6, ""));
	world_close(&world);
}

/* A path of any bytes comes back as it was. */
static void
test_paths(void)
{
	struct world world;
	struct rf_edit *left;
	struct rf_edit *edit;
	struct rf_version seen;
	char path[4096];
	char deep[4096];
	size_t index;
	int descriptor;

	world_new(&world, "paths");
	snprintf(path, sizeof(path), "a b/100%%\n\x01\x7f\xff\xfe/%%2e.txt");
	for (index = 0; index < 4095; index++)
		deep[index] = index % 200 == 199 ? '/' : 'n';
	deep[4095] = '\0';
	seen = version_of(0, 1000);
	CHECK(rf_edits_make(world.edits, path, &seen, &edit, &descriptor) == 0);
	close(descriptor);
	CHECK(rf_edits_make(world.edits, deep, &seen, &edit, &descriptor) == 0);
	close(descriptor);
	CHECK(rf_edits_make(world.edits, "", &seen, &edit, &descriptor) == EINVAL);
	CHECK(rf_edits_make(world.edits, "a/../b", &seen, &edit, &descriptor) == EINVAL);
	world_again(&world, BOOT_ONE);
	CHECK(rf_edits_broken(world.edits) == 0 && left_count(world.edits) == 2U);
	left = rf_edits_left(world.edits);
	CHECK(left != NULL && strcmp(left->path, path) == 0);
	CHECK(left != NULL && left->next != NULL && strcmp(left->next->path, deep) == 0);
	world_close(&world);
}

/*
 * The record with every field at its longest: a path of RF_PATH_MOST bytes,
 * each written as "%XX", the largest numbers and the earliest times.  It fits
 * and is read back as it was.
 */
static void
test_longest_record(void)
{
	struct world world;
	struct rf_edit *edit;
	struct rf_edit *left;
	struct rf_version seen;
	struct timespec early;
	static char path[RF_PATH_MOST + 1U];
	static char text[4U * RF_PATH_MOST];
	size_t index;
	size_t length;
	uint64_t number;
	int descriptor;

	/* Names of RF_NAME_MOST bytes that are all escaped, as many as a path holds. */
	for (index = 0; index < RF_PATH_MOST; index++)
		path[index] = index % (RF_NAME_MOST + 1U) == RF_NAME_MOST ? '/' : '\x01';
	path[RF_PATH_MOST] = '\0';
	early.tv_sec = -INT64_MAX;
	early.tv_nsec = 999999999L;
	memset(&seen, 0, sizeof(seen));
	seen.known = UINT32_MAX;
	seen.size = UINT64_C(1) << 40;
	seen.modified = early;
	seen.changed = early;
	seen.change = UINT64_MAX;
	seen.id = UINT64_MAX;

	/* A file of a high number makes the next number as long as it can be. */
	world_new(&world, "longest");
	name_write(world.edit, UINT64_MAX - 2U, "", "kept", 4);
	world_again(&world, BOOT_ONE);
	CHECK(rf_edits_make(world.edits, path, &seen, &edit, &descriptor) == 0);
	close(descriptor);
	number = edit->number;
	CHECK(number == UINT64_MAX - 1U);
	edit->phase = RF_EDIT_CLOSED;
	edit->truncated = 1;
	edit->sending = 1;
	edit->modified = early;
	edit->changed = early;
	CHECK(rf_edits_save(world.edits, edit) == 0);
	length = name_read(world.edit, number, ".edit", text, sizeof(text));
	CHECK(length > 3U * (RF_PATH_MOST - RF_PATH_MOST / RF_NAME_MOST) && length <= 3U * RF_PATH_MOST + 1024U);
	printf("longest record: %zu bytes of at most %u\n", length, (unsigned)(3U * RF_PATH_MOST + 1024U));

	/* Read back as it was. */
	world_again(&world, BOOT_ONE);
	for (left = rf_edits_left(world.edits); left != NULL && left->number != number; left = left->next)
		;
	CHECK(left != NULL);
	if (left != NULL) {
		CHECK(strcmp(left->path, path) == 0);
		CHECK(left->phase == RF_EDIT_CLOSED && left->truncated == 1 && left->sending == 1);
		CHECK(left->seen.known == seen.known && left->seen.size == seen.size);
		CHECK(left->seen.change == seen.change && left->seen.id == seen.id);
		CHECK(left->seen.modified.tv_sec == early.tv_sec && left->seen.modified.tv_nsec == early.tv_nsec);
		CHECK(left->seen.changed.tv_sec == early.tv_sec && left->seen.changed.tv_nsec == early.tv_nsec);
		CHECK(left->modified.tv_sec == early.tv_sec && left->modified.tv_nsec == early.tv_nsec);
		CHECK(left->changed.tv_sec == early.tv_sec && left->changed.tv_nsec == early.tv_nsec);
	}
	world_close(&world);
}

/* The rest of the calls: descriptors, refusals, the times, a version of another size, and what rf_edits_close frees. */
static void
test_basics(void)
{
	struct world world;
	struct rf_copy *copy;
	struct rf_edit *edit;
	struct rf_edit *left;
	struct rf_version seen;
	struct rf_version version;
	struct rf_edits_options options;
	struct rf_edits *edits;
	char path[1100];
	char byte;
	int descriptor;
	int other;

	world_new(&world, "basics");

	/* A copy with a unit missing, and a copy of no file of the cache, are not taken. */
	seen = version_of(SIZE, 1000);
	CHECK(rf_cache_take(world.store, "a", &seen, &copy, &descriptor) == 0);
	close(descriptor);
	CHECK(rf_edits_take(world.edits, copy, &edit) == EINVAL);
	rf_cache_give(world.store, copy, 0, 0);
	CHECK(rf_copy_whole("a", &seen, &copy) == 0);
	CHECK(rf_edits_take(world.edits, copy, &edit) == EINVAL);
	rf_copy_free(copy);
	CHECK(names_in(world.edit) == 0);

	/* A taken change shows the server's times until a program changes them; a second descriptor is of the same file. */
	edit = edit_taken(&world, "a");
	CHECK(edit->modified.tv_sec == 1000 && edit->changed.tv_nsec == 5);
	CHECK(edit->same_boot == 1 && edit->truncated == 0 && edit->sending == 0);
	CHECK(rf_edits_descriptor(world.edits, edit, &descriptor) == 0);
	CHECK(rf_edits_descriptor(world.edits, edit, &other) == 0);
	CHECK(pwrite(descriptor, "Z", 1, 0) == 1);
	CHECK(pread(other, &byte, 1, 0) == 1 && byte == 'Z');
	CHECK((fcntl(descriptor, F_GETFL) & O_ACCMODE) == O_RDWR);
	close(descriptor);
	close(other);

	/* A version of another size cannot make a copy, so the bytes are only deleted. */
	version = version_of(SIZE + 1U, 2000);
	CHECK(rf_edits_end(world.edits, edit, &version) == 0);
	CHECK(names_in(world.edit) == 0);

	/* An empty file is ended without a copy. */
	CHECK(rf_edits_make(world.edits, "e", &seen, &edit, &descriptor) == 0);
	close(descriptor);
	version = version_of(0, 2000);
	CHECK(rf_edits_end(world.edits, edit, &version) == 0);
	CHECK(names_in(world.edit) == 0);

	/* rf_edits_close frees what was not ended; the files stay for the next run. */
	edit_taken(&world, "b");
	edit_taken(&world, "c");
	world_again(&world, BOOT_ONE);
	CHECK(left_count(world.edits) == 2U);

	/* The changes left may be ended while they are walked. */
	left = rf_edits_left(world.edits);
	while (left != NULL) {
		edit = left;
		left = left->next;
		CHECK(rf_edits_end(world.edits, edit, NULL) == 0);
	}
	CHECK(rf_edits_left(world.edits) == NULL && names_in(world.edit) == 0);

	/* A boot mark that is not 32 digits and a directory that is a file are refused. */
	memset(&options, 0, sizeof(options));
	options.directory = world.edit;
	options.boot = "short";
	options.cache = world.store;
	CHECK(rf_edits_open(&options, &edits) == EINVAL);
	name_write(world.root, 1, "", "file", 4);
	name_path(path, sizeof(path), world.root, 1, "");
	options.directory = path;
	options.boot = BOOT_ONE;
	CHECK(rf_edits_open(&options, &edits) == ENOTDIR);
	world_close(&world);
}

/* A flush of the bytes that fails says so and changes nothing: the record stays OPEN and the bytes are kept. */
static void
test_sync_failure(
	int error)
{
	struct world world;
	struct rf_edit *edit;
	struct rf_edit *left;
	int descriptor;
	int result;

	world_new(&world, "sync");
	edit = edit_taken(&world, "a");
	CHECK(rf_edits_descriptor(world.edits, edit, &descriptor) == 0);
	fault_arm(FAULT_FAIL, CALL_FSYNC, 1, error);
	result = rf_edits_sync(descriptor);
	CHECK(fault_hit == 1 && result == error);
	fault_disarm();
	close(descriptor);
	CHECK(record_says(world.edit, edit->number, "open"));
	world_again(&world, BOOT_ONE);
	left = rf_edits_left(world.edits);
	CHECK(left != NULL && left->phase == RF_EDIT_OPEN && edit_has(&world, left, SIZE, SEED_A));
	world_close(&world);
}

/* A directory of the changes made now is flushed into its parent, and a failure of that is the open's failure. */
static void
test_new_directory(void)
{
	struct world world;
	struct rf_edits_options options;
	struct rf_edits *edits;
	char path[1200];

	world_new(&world, "parent");
	snprintf(path, sizeof(path), "%s/srv/fresh", world.root);
	memset(&options, 0, sizeof(options));
	options.directory = path;
	options.boot = BOOT_ONE;
	options.cache = world.store;
	fault_arm(FAULT_FAIL, CALL_FSYNC, 1, EIO);
	CHECK(rf_edits_open(&options, &edits) == EIO);
	CHECK(fault_hit == 1 && fault_directory == 1);
	fault_disarm();

	/* The directory is there now: nothing is flushed into its parent, and a flush that fails in it is not the open's. */
	fault_arm(FAULT_FAIL, CALL_FSYNC, 1, EIO);
	CHECK(rf_edits_open(&options, &edits) == 0);
	fault_disarm();
	rf_edits_close(edits);
	world_close(&world);
}

/*
 * A file opened with truncation while its change is being sent has two changes:
 * both are kept, the older first.  A truncating open that nobody used ends with
 * NULL and leaves the older one as it was.
 */
static void
test_two_of_one_path(void)
{
	struct world world;
	struct rf_edit *older;
	struct rf_edit *newer;
	struct rf_edit *left;
	struct rf_version seen;
	int descriptor;

	world_new(&world, "two");
	older = edit_written(&world, "same");
	older->sending = 1;
	CHECK(rf_edits_save(world.edits, older) == 0);
	seen = version_of(SIZE, 1000);
	CHECK(rf_edits_make(world.edits, "same", &seen, &newer, &descriptor) == 0);
	close(descriptor);
	CHECK(newer->number > older->number);
	world_again(&world, BOOT_ONE);
	CHECK(left_count(world.edits) == 2U && unsent(&world) == 2U);
	left = rf_edits_left(world.edits);
	CHECK(left != NULL && left->sending == 1 && left->phase == RF_EDIT_CLOSED && edit_has(&world, left, SIZE, SEED_B));
	CHECK(left != NULL && left->next != NULL && left->next->truncated == 1 && strcmp(left->next->path, "same") == 0);

	/* Ending the unused truncating one keeps the older. */
	if (left != NULL && left->next != NULL)
		CHECK(rf_edits_end(world.edits, left->next, NULL) == 0);
	world_again(&world, BOOT_ONE);
	left = rf_edits_left(world.edits);
	CHECK(left_count(world.edits) == 1U && left != NULL && edit_has(&world, left, SIZE, SEED_B));
	world_close(&world);
}

/* Takes, saves and ends changes of its own. */
static void *
thread_run(
	void *argument)
{
	struct thread_work *work;
	struct rf_copy *copy;
	struct rf_edit *edit;
	struct rf_version version;
	char path[32];
	unsigned round;

	work = argument;
	version = version_of(SIZE, 2000);
	for (round = 0; round < 20U; round++) {
		snprintf(path, sizeof(path), "t%u/%u", work->index, round);
		copy = copy_taken(work->world, path, SIZE, SEED_A);
		CHECK(rf_edits_take(work->world->edits, copy, &edit) == 0);
		rf_copy_free(copy);
		edit->phase = RF_EDIT_CLOSED;
		CHECK(rf_edits_save(work->world->edits, edit) == 0);
		CHECK(rf_edits_end(work->world->edits, edit, round % 2U == 0 ? &version : NULL) == 0);
	}
	return NULL;
}

/* Threads that work on different changes of one directory. */
static void
test_threads(void)
{
	struct world world;
	struct thread_work work[4];
	pthread_t threads[4];
	unsigned index;

	world_new(&world, "threads");
	for (index = 0; index < 4U; index++) {
		work[index].world = &world;
		work[index].index = index;
		CHECK(pthread_create(&threads[index], NULL, thread_run, &work[index]) == 0);
	}
	for (index = 0; index < 4U; index++)
		pthread_join(threads[index], NULL);
	CHECK(names_in(world.edit) == 0);
	world_close(&world);
}
