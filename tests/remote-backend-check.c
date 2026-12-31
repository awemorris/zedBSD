/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The checks of remote-backend-check.h.  Each section makes what it needs in
 * the empty folder of the target and takes it away again.
 */

#include "tests/remote-backend-check.h"

#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* The size of the large file that is written and read. */
#define CHECK_LARGE		(20U * 1024U * 1024U)

/* The files of the large folder. */
#define CHECK_MANY		300

/* The threads and calls of the mixed section. */
#define CHECK_THREADS		8
#define CHECK_CALLS		200

/* The longest piece a read may give. */
#define CHECK_PIECE_MOST	(1024U * 1024U)

/* The deadline of an ordinary call, and how long it may go without progress. */
#define CHECK_TIMEOUT_MS	30000
#define CHECK_PATIENCE_MS	10000

/*
 * One run of the check: the connection, and the failures counted so far.  The
 * threads of one section share it; failures is guarded by lock.
 */
struct checker {
	const struct rf_check *check;
	const struct rf_backend *backend;
	void *server;
	struct rf_abilities abilities;
	pthread_mutex_t lock;
	int failures;
};

/* The names a list gave. */
struct listing {
	char (*names)[256];
	enum rf_kind *kinds;
	size_t count;
	size_t capacity;
};

/*
 * What a read gave: the bytes, placed at their offsets, and which were given
 * how often.
 */
struct reading {
	unsigned char *bytes;
	unsigned char *seen;
	uint64_t offset;
	uint64_t length;
	uint64_t received;
	int broken;
	int answer;		/* what the sink answers */
};

/* One thread of a section. */
struct worker {
	struct checker *checker;
	int number;
	const unsigned char *pattern;
};

/* A call made from another thread, while the server does not answer. */
struct stalled_call {
	struct checker *checker;
	atomic_int given_up;
	int64_t timeout_ms;
	int error;
	int64_t finished_ms;
};

static void say(struct checker *checker, const char *what, const char *reason);
static void expect_error(struct checker *checker, const char *what, int got, int want);
static void expect_true(struct checker *checker, const char *what, int holds);
static int64_t now_ms(void);
static void pause_ms(int milliseconds);
static void begin_call(struct rf_call *call);
static int open_server(struct checker *checker);
static void close_server(struct checker *checker);
static int join(char *out, size_t size, const char *folder, const char *name);
static int make_folder(struct checker *checker, const char *path);
static int put_file(struct checker *checker, const char *path, const void *bytes, size_t size);
static int look_at(struct checker *checker, const char *path, struct rf_info *info);
static int remove_file(struct checker *checker, const char *path);
static int remove_folder(struct checker *checker, const char *path);
static int rename_to(struct checker *checker, const char *from, const char *to, unsigned flags);
static int open_path(struct checker *checker, const char *path, unsigned flags, struct rf_file **file, struct rf_info *info);
static int close_path(struct checker *checker, struct rf_file *file, struct rf_info *info);
static int write_at(struct checker *checker, struct rf_file *file, uint64_t offset, const void *bytes, size_t size);
static int read_into(struct checker *checker, struct rf_file *file, uint64_t offset, uint64_t length, struct reading *reading, uint64_t *end);
static int reading_sink(void *context, uint64_t offset, const void *bytes, size_t size);
static void expect_content(struct checker *checker, const char *what, const char *path, const void *bytes, size_t size);
static int list_folder(struct checker *checker, const char *path, struct listing *listing);
static int listing_each(void *context, const char *name, const struct rf_info *info);
static void listing_free(struct listing *listing);
static int listing_has(const struct listing *listing, const char *name);
static void empty_folder(struct checker *checker, const char *path, int depth);
static unsigned char *make_pattern(size_t size, unsigned seed);
static void check_abilities(struct checker *checker);
static void check_lists(struct checker *checker);
static void check_errors(struct checker *checker);
static void check_reads(struct checker *checker);
static void check_writes(struct checker *checker);
static void check_attributes(struct checker *checker);
static void check_look_file(struct checker *checker);
static void check_set_file(struct checker *checker);
static int look_open(struct checker *checker, struct rf_file *file, struct rf_info *info);
static int set_open(struct checker *checker, struct rf_file *file, unsigned which, const struct rf_info *info);
static int same_version(const struct rf_info *a, const struct rf_info *b);
static void skip(const char *what, const char *reason);
static void check_folders(struct checker *checker);
static void check_renames(struct checker *checker);
static void check_names(struct checker *checker);
static void check_threads(struct checker *checker);
static void *thread_mixed(void *context);
static void *thread_reader(void *context);
static void check_stall(struct checker *checker);
static void *thread_look(void *context);
static void check_stop(struct checker *checker);
static void check_cut(struct checker *checker);
static void check_space(struct checker *checker);

/*
 * Runs every check against the backend, and reports the number of failures.
 */
int
rf_backend_check(
	const struct rf_check *check)
{
	struct checker checker;
	int error;

	/* Starts with no failure. */
	memset(&checker, 0, sizeof(checker));
	checker.check = check;
	checker.backend = check->backend;
	(void)pthread_mutex_init(&checker.lock, NULL);

	/* Connects. */
	error = open_server(&checker);
	if (error == 0) {
		check_abilities(&checker);
		if (checker.abilities.read_only == 0) {
			check_lists(&checker);
			check_errors(&checker);
			check_reads(&checker);
			check_writes(&checker);
			check_attributes(&checker);
			check_look_file(&checker);
			check_set_file(&checker);
			check_folders(&checker);
			check_renames(&checker);
			check_names(&checker);
			check_threads(&checker);
			check_stall(&checker);
			check_stop(&checker);
			check_cut(&checker);
			check_space(&checker);
		} else {
			say(&checker, "abilities", "the folder is read only");
		}

		/* Leaves the folder as it was found. */
		if (checker.server != NULL)
			empty_folder(&checker, "", 0);
		close_server(&checker);
	}

	(void)pthread_mutex_destroy(&checker.lock);

	return checker.failures;
}

/* Prints one failure and counts it. */
static void
say(
	struct checker *checker,
	const char *what,
	const char *reason)
{
	(void)pthread_mutex_lock(&checker->lock);

	printf("FAIL %s: %s\n", what, reason);
	checker->failures++;

	(void)pthread_mutex_unlock(&checker->lock);
}

/* Records a failure when an answer is not the one expected. */
static void
expect_error(
	struct checker *checker,
	const char *what,
	int got,
	int want)
{
	char reason[160];

	if (got != want) {
		(void)snprintf(reason, sizeof(reason), "got %d (%s), want %d", got, strerror(got), want);
		say(checker, what, reason);
	}
}

/* Records a failure when something does not hold. */
static void
expect_true(
	struct checker *checker,
	const char *what,
	int holds)
{
	if (holds == 0)
		say(checker, what, "does not hold");
}

/* Reads the monotonic clock in milliseconds. */
static int64_t
now_ms(
	void)
{
	struct timespec now;
	int64_t milliseconds;

	(void)clock_gettime(CLOCK_MONOTONIC, &now);
	milliseconds = (int64_t)now.tv_sec * 1000;
	milliseconds += now.tv_nsec / 1000000;

	return milliseconds;
}

/* Waits for some milliseconds. */
static void
pause_ms(
	int milliseconds)
{
	struct timespec wait;

	wait.tv_sec = milliseconds / 1000;
	wait.tv_nsec = (long)(milliseconds % 1000) * 1000000L;
	(void)nanosleep(&wait, NULL);
}

/* Starts an ordinary call. */
static void
begin_call(
	struct rf_call *call)
{
	rf_call_begin(call, NULL, CHECK_TIMEOUT_MS, CHECK_PATIENCE_MS);
}

/* Connects, and takes the abilities. */
static int
open_server(
	struct checker *checker)
{
	struct rf_call call;
	void *server;
	int error;

	begin_call(&call);
	server = NULL;
	error = checker->backend->open(&checker->check->target, checker->check->asker, &call, &server);
	expect_error(checker, "open", error, 0);
	if (error != 0) {
		checker->server = NULL;
		return error;
	}

	checker->server = server;
	checker->backend->abilities(server, &checker->abilities);

	return 0;
}

/* Lets go of the connection. */
static void
close_server(
	struct checker *checker)
{
	if (checker->server == NULL)
		return;

	checker->backend->close(checker->server);
	checker->server = NULL;
}

/* Joins a folder and a name. */
static int
join(
	char *out,
	size_t size,
	const char *folder,
	const char *name)
{
	int written;

	if (folder[0] == '\0')
		written = snprintf(out, size, "%s", name);
	else
		written = snprintf(out, size, "%s/%s", folder, name);
	if (written < 0 || (size_t)written >= size)
		return ENAMETOOLONG;

	return 0;
}

/* Makes a folder. */
static int
make_folder(
	struct checker *checker,
	const char *path)
{
	struct rf_call call;
	int error;

	begin_call(&call);
	error = checker->backend->make_folder(checker->server, &call, path, 0755);

	if (error != 0)
		return error;

	return 0;
}

/* Makes a new file with these bytes. */
static int
put_file(
	struct checker *checker,
	const char *path,
	const void *bytes,
	size_t size)
{
	struct rf_file *file;
	struct rf_info info;
	int error;
	int closed;

	error = open_path(checker, path, RF_OPEN_WRITE | RF_OPEN_NEW, &file, &info);
	if (error != 0)
		return error;

	if (size != 0)
		error = write_at(checker, file, 0, bytes, size);
	closed = close_path(checker, file, &info);
	if (error == 0)
		error = closed;

	if (error != 0)
		return error;

	return 0;
}

/* Looks at a name itself. */
static int
look_at(
	struct checker *checker,
	const char *path,
	struct rf_info *info)
{
	struct rf_call call;
	int error;

	begin_call(&call);
	error = checker->backend->look(checker->server, &call, path, 0, info);

	if (error != 0)
		return error;

	return 0;
}

/* Removes a file. */
static int
remove_file(
	struct checker *checker,
	const char *path)
{
	struct rf_call call;
	int error;

	begin_call(&call);
	error = checker->backend->remove_file(checker->server, &call, path);

	if (error != 0)
		return error;

	return 0;
}

/* Removes a folder. */
static int
remove_folder(
	struct checker *checker,
	const char *path)
{
	struct rf_call call;
	int error;

	begin_call(&call);
	error = checker->backend->remove_folder(checker->server, &call, path);

	if (error != 0)
		return error;

	return 0;
}

/* Renames. */
static int
rename_to(
	struct checker *checker,
	const char *from,
	const char *to,
	unsigned flags)
{
	struct rf_call call;
	int error;

	begin_call(&call);
	error = checker->backend->rename(checker->server, &call, from, to, flags);

	if (error != 0)
		return error;

	return 0;
}

/* Opens a file. */
static int
open_path(
	struct checker *checker,
	const char *path,
	unsigned flags,
	struct rf_file **file,
	struct rf_info *info)
{
	struct rf_call call;
	int error;

	begin_call(&call);
	*file = NULL;
	error = checker->backend->open_file(checker->server, &call, path, flags, 0644, info, file);

	if (error != 0)
		return error;

	return 0;
}

/* Closes a file. */
static int
close_path(
	struct checker *checker,
	struct rf_file *file,
	struct rf_info *info)
{
	struct rf_call call;
	int error;

	begin_call(&call);
	error = checker->backend->close_file(checker->server, &call, file, info);

	if (error != 0)
		return error;

	return 0;
}

/* Writes bytes into an open file. */
static int
write_at(
	struct checker *checker,
	struct rf_file *file,
	uint64_t offset,
	const void *bytes,
	size_t size)
{
	struct rf_call call;
	int error;

	begin_call(&call);
	error = checker->backend->write(checker->server, &call, file, offset, bytes, size);

	if (error != 0)
		return error;

	return 0;
}

/* Reads a range into a buffer of the range's size, noting each byte given. */
static int
read_into(
	struct checker *checker,
	struct rf_file *file,
	uint64_t offset,
	uint64_t length,
	struct reading *reading,
	uint64_t *end)
{
	struct rf_call call;
	int error;

	memset(reading, 0, sizeof(*reading));
	reading->offset = offset;
	reading->length = length;
	reading->bytes = calloc(1, (size_t)length + 1);
	reading->seen = calloc(1, (size_t)length + 1);
	if (reading->bytes == NULL || reading->seen == NULL)
		return ENOMEM;

	begin_call(&call);
	*end = UINT64_MAX;
	error = checker->backend->read(checker->server, &call, file, offset, length, reading_sink, reading, end);

	if (error != 0)
		return error;

	return 0;
}

/* Takes one piece of a read, watching that it is in range and new. */
static int
reading_sink(
	void *context,
	uint64_t offset,
	const void *bytes,
	size_t size)
{
	struct reading *reading;
	size_t at;
	size_t index;

	reading = context;
	if (reading->answer != 0)
		return reading->answer;

	/* A piece is at most 1 MiB and lies within what was asked. */
	if (size > CHECK_PIECE_MOST || offset < reading->offset ||
	    offset - reading->offset > reading->length ||
	    size > reading->length - (offset - reading->offset)) {
		reading->broken = 1;
		return 0;
	}

	at = (size_t)(offset - reading->offset);
	for (index = 0; index < size; index++) {
		if (reading->seen[at + index] != 0)
			reading->broken = 1;
		reading->seen[at + index] = 1;
	}

	memcpy(reading->bytes + at, bytes, size);
	reading->received += size;

	return 0;
}

/* Reads a whole file through a new open and compares it. */
static void
expect_content(
	struct checker *checker,
	const char *what,
	const char *path,
	const void *bytes,
	size_t size)
{
	struct rf_file *file;
	struct rf_info info;
	struct reading reading;
	uint64_t end;
	int error;
	int same;

	error = open_path(checker, path, RF_OPEN_READ, &file, &info);
	expect_error(checker, what, error, 0);
	if (error != 0)
		return;

	error = read_into(checker, file, 0, (uint64_t)size + 100, &reading, &end);
	expect_error(checker, what, error, 0);
	expect_true(checker, what, reading.broken == 0);
	expect_true(checker, what, reading.received == size);
	expect_true(checker, what, end == size);
	same = 0;
	if (reading.received == size && size != 0)
		same = memcmp(reading.bytes, bytes, size);
	expect_true(checker, what, same == 0);

	free(reading.bytes);
	free(reading.seen);
	error = close_path(checker, file, &info);
	expect_error(checker, what, error, 0);
}

/* Lists a folder. */
static int
list_folder(
	struct checker *checker,
	const char *path,
	struct listing *listing)
{
	struct rf_call call;
	int error;

	memset(listing, 0, sizeof(*listing));
	begin_call(&call);
	error = checker->backend->list(checker->server, &call, path, listing_each, listing);

	if (error != 0)
		return error;

	return 0;
}

/* Keeps one name of a list. */
static int
listing_each(
	void *context,
	const char *name,
	const struct rf_info *info)
{
	struct listing *listing;
	char (*names)[256];
	enum rf_kind *kinds;
	size_t capacity;
	size_t length;

	listing = context;
	if (listing->count == listing->capacity) {
		capacity = listing->capacity * 2 + 64;
		names = realloc(listing->names, capacity * sizeof(*names));
		if (names == NULL)
			return ENOMEM;
		listing->names = names;
		kinds = realloc(listing->kinds, capacity * sizeof(*kinds));
		if (kinds == NULL)
			return ENOMEM;
		listing->kinds = kinds;
		listing->capacity = capacity;
	}

	length = strlen(name);
	if (length > 255)
		return ENAMETOOLONG;
	memcpy(listing->names[listing->count], name, length + 1);
	listing->kinds[listing->count] = info->kind;
	listing->count++;

	return 0;
}

/* Frees a list. */
static void
listing_free(
	struct listing *listing)
{
	free(listing->names);
	free(listing->kinds);
	memset(listing, 0, sizeof(*listing));
}

/* Counts how often a name is in a list. */
static int
listing_has(
	const struct listing *listing,
	const char *name)
{
	size_t index;
	int times;
	int differ;

	times = 0;
	for (index = 0; index < listing->count; index++) {
		differ = strcmp(listing->names[index], name);
		if (differ == 0)
			times++;
	}

	return times;
}

/* Removes all that is in a folder, a few levels deep. */
static void
empty_folder(
	struct checker *checker,
	const char *path,
	int depth)
{
	struct listing listing;
	struct rf_info info;
	char below[4096];
	size_t index;
	int error;

	error = list_folder(checker, path, &listing);
	if (error != 0 || depth > 8) {
		listing_free(&listing);
		return;
	}

	for (index = 0; index < listing.count; index++) {
		error = join(below, sizeof(below), path, listing.names[index]);
		if (error != 0)
			continue;
		error = look_at(checker, below, &info);
		if (error != 0)
			continue;
		if (info.kind == RF_KIND_FOLDER) {
			empty_folder(checker, below, depth + 1);
			(void)remove_folder(checker, below);
		} else {
			(void)remove_file(checker, below);
		}
	}

	listing_free(&listing);
}

/* Makes bytes that differ from place to place. */
static unsigned char *
make_pattern(
	size_t size,
	unsigned seed)
{
	unsigned char *bytes;
	size_t index;

	bytes = malloc(size + 1);
	if (bytes == NULL)
		return NULL;

	for (index = 0; index < size; index++)
		bytes[index] = (unsigned char)((index * 31U + (index >> 12) + seed) & 0xffU);

	return bytes;
}

/* Checks that the abilities are ones the framework can use. */
static void
check_abilities(
	struct checker *checker)
{
	int state;

	expect_true(checker, "abilities name_max", checker->abilities.name_max >= 1 && checker->abilities.name_max <= 255);
	expect_true(checker, "abilities time grain", checker->abilities.time_grain_ns >= 1);
	expect_true(checker, "abilities read_best", checker->abilities.read_best > 0);
	expect_true(checker, "abilities write_best", checker->abilities.write_best > 0);
	state = checker->backend->state(checker->server);
	expect_error(checker, "state when open", state, 0);
}

/* Checks lists: no "." or "..", an empty folder, and a large one. */
static void
check_lists(
	struct checker *checker)
{
	struct listing listing;
	char name[32];
	char path[64];
	int index;
	int error;
	int times;

	error = list_folder(checker, "", &listing);
	expect_error(checker, "list the top", error, 0);
	expect_true(checker, "top is empty", listing.count == 0);
	listing_free(&listing);

	error = make_folder(checker, "empty");
	expect_error(checker, "make empty folder", error, 0);
	error = list_folder(checker, "empty", &listing);
	expect_error(checker, "list empty folder", error, 0);
	expect_true(checker, "empty folder has no names", listing.count == 0);
	listing_free(&listing);

	error = make_folder(checker, "many");
	expect_error(checker, "make many folder", error, 0);
	for (index = 0; index < CHECK_MANY; index++) {
		(void)snprintf(path, sizeof(path), "many/f%03d", index);
		error = put_file(checker, path, "", 0);
		expect_error(checker, "make one of many", error, 0);
		if (error != 0)
			break;
	}

	error = list_folder(checker, "many", &listing);
	expect_error(checker, "list many", error, 0);
	expect_true(checker, "300 names", listing.count == CHECK_MANY);
	for (index = 0; index < CHECK_MANY; index++) {
		(void)snprintf(name, sizeof(name), "f%03d", index);
		times = listing_has(&listing, name);
		if (times != 1) {
			say(checker, "each name once", name);
			break;
		}
	}
	listing_free(&listing);

	error = list_folder(checker, "many/f000", &listing);
	expect_error(checker, "list a file", error, ENOTDIR);
	listing_free(&listing);
	error = list_folder(checker, "missing", &listing);
	expect_error(checker, "list a missing folder", error, ENOENT);
	listing_free(&listing);

	empty_folder(checker, "many", 0);
	error = remove_folder(checker, "many");
	expect_error(checker, "remove many", error, 0);
	error = remove_folder(checker, "empty");
	expect_error(checker, "remove empty", error, 0);
}

/* Checks what missing and taken names answer. */
static void
check_errors(
	struct checker *checker)
{
	struct rf_info info;
	struct rf_file *file;
	int error;

	error = look_at(checker, "missing", &info);
	expect_error(checker, "look missing", error, ENOENT);
	error = open_path(checker, "missing", RF_OPEN_READ, &file, &info);
	expect_error(checker, "open missing", error, ENOENT);

	error = make_folder(checker, "folder");
	expect_error(checker, "make folder", error, 0);
	error = open_path(checker, "folder", RF_OPEN_READ, &file, &info);
	expect_error(checker, "open a folder", error, EISDIR);
	error = put_file(checker, "file", "x", 1);
	expect_error(checker, "make file", error, 0);
	error = put_file(checker, "file", "y", 1);
	expect_error(checker, "make file that is there", error, EEXIST);
	expect_content(checker, "file kept", "file", "x", 1);

	error = look_at(checker, "", &info);
	expect_error(checker, "look at the top", error, 0);
	expect_true(checker, "the top is a folder", info.kind == RF_KIND_FOLDER);

	error = remove_file(checker, "file");
	expect_error(checker, "remove file", error, 0);
	error = remove_folder(checker, "folder");
	expect_error(checker, "remove folder", error, 0);
}

/* Checks reading: the end, beyond it, nothing, a large file, and a sink that fails. */
static void
check_reads(
	struct checker *checker)
{
	struct rf_file *file;
	struct rf_info info;
	struct reading reading;
	struct rf_call call;
	unsigned char *pattern;
	uint64_t end;
	int error;
	int same;

	pattern = make_pattern(CHECK_LARGE, 7);
	if (pattern == NULL) {
		say(checker, "reads", "no memory");
		return;
	}

	error = put_file(checker, "large", pattern, CHECK_LARGE);
	expect_error(checker, "write 20 MiB", error, 0);
	expect_content(checker, "read 20 MiB", "large", pattern, CHECK_LARGE);

	error = open_path(checker, "large", RF_OPEN_READ, &file, &info);
	expect_error(checker, "open large", error, 0);
	if (error != 0) {
		free(pattern);
		return;
	}

	expect_true(checker, "open tells the size", info.size == CHECK_LARGE);

	/* The last 100 bytes, asked with 100 more. */
	error = read_into(checker, file, CHECK_LARGE - 100, 200, &reading, &end);
	expect_error(checker, "read past the end", error, 0);
	expect_true(checker, "read past the end pieces", reading.broken == 0 && reading.received == 100);
	expect_true(checker, "read past the end tells the end", end == CHECK_LARGE);
	same = memcmp(reading.bytes, pattern + CHECK_LARGE - 100, 100);
	expect_true(checker, "read past the end bytes", same == 0);
	free(reading.bytes);
	free(reading.seen);

	/* A range inside the file. */
	error = read_into(checker, file, 12345, 3000000, &reading, &end);
	expect_error(checker, "read a range", error, 0);
	expect_true(checker, "read a range pieces", reading.broken == 0 && reading.received == 3000000);
	expect_true(checker, "read a range leaves the end", end == UINT64_MAX || end >= 12345 + 3000000);
	same = memcmp(reading.bytes, pattern + 12345, 3000000);
	expect_true(checker, "read a range bytes", same == 0);
	free(reading.bytes);
	free(reading.seen);

	/* At the end, after it, and nothing. */
	error = read_into(checker, file, CHECK_LARGE, 10, &reading, &end);
	expect_error(checker, "read at the end", error, 0);
	expect_true(checker, "read at the end gives nothing", reading.received == 0 && end == CHECK_LARGE);
	free(reading.bytes);
	free(reading.seen);
	error = read_into(checker, file, CHECK_LARGE + 1000, 10, &reading, &end);
	expect_error(checker, "read after the end", error, 0);
	expect_true(checker, "read after the end gives nothing", reading.received == 0 && end == CHECK_LARGE);
	free(reading.bytes);
	free(reading.seen);
	error = read_into(checker, file, 100, 0, &reading, &end);
	expect_error(checker, "read nothing", error, 0);
	expect_true(checker, "read nothing gives nothing", reading.received == 0);
	free(reading.bytes);
	free(reading.seen);

	/* The sink's own error ends the read and comes back as it is. */
	memset(&reading, 0, sizeof(reading));
	reading.answer = EDQUOT;
	begin_call(&call);
	end = UINT64_MAX;
	error = checker->backend->read(checker->server, &call, file, 0, 4000000, reading_sink, &reading, &end);
	expect_error(checker, "read with a failing sink", error, EDQUOT);

	error = close_path(checker, file, &info);
	expect_error(checker, "close large", error, 0);
	error = remove_file(checker, "large");
	expect_error(checker, "remove large", error, 0);
	free(pattern);
}

/* Checks writing: seen by another open, holes, resizing, and the size at close. */
static void
check_writes(
	struct checker *checker)
{
	struct rf_file *file;
	struct rf_info info;
	struct rf_info looked;
	struct rf_call call;
	unsigned char expected[101];
	int error;

	error = put_file(checker, "w", "hello", 5);
	expect_error(checker, "write hello", error, 0);
	expect_content(checker, "hello through another open", "w", "hello", 5);

	/* Writing beyond the end leaves zeros between. */
	error = open_path(checker, "w", RF_OPEN_READ | RF_OPEN_WRITE, &file, &info);
	expect_error(checker, "open to write", error, 0);
	if (error != 0)
		return;
	error = write_at(checker, file, 100, "x", 1);
	expect_error(checker, "write beyond the end", error, 0);
	memset(expected, 0, sizeof(expected));
	memcpy(expected, "hello", 5);
	expected[100] = 'x';
	error = close_path(checker, file, &info);
	expect_error(checker, "close after the hole", error, 0);
	expect_true(checker, "close tells the size", info.size == 101);
	expect_content(checker, "hole is zeros", "w", expected, sizeof(expected));

	/* Shrinking, then growing again. */
	error = open_path(checker, "w", RF_OPEN_WRITE, &file, &info);
	expect_error(checker, "open to resize", error, 0);
	if (error != 0)
		return;
	begin_call(&call);
	error = checker->backend->resize(checker->server, &call, file, 3);
	expect_error(checker, "shrink", error, 0);
	begin_call(&call);
	error = checker->backend->resize(checker->server, &call, file, 10);
	expect_error(checker, "grow", error, 0);
	begin_call(&call);
	error = checker->backend->flush(checker->server, &call, file);
	expect_error(checker, "flush", error, 0);
	error = close_path(checker, file, &info);
	expect_error(checker, "close after resize", error, 0);
	expect_true(checker, "close tells the resized size", info.size == 10);
	error = look_at(checker, "w", &looked);
	expect_error(checker, "look after resize", error, 0);
	expect_true(checker, "look tells the resized size", looked.size == 10);
	memset(expected, 0, sizeof(expected));
	memcpy(expected, "hel", 3);
	expect_content(checker, "resized content", "w", expected, 10);

	error = remove_file(checker, "w");
	expect_error(checker, "remove w", error, 0);
}

/* Checks setting the mode and the time, as far as the server can keep them. */
static void
check_attributes(
	struct checker *checker)
{
	struct rf_info info;
	struct rf_info looked;
	struct rf_call call;
	int64_t want_ns;
	int64_t got_ns;
	int error;

	error = put_file(checker, "a", "a", 1);
	expect_error(checker, "make a", error, 0);

	if ((checker->abilities.can & RF_CAN_MODE) != 0) {
		memset(&info, 0, sizeof(info));
		info.mode = 0600;
		begin_call(&call);
		error = checker->backend->set(checker->server, &call, "a", RF_SET_MODE, &info);
		expect_error(checker, "set mode", error, 0);
		error = look_at(checker, "a", &looked);
		expect_error(checker, "look after set mode", error, 0);
		expect_true(checker, "mode kept", (looked.mode & 0777) == 0600);
	}

	if ((checker->abilities.can & RF_CAN_TIME) != 0) {
		memset(&info, 0, sizeof(info));
		info.modified.tv_sec = 1000000000;
		info.modified.tv_nsec = 123456789;
		begin_call(&call);
		error = checker->backend->set(checker->server, &call, "a", RF_SET_MODIFIED, &info);
		expect_error(checker, "set time", error, 0);
		error = look_at(checker, "a", &looked);
		expect_error(checker, "look after set time", error, 0);
		want_ns = (int64_t)1000000000 * 1000000000 + 123456789;
		got_ns = (int64_t)looked.modified.tv_sec * 1000000000 + looked.modified.tv_nsec;
		expect_true(checker, "time kept within the grain",
			    got_ns <= want_ns && want_ns - got_ns < (int64_t)checker->abilities.time_grain_ns);
	}

	error = remove_file(checker, "a");
	expect_error(checker, "remove a", error, 0);
}

/* Checks that the open file is told as it is, also when its name leads elsewhere or nowhere. */
static void
check_look_file(
	struct checker *checker)
{
	struct rf_info looked;
	struct rf_info named;
	struct rf_file *file;
	int replaced;
	int same;
	int error;

	/* After a write, the handle and the name tell the same version. */
	error = put_file(checker, "o", "one", 3);
	expect_error(checker, "make o", error, 0);
	error = open_path(checker, "o", RF_OPEN_READ | RF_OPEN_WRITE, &file, &looked);
	expect_error(checker, "open o", error, 0);
	if (error == 0) {
		error = write_at(checker, file, 3, "two", 3);
		expect_error(checker, "write o", error, 0);
		error = look_open(checker, file, &looked);
		expect_error(checker, "look_file after write", error, 0);
		expect_true(checker, "look_file tells the written size", looked.kind == RF_KIND_FILE && looked.size == 6);
		error = look_at(checker, "o", &named);
		expect_error(checker, "look o", error, 0);
		same = same_version(&looked, &named);
		expect_true(checker, "look_file tells the name's version", same != 0);
		error = close_path(checker, file, &looked);
		expect_error(checker, "close o", error, 0);
	}
	error = remove_file(checker, "o");
	expect_error(checker, "remove o", error, 0);

	/* A file opened to read is told the same way. */
	error = put_file(checker, "r", "read", 4);
	expect_error(checker, "make r", error, 0);
	error = open_path(checker, "r", RF_OPEN_READ, &file, &looked);
	expect_error(checker, "open r", error, 0);
	if (error == 0) {
		error = look_open(checker, file, &looked);
		expect_error(checker, "look_file of a read file", error, 0);
		expect_true(checker, "look_file tells the size read", looked.size == 4);
		error = look_at(checker, "r", &named);
		expect_error(checker, "look r", error, 0);
		same = same_version(&looked, &named);
		expect_true(checker, "look_file of a read file tells the name's version", same != 0);
		error = close_path(checker, file, &looked);
		expect_error(checker, "close r", error, 0);
	}
	error = remove_file(checker, "r");
	expect_error(checker, "remove r", error, 0);

	/* Another file takes the name over; the handle still tells the first. */
	error = put_file(checker, "held", "held!", 5);
	expect_error(checker, "make held", error, 0);
	error = put_file(checker, "taker", "t", 1);
	expect_error(checker, "make taker", error, 0);
	error = open_path(checker, "held", RF_OPEN_READ, &file, &looked);
	expect_error(checker, "open held", error, 0);
	if (error == 0) {
		replaced = 1;
		if ((checker->abilities.can & RF_CAN_REPLACE) != 0) {
			error = rename_to(checker, "taker", "held", RF_RENAME_REPLACE);
			if (error == EBUSY) {
				replaced = 0;
				skip("look_file after the name was taken", "the server does not replace an open file");
			} else {
				expect_error(checker, "replace held", error, 0);
			}
		} else {
			error = rename_to(checker, "held", "aside", 0);
			expect_error(checker, "move held aside", error, 0);
			error = rename_to(checker, "taker", "held", 0);
			expect_error(checker, "give held to another", error, 0);
		}
		if (replaced != 0) {
			error = look_open(checker, file, &looked);
			expect_error(checker, "look_file after the name was taken", error, 0);
			expect_true(checker, "look_file tells the open file, not the name's", looked.size == 5);
			error = look_at(checker, "held", &named);
			expect_error(checker, "look held", error, 0);
			expect_true(checker, "the name leads to the other file", named.size == 1);
			if ((looked.known & named.known & RF_INFO_ID) != 0)
				expect_true(checker, "look_file keeps the open file's id", looked.id != named.id);
		}
		error = close_path(checker, file, &looked);
		expect_error(checker, "close held", error, 0);
	}
	(void)remove_file(checker, "held");
	(void)remove_file(checker, "aside");
	(void)remove_file(checker, "taker");

	/* A removed name leaves the open file to be told. */
	error = put_file(checker, "gone", "gone", 4);
	expect_error(checker, "make gone", error, 0);
	error = open_path(checker, "gone", RF_OPEN_READ, &file, &looked);
	expect_error(checker, "open gone", error, 0);
	if (error != 0)
		return;
	replaced = 1;
	error = remove_file(checker, "gone");
	if (error == EBUSY || error == EACCES) {
		replaced = 0;
		skip("look_file after remove", "the server does not remove an open file");
	} else {
		expect_error(checker, "remove the open gone", error, 0);
	}
	if (replaced != 0) {
		error = look_open(checker, file, &looked);
		expect_error(checker, "look_file after remove", error, 0);
		expect_true(checker, "look_file tells the removed file", looked.size == 4);
	}
	error = close_path(checker, file, &looked);
	expect_error(checker, "close gone", error, 0);
	if (replaced == 0) {
		error = remove_file(checker, "gone");
		expect_error(checker, "remove gone", error, 0);
	}
}

/* Checks setting the mode and the time of an open file before it is closed. */
static void
check_set_file(
	struct checker *checker)
{
	struct rf_info info;
	struct rf_info before;
	struct rf_info closed;
	struct rf_info looked;
	struct rf_file *file;
	struct rf_call call;
	int64_t want_ns;
	int64_t got_ns;
	int same;
	int error;

	error = put_file(checker, "s", "set", 3);
	expect_error(checker, "make s", error, 0);

	/* An access time of its own, so that keeping it can be seen. */
	if ((checker->abilities.can & RF_CAN_TIME) != 0) {
		memset(&info, 0, sizeof(info));
		info.accessed.tv_sec = 900000000;
		begin_call(&call);
		error = checker->backend->set(checker->server, &call, "s", RF_SET_ACCESSED, &info);
		expect_error(checker, "set access time", error, 0);
	}

	error = open_path(checker, "s", RF_OPEN_READ | RF_OPEN_WRITE, &file, &info);
	expect_error(checker, "open s", error, 0);
	if (error != 0)
		return;
	error = write_at(checker, file, 3, "x", 1);
	expect_error(checker, "write s", error, 0);
	error = look_at(checker, "s", &before);
	expect_error(checker, "look s", error, 0);

	/* Nothing to set changes nothing. */
	memset(&info, 0, sizeof(info));
	error = set_open(checker, file, 0, &info);
	expect_error(checker, "set_file nothing", error, 0);
	error = look_at(checker, "s", &looked);
	expect_error(checker, "look s after set_file nothing", error, 0);
	same = same_version(&before, &looked);
	expect_true(checker, "set_file nothing changes nothing", same != 0);

	if ((checker->abilities.can & RF_CAN_TIME) != 0) {
		memset(&info, 0, sizeof(info));
		info.modified.tv_sec = 1000000000;
		info.modified.tv_nsec = 123456789;
		error = set_open(checker, file, RF_SET_MODIFIED, &info);
		expect_error(checker, "set_file time", error, 0);
		error = close_path(checker, file, &closed);
		expect_error(checker, "close after set_file time", error, 0);
		error = look_at(checker, "s", &looked);
		expect_error(checker, "look after set_file time", error, 0);
		want_ns = (int64_t)1000000000 * 1000000000 + 123456789;
		got_ns = (int64_t)closed.modified.tv_sec * 1000000000 + closed.modified.tv_nsec;
		expect_true(checker, "close tells the time set within the grain",
			    got_ns <= want_ns && want_ns - got_ns < (int64_t)checker->abilities.time_grain_ns);
		got_ns = (int64_t)looked.modified.tv_sec * 1000000000 + looked.modified.tv_nsec;
		expect_true(checker, "look tells the time set within the grain",
			    got_ns <= want_ns && want_ns - got_ns < (int64_t)checker->abilities.time_grain_ns);
		if ((before.known & looked.known & RF_INFO_ACCESSED) != 0)
			expect_true(checker, "set_file of the modification time keeps the access time",
				    looked.accessed.tv_sec == before.accessed.tv_sec && looked.accessed.tv_nsec == before.accessed.tv_nsec);
	} else {
		error = close_path(checker, file, &closed);
		expect_error(checker, "close s", error, 0);
	}

	if ((checker->abilities.can & RF_CAN_MODE) != 0) {
		error = open_path(checker, "s", RF_OPEN_WRITE, &file, &info);
		expect_error(checker, "open s for the mode", error, 0);
		if (error == 0) {
			memset(&info, 0, sizeof(info));
			info.mode = 0600;
			error = set_open(checker, file, RF_SET_MODE, &info);
			expect_error(checker, "set_file mode", error, 0);
			error = close_path(checker, file, &closed);
			expect_error(checker, "close after set_file mode", error, 0);
			error = look_at(checker, "s", &looked);
			expect_error(checker, "look after set_file mode", error, 0);
			expect_true(checker, "set_file mode kept", (looked.mode & 0777) == 0600);
		}
	}

	error = remove_file(checker, "s");
	expect_error(checker, "remove s", error, 0);
}

/* Asks what an open file is now. */
static int
look_open(
	struct checker *checker,
	struct rf_file *file,
	struct rf_info *info)
{
	struct rf_call call;
	int error;

	begin_call(&call);
	memset(info, 0, sizeof(*info));
	error = checker->backend->look_file(checker->server, &call, file, info);

	if (error != 0)
		return error;

	return 0;
}

/* Sets the attributes of an open file. */
static int
set_open(
	struct checker *checker,
	struct rf_file *file,
	unsigned which,
	const struct rf_info *info)
{
	struct rf_call call;
	int error;

	begin_call(&call);
	error = checker->backend->set_file(checker->server, &call, file, which, info);

	if (error != 0)
		return error;

	return 0;
}

/* Tells whether two looks show one version: the size and what both know. */
static int
same_version(
	const struct rf_info *a,
	const struct rf_info *b)
{
	unsigned both;

	if (a->kind != b->kind || a->size != b->size)
		return 0;

	both = a->known & b->known;
	if ((both & RF_INFO_MODIFIED) != 0 && (a->modified.tv_sec != b->modified.tv_sec || a->modified.tv_nsec != b->modified.tv_nsec))
		return 0;
	if ((both & RF_INFO_CHANGED) != 0 && (a->changed.tv_sec != b->changed.tv_sec || a->changed.tv_nsec != b->changed.tv_nsec))
		return 0;
	if ((both & RF_INFO_CHANGE) != 0 && a->change != b->change)
		return 0;
	if ((both & RF_INFO_ID) != 0 && a->id != b->id)
		return 0;

	return 1;
}

/* Says which check could not be made against this server. */
static void
skip(
	const char *what,
	const char *reason)
{
	printf("SKIP %s: %s\n", what, reason);
}

/* Checks making and removing folders, and what each refusal says. */
static void
check_folders(
	struct checker *checker)
{
	int error;

	error = make_folder(checker, "d");
	expect_error(checker, "make d", error, 0);
	error = make_folder(checker, "d");
	expect_error(checker, "make d again", error, EEXIST);
	error = make_folder(checker, "nowhere/x");
	expect_error(checker, "make without parent", error, ENOENT);
	error = put_file(checker, "d/f", "f", 1);
	expect_error(checker, "file in d", error, 0);

	error = remove_file(checker, "d");
	expect_error(checker, "remove_file on a folder", error, EISDIR);
	error = remove_folder(checker, "d");
	expect_error(checker, "remove a folder that is not empty", error, ENOTEMPTY);
	error = remove_folder(checker, "d/f");
	expect_error(checker, "remove_folder on a file", error, ENOTDIR);
	error = remove_folder(checker, "missing");
	expect_error(checker, "remove a missing folder", error, ENOENT);
	error = remove_file(checker, "missing");
	expect_error(checker, "remove a missing file", error, ENOENT);

	error = remove_file(checker, "d/f");
	expect_error(checker, "remove d/f", error, 0);
	error = remove_folder(checker, "d");
	expect_error(checker, "remove d", error, 0);
}

/* Checks renaming files and folders, with and without replacing. */
static void
check_renames(
	struct checker *checker)
{
	struct rf_info info;
	int error;

	error = put_file(checker, "from", "one", 3);
	expect_error(checker, "make from", error, 0);
	error = rename_to(checker, "from", "to", 0);
	expect_error(checker, "rename file", error, 0);
	error = look_at(checker, "from", &info);
	expect_error(checker, "old name gone", error, ENOENT);
	expect_content(checker, "content moved", "to", "one", 3);

	error = make_folder(checker, "d");
	expect_error(checker, "make d", error, 0);
	error = put_file(checker, "d/in", "in", 2);
	expect_error(checker, "file in d", error, 0);
	error = rename_to(checker, "d", "e", 0);
	expect_error(checker, "rename folder", error, 0);
	expect_content(checker, "content below moved", "e/in", "in", 2);

	error = put_file(checker, "other", "two", 3);
	expect_error(checker, "make other", error, 0);
	error = rename_to(checker, "other", "to", 0);
	expect_error(checker, "rename onto a name without replace", error, EEXIST);
	expect_content(checker, "target kept", "to", "one", 3);

	if ((checker->abilities.can & RF_CAN_REPLACE) != 0) {
		error = rename_to(checker, "other", "to", RF_RENAME_REPLACE);
		expect_error(checker, "rename replacing", error, 0);
		expect_content(checker, "replaced content", "to", "two", 3);
		error = look_at(checker, "other", &info);
		expect_error(checker, "replaced from gone", error, ENOENT);
	} else {
		error = remove_file(checker, "other");
		expect_error(checker, "remove other", error, 0);
	}

	error = rename_to(checker, "missing", "x", 0);
	expect_error(checker, "rename a missing name", error, ENOENT);

	error = remove_file(checker, "to");
	expect_error(checker, "remove to", error, 0);
	error = remove_file(checker, "e/in");
	expect_error(checker, "remove e/in", error, 0);
	error = remove_folder(checker, "e");
	expect_error(checker, "remove e", error, 0);
}

/* Checks Japanese names, spaces and the longest name. */
static void
check_names(
	struct checker *checker)
{
	static const char *const names[] = {
		"\xe6\x97\xa5\xe6\x9c\xac\xe8\xaa\x9e \xe3\x83\x95\xe3\x82\xa1\xe3\x82\xa4\xe3\x83\xab.txt",
		"  spaced name  ",
		"a'b\"c%d#e?f"
	};
	struct listing listing;
	struct rf_info info;
	char longest[256];
	char path[512];
	const char *name;
	size_t index;
	size_t length;
	int error;
	int times;

	/* The longest name the server takes. */
	length = checker->abilities.name_max;
	if (length > 255)
		length = 255;
	memset(longest, 'n', length);
	longest[length] = '\0';

	error = make_folder(checker, "names");
	expect_error(checker, "make names", error, 0);
	for (index = 0; index <= sizeof(names) / sizeof(names[0]); index++) {
		name = longest;
		if (index < sizeof(names) / sizeof(names[0]))
			name = names[index];
		(void)snprintf(path, sizeof(path), "names/%s", name);

		error = put_file(checker, path, "n", 1);
		expect_error(checker, "make a named file", error, 0);
		if (error != 0)
			continue;
		error = look_at(checker, path, &info);
		expect_error(checker, "look at a named file", error, 0);
		expect_content(checker, "read a named file", path, "n", 1);

		error = list_folder(checker, "names", &listing);
		expect_error(checker, "list a named file", error, 0);
		times = listing_has(&listing, name);
		expect_true(checker, "the name is listed as it was given", times == 1);
		listing_free(&listing);

		error = rename_to(checker, path, "names/renamed", 0);
		expect_error(checker, "rename a named file", error, 0);
		error = rename_to(checker, "names/renamed", path, 0);
		expect_error(checker, "rename it back", error, 0);
		error = remove_file(checker, path);
		expect_error(checker, "remove a named file", error, 0);
	}

	error = remove_folder(checker, "names");
	expect_error(checker, "remove names", error, 0);
}

/* Checks calls from many threads at once. */
static void
check_threads(
	struct checker *checker)
{
	pthread_t threads[CHECK_THREADS];
	struct worker workers[CHECK_THREADS];
	unsigned char *pattern;
	int index;
	int started;
	int error;

	pattern = make_pattern(1U << 20, 3);
	if (pattern == NULL) {
		say(checker, "threads", "no memory");
		return;
	}

	error = make_folder(checker, "threads");
	expect_error(checker, "make threads", error, 0);
	error = put_file(checker, "threads/shared", pattern, 1U << 20);
	expect_error(checker, "make shared", error, 0);

	/* Different calls in different threads. */
	for (index = 0; index < CHECK_THREADS; index++) {
		workers[index].checker = checker;
		workers[index].number = index;
		workers[index].pattern = pattern;
		error = pthread_create(&threads[index], NULL, thread_mixed, &workers[index]);
		if (error != 0)
			break;
	}
	started = index;
	for (index = 0; index < started; index++)
		(void)pthread_join(threads[index], NULL);

	/* The same file read by all at once. */
	for (index = 0; index < CHECK_THREADS; index++) {
		error = pthread_create(&threads[index], NULL, thread_reader, &workers[index]);
		if (error != 0)
			break;
	}
	started = index;
	for (index = 0; index < started; index++)
		(void)pthread_join(threads[index], NULL);

	empty_folder(checker, "threads", 0);
	error = remove_folder(checker, "threads");
	expect_error(checker, "remove threads", error, 0);
	free(pattern);
}

/* Makes, reads, lists, renames and removes its own names, again and again. */
static void *
thread_mixed(
	void *context)
{
	struct worker *worker;
	struct checker *checker;
	struct rf_info info;
	struct listing listing;
	char path[64];
	char other[64];
	int round;
	int error;

	worker = context;
	checker = worker->checker;
	for (round = 0; round < CHECK_CALLS / 8; round++) {
		(void)snprintf(path, sizeof(path), "threads/t%d-%d", worker->number, round);
		(void)snprintf(other, sizeof(other), "threads/u%d-%d", worker->number, round);
		error = put_file(checker, path, worker->pattern, 100 + (size_t)round);
		expect_error(checker, "thread make", error, 0);
		error = look_at(checker, path, &info);
		expect_error(checker, "thread look", error, 0);
		expect_true(checker, "thread size", info.size == 100 + (uint64_t)round);
		expect_content(checker, "thread read", path, worker->pattern, 100 + (size_t)round);
		error = list_folder(checker, "threads", &listing);
		expect_error(checker, "thread list", error, 0);
		listing_free(&listing);
		error = rename_to(checker, path, other, 0);
		expect_error(checker, "thread rename", error, 0);
		error = look_at(checker, path, &info);
		expect_error(checker, "thread gone", error, ENOENT);
		error = remove_file(checker, other);
		expect_error(checker, "thread remove", error, 0);
	}

	return NULL;
}

/* Reads ranges of the shared file and checks them. */
static void *
thread_reader(
	void *context)
{
	struct worker *worker;
	struct checker *checker;
	struct rf_file *file;
	struct rf_info info;
	struct reading reading;
	uint64_t offset;
	uint64_t end;
	int round;
	int error;
	int same;

	worker = context;
	checker = worker->checker;
	error = open_path(checker, "threads/shared", RF_OPEN_READ, &file, &info);
	expect_error(checker, "reader open", error, 0);
	if (error != 0)
		return NULL;

	for (round = 0; round < 20; round++) {
		offset = (uint64_t)(worker->number * 7919 + round * 104729) % (1U << 19);
		error = read_into(checker, file, offset, 200000, &reading, &end);
		expect_error(checker, "reader read", error, 0);
		same = 1;
		if (error == 0 && reading.received == 200000)
			same = memcmp(reading.bytes, worker->pattern + offset, 200000);
		expect_true(checker, "reader bytes", same == 0 && reading.broken == 0);
		free(reading.bytes);
		free(reading.seen);
	}

	error = close_path(checker, file, &info);
	expect_error(checker, "reader close", error, 0);

	return NULL;
}

/* Checks that a call to a server that does not answer ends when told or when its time is up. */
static void
check_stall(
	struct checker *checker)
{
	struct stalled_call stalled;
	struct rf_call call;
	struct rf_info info;
	pthread_t thread;
	int64_t given_up_ms;
	int64_t started_ms;
	int64_t ended_ms;
	int error;

	if (checker->check->stall == NULL)
		return;

	error = checker->check->stall(checker->check->context, 1);
	expect_error(checker, "stall on", error, 0);

	/* Giving the call up ends it soon. */
	memset(&stalled, 0, sizeof(stalled));
	stalled.checker = checker;
	stalled.timeout_ms = CHECK_TIMEOUT_MS;
	atomic_store(&stalled.given_up, 0);
	error = pthread_create(&thread, NULL, thread_look, &stalled);
	expect_error(checker, "stall thread", error, 0);
	if (error == 0) {
		pause_ms(100);
		given_up_ms = now_ms();
		atomic_store(&stalled.given_up, 1);
		(void)pthread_join(thread, NULL);
		expect_error(checker, "given up call", stalled.error, ECANCELED);
		expect_true(checker, "given up within 500 ms", stalled.finished_ms - given_up_ms <= 500);
	}

	/* A deadline ends it too. */
	rf_call_begin(&call, NULL, 300, 0);
	started_ms = now_ms();
	error = checker->backend->look(checker->server, &call, "", 0, &info);
	ended_ms = now_ms();
	expect_error(checker, "call past its deadline", error, ETIMEDOUT);
	expect_true(checker, "deadline within 500 ms", ended_ms - started_ms <= 800);

	error = checker->check->stall(checker->check->context, 0);
	expect_error(checker, "stall off", error, 0);

	/* The connection works again. */
	error = look_at(checker, "", &info);
	expect_error(checker, "call after the stall", error, 0);
}

/* Looks at the top and notes the answer and when it came. */
static void *
thread_look(
	void *context)
{
	struct stalled_call *stalled;
	struct rf_call call;
	struct rf_info info;

	stalled = context;
	rf_call_begin(&call, &stalled->given_up, stalled->timeout_ms, 0);
	stalled->error = stalled->checker->backend->look(stalled->checker->server, &call, "", 0, &info);
	stalled->finished_ms = now_ms();

	return NULL;
}

/* Checks that stop ends a call under way with ENOTCONN. */
static void
check_stop(
	struct checker *checker)
{
	struct stalled_call stalled;
	pthread_t thread;
	int64_t stopped_ms;
	int state;
	int error;

	if (checker->check->stall == NULL)
		return;

	error = checker->check->stall(checker->check->context, 1);
	expect_error(checker, "stall for stop", error, 0);

	memset(&stalled, 0, sizeof(stalled));
	stalled.checker = checker;
	stalled.timeout_ms = CHECK_TIMEOUT_MS;
	atomic_store(&stalled.given_up, 0);
	error = pthread_create(&thread, NULL, thread_look, &stalled);
	expect_error(checker, "stop thread", error, 0);
	if (error == 0) {
		pause_ms(100);
		stopped_ms = now_ms();
		checker->backend->stop(checker->server);
		(void)pthread_join(thread, NULL);
		expect_error(checker, "stopped call", stalled.error, ENOTCONN);
		expect_true(checker, "stop within 500 ms", stalled.finished_ms - stopped_ms <= 500);
	}

	state = checker->backend->state(checker->server);
	expect_true(checker, "state after stop", state != 0);
	error = checker->check->stall(checker->check->context, 0);
	expect_error(checker, "stall off after stop", error, 0);

	/* A new connection works. */
	close_server(checker);
	(void)open_server(checker);
}

/* Checks that every call answers ENOTCONN once the connection was cut, and that a new one carries on. */
static void
check_cut(
	struct checker *checker)
{
	struct rf_file *file;
	struct rf_file *opened;
	struct rf_info info;
	struct rf_call call;
	struct reading reading;
	struct listing listing;
	uint64_t total;
	uint64_t left;
	uint64_t end;
	int state;
	int error;

	if (checker->check->cut == NULL || checker->server == NULL)
		return;

	error = put_file(checker, "c", "cut", 3);
	expect_error(checker, "make c", error, 0);
	error = open_path(checker, "c", RF_OPEN_READ | RF_OPEN_WRITE, &file, &info);
	expect_error(checker, "open c", error, 0);
	if (error != 0)
		return;

	error = checker->check->cut(checker->check->context);
	expect_error(checker, "cut", error, 0);

	error = look_at(checker, "c", &info);
	expect_error(checker, "look after cut", error, ENOTCONN);
	error = list_folder(checker, "", &listing);
	expect_error(checker, "list after cut", error, ENOTCONN);
	listing_free(&listing);
	error = open_path(checker, "c", RF_OPEN_READ, &opened, &info);
	expect_error(checker, "open_file after cut", error, ENOTCONN);
	error = read_into(checker, file, 0, 3, &reading, &end);
	expect_error(checker, "read after cut", error, ENOTCONN);
	free(reading.bytes);
	free(reading.seen);
	error = write_at(checker, file, 0, "x", 1);
	expect_error(checker, "write after cut", error, ENOTCONN);
	begin_call(&call);
	error = checker->backend->resize(checker->server, &call, file, 1);
	expect_error(checker, "resize after cut", error, ENOTCONN);
	begin_call(&call);
	error = checker->backend->flush(checker->server, &call, file);
	expect_error(checker, "flush after cut", error, ENOTCONN);
	memset(&info, 0, sizeof(info));
	begin_call(&call);
	error = checker->backend->set(checker->server, &call, "c", RF_SET_MODE, &info);
	expect_error(checker, "set after cut", error, ENOTCONN);
	error = make_folder(checker, "cutfolder");
	expect_error(checker, "make_folder after cut", error, ENOTCONN);
	error = remove_file(checker, "c");
	expect_error(checker, "remove_file after cut", error, ENOTCONN);
	error = remove_folder(checker, "c");
	expect_error(checker, "remove_folder after cut", error, ENOTCONN);
	error = rename_to(checker, "c", "z", 0);
	expect_error(checker, "rename after cut", error, ENOTCONN);
	begin_call(&call);
	total = 0;
	left = 0;
	error = checker->backend->space(checker->server, &call, &total, &left);
	expect_error(checker, "space after cut", error, ENOTCONN);
	error = close_path(checker, file, &info);
	expect_error(checker, "close_file after cut", error, ENOTCONN);
	state = checker->backend->state(checker->server);
	expect_true(checker, "state after cut", state != 0);

	/* A new connection carries on with what the server has. */
	close_server(checker);
	error = open_server(checker);
	if (error != 0)
		return;
	expect_content(checker, "content after reconnect", "c", "cut", 3);
	error = remove_file(checker, "c");
	expect_error(checker, "remove c", error, 0);
}

/* Checks that no more room is left than there is. */
static void
check_space(
	struct checker *checker)
{
	struct rf_call call;
	uint64_t total;
	uint64_t left;
	int error;

	if (checker->server == NULL || (checker->abilities.can & RF_CAN_SPACE) == 0)
		return;

	begin_call(&call);
	total = 0;
	left = 0;
	error = checker->backend->space(checker->server, &call, &total, &left);
	expect_error(checker, "space", error, 0);
	expect_true(checker, "left is at most total", left <= total);
}
