/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Writing files through Remote Files (userland/desktop/remotefiles/mount.c with
 * content.c, folder.c, change.c and edit.c) against the fake backend of
 * tests/remote-backend-fake.c and the fake kernel of tests/cloud-kernel-fake.c:
 * a program's open, write, fsync and close, with the server cut, refusing or
 * slow, and at the end many random runs of them in which nothing a program
 * closed or synced may be lost.
 *
 *   remote-write-host-test SCRATCH RUNS [SEED]
 *
 * RUNS is how many random runs of 40 steps are made.  The daemon is built with
 * its times divided by 20 (RF_TIME_DIV).  The expected values are worked out
 * from what each case does to the program's file and to the server.
 */

#include "userland/desktop/remotefiles/mount.h"

#include "tests/cloud-kernel-fake.h"
#include "tests/remote-backend-fake.h"
#include "userland/base/libuserfs/userfs.h"

#include <sys/stat.h>
#include <sys/types.h>

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define KIB		1024ULL
#define UNIT		(64ULL * KIB)
#define OLD_TIME	1700000000
#define BOOT		"0123456789abcdef0123456789abcdef"

/* Longer than what the server told of a name is believed, which RF_TIME_DIV does not divide. */
#define LIFE_MS		3300

/* The most bytes a file of the cases has, and the files and steps of a random run. */
#define MOST_BYTES	(400U * 1024U)
#define RUN_FILES	3U
#define RUN_STEPS	40U

/* One server, its mount and the program's view of it. */
struct rig {
	struct rf_server *server;
	struct rf_mount *mount;
	struct userfs_session *session;
	char host[32];
	char directory[600];
	char lists[600];
	char cache[600];
	char edits[600];
	int writing;
};

/* Some bytes a file had. */
struct bytes {
	uint8_t *data;
	size_t size;
};

/* One file of a random run, as the program knows it. */
struct run_file {
	char path[32];
	struct fake_file *open;
	struct bytes now;		/* what the program sees while open */
	struct bytes closed;		/* what it last closed */
};

static int test_failures;
static char scratch[512];
static unsigned rigs_made;

/* A rename into the changes' directory fails with this while it is set. */
static atomic_int rename_fails;

/* The sessions of the mounts that are gone; kept, as their programs may still hold files. */
static struct userfs_session *dead_sessions[8192];
static unsigned dead_count;

int __real_rename(const char *from, const char *to);
int __wrap_rename(const char *from, const char *to);
void __wrap_userfs_session_close(struct userfs_session *session);

static int64_t now_ms(void);
static void sleep_ms(int ms);
static void expect(const char *what, int good);
static void expect_number(const char *what, long long got, long long want);
static int ask_nobody(void *context, const struct rf_question *question, struct rf_answer *answer);
static void note_phase(void *context, enum rf_phase phase, int error, const char *detail);
static void rig_start(struct rig *rig, const char *host, const char *name, int writing);
static void rig_close(struct rig *rig);
static void rig_again(struct rig *rig);
static int wait_phase(struct rig *rig, enum rf_phase phase);
static void disconnect(struct rig *rig);
static void reconnect(struct rig *rig);
static void stall(struct rig *rig, int on);
static void plan_error(struct rig *rig, const char *operation, int error);
static void plan_plain(struct rig *rig);
static void fill_bytes(struct bytes *bytes, size_t size, unsigned seed);
static void set_bytes(struct bytes *bytes, const void *data, size_t size);
static void free_bytes(struct bytes *bytes);
static int same_bytes(const struct bytes *a, const struct bytes *b);
static void put(const char *host, const char *path, const struct bytes *bytes);
static int server_has(const char *host, const char *path, const struct bytes *bytes);
static int wait_server(const char *host, const char *path, const struct bytes *bytes);
static int edit_has(const struct rig *rig, const char *path, const struct bytes *bytes);
static unsigned count_records(const struct rig *rig);
static int wait_records(const struct rig *rig, unsigned count);
static int wait_unsent(struct rig *rig, unsigned waiting, unsigned blocked);
static int read_all(struct fake_file *file, struct bytes *bytes);
static int write_range(struct fake_file *file, uint64_t offset, const uint8_t *data, size_t length);
static struct fake_file *open_file(struct rig *rig, const char *path, uint32_t flags);
static time_t close_timed(struct fake_file *file);
static void test_read_only_mount(void);
static void test_save(void);
static void test_server_read_only(void);
static void test_disconnected(void);
static void test_truncate(void);
static void test_truncate_unused(void);
static void test_truncate_sending(void);
static void test_release_late(void);
static void test_again_and_again(void);
static void test_sync(void);
static void test_refused(void);
static void test_other_writer(void);
static void test_removed_unsent(void);
static void test_told_gone(void);
static void test_folder_removed(void);
static void test_removed_folding(void);
static void test_removed_sent(void);
static void refuse_change(struct rig *rig, const char *path, struct bytes *want);
static void test_growing(void);
static void test_growing_other(void);
static void test_left(void);
static void test_left_open(void);
static void test_no_room(void);
static void test_told_no_room(void);
static void note_trouble(void *context, const struct rf_change_state *state);
static void test_random(unsigned runs, unsigned seed);
static void run_case(const char *name, void (*body)(void));

/*
 * Runs every case, then the random runs.
 */
int
main(
	int argc,
	char **argv)
{
	unsigned runs;
	unsigned seed;
	int written;
	char *made;

	/* Each run works in a directory of its own. */
	if (argc < 3) {
		(void)fprintf(stderr, "usage: %s SCRATCH RUNS [SEED]\n", argv[0]);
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
	runs = (unsigned)strtoul(argv[2], NULL, 10);
	seed = 20261231U;
	if (argc > 3)
		seed = (unsigned)strtoul(argv[3], NULL, 10);

	/* Each line is flushed, so a case that stops the program is seen. */
	(void)setvbuf(stdout, NULL, _IOLBF, 0);
	run_case("read-only mount", test_read_only_mount);
	run_case("save", test_save);
	run_case("server read-only", test_server_read_only);
	run_case("disconnected", test_disconnected);
	run_case("truncate", test_truncate);
	run_case("truncate unused", test_truncate_unused);
	run_case("truncate while sending", test_truncate_sending);
	run_case("release late", test_release_late);
	run_case("again and again", test_again_and_again);
	run_case("sync", test_sync);
	run_case("refused", test_refused);
	run_case("other writer", test_other_writer);
	run_case("removed, not sent", test_removed_unsent);
	run_case("told gone for a while", test_told_gone);
	run_case("folder removed, not sent", test_folder_removed);
	run_case("removed, names that fold", test_removed_folding);
	run_case("removed, nothing unsent", test_removed_sent);
	run_case("growing", test_growing);
	run_case("growing, another writer", test_growing_other);
	run_case("left", test_left);
	run_case("left open", test_left_open);
	run_case("no room", test_no_room);
	run_case("no room on the server, told", test_told_no_room);
	test_random(runs, seed);

	if (test_failures != 0) {
		(void)printf("write: %d checks failed\n", test_failures);
		return 1;
	}
	(void)printf("write: all checks passed\n");
	return 0;
}

/* Runs one case and says how long it took. */
static void
run_case(
	const char *name,
	void (*body)(void))
{
	int64_t start;
	int before;

	(void)printf("case: %s\n", name);
	before = test_failures;
	start = now_ms();
	body();
	(void)printf("case: %s %s (%lld ms)\n", name, test_failures == before ? "ok" : "failed", (long long)(now_ms() - start));
}

/* Fails a rename into the changes' directory while the test says so. */
int
__wrap_rename(
	const char *from,
	const char *to)
{
	int error;
	const char *inside;

	error = atomic_load(&rename_fails);
	inside = strstr(to, "-edit/");
	if (error != 0 && inside != NULL) {
		errno = error;
		return -1;
	}
	return __real_rename(from, to);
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

/* Connects and mounts, writing when writing is set, with the directories of name. */
static void
rig_start(
	struct rig *rig,
	const char *host,
	const char *name,
	int writing)
{
	memset(rig, 0, sizeof(*rig));
	(void)snprintf(rig->host, sizeof(rig->host), "%s", host);
	(void)snprintf(rig->cache, sizeof(rig->cache), "%s/%s-cache", scratch, name);
	(void)snprintf(rig->edits, sizeof(rig->edits), "%s/%s-edit", scratch, name);
	rig->writing = writing;
	rig_again(rig);
}

/* Connects and mounts again with the same copies and changes. */
static void
rig_again(
	struct rig *rig)
{
	struct rf_server_options options;
	struct rf_mount_options mount;
	int error;

	rigs_made++;
	(void)snprintf(rig->directory, sizeof(rig->directory), "%s/mnt%u", scratch, rigs_made);
	(void)snprintf(rig->lists, sizeof(rig->lists), "%s/lists%u", scratch, rigs_made);
	error = 0;
	if (mkdir(rig->directory, 0700) != 0 || mkdir(rig->lists, 0700) != 0)
		error = errno;
	expect_number("the rig's directories", error, 0);

	rf_server_defaults(&options);
	options.backend = &rf_fake_backend;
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
	options.grace_ms = 100;
	options.silence_ms = 20000;
	options.probe_ms = 10000;
	options.wake_ms = 300;
	error = rf_server_open(&options, &rig->server);
	if (error == 0)
		error = wait_phase(rig, RF_PHASE_CONNECTED);

	memset(&mount, 0, sizeof(mount));
	mount.server = rig->server;
	mount.scheme = "fake";
	mount.host = rig->host;
	mount.directory = rig->directory;
	mount.lists = rig->lists;
	mount.cache = rig->cache;
	mount.boot = BOOT;
	mount.wait_seconds = 15;
	mount.troubled = note_trouble;
	if (rig->writing != 0)
		mount.edits = rig->edits;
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

/* Cuts the server and lets no connection open again. */
static void
disconnect(
	struct rig *rig)
{
	struct fake_entry *entries;
	int64_t until;
	size_t count;

	plan_error(rig, "open", ENOTCONN);
	rf_fake_cut(rig->host);
	until = now_ms() + 5000;
	while (rf_server_phase(rig->server) == RF_PHASE_CONNECTED && now_ms() < until) {
		entries = NULL;
		if (fake_list(rig->session, "", &entries, &count) == 0)
			free(entries);
		sleep_ms(20);
	}
	expect("disconnected", rf_server_phase(rig->server) != RF_PHASE_CONNECTED);
}

/* Lets the server be reached again and waits for it. */
static void
reconnect(
	struct rig *rig)
{
	plan_plain(rig);
	expect_number("reconnected", wait_phase(rig, RF_PHASE_CONNECTED), 0);
}

/* Holds back every answer of the server, or lets them go. */
static void
stall(
	struct rig *rig,
	int on)
{
	rf_fake_stall(rig->host, on);
}

/* Makes every call of an operation answer error. */
static void
plan_error(
	struct rig *rig,
	const char *operation,
	int error)
{
	struct rf_fake_plan plan;

	rf_fake_plain(&plan);
	plan.operation = operation;
	plan.error = error;
	rf_fake_set(rig->host, &plan);
}

/* Gives the server its plain plan. */
static void
plan_plain(
	struct rig *rig)
{
	struct rf_fake_plan plan;

	rf_fake_plain(&plan);
	rf_fake_set(rig->host, &plan);
}

/* Makes size bytes told apart by seed. */
static void
fill_bytes(
	struct bytes *bytes,
	size_t size,
	unsigned seed)
{
	size_t at;

	bytes->data = malloc(size + 1U);
	if (bytes->data == NULL)
		exit(1);
	bytes->size = size;
	for (at = 0; at < size; at++)
		bytes->data[at] = (uint8_t)(((at + (size_t)seed * 977U) * 0x9e3779b97f4a7c15ULL) >> 56);
}

/* Copies bytes into one of the test's. */
static void
set_bytes(
	struct bytes *bytes,
	const void *data,
	size_t size)
{
	uint8_t *made;

	made = malloc(size + 1U);
	if (made == NULL)
		exit(1);
	if (size != 0U)
		memcpy(made, data, size);
	free(bytes->data);
	bytes->data = made;
	bytes->size = size;
}

/* Frees one of the test's. */
static void
free_bytes(
	struct bytes *bytes)
{
	free(bytes->data);
	bytes->data = NULL;
	bytes->size = 0;
}

/* Tells whether two are the same. */
static int
same_bytes(
	const struct bytes *a,
	const struct bytes *b)
{
	if (a->size != b->size)
		return 0;
	if (a->size == 0U)
		return 1;
	return memcmp(a->data, b->data, a->size) == 0;
}

/* Another client writes a file. */
static void
put(
	const char *host,
	const char *path,
	const struct bytes *bytes)
{
	int error;

	error = rf_fake_put(host, path, bytes->data, bytes->size, 0644, OLD_TIME);
	expect_number("put", error, 0);
}

/* Tells whether the server's file has the bytes. */
static int
server_has(
	const char *host,
	const char *path,
	const struct bytes *bytes)
{
	struct bytes there;
	void *data;
	size_t size;
	int error;
	int same;

	data = NULL;
	size = 0;
	error = rf_fake_get(host, path, &data, &size);
	if (error != 0)
		return 0;
	there.data = data;
	there.size = size;
	same = same_bytes(&there, bytes);
	free(data);
	return same;
}

/* Waits up to five seconds for the server to have the bytes. */
static int
wait_server(
	const char *host,
	const char *path,
	const struct bytes *bytes)
{
	int64_t until;

	until = now_ms() + 5000;
	while (server_has(host, path, bytes) == 0) {
		if (now_ms() > until)
			return 0;
		sleep_ms(5);
	}
	return 1;
}

/* Tells whether a change of path with its record holds the bytes on the disk. */
static int
edit_has(
	const struct rig *rig,
	const char *path,
	const struct bytes *bytes)
{
	DIR *directory;
	struct dirent *entry;
	char name[1200];
	char line[600];
	char text[16384];
	struct bytes there;
	struct stat status;
	ssize_t got;
	size_t length;
	uint8_t *data;
	int opened;
	int found;

	directory = opendir(rig->edits);
	if (directory == NULL)
		return 0;
	found = 0;
	(void)snprintf(line, sizeof(line), "\npath %s\n", path);
	while (found == 0 && (entry = readdir(directory)) != NULL) {
		length = strlen(entry->d_name);
		if (length < 5U || strcmp(entry->d_name + length - 5U, ".edit") != 0)
			continue;

		/* The record names the path. */
		(void)snprintf(name, sizeof(name), "%s/%s", rig->edits, entry->d_name);
		opened = open(name, O_RDONLY);
		if (opened < 0)
			continue;
		got = read(opened, text, sizeof(text) - 1U);
		(void)close(opened);
		if (got <= 0)
			continue;
		text[got] = '\0';
		if (strstr(text, line) == NULL)
			continue;

		/* The bytes beside it. */
		name[strlen(name) - 5U] = '\0';
		opened = open(name, O_RDONLY);
		if (opened < 0)
			continue;
		data = NULL;
		if (fstat(opened, &status) == 0 && (size_t)status.st_size == bytes->size)
			data = malloc(bytes->size + 1U);
		if (data != NULL) {
			got = pread(opened, data, bytes->size, 0);
			there.data = data;
			there.size = bytes->size;
			if (got == (ssize_t)bytes->size)
				found = same_bytes(&there, bytes);
			free(data);
		}
		(void)close(opened);
	}
	(void)closedir(directory);
	return found;
}

/* Counts the records of the changes on the disk. */
static unsigned
count_records(
	const struct rig *rig)
{
	DIR *directory;
	struct dirent *entry;
	size_t length;
	unsigned count;

	directory = opendir(rig->edits);
	if (directory == NULL)
		return 0;
	count = 0;
	while ((entry = readdir(directory)) != NULL) {
		length = strlen(entry->d_name);
		if (length >= 5U && strcmp(entry->d_name + length - 5U, ".edit") == 0)
			count++;
	}
	(void)closedir(directory);
	return count;
}

/* Waits up to five seconds for that many records. */
static int
wait_records(
	const struct rig *rig,
	unsigned count)
{
	int64_t until;

	until = now_ms() + 5000;
	while (count_records(rig) != count) {
		if (now_ms() > until)
			return 0;
		sleep_ms(5);
	}
	return 1;
}

/* Waits up to five seconds for the mount's count of what is not sent. */
static int
wait_unsent(
	struct rig *rig,
	unsigned waiting,
	unsigned blocked)
{
	unsigned now_waiting;
	unsigned now_blocked;
	int64_t until;

	until = now_ms() + 5000;
	for (;;) {
		rf_mount_unsent(rig->mount, &now_waiting, &now_blocked);
		if (now_waiting == waiting && now_blocked == blocked)
			return 1;
		if (now_ms() > until) {
			(void)printf("unsent: %u waiting, %u blocked\n", now_waiting, now_blocked);
			return 0;
		}
		sleep_ms(5);
	}
}

/* Reads a whole open file. */
static int
read_all(
	struct fake_file *file,
	struct bytes *bytes)
{
	uint8_t *data;
	uint64_t size;
	size_t got;
	size_t done;
	int error;

	size = fake_size(file);
	data = malloc((size_t)size + 1U);
	if (data == NULL)
		exit(1);
	for (done = 0; done < size; done += got) {
		error = fake_read(file, done, data + done, (size_t)size - done, &got);
		if (error != 0 || got == 0U) {
			free(data);
			return error != 0 ? error : EIO;
		}
	}
	free(bytes->data);
	bytes->data = data;
	bytes->size = (size_t)size;
	return 0;
}

/* Writes a range of an open file. */
static int
write_range(
	struct fake_file *file,
	uint64_t offset,
	const uint8_t *data,
	size_t length)
{
	return fake_write(file, offset, data, length);
}

/* A program's open; ends the test when it cannot. */
static struct fake_file *
open_file(
	struct rig *rig,
	const char *path,
	uint32_t flags)
{
	struct fake_file *file;
	int error;

	file = NULL;
	error = fake_open(rig->session, path, flags, &file);
	expect_number("open", error, 0);
	if (error != 0)
		exit(1);
	return file;
}

/* Closes a file and gives the time its bytes were last changed. */
static time_t
close_timed(
	struct fake_file *file)
{
	struct stat status;

	fake_flush(file);
	memset(&status, 0, sizeof(status));
	expect("fstat", fstat(fake_descriptor(file), &status) == 0);
	fake_close(file);
	return status.st_mtime;
}

/* Without a directory for the changes the mount writes nothing. */
static void
test_read_only_mount(void)
{
	struct rig rig;
	struct fake_file *file;
	struct bytes old;
	struct bytes read;
	int error;

	rf_fake_reset("ro");
	fill_bytes(&old, 100U * KIB, 1U);
	put("ro", "notes", &old);
	rig_start(&rig, "ro", "ro", 0);
	expect("read-only: mounted read-only", (fake_mount_flags(rig.session) & USERFS_MOUNT_READONLY) != 0U);

	file = NULL;
	error = fake_open(rig.session, "notes", USERFS_OPEN_TRUNCATE, &file);
	expect_number("read-only: a truncating open", error, EROFS);

	file = open_file(&rig, "notes", 0U);
	memset(&read, 0, sizeof(read));
	expect_number("read-only: read", read_all(file, &read), 0);
	expect("read-only: the bytes", same_bytes(&read, &old));

	/* The kernel refuses to write on a read-only mount before the daemon is asked. */
	expect_number("read-only: a write", fake_write(file, 0U, "new", 3U), EROFS);
	expect_number("read-only: a truncation", fake_truncate(file, 0U), EROFS);
	fake_close(file);

	expect("read-only: the server is as it was", server_has("ro", "notes", &old));
	expect_number("read-only: nothing is kept", count_records(&rig), 0);
	rig_close(&rig);
	free_bytes(&old);
	free_bytes(&read);
}

/* A line changed and saved: one write of one unit, the record gone, the saved time kept. */
static void
test_save(void)
{
	struct rig rig;
	struct fake_file *file;
	struct rf_fake_plan plan;
	struct userfs_attr attr;
	struct bytes want;
	struct bytes read;
	unsigned writes;
	time_t saved;

	rf_fake_reset("save");
	fill_bytes(&want, 100U * KIB, 2U);
	put("save", "notes.txt", &want);

	/* The server cannot set times, so it keeps its own of the write. */
	rf_fake_plain(&plan);
	plan.can &= ~(unsigned)RF_CAN_TIME;
	rf_fake_set("save", &plan);
	rig_start(&rig, "save", "save", 1);
	expect("save: mounted writable", (fake_mount_flags(rig.session) & USERFS_MOUNT_READONLY) == 0U);

	file = open_file(&rig, "notes.txt", 0U);
	memset(&read, 0, sizeof(read));
	expect_number("save: read first", read_all(file, &read), 0);
	memcpy(want.data + 1000, "another line\n", 13);
	writes = rf_fake_calls("save", "write");
	stall(&rig, 1);
	expect_number("save: write", write_range(file, 1000, (const uint8_t *)"another line\n", 13), 0);
	saved = close_timed(file);
	sleep_ms(1100);
	stall(&rig, 0);

	expect("save: the server has it", wait_server("save", "notes.txt", &want));
	expect("save: the record goes", wait_records(&rig, 0U));
	expect_number("save: one write", rf_fake_calls("save", "write") - writes, 1);

	/* The time stays the one of the save, not the server's later one. */
	expect_number("save: stat", fake_stat(rig.session, "notes.txt", &attr), 0);
	expect_number("save: the saved time", attr.mtime, saved);
	expect_number("save: the size", attr.size, 100U * KIB);

	/* It reads as saved. */
	file = open_file(&rig, "notes.txt", 0U);
	expect_number("save: read", read_all(file, &read), 0);
	expect("save: the bytes", same_bytes(&read, &want));
	fake_close(file);
	rig_close(&rig);
	free_bytes(&want);
	free_bytes(&read);
}

/* A read-only server takes no change. */
static void
test_server_read_only(void)
{
	struct rig rig;
	struct fake_file *file;
	struct rf_fake_plan plan;
	struct bytes old;
	int error;

	rf_fake_reset("sro");
	fill_bytes(&old, 10U * KIB, 3U);
	put("sro", "f", &old);
	rf_fake_plain(&plan);
	plan.read_only = 1;
	rf_fake_set("sro", &plan);
	rig_start(&rig, "sro", "sro", 1);

	file = open_file(&rig, "f", 0U);
	error = write_range(file, 0, (const uint8_t *)"x", 1);
	expect_number("server read-only: write", error, EROFS);
	fake_close(file);
	file = NULL;
	error = fake_open(rig.session, "f", USERFS_OPEN_TRUNCATE, &file);
	expect_number("server read-only: a truncating open", error, EROFS);
	expect("server read-only: unchanged", server_has("sro", "f", &old));
	expect_number("server read-only: nothing is kept", count_records(&rig), 0);
	rig_close(&rig);
	free_bytes(&old);
}

/* Written while the server is away: taken, opened again from the disk, and sent once it is back. */
static void
test_disconnected(void)
{
	struct rig rig;
	struct fake_file *file;
	struct userfs_attr attr;
	struct bytes want;
	struct bytes read;

	rf_fake_reset("cut");
	fill_bytes(&want, 200U * KIB, 4U);
	put("cut", "f", &want);
	rig_start(&rig, "cut", "cut", 1);

	file = open_file(&rig, "f", 0U);
	memset(&read, 0, sizeof(read));
	expect_number("cut: read", read_all(file, &read), 0);
	disconnect(&rig);

	memcpy(want.data + 70000, "written while away", 18);
	expect_number("cut: write", write_range(file, 70000, (const uint8_t *)"written while away", 18), 0);
	fake_close(file);

	/* Opening it again does not ask the server, and reads the new bytes. */
	file = open_file(&rig, "f", 0U);
	expect("cut: every byte is there", fake_present(file) == 1);
	expect_number("cut: read again", read_all(file, &read), 0);
	expect("cut: the new bytes", same_bytes(&read, &want));
	expect_number("cut: stat", fake_stat(rig.session, "f", &attr), 0);
	expect_number("cut: the size", attr.size, 200U * KIB);
	fake_close(file);
	expect("cut: waiting", wait_unsent(&rig, 1U, 0U));
	expect("cut: kept on the disk", edit_has(&rig, "f", &want));

	reconnect(&rig);
	expect("cut: sent", wait_server("cut", "f", &want));
	expect("cut: the record goes", wait_records(&rig, 0U));
	rig_close(&rig);
	free_bytes(&want);
	free_bytes(&read);
}

/* A truncating open leaves the server alone until the new bytes are closed. */
static void
test_truncate(void)
{
	struct rig rig;
	struct fake_file *file;
	struct bytes old;
	struct bytes want;
	struct userfs_attr attr;

	rf_fake_reset("trunc");
	fill_bytes(&old, 150U * KIB, 5U);
	put("trunc", "f", &old);
	rig_start(&rig, "trunc", "trunc", 1);

	file = open_file(&rig, "f", USERFS_OPEN_TRUNCATE);
	expect_number("trunc: empty", (long long)fake_size(file), 0);
	sleep_ms(100);
	expect("trunc: the server as before", server_has("trunc", "f", &old));
	expect_number("trunc: stat while open", fake_stat(rig.session, "f", &attr), 0);
	expect_number("trunc: size while open", attr.size, 0);
	fill_bytes(&want, 3U * KIB, 6U);
	expect_number("trunc: write", write_range(file, 0, want.data, want.size), 0);
	fake_close(file);
	expect("trunc: sent", wait_server("trunc", "f", &want));
	expect("trunc: the record goes", wait_records(&rig, 0U));
	rig_close(&rig);
	free_bytes(&old);
	free_bytes(&want);
}

/* A truncating open nobody used changes nothing, on the server or on the disk. */
static void
test_truncate_unused(void)
{
	struct rig rig;
	struct fake_file *file;
	struct bytes old;
	struct bytes want;
	int error;

	rf_fake_reset("unused");
	fill_bytes(&old, 80U * KIB, 7U);
	put("unused", "f", &old);
	rig_start(&rig, "unused", "unused", 1);

	/* The kernel's caller did not take the answer. */
	fake_unused_next(rig.session);
	file = NULL;
	error = fake_open(rig.session, "f", USERFS_OPEN_TRUNCATE, &file);
	expect("unused: the open fails", error != 0 && file == NULL);
	expect("unused: nothing is kept", wait_records(&rig, 0U));
	sleep_ms(100);
	expect("unused: the server as before", server_has("unused", "f", &old));

	/* Over a change not sent yet: the older change goes on. */
	want.data = NULL;
	set_bytes(&want, old.data, old.size);
	file = open_file(&rig, "f", 0U);
	expect_number("unused: read first", read_all(file, &want), 0);
	stall(&rig, 1);
	memcpy(want.data, "older change", 12);
	expect_number("unused: write", write_range(file, 0, (const uint8_t *)"older change", 12), 0);
	fake_close(file);
	fake_unused_next(rig.session);
	file = NULL;
	error = fake_open(rig.session, "f", USERFS_OPEN_TRUNCATE, &file);
	expect("unused: the second open fails", error != 0 && file == NULL);
	stall(&rig, 0);
	expect("unused: the older change is sent", wait_server("unused", "f", &want));
	expect("unused: and ends", wait_records(&rig, 0U));
	rig_close(&rig);
	free_bytes(&old);
	free_bytes(&want);
}

/* A file opened with truncation while its older change is being sent. */
static void
test_truncate_sending(void)
{
	struct rf_fake_plan plan;
	struct rig rig;
	struct fake_file *file;
	struct bytes first;
	struct bytes second;
	int64_t start;

	rf_fake_reset("over");
	fill_bytes(&first, 3U * UNIT, 8U);
	put("over", "f", &first);
	rig_start(&rig, "over", "over", 1);

	file = open_file(&rig, "f", 0U);
	memset(&second, 0, sizeof(second));
	expect_number("over: read first", read_all(file, &second), 0);
	free_bytes(&second);

	/*
	 * The first change is being sent, its calls slow, when the file is opened
	 * again: the open waits for the calls before the write and gives the write up.
	 */
	rf_fake_plain(&plan);
	plan.delay_ms = 1500;
	rf_fake_set(rig.host, &plan);
	memset(first.data, 'A', first.size);
	expect_number("over: write", write_range(file, 0, first.data, first.size), 0);
	fake_close(file);
	sleep_ms(100);

	start = now_ms();
	file = open_file(&rig, "f", USERFS_OPEN_TRUNCATE);
	expect("over: the write is given up for the open", now_ms() - start < 5000);
	fill_bytes(&second, 2U * UNIT + 100U, 9U);
	expect_number("over: the second write", write_range(file, 0, second.data, second.size), 0);
	fake_close(file);
	plan_plain(&rig);
	expect("over: the newer one is what stays", wait_server("over", "f", &second));
	expect("over: nothing is left", wait_records(&rig, 0U));
	sleep_ms(100);
	expect("over: and it stays", server_has("over", "f", &second));
	rig_close(&rig);
	free_bytes(&first);
	free_bytes(&second);
}

/* What an opening thread of test_release_late does. */
struct late {
	struct rig *rig;
	struct fake_file *file;
	int error;
	atomic_int done;
};

/* Opens in a thread, as the open waits for the RELEASE before it. */
static void *
late_main(
	void *argument)
{
	struct late *late;

	late = argument;
	late->error = fake_open(late->rig->session, "f", 0U, &late->file);
	atomic_store(&late->done, 1);
	return NULL;
}

/* An OPEN that reaches the daemon before the RELEASE of the content before it. */
static void
test_release_late(void)
{
	struct rig rig;
	struct fake_file *file;
	struct bytes want;
	struct bytes read;
	struct late late;
	pthread_t thread;

	rf_fake_reset("late");
	fill_bytes(&want, 70U * KIB, 10U);
	put("late", "f", &want);
	rig_start(&rig, "late", "late", 1);

	file = open_file(&rig, "f", 0U);
	memcpy(want.data, "held", 4);
	expect_number("late: write", write_range(file, 0, (const uint8_t *)"held", 4), 0);
	fake_hold_releases(rig.session);
	fake_close(file);

	memset(&late, 0, sizeof(late));
	late.rig = &rig;
	atomic_init(&late.done, 0);
	expect_number("late: thread", pthread_create(&thread, NULL, late_main, &late), 0);
	sleep_ms(200);
	expect("late: the open waits for the release", atomic_load(&late.done) == 0);
	fake_deliver_releases(rig.session);
	(void)pthread_join(thread, NULL);
	expect_number("late: open", late.error, 0);
	if (late.error == 0) {
		memset(&read, 0, sizeof(read));
		expect_number("late: read", read_all(late.file, &read), 0);
		expect("late: the new bytes", same_bytes(&read, &want));
		fake_close(late.file);
		free_bytes(&read);
	}
	fake_deliver_releases(rig.session);
	expect("late: sent", wait_server("late", "f", &want));
	rig_close(&rig);
	free_bytes(&want);
}

/* Write, close, open and read, a thousand times, half of them with the server away. */
static void
test_again_and_again(void)
{
	struct rig rig;
	struct fake_file *file;
	struct bytes want;
	struct bytes read;
	unsigned round;
	uint8_t mark[8];
	int failed;
	int error;

	rf_fake_reset("again");
	fill_bytes(&want, 130U * KIB, 11U);
	put("again", "f", &want);
	rig_start(&rig, "again", "again", 1);

	file = open_file(&rig, "f", 0U);
	memset(&read, 0, sizeof(read));
	expect_number("again: read", read_all(file, &read), 0);
	fake_close(file);

	failed = 0;
	for (round = 0; round < 1000U && failed == 0; round++) {
		if (round == 500U)
			disconnect(&rig);
		(void)snprintf((char *)mark, sizeof(mark), "%06u", round);
		file = open_file(&rig, "f", 0U);
		error = write_range(file, (round * 997U) % (129U * KIB), mark, 6);
		memcpy(want.data + (round * 997U) % (129U * KIB), mark, 6);
		fake_close(file);
		file = open_file(&rig, "f", 0U);
		if (error == 0)
			error = read_all(file, &read);
		fake_close(file);
		if (error != 0 || same_bytes(&read, &want) == 0) {
			(void)printf("again: round %u: error %d\n", round, error);
			failed = 1;
		}
	}
	expect("again: every round reads what was closed", failed == 0);
	reconnect(&rig);
	expect("again: sent", wait_server("again", "f", &want));
	expect("again: nothing is left", wait_records(&rig, 0U));
	rig_close(&rig);
	free_bytes(&want);
	free_bytes(&read);
}

/* fsync gives 0 only when the server has it, and says why when it cannot. */
static void
test_sync(void)
{
	struct rig rig;
	struct fake_file *file;
	struct rf_fake_plan plan;
	struct bytes want;
	struct bytes read;
	int64_t began;

	rf_fake_reset("sync");
	fill_bytes(&want, 40U * KIB, 12U);
	put("sync", "f", &want);
	rig_start(&rig, "sync", "sync", 1);

	/* A file that was not changed. */
	file = open_file(&rig, "f", 0U);
	expect_number("sync: unchanged", fake_sync(file), 0);
	memset(&read, 0, sizeof(read));
	expect_number("sync: read", read_all(file, &read), 0);

	memcpy(want.data, "synced", 6);
	expect_number("sync: write", write_range(file, 0, (const uint8_t *)"synced", 6), 0);
	expect_number("sync: fsync", fake_sync(file), 0);
	expect("sync: the server has it at once", server_has("sync", "f", &want));

	/* The server away: ENETUNREACH, and the bytes stay. */
	disconnect(&rig);
	memcpy(want.data, "away!!", 6);
	expect_number("sync: write away", write_range(file, 0, (const uint8_t *)"away!!", 6), 0);
	expect_number("sync: fsync away", fake_sync(file), ENETUNREACH);
	expect("sync: kept away", edit_has(&rig, "f", &want));
	reconnect(&rig);

	/* The next fsync sends what was kept. */
	expect_number("sync: fsync once back", fake_sync(file), 0);
	expect("sync: sent when back", server_has("sync", "f", &want));

	/* A server that does not answer: ETIMEDOUT after the wait. */
	stall(&rig, 1);
	memcpy(want.data, "silent", 6);
	expect_number("sync: write silent", write_range(file, 0, (const uint8_t *)"silent", 6), 0);
	began = now_ms();
	expect_number("sync: fsync silent", fake_sync(file), ETIMEDOUT);
	expect("sync: it waited its time", now_ms() - began >= 1000);
	stall(&rig, 0);
	expect("sync: sent after the silence", wait_server("sync", "f", &want));
	fake_close(file);
	expect("sync: nothing left", wait_records(&rig, 0U));

	/* A server without a flush still gets every byte before fsync answers 0. */
	rf_fake_plain(&plan);
	plan.can &= ~(unsigned)RF_CAN_FLUSH;
	rf_fake_set("sync", &plan);
	file = open_file(&rig, "f", 0U);
	memcpy(want.data, "noflus", 6);
	expect_number("sync: write without flush", write_range(file, 0, (const uint8_t *)"noflus", 6), 0);
	expect_number("sync: fsync without flush", fake_sync(file), 0);
	expect("sync: the server has it", server_has("sync", "f", &want));
	fake_close(file);
	expect("sync: ends", wait_records(&rig, 0U));
	rig_close(&rig);
	free_bytes(&want);
	free_bytes(&read);
}

/* The server refuses the write: blocked, told to fsync, and tried again when asked. */
static void
test_refused(void)
{
	struct rig rig;
	struct fake_file *file;
	struct bytes old;
	struct bytes want;
	struct bytes read;

	rf_fake_reset("refuse");
	fill_bytes(&old, 90U * KIB, 13U);
	put("refuse", "f", &old);
	rig_start(&rig, "refuse", "refuse", 1);

	want.data = NULL;
	set_bytes(&want, old.data, old.size);
	file = open_file(&rig, "f", 0U);
	memset(&read, 0, sizeof(read));
	expect_number("refused: read", read_all(file, &read), 0);
	plan_error(&rig, "write", EACCES);
	memcpy(want.data, "refused", 7);
	expect_number("refused: write", write_range(file, 0, (const uint8_t *)"refused", 7), 0);
	fake_close(file);
	expect("refused: blocked", wait_unsent(&rig, 0U, 1U));
	expect("refused: kept", edit_has(&rig, "f", &want));
	expect("refused: the server as before", server_has("refuse", "f", &old));

	/* It is still opened from the disk, and fsync says why. */
	file = open_file(&rig, "f", 0U);
	expect_number("refused: read again", read_all(file, &read), 0);
	expect("refused: the new bytes", same_bytes(&read, &want));
	expect_number("refused: fsync", fake_sync(file), EACCES);

	/* Once the server takes it, an fsync tries once more. */
	plan_plain(&rig);
	expect_number("refused: fsync again", fake_sync(file), 0);
	expect("refused: sent", server_has("refuse", "f", &want));
	fake_close(file);
	expect("refused: nothing left", wait_records(&rig, 0U));
	rig_close(&rig);
	free_bytes(&old);
	free_bytes(&want);
	free_bytes(&read);
}

/* Somebody else changes or removes the file before it is sent: it is not overwritten. */
static void
test_other_writer(void)
{
	struct rig rig;
	struct fake_file *file;
	struct bytes theirs;
	struct bytes want;
	struct bytes read;
	int case_number;
	const char *path;

	rf_fake_reset("other");
	rig_start(&rig, "other", "other", 1);

	for (case_number = 0; case_number < 2; case_number++) {
		path = case_number == 0 ? "changed" : "removed";
		fill_bytes(&want, 20U * KIB, 14U);
		put("other", path, &want);
		file = open_file(&rig, path, 0U);
		memset(&read, 0, sizeof(read));
		expect_number("other: read", read_all(file, &read), 0);
		stall(&rig, 1);
		memcpy(want.data, "mine", 4);
		expect_number("other: write", write_range(file, 0, (const uint8_t *)"mine", 4), 0);
		fill_bytes(&theirs, 21U * KIB, 15U);
		if (case_number == 0)
			put("other", path, &theirs);
		else
			expect_number("other: remove", rf_fake_take("other", path), 0);
		fake_close(file);
		stall(&rig, 0);
		expect("other: blocked", wait_unsent(&rig, 0U, (unsigned)case_number + 1U));
		if (case_number == 0)
			expect("other: theirs stays", server_has("other", path, &theirs));
		expect("other: mine is kept", edit_has(&rig, path, &want));
		free_bytes(&want);
		free_bytes(&theirs);
		free_bytes(&read);
	}
	rig_close(&rig);
}

/* Changes a file while the server refuses to write it, so that the change stays here; want becomes what it holds. */
static void
refuse_change(
	struct rig *rig,
	const char *path,
	struct bytes *want)
{
	struct fake_file *file;

	file = open_file(rig, path, 0U);
	expect_number("unsent: read", read_all(file, want), 0);
	plan_error(rig, "write", EACCES);
	memcpy(want->data, "mine", 4);
	expect_number("unsent: write", write_range(file, 0, (const uint8_t *)"mine", 4), 0);
	fake_close(file);
	expect("unsent: blocked", wait_unsent(rig, 0U, 1U));
}

/*
 * The server loses a file whose change it does not have, and later another
 * client makes one of that name: programs go on with the file as it is here,
 * in one change, and the other's file is left alone.
 */
static void
test_removed_unsent(void)
{
	struct rig rig;
	struct fake_file *file;
	struct userfs_attr attr;
	struct bytes want;
	struct bytes theirs;
	struct bytes read;
	int error;

	rf_fake_reset("away");
	fill_bytes(&want, 20U * KIB, 30U);
	fill_bytes(&theirs, 21U * KIB, 31U);
	put("away", "f", &want);
	rig_start(&rig, "away", "away", 1);
	refuse_change(&rig, "f", &want);

	/* What was told of the name before is too old to be used. */
	expect_number("removed: remove", rf_fake_take("away", "f"), 0);
	sleep_ms(LIFE_MS);
	error = fake_stat(rig.session, "f", &attr);
	expect_number("removed: stat", error, 0);
	if (error == 0)
		expect_number("removed: the size here", attr.size, 20U * KIB);

	/* It is opened and saved again as if the server had it. */
	memset(&read, 0, sizeof(read));
	file = open_file(&rig, "f", 0U);
	expect_number("removed: read", read_all(file, &read), 0);
	expect("removed: the bytes here", same_bytes(&read, &want));
	memcpy(want.data + 100, "again", 5);
	expect_number("removed: write", write_range(file, 100, (const uint8_t *)"again", 5), 0);
	fake_close(file);
	expect("removed: blocked", wait_unsent(&rig, 0U, 1U));
	expect("removed: one record", wait_records(&rig, 1U));
	expect("removed: kept", edit_has(&rig, "f", &want));

	/* Another client's new file of the name. */
	put("away", "f", &theirs);
	sleep_ms(LIFE_MS);
	file = open_file(&rig, "f", 0U);
	expect_number("made again: read", read_all(file, &read), 0);
	expect("made again: the bytes here", same_bytes(&read, &want));
	memcpy(want.data + 200, "more", 4);
	expect_number("made again: write", write_range(file, 200, (const uint8_t *)"more", 4), 0);
	fake_close(file);
	expect("made again: blocked", wait_unsent(&rig, 0U, 1U));
	expect("made again: one record", wait_records(&rig, 1U));
	expect("made again: kept", edit_has(&rig, "f", &want));
	expect("made again: theirs stays", server_has("away", "f", &theirs));

	/* Saved from empty, the new bytes take the place of the older ones. */
	free_bytes(&want);
	fill_bytes(&want, 3U * KIB, 32U);
	file = open_file(&rig, "f", USERFS_OPEN_TRUNCATE);
	expect_number("from empty: write", write_range(file, 0, want.data, want.size), 0);
	fake_close(file);
	expect("from empty: one record", wait_records(&rig, 1U));
	expect("from empty: blocked", wait_unsent(&rig, 0U, 1U));
	expect("from empty: kept", edit_has(&rig, "f", &want));
	expect("from empty: theirs stays", server_has("away", "f", &theirs));
	rig_close(&rig);
	free_bytes(&want);
	free_bytes(&theirs);
	free_bytes(&read);
}

/*
 * A server that has a part of a change tells for a while that the name is not
 * there: the file is still read from here, not half old and half new, and all
 * of it is sent in the end.
 */
static void
test_told_gone(void)
{
	struct rf_fake_plan plan;
	struct rig rig;
	struct fake_file *file;
	struct userfs_attr attr;
	struct bytes old;
	struct bytes want;
	struct bytes read;

	rf_fake_reset("half");
	fill_bytes(&old, 40U * UNIT, 33U);
	fill_bytes(&want, 40U * UNIT, 34U);
	put("half", "f", &old);
	rig_start(&rig, "half", "half", 1);

	/* The first write of the change goes through and the second is refused. */
	file = open_file(&rig, "f", 0U);
	rf_fake_plain(&plan);
	plan.operation = "write";
	plan.after = 1U;
	plan.error = EACCES;
	rf_fake_set(rig.host, &plan);
	expect_number("told gone: write", write_range(file, 0, want.data, want.size), 0);
	fake_close(file);
	expect("told gone: blocked", wait_unsent(&rig, 0U, 1U));
	expect("told gone: a part was sent", server_has("half", "f", &old) == 0 && server_has("half", "f", &want) == 0);

	plan_error(&rig, "look", ENOENT);
	sleep_ms(LIFE_MS);
	expect_number("told gone: stat", fake_stat(rig.session, "f", &attr), 0);

	/* The server has the name again. */
	plan_plain(&rig);
	sleep_ms(LIFE_MS);
	memset(&read, 0, sizeof(read));
	file = open_file(&rig, "f", 0U);
	expect_number("told gone: read", read_all(file, &read), 0);
	expect("told gone: the bytes here", same_bytes(&read, &want));
	memcpy(want.data + 100, "again", 5);
	expect_number("told gone: write again", write_range(file, 100, (const uint8_t *)"again", 5), 0);
	fake_close(file);
	expect("told gone: all of it is sent", wait_server("half", "f", &want));
	expect("told gone: nothing left", wait_records(&rig, 0U));
	expect("told gone: nothing waits", wait_unsent(&rig, 0U, 0U));
	rig_close(&rig);
	free_bytes(&old);
	free_bytes(&want);
	free_bytes(&read);
}

/* The folder above a change not sent goes: its list says so, and the way to the file stays. */
static void
test_folder_removed(void)
{
	struct rig rig;
	struct fake_file *file;
	struct fake_entry *entries;
	struct userfs_attr attr;
	struct bytes want;
	struct bytes theirs;
	struct bytes read;
	size_t count;
	int error;

	rf_fake_reset("above");
	fill_bytes(&want, 20U * KIB, 35U);
	fill_bytes(&theirs, 30U * KIB, 36U);
	put("above", "d/f", &want);
	rig_start(&rig, "above", "above", 1);
	refuse_change(&rig, "d/f", &want);

	/* The list is asked while the folder's attributes are still believed. */
	expect_number("folder: remove", rf_fake_take("above", "d"), 0);
	entries = NULL;
	error = fake_list(rig.session, "d", &entries, &count);
	expect_number("folder: list", error, ESTALE);
	if (error == 0)
		free(entries);
	expect_number("folder: stat of the file", fake_stat(rig.session, "d/f", &attr), 0);

	/* The folder is looked at by its name too. */
	sleep_ms(LIFE_MS);
	expect_number("folder: stat of the folder", fake_stat(rig.session, "d", &attr), 0);
	expect("folder: still a folder", S_ISDIR(attr.mode));
	expect_number("folder: stat of the file later", fake_stat(rig.session, "d/f", &attr), 0);

	put("above", "d/f", &theirs);
	sleep_ms(LIFE_MS);
	memset(&read, 0, sizeof(read));
	file = open_file(&rig, "d/f", 0U);
	expect_number("folder: read", read_all(file, &read), 0);
	expect("folder: the bytes here", same_bytes(&read, &want));
	memcpy(want.data + 100, "again", 5);
	expect_number("folder: write", write_range(file, 100, (const uint8_t *)"again", 5), 0);
	fake_close(file);
	expect("folder: blocked", wait_unsent(&rig, 0U, 1U));
	expect("folder: one record", wait_records(&rig, 1U));
	expect("folder: kept", edit_has(&rig, "d/f", &want));
	expect("folder: theirs stays", server_has("above", "d/f", &theirs));
	rig_close(&rig);
	free_bytes(&want);
	free_bytes(&theirs);
	free_bytes(&read);
}

/* A server whose names fold tells of a name by the folder's list, which no longer has it. */
static void
test_removed_folding(void)
{
	struct rf_fake_plan plan;
	struct rig rig;
	struct fake_file *file;
	struct userfs_attr attr;
	struct bytes want;
	struct bytes read;
	int index;

	rf_fake_reset("folds");
	fill_bytes(&want, 20U * KIB, 37U);
	put("folds", "f", &want);
	rf_fake_plain(&plan);
	plan.can |= RF_CAN_FOLD;
	rf_fake_set("folds", &plan);
	rig_start(&rig, "folds", "folds", 1);
	refuse_change(&rig, "f", &want);

	/* Asked for the list first, then answered from the list just told. */
	expect_number("folding: remove", rf_fake_take("folds", "f"), 0);
	sleep_ms(LIFE_MS);
	for (index = 0; index < 2; index++)
		expect_number("folding: stat", fake_stat(rig.session, "f", &attr), 0);
	expect_number("folding: another name", fake_stat(rig.session, "g", &attr), ENOENT);
	memset(&read, 0, sizeof(read));
	file = open_file(&rig, "f", 0U);
	expect_number("folding: read", read_all(file, &read), 0);
	expect("folding: the bytes here", same_bytes(&read, &want));
	fake_close(file);
	expect("folding: one record", wait_records(&rig, 1U));
	rig_close(&rig);
	free_bytes(&want);
	free_bytes(&read);
}

/*
 * A file with nothing unsent goes when the server loses it, and the next one
 * of its name is another file: on a mount that only reads and on one that
 * writes, there after a change that was sent.
 */
static void
test_removed_sent(void)
{
	struct rig rig;
	struct fake_file *file;
	struct fake_entry *entries;
	struct userfs_attr attr;
	struct bytes want;
	struct bytes theirs;
	struct bytes read;
	uint64_t node;
	size_t count;
	int writing;

	memset(&read, 0, sizeof(read));
	for (writing = 0; writing < 2; writing++) {
		rf_fake_reset("plain");
		fill_bytes(&want, 20U * KIB, 38U);
		fill_bytes(&theirs, 21U * KIB, 39U);
		put("plain", "d/f", &want);
		rig_start(&rig, "plain", writing == 0 ? "plain-read" : "plain-write", writing);

		file = open_file(&rig, "d/f", 0U);
		expect_number("nothing unsent: read", read_all(file, &read), 0);
		node = fake_node(file);
		if (writing != 0) {
			memcpy(want.data, "mine", 4);
			expect_number("nothing unsent: write", write_range(file, 0, (const uint8_t *)"mine", 4), 0);
		}
		fake_close(file);
		expect("nothing unsent: sent", wait_server("plain", "d/f", &want));
		expect("nothing unsent: no record", wait_records(&rig, 0U));

		/* The name goes, and so does it from the list. */
		expect_number("nothing unsent: remove", rf_fake_take("plain", "d/f"), 0);
		sleep_ms(LIFE_MS);
		expect_number("nothing unsent: stat", fake_stat(rig.session, "d/f", &attr), ENOENT);
		entries = NULL;
		count = 1;
		expect_number("nothing unsent: list", fake_list(rig.session, "d", &entries, &count), 0);
		expect_number("nothing unsent: names", (long long)count, 0);
		free(entries);

		/* Another file of the name has its own number and bytes. */
		put("plain", "d/f", &theirs);
		sleep_ms(LIFE_MS);
		file = open_file(&rig, "d/f", 0U);
		expect_number("nothing unsent: read theirs", read_all(file, &read), 0);
		expect("nothing unsent: their bytes", same_bytes(&read, &theirs));
		expect("nothing unsent: another node", fake_node(file) != node);
		fake_close(file);

		/* The folder goes too. */
		expect_number("nothing unsent: remove the folder", rf_fake_take("plain", "d"), 0);
		sleep_ms(LIFE_MS);
		expect_number("nothing unsent: stat of the folder", fake_stat(rig.session, "d", &attr), ENOENT);
		rig_close(&rig);
		free_bytes(&want);
		free_bytes(&theirs);
	}
	free_bytes(&read);
}

/* A file kept open and growing reaches the server a whole unit at a time. */
static void
test_growing(void)
{
	struct rig rig;
	struct fake_file *file;
	struct bytes want;
	struct bytes head;
	struct bytes whole;
	int64_t until;
	size_t at;

	rf_fake_reset("grow");
	fill_bytes(&want, 0U, 16U);
	put("grow", "log", &want);
	free_bytes(&want);
	fill_bytes(&want, 5U * UNIT + 100U, 16U);
	rig_start(&rig, "grow", "grow", 1);

	file = open_file(&rig, "log", 0U);
	expect_number("grow: the first write", write_range(file, 0, want.data, 2U * UNIT + 10U), 0);
	fake_flush(file);

	/* The two whole units come while the file is open. */
	head.data = want.data;
	head.size = 2U * UNIT;
	until = now_ms() + 5000;
	while (server_has("grow", "log", &head) == 0 && now_ms() < until)
		sleep_ms(10);
	expect("grow: whole units arrive", server_has("grow", "log", &head));

	for (at = 2U * UNIT + 10U; at < want.size; at += UNIT) {
		size_t length;

		length = want.size - at;
		if (length > UNIT)
			length = UNIT;
		expect_number("grow: write", write_range(file, at, want.data + at, length), 0);
		fake_flush(file);
	}
	head.size = 5U * UNIT;
	until = now_ms() + 5000;
	while (server_has("grow", "log", &head) == 0 && now_ms() < until)
		sleep_ms(10);
	expect("grow: the next units arrive", server_has("grow", "log", &head));

	fake_close(file);
	whole.data = want.data;
	whole.size = want.size;
	expect("grow: all of it after close", wait_server("grow", "log", &whole));
	expect("grow: nothing left", wait_records(&rig, 0U));
	rig_close(&rig);
	free_bytes(&want);
}

/*
 * Another writer appends after a unit of a growing file was written and before
 * the server is looked at: the bytes there are theirs and stay.
 */
static void
test_growing_other(void)
{
	struct rf_fake_plan plan;
	struct rig rig;
	struct fake_file *file;
	struct bytes want;
	struct bytes head;
	struct bytes theirs;
	int64_t until;

	rf_fake_reset("gmore");
	fill_bytes(&want, 0U, 20U);
	put("gmore", "log", &want);
	free_bytes(&want);
	fill_bytes(&want, 2U * UNIT + 10U, 20U);
	rig_start(&rig, "gmore", "gmore", 1);

	file = open_file(&rig, "log", 0U);
	expect_number("gmore: write", write_range(file, 0, want.data, want.size), 0);
	fake_flush(file);

	/* Each call is slow, so the other writer comes between the write and the look. */
	rf_fake_plain(&plan);
	plan.delay_ms = 300;
	rf_fake_set(rig.host, &plan);
	head.data = want.data;
	head.size = 2U * UNIT;
	until = now_ms() + 5000;
	while (server_has("gmore", "log", &head) == 0 && now_ms() < until)
		sleep_ms(5);
	expect("gmore: whole units arrive", server_has("gmore", "log", &head));
	fill_bytes(&theirs, 2U * UNIT + 100U, 21U);
	memcpy(theirs.data, want.data, 2U * UNIT);
	put("gmore", "log", &theirs);
	sleep_ms(500);
	plan_plain(&rig);

	fake_close(file);
	expect("gmore: blocked", wait_unsent(&rig, 0U, 1U));
	expect("gmore: theirs stays", server_has("gmore", "log", &theirs));
	expect("gmore: mine is kept", edit_has(&rig, "log", &want));
	rig_close(&rig);
	free_bytes(&want);
	free_bytes(&theirs);
}

/* A mount closed with a change not sent keeps it; the next one counts it and does not send it. */
static void
test_left(void)
{
	struct rig rig;
	struct fake_file *file;
	struct bytes old;
	struct bytes want;

	rf_fake_reset("left");
	fill_bytes(&old, 10U * KIB, 17U);
	put("left", "f", &old);
	rig_start(&rig, "left", "left", 1);

	want.data = NULL;
	set_bytes(&want, old.data, old.size);
	file = open_file(&rig, "f", 0U);
	expect_number("left: read first", read_all(file, &want), 0);
	stall(&rig, 1);
	memcpy(want.data, "left behind", 11);
	expect_number("left: write", write_range(file, 0, (const uint8_t *)"left behind", 11), 0);
	fake_close(file);
	sleep_ms(100);
	rf_mount_close(rig.mount);
	stall(&rig, 0);
	rf_server_close(rig.server);
	expect("left: kept", edit_has(&rig, "f", &want));
	expect("left: the server as before", server_has("left", "f", &old));

	rig_again(&rig);
	expect("left: counted", wait_unsent(&rig, 1U, 0U));
	sleep_ms(200);
	expect("left: not sent by itself", server_has("left", "f", &old));
	expect("left: still kept", edit_has(&rig, "f", &want));
	rig_close(&rig);
	free_bytes(&old);
	free_bytes(&want);
}

/* The daemon goes while a written file is open: the bytes the kernel writes back stay in the change. */
static void
test_left_open(void)
{
	struct rig rig;
	struct fake_file *file;
	struct bytes want;

	rf_fake_reset("open");
	fill_bytes(&want, 10U * KIB, 18U);
	put("open", "f", &want);
	rig_start(&rig, "open", "open", 1);

	file = open_file(&rig, "f", 0U);
	memcpy(want.data, "still open", 10);
	expect_number("open: write", write_range(file, 0, (const uint8_t *)"still open", 10), 0);
	rf_mount_close(rig.mount);
	rf_server_close(rig.server);
	fake_close(file);
	expect("open: the bytes are in the change", edit_has(&rig, "f", &want));
	free_bytes(&want);
}

/* What the mount told of a change that is not on the server; told counts once it is written. */
static atomic_int told_count;
static char told_path[64];
static int told_error;
static int told_partial;

static void
note_trouble(
	void *context,
	const struct rf_change_state *state)
{
	(void)context;
	(void)snprintf(told_path, sizeof(told_path), "%s", state->path);
	told_error = state->error;
	told_partial = state->partial;
	atomic_fetch_add(&told_count, 1);
}

/* 0 when the change listed is the one of f, with no room. */
static int
one_unsent(
	void *context,
	const struct rf_change_state *state)
{
	unsigned *count;
	int same;

	count = context;
	(*count)++;
	same = strcmp(state->path, "f") == 0 && state->error == ENOSPC && state->partial == 0;
	return same ? 0 : 1;
}

/* A file that grows past the server's room: the mount tells and lists its path and ENOSPC. */
static void
test_told_no_room(void)
{
	struct rf_fake_plan plan;
	struct rig rig;
	struct fake_file *file;
	struct bytes old;
	struct bytes more;
	int64_t until;
	unsigned count;

	rf_fake_reset("full");
	fill_bytes(&old, 90U * KIB, 41U);
	fill_bytes(&more, 64U * KIB, 43U);
	put("full", "f", &old);
	atomic_store(&told_count, 0);
	rig_start(&rig, "full", "full", 1);
	file = open_file(&rig, "f", 0U);
	rf_fake_plain(&plan);
	plan.room = 0;
	rf_fake_set("full", &plan);
	expect_number("told: write", write_range(file, old.size, more.data, more.size), 0);
	fake_close(file);
	until = now_ms() + 10000;
	while (atomic_load(&told_count) == 0 && now_ms() < until)
		sleep_ms(2);
	expect_number("told: once", atomic_load(&told_count), 1);
	expect("told: the path", strcmp(told_path, "f") == 0);
	expect_number("told: the errno", told_error, ENOSPC);
	expect_number("told: no part there", told_partial, 0);
	count = 0;
	expect_number("told: listed", rf_mount_unsent_list(rig.mount, one_unsent, &count), 0);
	expect_number("told: one listed", (int)count, 1);
	expect("told: the server as before", server_has("full", "f", &old));
	rig_close(&rig);
	free_bytes(&old);
	free_bytes(&more);
}

/* A MODIFY the disk has no room for fails the write and changes nothing. */
static void
test_no_room(void)
{
	struct rig rig;
	struct fake_file *file;
	struct bytes old;
	struct bytes read;
	int error;

	rf_fake_reset("full");
	fill_bytes(&old, 100U * KIB, 19U);
	put("full", "f", &old);
	rig_start(&rig, "full", "full", 1);

	file = open_file(&rig, "f", 0U);
	atomic_store(&rename_fails, ENOSPC);
	error = write_range(file, 0, (const uint8_t *)"no", 2);
	atomic_store(&rename_fails, 0);
	expect("full: the write fails", error == ENOSPC || error == EIO);
	memset(&read, 0, sizeof(read));
	expect_number("full: reading goes on", read_all(file, &read), 0);
	expect("full: unchanged", same_bytes(&read, &old));
	fake_close(file);
	expect("full: the server as before", server_has("full", "f", &old));
	expect_number("full: no record", count_records(&rig), 0);

	/* The next one works. */
	file = open_file(&rig, "f", 0U);
	expect_number("full: write once there is room", write_range(file, 0, (const uint8_t *)"ok", 2), 0);
	memcpy(old.data, "ok", 2);
	fake_close(file);
	expect("full: sent", wait_server("full", "f", &old));
	rig_close(&rig);
	free_bytes(&old);
	free_bytes(&read);
}

/* A number below most, from the run's state. */
static unsigned
pick(
	unsigned *state,
	unsigned most)
{
	*state = *state * 1103515245U + 12345U;
	return (*state >> 8) % most;
}

/* Checks that the bytes are on the server or in a change on the disk. */
static int
kept(
	const struct rig *rig,
	const char *path,
	const struct bytes *bytes)
{
	int found;

	/* The disk first: a change ends only after the server has it. */
	found = edit_has(rig, path, bytes);
	if (found != 0)
		return 1;
	return server_has(rig->host, path, bytes);
}

/* Restarts the mount and takes each file to what the server has. */
static int
run_restart(
	struct rig *rig,
	struct run_file *files)
{
	unsigned index;
	void *data;
	size_t size;
	int good;

	plan_plain(rig);
	stall(rig, 0);
	rf_mount_close(rig->mount);
	rf_server_close(rig->server);
	good = 1;
	for (index = 0; index < RUN_FILES; index++) {
		/* What was open is written back into the change, then closed. */
		if (files[index].open != NULL) {
			fake_close(files[index].open);
			files[index].open = NULL;
			set_bytes(&files[index].closed, files[index].now.data, files[index].now.size);
		}
		if (kept(rig, files[index].path, &files[index].closed) == 0) {
			(void)printf("random: lost %s over a restart (%zu bytes)\n", files[index].path, files[index].closed.size);
			good = 0;
		}
	}
	rig_again(rig);

	/* The program sees the server's file again: what was not sent is kept, not shown. */
	for (index = 0; index < RUN_FILES; index++) {
		data = NULL;
		size = 0;
		if (rf_fake_get(rig->host, files[index].path, &data, &size) == 0)
			set_bytes(&files[index].closed, data, size);
		free(data);
	}
	return good;
}

/* One random run of RUN_STEPS steps over three files; returns 1 when nothing was lost. */
static int
run_once(
	struct rig *rig,
	unsigned run,
	unsigned seed)
{
	struct run_file files[RUN_FILES];
	struct run_file *file;
	struct rf_fake_plan plan;
	struct bytes read;
	struct bytes piece;
	unsigned state;
	unsigned step;
	unsigned index;
	unsigned what;
	uint64_t offset;
	size_t length;
	uint8_t *grown;
	int disconnected;
	int error;
	int good;

	state = seed * 7919U + run * 104729U + 1U;
	memset(files, 0, sizeof(files));
	memset(&read, 0, sizeof(read));
	for (index = 0; index < RUN_FILES; index++) {
		(void)snprintf(files[index].path, sizeof(files[index].path), "r%u_%u", run, index);
		fill_bytes(&files[index].closed, pick(&state, 200U) * 1024U + 1U, run + index);
		put(rig->host, files[index].path, &files[index].closed);
	}

	good = 1;
	disconnected = 0;
	for (step = 0; step < RUN_STEPS && good != 0; step++) {
		file = &files[pick(&state, RUN_FILES)];
		what = pick(&state, 20U);

		/* The server's troubles come and go. */
		if (what == 16U) {
			if (disconnected != 0) {
				reconnect(rig);
				disconnected = 0;
			} else {
				disconnect(rig);
				disconnected = 1;
			}
			continue;
		}
		if (what == 17U && disconnected == 0) {
			rf_fake_plain(&plan);
			index = pick(&state, 4U);
			if (index == 0U) {
				plan.operation = "write";
				plan.error = pick(&state, 2U) == 0U ? EACCES : EIO;
			} else if (index == 1U) {
				plan.operation = "flush";
				plan.error = EIO;
			} else if (index == 2U) {
				plan.operation = "write";
				plan.cut = 2;
				plan.after = pick(&state, 2U);
			} else {
				plan.delay_ms = (int)pick(&state, 20U);
			}
			rf_fake_set(rig->host, &plan);
			continue;
		}
		if (what == 18U && disconnected == 0) {
			plan_plain(rig);
			continue;
		}
		if (what == 19U) {
			if (pick(&state, 4U) != 0U)
				continue;
			if (run_restart(rig, files) == 0)
				good = 0;
			disconnected = 0;
			continue;
		}

		/* Opening, with or without truncation. */
		if (file->open == NULL) {
			error = fake_open(rig->session, file->path, what < 3U ? USERFS_OPEN_TRUNCATE : 0U, &file->open);
			if (error != 0) {
				file->open = NULL;
				continue;
			}
			if (what < 3U) {
				set_bytes(&file->now, "", 0);
				continue;
			}
			error = read_all(file->open, &read);
			if (error == 0 && same_bytes(&read, &file->closed) == 0) {
				(void)printf("random: %s reads %zu bytes, not the %zu closed\n", file->path, read.size, file->closed.size);
				good = 0;
			}
			if (error != 0) {
				fake_close(file->open);
				file->open = NULL;
				continue;
			}
			set_bytes(&file->now, read.data, read.size);
			continue;
		}

		if (what < 9U) {
			/* Writing somewhere, maybe past the end. */
			offset = pick(&state, (unsigned)file->now.size + 70000U);
			length = 1U + pick(&state, 90000U);
			if (offset + length > MOST_BYTES)
				continue;
			fill_bytes(&piece, length, step + run);
			error = write_range(file->open, offset, piece.data, length);
			if (error == 0) {
				if (offset + length > file->now.size) {
					grown = calloc(1U, (size_t)(offset + length) + 1U);
					if (grown == NULL)
						exit(1);
					memcpy(grown, file->now.data, file->now.size);
					free(file->now.data);
					file->now.data = grown;
					file->now.size = (size_t)(offset + length);
				}
				memcpy(file->now.data + offset, piece.data, length);
			}
			free_bytes(&piece);
		} else if (what < 11U) {
			length = pick(&state, (unsigned)file->now.size + 1U);
			error = fake_truncate(file->open, length);
			if (error == 0)
				file->now.size = length;
		} else if (what < 13U) {
			error = fake_sync(file->open);
			if (error == 0 && kept(rig, file->path, &file->now) == 0) {
				(void)printf("random: lost %s after an fsync (%zu bytes)\n", file->path, file->now.size);
				good = 0;
			}
		} else {
			fake_close(file->open);
			file->open = NULL;
			set_bytes(&file->closed, file->now.data, file->now.size);
			if (kept(rig, file->path, &file->closed) == 0) {
				(void)printf("random: lost %s after a close (%zu bytes)\n", file->path, file->closed.size);
				good = 0;
			}
		}
	}

	/* At the end everything closed is on the server or on the disk. */
	if (disconnected != 0)
		reconnect(rig);
	plan_plain(rig);
	for (index = 0; index < RUN_FILES; index++) {
		if (files[index].open != NULL) {
			fake_close(files[index].open);
			files[index].open = NULL;
			set_bytes(&files[index].closed, files[index].now.data, files[index].now.size);
		}
		if (kept(rig, files[index].path, &files[index].closed) == 0) {
			(void)printf("random: lost %s at the end (%zu bytes)\n", files[index].path, files[index].closed.size);
			good = 0;
		}
		free_bytes(&files[index].now);
		free_bytes(&files[index].closed);
	}
	free_bytes(&read);
	return good;
}

/* The random runs; the seed makes them again. */
static void
test_random(
	unsigned runs,
	unsigned seed)
{
	struct rig rig;
	unsigned run;
	int good;

	(void)printf("random: %u runs of %u steps, seed %u\n", runs, RUN_STEPS, seed);
	rf_fake_reset("random");
	rig_start(&rig, "random", "random", 1);
	good = 1;
	for (run = 0; run < runs && good != 0; run++) {
		good = run_once(&rig, run, seed);
		if (good == 0)
			(void)printf("random: run %u failed (seed %u)\n", run, seed);

		/* Now and then a fresh mount, which keeps the changes directory small. */
		if (run % 50U == 49U) {
			rf_mount_close(rig.mount);
			rf_server_close(rig.server);
			rf_fake_reset("random");
			rig_again(&rig);
		}
	}
	expect("random: nothing closed or synced is lost", good);
	rig_close(&rig);
}
