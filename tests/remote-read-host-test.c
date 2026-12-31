/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Reading files through Remote Files (userland/desktop/remotefiles/content.c
 * with mount.c, folder.c and cache.c) against the fake backend of
 * tests/remote-backend-fake.c and the fake kernel of tests/cloud-kernel-fake.c:
 * a program's open, read and close, with the copy on the disk, the read-ahead,
 * changes made by somebody else, a connection that is cut or silent, and a
 * disk that is full.
 *
 *   remote-read-host-test SCRATCH            every check
 *   remote-read-host-test SCRATCH --speed    one long file over a slow server, timed
 *
 * The expected values are worked out from what each case does to the server.
 */

#include "userland/desktop/remotefiles/mount.h"

#include "tests/cloud-kernel-fake.h"
#include "tests/remote-backend-fake.h"
#include "userland/base/libuserfs/userfs.h"

#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/types.h>

#include <dirent.h>
#include <errno.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define MIB		(1024ULL * 1024ULL)
#define KIB		1024ULL
#define CHUNK		(128U * 1024U)
#define SLOW_SIZE	(32U * MIB)	/* of each of the six files over the slow line */
#define OLD_TIME	1700000000
#define BOOT_A		"0123456789abcdef0123456789abcdef"
#define BOOT_B		"fedcba9876543210fedcba9876543210"

/* One server, its mount and the program's view of it. */
struct rig {
	struct rf_server *server;
	struct rf_mount *mount;
	struct userfs_session *session;
	char host[32];
	char directory[600];
	char cache[600];
};

/* One thread that reads one range and keeps what came of it. */
struct reader {
	pthread_t thread;
	struct fake_file *file;
	uint64_t offset;
	uint64_t length;
	unsigned seed;
	int error;
	int same;
};

/* One thread that reads a whole file of its own, noting when its first MiB and its end came. */
struct whole {
	pthread_t thread;
	struct rig *rig;
	char path[16];
	uint64_t size;
	unsigned seed;
	int64_t first_ms;
	int64_t done_ms;
	int good;
};

/* One thread of the eight that read four files at random. */
struct random_reader {
	pthread_t thread;
	struct rig *rig;
	unsigned index;
	int good;
};

/* What a hooked sink passes on. */
struct hook_sink {
	int (*sink)(void *context, uint64_t offset, const void *bytes, size_t size);
	void *context;
	struct rf_call *call;
};

static int test_failures;
static char scratch[512];
static unsigned rigs_made;

/* The fake backend with hooks on its reads and on what it tells of "huge". */
static struct rf_backend hooked_backend;

/* A read piece that begins in [hang_from, hang_to) waits until its call ends or the range moves. */
static atomic_ullong hang_from;
static atomic_ullong hang_to;
static atomic_uint hung;		/* pieces waiting now */
static atomic_ullong bytes_given;	/* bytes the server's reads gave */
static atomic_uint throttle_us;		/* a wait before each piece */

/* What statvfs says is free; UINT64_MAX: the real value. */
static atomic_ullong disk_free = UINT64_MAX;

/* The sessions of the mounts that are gone; kept, as their programs may still hold files. */
static struct userfs_session *dead_sessions[64];
static unsigned dead_count;

int __real_statvfs(const char *path, struct statvfs *disk);
int __wrap_statvfs(const char *path, struct statvfs *disk);
void __wrap_userfs_session_close(struct userfs_session *session);

static int64_t now_ms(void);
static void sleep_ms(int ms);
static void expect(const char *what, int good);
static void expect_number(const char *what, long long got, long long want);
static int ask_nobody(void *context, const struct rf_question *question, struct rf_answer *answer);
static void note_phase(void *context, enum rf_phase phase, int error, const char *detail);
static int hook_read(void *server, struct rf_call *call, struct rf_file *file, uint64_t offset, uint64_t length,
    int (*sink)(void *context, uint64_t offset, const void *bytes, size_t size), void *context, uint64_t *end);
static int hook_sink(void *context, uint64_t offset, const void *bytes, size_t size);
static int hook_look(void *server, struct rf_call *call, const char *path, int follow, struct rf_info *info);
static int hook_list(void *server, struct rf_call *call, const char *path,
    int (*each)(void *context, const char *name, const struct rf_info *info), void *context);
static void hook_hang(uint64_t from, uint64_t to);
static int wait_hung(void);
static void rig_start(struct rig *rig, const char *host, const char *cache, const char *boot);
static void rig_close(struct rig *rig);
static int wait_phase(struct rig *rig, enum rf_phase phase);
static uint8_t pattern(uint64_t offset, unsigned seed);
static void put_pattern(const char *host, const char *path, uint64_t size, unsigned seed, int64_t modified);
static struct fake_file *open_file(struct rig *rig, const char *path);
static int read_range(struct fake_file *file, uint64_t offset, uint64_t length, unsigned seed, int *same);
static int read_good(struct fake_file *file, uint64_t offset, uint64_t length, unsigned seed);
static unsigned count_files(const char *directory, const char *suffix);
static int wait_files(const char *directory, const char *suffix, unsigned count);
static void *reader_main(void *argument);
static void *whole_main(void *argument);
static void *random_main(void *argument);
static void test_sizes(void);
static void test_long(void);
static void test_again(void);
static void test_changed_before(void);
static void test_changed_in_use(void);
static void test_shrunk(void);
static void test_far(void);
static void test_cut(void);
static void test_stall(void);
static void test_slow(void);
static void test_eight(void);
static void test_huge(void);
static void test_no_room(void);
static void test_young(void);
static void test_truncate(void);
static void test_held(void);
static void test_close_midway(void);
static void test_busy(void);
static void test_remount(void);
static void test_speed(void);

/*
 * Runs every check, or the timed one.
 */
int
main(
	int argc,
	char **argv)
{
	int written;
	int differ;
	char *made;

	/* Each run works in a directory of its own. */
	if (argc < 2) {
		(void)fprintf(stderr, "usage: %s SCRATCH [--speed]\n", argv[0]);
		return 2;
	}
	written = snprintf(scratch, sizeof(scratch), "%s/run.XXXXXX", argv[1]);
	if (written < 0 || (size_t)written >= sizeof(scratch))
		return 2;
	made = mkdtemp(scratch);
	if (made == NULL) {
		perror("mkdtemp");
		return 2;
	}

	hooked_backend = rf_fake_backend;
	hooked_backend.read = hook_read;
	hooked_backend.look = hook_look;
	hooked_backend.list = hook_list;

	if (argc > 2) {
		differ = strcmp(argv[2], "--speed");
		if (differ != 0)
			return 2;
		test_speed();
	} else {
		test_sizes();
		test_long();
		test_again();
		test_changed_before();
		test_changed_in_use();
		test_shrunk();
		test_far();
		test_cut();
		test_stall();
		test_slow();
		test_eight();
		test_huge();
		test_no_room();
		test_young();
		test_truncate();
		test_held();
		test_busy();
		test_close_midway();
		test_remount();
	}

	if (test_failures != 0) {
		(void)printf("read: %d checks failed\n", test_failures);
		return 1;
	}
	(void)printf("read: all checks passed\n");
	return 0;
}

/* Says what the test sets as free space, else what the disk says. */
int
__wrap_statvfs(
	const char *path,
	struct statvfs *disk)
{
	unsigned long long free_bytes;
	int status;

	status = __real_statvfs(path, disk);
	free_bytes = atomic_load(&disk_free);
	if (status == 0 && free_bytes != UINT64_MAX && disk->f_frsize != 0U)
		disk->f_bavail = free_bytes / disk->f_frsize;
	return status;
}

/* The daemon is gone; the fake keeps its programs' files. */
void
__wrap_userfs_session_close(
	struct userfs_session *session)
{
	fake_kill(session);
	if (dead_count < sizeof(dead_sessions) / sizeof(dead_sessions[0]))
		dead_sessions[dead_count++] = session;
}

/* Reads the monotonic clock in milliseconds. */
static int64_t
now_ms(
	void)
{
	struct timespec now;

	(void)clock_gettime(CLOCK_MONOTONIC, &now);
	return (int64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

/* Sleeps, only to give time to what a check then waits for. */
static void
sleep_ms(
	int ms)
{
	struct timespec pause;

	pause.tv_sec = ms / 1000;
	pause.tv_nsec = (long)(ms % 1000) * 1000000L;
	(void)nanosleep(&pause, NULL);
}

/* Counts a check that did not hold. */
static void
expect(
	const char *what,
	int good)
{
	if (good != 0)
		return;
	test_failures++;
	(void)printf("FAIL: %s\n", what);
}

/* Counts a number that is not the one wanted. */
static void
expect_number(
	const char *what,
	long long got,
	long long want)
{
	if (got == want)
		return;
	test_failures++;
	(void)printf("FAIL: %s: got %lld, want %lld\n", what, got, want);
}

/* Nobody answers questions; the fake never asks. */
static int
ask_nobody(
	void *context,
	const struct rf_question *question,
	struct rf_answer *answer)
{
	(void)context;
	(void)question;
	(void)answer;
	return EAGAIN;
}

/* The phases are polled, so nothing is kept of the news. */
static void
note_phase(
	void *context,
	enum rf_phase phase,
	int error,
	const char *detail)
{
	(void)context;
	(void)phase;
	(void)error;
	(void)detail;
}

/* The fake's read with each piece passed through the hooks. */
static int
hook_read(
	void *server,
	struct rf_call *call,
	struct rf_file *file,
	uint64_t offset,
	uint64_t length,
	int (*sink)(void *context, uint64_t offset, const void *bytes, size_t size),
	void *context,
	uint64_t *end)
{
	struct hook_sink hooked;
	int error;

	hooked.sink = sink;
	hooked.context = context;
	hooked.call = call;
	error = rf_fake_backend.read(server, call, file, offset, length, hook_sink, &hooked, end);
	return error;
}

/* Waits while the piece is in the hanging range, then passes it on. */
static int
hook_sink(
	void *context,
	uint64_t offset,
	const void *bytes,
	size_t size)
{
	struct hook_sink *hooked;
	unsigned waited;
	unsigned throttle;
	int ended;
	int error;

	hooked = context;
	waited = 0;
	while (offset >= atomic_load(&hang_from) && offset < atomic_load(&hang_to)) {
		if (waited == 0) {
			atomic_fetch_add(&hung, 1U);
			waited = 1;
		}
		ended = rf_call_ended(hooked->call);
		if (ended != 0) {
			atomic_fetch_sub(&hung, 1U);
			return ended;
		}
		sleep_ms(1);
	}
	if (waited != 0)
		atomic_fetch_sub(&hung, 1U);

	throttle = atomic_load(&throttle_us);
	if (throttle != 0U)
		sleep_ms((int)(throttle / 1000U));

	atomic_fetch_add(&bytes_given, (unsigned long long)size);
	error = hooked->sink(hooked->context, offset, bytes, size);
	return error;
}

/* The fake's look, with "huge" told as 2 TiB long. */
static int
hook_look(
	void *server,
	struct rf_call *call,
	const char *path,
	int follow,
	struct rf_info *info)
{
	int error;
	int differ;

	error = rf_fake_backend.look(server, call, path, follow, info);
	differ = strcmp(path, "huge");
	if (error == 0 && differ == 0)
		info->size = 2ULL << 40;
	return error;
}

/* What the hooked list passes a name on with. */
struct hook_names {
	int (*each)(void *context, const char *name, const struct rf_info *info);
	void *context;
};

/* Passes one name on, "huge" told as 2 TiB long. */
static int
hook_name(
	void *context,
	const char *name,
	const struct rf_info *info)
{
	struct hook_names *names;
	struct rf_info told;
	int differ;
	int error;

	names = context;
	told = *info;
	differ = strcmp(name, "huge");
	if (differ == 0)
		told.size = 2ULL << 40;
	error = names->each(names->context, name, &told);
	return error;
}

/* The fake's list through hook_name. */
static int
hook_list(
	void *server,
	struct rf_call *call,
	const char *path,
	int (*each)(void *context, const char *name, const struct rf_info *info),
	void *context)
{
	struct hook_names names;
	int error;

	names.each = each;
	names.context = context;
	error = rf_fake_backend.list(server, call, path, hook_name, &names);
	return error;
}

/* Sets the hanging range; from == to: none. */
static void
hook_hang(
	uint64_t from,
	uint64_t to)
{
	atomic_store(&hang_to, 0);
	atomic_store(&hang_from, from);
	atomic_store(&hang_to, to);
}

/* Waits up to five seconds for a piece to hang. */
static int
wait_hung(
	void)
{
	int64_t until;

	until = now_ms() + 5000;
	while (atomic_load(&hung) == 0U) {
		if (now_ms() > until)
			return ETIMEDOUT;
		sleep_ms(1);
	}
	return 0;
}

/* Connects and mounts with the copies in SCRATCH/cache and the given boot mark. */
static void
rig_start(
	struct rig *rig,
	const char *host,
	const char *cache,
	const char *boot)
{
	struct rf_server_options options;
	struct rf_mount_options mount;
	char lists[600];
	int error;

	memset(rig, 0, sizeof(*rig));
	rigs_made++;
	(void)snprintf(rig->host, sizeof(rig->host), "%s", host);
	(void)snprintf(rig->directory, sizeof(rig->directory), "%s/mnt%u", scratch, rigs_made);
	(void)snprintf(lists, sizeof(lists), "%s/lists%u", scratch, rigs_made);
	(void)snprintf(rig->cache, sizeof(rig->cache), "%s/%s", scratch, cache);
	error = 0;
	if (mkdir(rig->directory, 0700) != 0 || mkdir(lists, 0700) != 0)
		error = errno;
	expect_number("the rig's directories", error, 0);

	rf_server_defaults(&options);
	options.backend = &hooked_backend;
	options.target.host = rig->host;
	options.target.port = 0;
	options.target.user = "";
	options.target.domain = "";
	options.target.place = "";
	options.target.folder = "";
	options.target.key_file = "";
	options.asker.ask = ask_nobody;
	options.changed = note_phase;
	options.open_ms = 5000;
	options.retry_ms = 20;
	options.offline_ms = 600000;
	options.grace_ms = 400;
	options.silence_ms = 2000;
	options.probe_ms = 1000;
	options.wake_ms = 300;
	error = rf_server_open(&options, &rig->server);
	if (error == 0)
		error = wait_phase(rig, RF_PHASE_CONNECTED);

	memset(&mount, 0, sizeof(mount));
	mount.server = rig->server;
	mount.scheme = "fake";
	mount.host = rig->host;
	mount.directory = rig->directory;
	mount.lists = lists;
	mount.cache = rig->cache;
	mount.boot = boot;
	mount.wait_seconds = 15;
	if (error == 0)
		error = rf_mount_open(&mount, &rig->mount);
	if (error == 0)
		error = fake_session_wait(rig->directory, &rig->session);
	expect_number("the rig opens", error, 0);
	if (error != 0)
		exit(1);
}

/* Closes the mount and the server. */
static void
rig_close(
	struct rig *rig)
{
	rf_mount_close(rig->mount);
	rf_server_close(rig->server);
}

/* Waits up to five seconds for a phase. */
static int
wait_phase(
	struct rig *rig,
	enum rf_phase phase)
{
	int64_t until;
	enum rf_phase now;

	until = now_ms() + 5000;
	for (;;) {
		now = rf_server_phase(rig->server);
		if (now == phase)
			return 0;
		if (now_ms() > until)
			return ETIMEDOUT;
		sleep_ms(2);
	}
}

/* The byte at offset of the file written with seed. */
static uint8_t
pattern(
	uint64_t offset,
	unsigned seed)
{
	uint64_t mixed;

	mixed = (offset + (uint64_t)seed * 977U) * 0x9e3779b97f4a7c15ULL;
	return (uint8_t)(mixed >> 56);
}

/* Writes a file of the pattern on the server as another client would. */
static void
put_pattern(
	const char *host,
	const char *path,
	uint64_t size,
	unsigned seed,
	int64_t modified)
{
	uint8_t *bytes;
	uint64_t offset;
	int error;

	bytes = malloc((size_t)size + 1U);
	if (bytes == NULL)
		exit(1);
	for (offset = 0; offset < size; offset++)
		bytes[offset] = pattern(offset, seed);
	error = rf_fake_put(host, path, bytes, (size_t)size, 0644, modified);
	expect_number("put", error, 0);
	free(bytes);
}

/* A program's open for reading; ends the test when it cannot. */
static struct fake_file *
open_file(
	struct rig *rig,
	const char *path)
{
	struct fake_file *file;
	int error;

	file = NULL;
	error = fake_open(rig->session, path, 0U, &file);
	expect_number("open", error, 0);
	if (error != 0)
		exit(1);
	return file;
}

/* Reads a range in pieces of CHUNK and says whether it holds seed's pattern. */
static int
read_range(
	struct fake_file *file,
	uint64_t offset,
	uint64_t length,
	unsigned seed,
	int *same)
{
	uint8_t *bytes;
	uint64_t done;
	uint64_t index;
	size_t want;
	size_t got;
	int error;

	bytes = malloc(CHUNK);
	if (bytes == NULL)
		exit(1);
	*same = 1;
	error = 0;
	for (done = 0; done < length; done += got) {
		want = CHUNK;
		if (length - done < want)
			want = (size_t)(length - done);
		error = fake_read(file, offset + done, bytes, want, &got);
		if (error != 0)
			break;
		if (got == 0U) {
			*same = 0;
			break;
		}
		for (index = 0; index < got; index++) {
			if (bytes[index] != pattern(offset + done + index, seed)) {
				*same = 0;
				break;
			}
		}
	}
	free(bytes);
	return error;
}

/* Whether a range reads without an error and holds seed's pattern. */
static int
read_good(
	struct fake_file *file,
	uint64_t offset,
	uint64_t length,
	unsigned seed)
{
	int same;
	int error;

	error = read_range(file, offset, length, seed, &same);
	if (error != 0)
		(void)printf("read at %llu: errno %d\n", (unsigned long long)offset, error);
	return error == 0 && same != 0;
}

/* Counts the files of a directory whose names end in suffix ("" counts all). */
static unsigned
count_files(
	const char *directory,
	const char *suffix)
{
	DIR *open_directory;
	struct dirent *entry;
	size_t length;
	size_t tail;
	unsigned count;
	int differ;

	open_directory = opendir(directory);
	if (open_directory == NULL)
		return 0;
	tail = strlen(suffix);
	count = 0;
	for (;;) {
		entry = readdir(open_directory);
		if (entry == NULL)
			break;
		if (entry->d_name[0] == '.')
			continue;
		length = strlen(entry->d_name);
		if (length < tail)
			continue;
		differ = strcmp(entry->d_name + length - tail, suffix);
		if (differ == 0)
			count++;
	}
	(void)closedir(open_directory);
	return count;
}

/* Waits up to five seconds for a directory to have count files of a suffix. */
static int
wait_files(
	const char *directory,
	const char *suffix,
	unsigned count)
{
	int64_t until;
	unsigned now;

	until = now_ms() + 5000;
	for (;;) {
		now = count_files(directory, suffix);
		if (now == count)
			return 0;
		if (now_ms() > until) {
			(void)printf("files \"%s\" in %s: %u, want %u\n", suffix, directory, now, count);
			return ETIMEDOUT;
		}
		sleep_ms(2);
	}
}

/* Reads one range on a thread of its own. */
static void *
reader_main(
	void *argument)
{
	struct reader *reader;

	reader = argument;
	reader->error = read_range(reader->file, reader->offset, reader->length, reader->seed, &reader->same);
	return NULL;
}

/* Reads a whole file of its own a MiB at a time. */
static void *
whole_main(
	void *argument)
{
	struct whole *whole;
	struct fake_file *file;
	uint64_t done;
	int same;
	int error;

	whole = argument;
	whole->good = 1;
	file = open_file(whole->rig, whole->path);
	for (done = 0; done < whole->size; done += MIB) {
		error = read_range(file, done, MIB, whole->seed, &same);
		if (error != 0 || same == 0)
			whole->good = 0;
		if (done == 0)
			whole->first_ms = now_ms();
	}
	whole->done_ms = now_ms();
	fake_close(file);
	return NULL;
}

/* Reads random ranges of one of four files, fifty times. */
static void *
random_main(
	void *argument)
{
	struct random_reader *reader;
	struct fake_file *file;
	char path[16];
	unsigned state;
	unsigned round;
	unsigned which;
	uint64_t offset;
	uint64_t length;
	int good;

	reader = argument;
	reader->good = 1;
	which = reader->index % 4U;
	(void)snprintf(path, sizeof(path), "f%u", which);
	file = open_file(reader->rig, path);
	state = reader->index * 7919U + 1U;
	for (round = 0; round < 50U; round++) {
		state = state * 1103515245U + 12345U;
		offset = (state >> 4) % (4U * MIB);
		state = state * 1103515245U + 12345U;
		length = (state >> 8) % (96U * KIB) + 1U;
		if (length > 4U * MIB - offset)
			length = 4U * MIB - offset;
		good = read_good(file, offset, length, which + 1U);
		if (good == 0)
			reader->good = 0;
	}
	fake_close(file);
	return NULL;
}

/* Files of awkward sizes read whole; an empty one is present and not kept. */
static void
test_sizes(
	void)
{
	static const uint64_t sizes[] = { 1U, 65535U, 65536U, 65537U, MIB + 5U, 10U * MIB + 3U };
	struct rig rig;
	struct fake_file *file;
	char path[16];
	unsigned index;
	unsigned before;
	unsigned reads;
	int good;

	rf_fake_reset("sizes");
	for (index = 0; index < sizeof(sizes) / sizeof(sizes[0]); index++) {
		(void)snprintf(path, sizeof(path), "s%u", index);
		put_pattern("sizes", path, sizes[index], index, OLD_TIME);
	}
	put_pattern("sizes", "empty", 0, 0, OLD_TIME);
	rig_start(&rig, "sizes", "cache-sizes", BOOT_A);

	before = rf_fake_calls("sizes", "read");
	file = open_file(&rig, "empty");
	expect("an empty file is present", fake_present(file) == 1);
	expect_number("its size", (long long)fake_size(file), 0);
	fake_close(file);
	reads = rf_fake_calls("sizes", "read");
	expect_number("an empty file is not read", reads, before);
	expect_number("an empty file is not kept", wait_files(rig.cache, "", 0), 0);

	for (index = 0; index < sizeof(sizes) / sizeof(sizes[0]); index++) {
		(void)snprintf(path, sizeof(path), "s%u", index);
		file = open_file(&rig, path);
		expect_number("size", (long long)fake_size(file), (long long)sizes[index]);
		good = read_good(file, 0, sizes[index], index);
		expect("the whole file", good);
		fake_close(file);
	}
	rig_close(&rig);
}

/* A 64 MiB file read at a thousand random places, then from the start to the end. */
static void
test_long(
	void)
{
	struct rig rig;
	struct fake_file *file;
	unsigned state;
	unsigned round;
	uint64_t offset;
	uint64_t length;
	int good;
	int all;

	rf_fake_reset("long");
	put_pattern("long", "big", 64U * MIB, 3, OLD_TIME);
	rig_start(&rig, "long", "cache-long", BOOT_A);

	file = open_file(&rig, "big");
	state = 42U;
	all = 1;
	for (round = 0; round < 1000U; round++) {
		state = state * 1103515245U + 12345U;
		offset = (state >> 2) % (64U * MIB);
		state = state * 1103515245U + 12345U;
		length = (state >> 8) % (64U * KIB) + 1U;
		if (length > 64U * MIB - offset)
			length = 64U * MIB - offset;
		good = read_good(file, offset, length, 3);
		if (good == 0) {
			all = 0;
			break;
		}
	}
	expect("a thousand random reads", all);
	good = read_good(file, 0, 64U * MIB, 3);
	expect("the whole file in order", good);
	fake_close(file);
	rig_close(&rig);
}

/* A second open of the same version reads nothing from the server; a partial copy brings only the rest. */
static void
test_again(
	void)
{
	struct rig rig;
	struct fake_file *file;
	unsigned reads;
	unsigned opens;
	unsigned long long before;
	int good;

	rf_fake_reset("again");
	put_pattern("again", "three", 3U * MIB, 5, OLD_TIME);
	put_pattern("again", "part", 64U * MIB, 6, OLD_TIME);
	rig_start(&rig, "again", "cache-again", BOOT_A);

	file = open_file(&rig, "three");
	good = read_good(file, 0, 3U * MIB, 5);
	expect("first read", good);
	fake_close(file);
	expect_number("the copy is kept", wait_files(rig.cache, ".map", 1), 0);
	reads = rf_fake_calls("again", "read");
	opens = rf_fake_calls("again", "open_file");
	file = open_file(&rig, "three");
	expect("the second open is present", fake_present(file) == 1);
	good = read_good(file, 0, 3U * MIB, 5);
	expect("second read", good);
	fake_close(file);
	expect_number("no new read", rf_fake_calls("again", "read"), reads);
	expect_number("no new open", rf_fake_calls("again", "open_file"), opens);

	file = open_file(&rig, "part");
	good = read_good(file, 0, 2U * MIB, 6);
	expect("the first two MiB", good);
	fake_close(file);
	expect_number("the part is kept", wait_files(rig.cache, ".map", 2), 0);
	before = atomic_load(&bytes_given);
	file = open_file(&rig, "part");
	expect("a part is not present", fake_present(file) == 0);
	good = read_good(file, 0, 64U * MIB, 6);
	expect("the whole after a part", good);
	expect("only the rest came", atomic_load(&bytes_given) - before <= 62U * MIB);
	fake_close(file);
	rig_close(&rig);
}

/* A file changed between two opens is read new, and the old copy goes. */
static void
test_changed_before(
	void)
{
	struct rig rig;
	struct fake_file *file;
	int good;

	rf_fake_reset("before");
	put_pattern("before", "f", MIB, 1, OLD_TIME);
	rig_start(&rig, "before", "cache-before", BOOT_A);

	file = open_file(&rig, "f");
	good = read_good(file, 0, MIB, 1);
	expect("the first version", good);
	fake_close(file);
	expect_number("its copy is kept", wait_files(rig.cache, ".map", 1), 0);

	put_pattern("before", "f", MIB + 100U, 2, OLD_TIME + 100);
	/* An open asks the server again when what it knows is older than a second. */
	sleep_ms(1100);
	file = open_file(&rig, "f");
	expect("not present", fake_present(file) == 0);
	expect_number("the new size", (long long)fake_size(file), (long long)(MIB + 100U));
	good = read_good(file, 0, MIB + 100U, 2);
	expect("the new version", good);
	fake_close(file);
	expect_number("one copy is left", wait_files(rig.cache, ".map", 1), 0);
	rig_close(&rig);
}

/* A file changed while open: the program reads on, the name gets a new node and the copy is dropped. */
static void
test_changed_in_use(
	void)
{
	struct rig rig;
	struct fake_file *file;
	struct userfs_attr attr;
	int good;
	int error;

	rf_fake_reset("inuse");
	put_pattern("inuse", "f", 8U * MIB, 1, OLD_TIME);
	rig_start(&rig, "inuse", "cache-inuse", BOOT_A);

	file = open_file(&rig, "f");
	good = read_good(file, 0, 64U * KIB, 1);
	expect("before the change", good);

	put_pattern("inuse", "f", 8U * MIB, 2, OLD_TIME + 100);
	rf_fake_cut("inuse");
	good = read_good(file, 6U * MIB, 64U * KIB, 2);
	expect("what had not come is read as it is now", good);

	/* What the folders know is asked again after three seconds. */
	sleep_ms(3100);
	error = fake_stat(rig.session, "f", &attr);
	expect_number("stat of the name", error, 0);
	expect("the name has a new node", attr.node != fake_node(file));
	error = fake_getattr(rig.session, fake_node(file), &attr);
	expect_number("the open node still answers", error, 0);
	expect_number("with its size", (long long)attr.size, (long long)(8U * MIB));
	fake_close(file);
	expect_number("the copy is dropped", wait_files(rig.cache, "", 0), 0);

	file = open_file(&rig, "f");
	good = read_good(file, 0, 8U * MIB, 2);
	expect("the next open reads the new file", good);
	fake_close(file);
	rig_close(&rig);
}

/* A file that shrank while open: what is gone is EIO. */
static void
test_shrunk(
	void)
{
	struct rig rig;
	struct fake_file *file;
	int same;
	int error;

	rf_fake_reset("shrunk");
	put_pattern("shrunk", "f", 8U * MIB, 1, OLD_TIME);
	rig_start(&rig, "shrunk", "cache-shrunk", BOOT_A);

	file = open_file(&rig, "f");
	error = read_range(file, 0, 64U * KIB, 1, &same);
	expect_number("the head", error, 0);
	put_pattern("shrunk", "f", 2U * MIB, 1, OLD_TIME + 100);
	error = read_range(file, 6U * MIB, 64U * KIB, 1, &same);
	expect_number("past the new end", error, EIO);
	fake_close(file);
	expect_number("the copy is dropped", wait_files(rig.cache, "", 0), 0);
	rig_close(&rig);
}

/* A far read gives up the read-ahead of the old place at once. */
static void
test_far(
	void)
{
	struct rig rig;
	struct fake_file *file;
	uint64_t offset;
	int64_t began;
	int64_t until;
	int good;
	int all;

	rf_fake_reset("far");
	put_pattern("far", "big", 64U * MIB, 4, OLD_TIME);
	rig_start(&rig, "far", "cache-far", BOOT_A);

	hook_hang(8U * MIB, 40U * MIB);
	file = open_file(&rig, "big");
	all = 1;
	for (offset = 0; offset < 8U * MIB; offset += MIB) {
		good = read_good(file, offset, MIB, 4);
		if (good == 0)
			all = 0;
	}
	expect("in order up to the hanging part", all);
	expect_number("the read-ahead hangs", wait_hung(), 0);
	began = now_ms();
	good = read_good(file, 56U * MIB, 64U * KIB, 4);
	expect("the far read", good);
	until = began + 5000;
	while (atomic_load(&hung) != 0U && now_ms() < until)
		sleep_ms(1);
	expect("the old read-ahead ended within 500 ms", atomic_load(&hung) == 0U && now_ms() - began <= 500);
	hook_hang(0, 0);
	fake_close(file);
	rig_close(&rig);
}

/* A cut connection: what is there reads; the rest waits for a new connection or says it cannot be reached. */
static void
test_cut(
	void)
{
	struct rig rig;
	struct fake_file *file;
	struct rf_fake_plan plan;
	struct reader reader;
	int good;
	int same;
	int error;

	rf_fake_reset("cut");
	put_pattern("cut", "f", 16U * MIB, 7, OLD_TIME);
	rig_start(&rig, "cut", "cache-cut", BOOT_A);

	file = open_file(&rig, "f");
	good = read_good(file, 0, MIB, 7);
	expect("before the cut", good);

	rf_fake_plain(&plan);
	plan.operation = "open";
	plan.error = ECONNREFUSED;
	rf_fake_set("cut", &plan);
	rf_fake_cut("cut");
	good = read_good(file, 0, MIB, 7);
	expect("what is there still reads", good);
	error = read_range(file, 12U * MIB, 64U * KIB, 7, &same);
	expect_number("what is not there", error, ENETUNREACH);

	rf_fake_plain(&plan);
	rf_fake_set("cut", &plan);
	expect_number("reconnects", wait_phase(&rig, RF_PHASE_CONNECTED), 0);
	good = read_good(file, 12U * MIB, 64U * KIB, 7);
	expect("and reads after", good);

	/* Cut while a read is under way: the new connection finishes it. */
	hook_hang(6U * MIB, 7U * MIB);
	memset(&reader, 0, sizeof(reader));
	reader.file = file;
	reader.offset = 6U * MIB;
	reader.length = 64U * KIB;
	reader.seed = 7;
	(void)pthread_create(&reader.thread, NULL, reader_main, &reader);
	expect_number("the read hangs", wait_hung(), 0);
	rf_fake_cut("cut");
	hook_hang(0, 0);
	(void)pthread_join(reader.thread, NULL);
	expect_number("cut in the middle: no error", reader.error, 0);
	expect("cut in the middle: the bytes", reader.same);
	fake_close(file);
	rig_close(&rig);
}

/* A server that answers nothing ends a read with ETIMEDOUT within 45 seconds. */
static void
test_stall(
	void)
{
	struct rig rig;
	struct fake_file *file;
	int64_t began;
	int64_t took;
	int same;
	int good;
	int error;

	rf_fake_reset("stall");
	put_pattern("stall", "f", 16U * MIB, 8, OLD_TIME);
	rig_start(&rig, "stall", "cache-stall", BOOT_A);

	file = open_file(&rig, "f");
	good = read_good(file, 0, 64U * KIB, 8);
	expect("before the stall", good);
	rf_fake_stall("stall", 1);
	began = now_ms();
	error = read_range(file, 12U * MIB, 64U * KIB, 8, &same);
	took = now_ms() - began;
	expect_number("a silent server", error, ETIMEDOUT);
	expect("within 45 seconds", took <= 45000);
	(void)printf("read: the silent server ended the read after %lld ms\n", (long long)took);
	rf_fake_stall("stall", 0);
	fake_close(file);
	rig_close(&rig);
}

/*
 * Six files read at once over a slow line all go on.  The check compares how
 * far the readers are, so a file is long: with 8 MiB, a loaded machine could
 * end one before another, which gets its first MiB in small steps, had it.
 * The price: a first MiB held back by about 8 MiB of reading, but by less than
 * a whole file, passes.
 */
static void
test_slow(
	void)
{
	struct rig rig;
	struct whole whole[6];
	char path[16];
	unsigned index;
	int64_t last_first;
	int64_t first_done;
	int all;

	rf_fake_reset("slow");
	for (index = 0; index < 6U; index++) {
		(void)snprintf(path, sizeof(path), "w%u", index);
		put_pattern("slow", path, SLOW_SIZE, index, OLD_TIME);
	}
	rig_start(&rig, "slow", "cache-slow", BOOT_A);

	atomic_store(&throttle_us, 50000U);
	for (index = 0; index < 6U; index++) {
		memset(&whole[index], 0, sizeof(whole[index]));
		whole[index].rig = &rig;
		whole[index].size = SLOW_SIZE;
		whole[index].seed = index;
		(void)snprintf(whole[index].path, sizeof(whole[index].path), "w%u", index);
		(void)pthread_create(&whole[index].thread, NULL, whole_main, &whole[index]);
	}
	all = 1;
	last_first = 0;
	first_done = INT64_MAX;
	for (index = 0; index < 6U; index++) {
		(void)pthread_join(whole[index].thread, NULL);
		if (whole[index].good == 0)
			all = 0;
		if (whole[index].first_ms > last_first)
			last_first = whole[index].first_ms;
		if (whole[index].done_ms < first_done)
			first_done = whole[index].done_ms;
	}
	atomic_store(&throttle_us, 0U);
	expect("six files read whole", all);
	expect("each had its first MiB before any was done", last_first < first_done);
	rig_close(&rig);
}

/* Eight threads over four files. */
static void
test_eight(
	void)
{
	struct rig rig;
	struct random_reader readers[8];
	char path[16];
	unsigned index;
	int all;

	rf_fake_reset("eight");
	for (index = 0; index < 4U; index++) {
		(void)snprintf(path, sizeof(path), "f%u", index);
		put_pattern("eight", path, 4U * MIB, index + 1U, OLD_TIME);
	}
	rig_start(&rig, "eight", "cache-eight", BOOT_A);
	for (index = 0; index < 8U; index++) {
		memset(&readers[index], 0, sizeof(readers[index]));
		readers[index].rig = &rig;
		readers[index].index = index;
		(void)pthread_create(&readers[index].thread, NULL, random_main, &readers[index]);
	}
	all = 1;
	for (index = 0; index < 8U; index++) {
		(void)pthread_join(readers[index].thread, NULL);
		if (readers[index].good == 0)
			all = 0;
	}
	expect("eight threads over four files", all);
	rig_close(&rig);
}

/* A file longer than a copy can be is EFBIG. */
static void
test_huge(
	void)
{
	struct rig rig;
	struct fake_file *file;
	int error;

	rf_fake_reset("huge");
	put_pattern("huge", "huge", 10, 1, OLD_TIME);
	rig_start(&rig, "huge", "cache-huge", BOOT_A);
	file = NULL;
	error = fake_open(rig.session, "huge", 0U, &file);
	expect_number("over 1 TiB", error, EFBIG);
	rig_close(&rig);
}

/* With no room on the disk the answer is ENOSPC. */
static void
test_no_room(
	void)
{
	struct rig rig;
	struct fake_file *file;
	int same;
	int error;

	rf_fake_reset("room");
	put_pattern("room", "f", 4U * MIB, 1, OLD_TIME);
	rig_start(&rig, "room", "cache-room", BOOT_A);
	atomic_store(&disk_free, 0);
	file = NULL;
	error = fake_open(rig.session, "f", 0U, &file);
	if (error == 0) {
		error = read_range(file, 0, 64U * KIB, 1, &same);
		fake_close(file);
	}
	expect_number("no room", error, ENOSPC);
	atomic_store(&disk_free, UINT64_MAX);
	rig_close(&rig);
}

/* A file modified within two seconds of the open is not reused. */
static void
test_young(
	void)
{
	struct rig rig;
	struct fake_file *file;
	unsigned reads;
	int good;

	rf_fake_reset("young");
	put_pattern("young", "f", MIB, 1, (int64_t)time(NULL));
	rig_start(&rig, "young", "cache-young", BOOT_A);
	file = open_file(&rig, "f");
	good = read_good(file, 0, MIB, 1);
	expect("first read", good);
	fake_close(file);
	reads = rf_fake_calls("young", "read");
	sleep_ms(200);
	file = open_file(&rig, "f");
	expect("a young file is not present", fake_present(file) == 0);
	good = read_good(file, 0, MIB, 1);
	expect("second read", good);
	expect("it is read again", rf_fake_calls("young", "read") > reads);
	fake_close(file);
	rig_close(&rig);
}

/* Truncating is refused. */
static void
test_truncate(
	void)
{
	struct rig rig;
	struct fake_file *file;
	int error;

	rf_fake_reset("trunc");
	put_pattern("trunc", "f", 100, 1, OLD_TIME);
	rig_start(&rig, "trunc", "cache-trunc", BOOT_A);
	file = NULL;
	error = fake_open(rig.session, "f", USERFS_OPEN_TRUNCATE, &file);
	expect_number("truncate", error, EROFS);
	rig_close(&rig);
}

/* The next open comes before the RELEASE of the last one is delivered. */
static void
test_held(
	void)
{
	struct rig rig;
	struct fake_file *file;
	int good;

	rf_fake_reset("held");
	put_pattern("held", "f", 2U * MIB, 1, OLD_TIME);
	rig_start(&rig, "held", "cache-held", BOOT_A);
	fake_hold_releases(rig.session);
	file = open_file(&rig, "f");
	good = read_good(file, 0, 2U * MIB, 1);
	expect("first", good);
	fake_close(file);
	file = open_file(&rig, "f");
	good = read_good(file, 0, 2U * MIB, 1);
	expect("second, before the release", good);
	fake_close(file);
	fake_deliver_releases(rig.session);
	file = open_file(&rig, "f");
	good = read_good(file, 0, 2U * MIB, 1);
	expect("third, after the releases", good);
	fake_close(file);
	rig_close(&rig);
}

/* The mount counts the files programs have open. */
static void
test_busy(
	void)
{
	struct rig rig;
	struct fake_file *first;
	struct fake_file *again;
	struct fake_file *other;
	int64_t until;

	rf_fake_reset("busy");
	put_pattern("busy", "a", 100, 1, OLD_TIME);
	put_pattern("busy", "b", 100, 2, OLD_TIME);
	rig_start(&rig, "busy", "cache-busy", BOOT_A);
	expect_number("nothing open", rf_mount_busy(rig.mount), 0);
	first = open_file(&rig, "a");
	expect_number("one open", rf_mount_busy(rig.mount), 1);
	other = open_file(&rig, "b");
	again = open_file(&rig, "a");
	expect_number("two files open, one of them twice", rf_mount_busy(rig.mount), 2);
	fake_close(again);
	fake_close(other);
	fake_close(first);
	/* The RELEASE comes to the daemon a moment after the close. */
	until = now_ms() + 5000;
	while (rf_mount_busy(rig.mount) != 0U && now_ms() < until)
		sleep_ms(1);
	expect_number("closed", rf_mount_busy(rig.mount), 0);
	rig_close(&rig);
}

/* Closing the mount while a read waits ends at once, and what is there still reads. */
static void
test_close_midway(
	void)
{
	struct rig rig;
	struct fake_file *file;
	struct reader reader;
	int64_t began;
	int64_t took;
	int good;

	rf_fake_reset("midway");
	put_pattern("midway", "f", 32U * MIB, 9, OLD_TIME);
	rig_start(&rig, "midway", "cache-midway", BOOT_A);
	hook_hang(8U * MIB, 32U * MIB);
	file = open_file(&rig, "f");
	good = read_good(file, 0, MIB, 9);
	expect("the head", good);

	memset(&reader, 0, sizeof(reader));
	reader.file = file;
	reader.offset = 16U * MIB;
	reader.length = 64U * KIB;
	reader.seed = 9;
	(void)pthread_create(&reader.thread, NULL, reader_main, &reader);
	expect_number("a read hangs", wait_hung(), 0);
	began = now_ms();
	rf_mount_close(rig.mount);
	took = now_ms() - began;
	expect("the close ends within a second", took <= 1000);
	(void)pthread_join(reader.thread, NULL);
	expect("the waiting read ends with an error", reader.error != 0);
	good = read_good(file, 0, MIB, 9);
	expect("what was there still reads", good);
	hook_hang(0, 0);
	fake_close(file);
	rf_server_close(rig.server);
}

/* A new mount reuses the copies; after a restart of the machine only those that were synced. */
static void
test_remount(
	void)
{
	struct rig rig;
	struct fake_file *file;
	unsigned reads;
	int good;
	unsigned round;
	static const char *const boots[] = { BOOT_A, BOOT_A, BOOT_B };

	rf_fake_reset("remount");
	put_pattern("remount", "large", 17U * MIB, 1, OLD_TIME);
	put_pattern("remount", "small", MIB, 2, OLD_TIME);

	for (round = 0; round < 3U; round++) {
		rig_start(&rig, "remount", "cache-remount", boots[round]);
		reads = rf_fake_calls("remount", "read");
		file = open_file(&rig, "large");
		if (round != 0)
			expect("the large copy is present", fake_present(file) == 1);
		good = read_good(file, 0, 17U * MIB, 1);
		expect("the large file", good);
		fake_close(file);
		if (round != 0)
			expect_number("no read of the large one", rf_fake_calls("remount", "read"), reads);

		reads = rf_fake_calls("remount", "read");
		file = open_file(&rig, "small");
		if (round == 1U)
			expect("the small copy is present", fake_present(file) == 1);
		if (round == 2U)
			expect("after a restart the small one is gone", fake_present(file) == 0);
		good = read_good(file, 0, MIB, 2);
		expect("the small file", good);
		fake_close(file);
		if (round == 2U)
			expect("the small one is read again", rf_fake_calls("remount", "read") > reads);
		expect_number("both copies are kept", wait_files(rig.cache, ".map", 2), 0);
		rig_close(&rig);
	}
}

/* 256 MiB in order over a server that takes 20 ms to answer. */
static void
test_speed(
	void)
{
	struct rig rig;
	struct fake_file *file;
	struct rf_fake_plan plan;
	int64_t began;
	int64_t took;
	int good;

	rf_fake_reset("speed");
	put_pattern("speed", "f", 256U * MIB, 1, OLD_TIME);
	rig_start(&rig, "speed", "cache-speed", BOOT_A);
	rf_fake_plain(&plan);
	plan.delay_ms = 20;
	rf_fake_set("speed", &plan);
	file = open_file(&rig, "f");
	began = now_ms();
	good = read_good(file, 0, 256U * MIB, 1);
	took = now_ms() - began;
	expect("the long file", good);
	if (took < 1)
		took = 1;
	(void)printf("speed: %lld KiB/s\n", (long long)(256LL * 1024LL * 1000LL / took));
	fake_close(file);
	rig_close(&rig);
}
