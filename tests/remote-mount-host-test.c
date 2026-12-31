/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The mount of Remote Files (userland/desktop/remotefiles/mount.c and
 * folder.c) against the fake backend of tests/remote-backend-fake.c and the
 * fake kernel of tests/cloud-kernel-fake.c: a program's stat and ls, and what
 * they get when the server is slow, silent, gone or full of links.
 *
 *   remote-mount-host-test SCRATCH         every check
 *   remote-mount-host-test SCRATCH --big   one list of 300,000 names, timed
 *
 * The expected values are worked out from what each case does to the server.
 */

#include "userland/desktop/remotefiles/mount.h"

#include "tests/cloud-kernel-fake.h"
#include "tests/remote-backend-fake.h"
#include "userland/base/libuserfs/userfs.h"

#include <errno.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

#define BIG_NAMES	300000U

/* One server, its mount and the program's view of it. */
struct rig {
	struct rf_server *server;
	struct rf_mount *mount;
	struct userfs_session *session;
	char host[32];
	char directory[512];
};

/* One thread that lists the top. */
struct lister {
	struct rig *rig;
	pthread_t thread;
	int error;
	size_t count;
};

static int test_failures;
static char scratch[256];
static unsigned rigs_made;

/* What userfs_session_open was last given. */
static uint32_t mount_flags;
static char mount_source[64];

/* How often the mount said it was gone. */
static pthread_mutex_t gone_lock = PTHREAD_MUTEX_INITIALIZER;
static unsigned gone_count;

/* The programs still in a call; the fake's session must outlive them. */
static atomic_int programs_asking;

/* The fake backend with a list of its own for the folder "big". */
static struct rf_backend big_backend;

int __real_userfs_session_open(const struct userfs_options *options, const struct userfs_operations *operations, void *context,
    struct userfs_session **result);
int __wrap_userfs_session_open(const struct userfs_options *options, const struct userfs_operations *operations, void *context,
    struct userfs_session **result);
void __real_userfs_session_close(struct userfs_session *session);
void __wrap_userfs_session_close(struct userfs_session *session);

static int64_t now_ms(void);
static void sleep_ms(int ms);
static void expect(const char *what, int good);
static void expect_number(const char *what, long long got, long long want);
static int ask_nobody(void *context, const struct rf_question *question, struct rf_answer *answer);
static void note_phase(void *context, enum rf_phase phase, int error, const char *detail);
static void note_gone(void *context);
static unsigned gone_times(void);
static void fill_options(struct rf_server_options *options, const char *host);
static int rig_open(struct rig *rig, const struct rf_server_options *options);
static void rig_start(struct rig *rig, const char *host, int silence_ms);
static void rig_close(struct rig *rig);
static int wait_phase(struct rig *rig, enum rf_phase phase);
static void put(const char *host, const char *path, const char *text, unsigned mode);
static int stat_of(struct rig *rig, const char *path, struct userfs_attr *attr);
static int stat_is(struct rig *rig, const char *path, int want);
static int64_t stat_timed(struct rig *rig, const char *path, int *error);
static const struct fake_entry *entry_of(const struct fake_entry *entries, size_t count, const char *name);
static void plan_open_error(const char *host, int error);
static void plan_delay(const char *host, int delay_ms);
static void plan_can(const char *host, unsigned can);
static void *lister_main(void *argument);
static void *stater_main(void *argument);
static int big_list(void *server, struct rf_call *call, const char *path,
    int (*each)(void *context, const char *name, const struct rf_info *info), void *context);
static void test_names(void);
static void test_attributes(void);
static void test_forty(void);
static void test_five(void);
static void test_new_file(void);
static void test_vanished(void);
static void test_fold(void);
static void test_other(void);
static void test_links(void);
static void test_cut(void);
static void test_refused(int open_error, enum rf_phase phase, const char *host);
static void test_wake(void);
static void test_silence(void);
static void test_close_asked(void);
static void test_gone(void);
static void test_place(void);
static void test_never_connected(void);
static void test_big(void);

/*
 * Runs every check, or the big list.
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
		(void)fprintf(stderr, "usage: %s SCRATCH [--big]\n", argv[0]);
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

	big_backend = rf_fake_backend;
	big_backend.list = big_list;

	if (argc > 2) {
		differ = strcmp(argv[2], "--big");
		if (differ != 0)
			return 2;
		test_big();
	} else {
		test_names();
		test_attributes();
		test_forty();
		test_five();
		test_new_file();
		test_vanished();
		test_fold();
		test_other();
		test_links();
		test_cut();
		test_refused(EPERM, RF_PHASE_FAILED, "refused");
		test_refused(EAGAIN, RF_PHASE_QUESTION, "asked");
		test_wake();
		test_silence();
		test_close_asked();
		test_gone();
		test_place();
		test_never_connected();
	}

	if (test_failures != 0) {
		(void)printf("mount: %d checks failed\n", test_failures);
		return 1;
	}
	(void)printf("mount: all checks passed\n");
	return 0;
}

/* Keeps what the daemon mounted with, then lets the fake mount. */
int
__wrap_userfs_session_open(
	const struct userfs_options *options,
	const struct userfs_operations *operations,
	void *context,
	struct userfs_session **result)
{
	int error;

	mount_flags = options->flags;
	(void)snprintf(mount_source, sizeof(mount_source), "%s", options->name);
	error = __real_userfs_session_open(options, operations, context, result);
	return error;
}

/* Waits for the test's programs to have their answers before the fake's session is freed. */
void
__wrap_userfs_session_close(
	struct userfs_session *session)
{
	int64_t until;

	until = now_ms() + 5000;
	while (atomic_load(&programs_asking) != 0 && now_ms() < until)
		sleep_ms(1);
	__real_userfs_session_close(session);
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

/* Counts the times the mount said it was unmounted. */
static void
note_gone(
	void *context)
{
	(void)context;
	(void)pthread_mutex_lock(&gone_lock);
	gone_count++;
	(void)pthread_mutex_unlock(&gone_lock);
}

/* Reads how often the mount said it was gone. */
static unsigned
gone_times(
	void)
{
	unsigned times;

	(void)pthread_mutex_lock(&gone_lock);
	times = gone_count;
	(void)pthread_mutex_unlock(&gone_lock);
	return times;
}

/* The options of a server with short times. */
static void
fill_options(
	struct rf_server_options *options,
	const char *host)
{
	rf_server_defaults(options);
	options->backend = &rf_fake_backend;
	options->target.host = host;
	options->target.port = 0;
	options->target.user = "";
	options->target.domain = "";
	options->target.place = "";
	options->target.folder = "";
	options->target.key_file = "";
	options->asker.ask = ask_nobody;
	options->changed = note_phase;
	options->open_ms = 5000;
	options->retry_ms = 20;
	options->offline_ms = 600000;
	options->grace_ms = 400;
	options->silence_ms = 2000;
	options->probe_ms = 1000;
	options->wake_ms = 300;
}

/* Connects, mounts and waits for the fake kernel to have the mount. */
static int
rig_open(
	struct rig *rig,
	const struct rf_server_options *options)
{
	struct rf_mount_options mount;
	char lists[512];
	char cache[512];
	int error;

	rigs_made++;
	(void)snprintf(rig->directory, sizeof(rig->directory), "%s/mnt%u", scratch, rigs_made);
	(void)snprintf(lists, sizeof(lists), "%s/lists%u", scratch, rigs_made);
	if (mkdir(rig->directory, 0700) != 0 || mkdir(lists, 0700) != 0)
		return errno;
	(void)snprintf(cache, sizeof(cache), "%s/cache%u", scratch, rigs_made);

	error = rf_server_open(options, &rig->server);
	if (error != 0)
		return error;
	error = wait_phase(rig, RF_PHASE_CONNECTED);
	if (error != 0)
		return error;

	memset(&mount, 0, sizeof(mount));
	mount.server = rig->server;
	mount.scheme = "fake";
	mount.host = rig->host;
	mount.directory = rig->directory;
	mount.lists = lists;
	mount.cache = cache;
	mount.boot = "0123456789abcdef0123456789abcdef";
	mount.wait_seconds = 15;
	mount.gone = note_gone;
	error = rf_mount_open(&mount, &rig->mount);
	if (error != 0)
		return error;
	error = fake_session_wait(rig->directory, &rig->session);
	return error;
}

/* A connected and mounted server with the usual short times. */
static void
rig_start(
	struct rig *rig,
	const char *host,
	int silence_ms)
{
	struct rf_server_options options;
	int error;

	memset(rig, 0, sizeof(*rig));
	(void)snprintf(rig->host, sizeof(rig->host), "%s", host);
	fill_options(&options, rig->host);
	if (silence_ms != 0)
		options.silence_ms = silence_ms;
	error = rig_open(rig, &options);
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

/* Writes a file on the server as another client would. */
static void
put(
	const char *host,
	const char *path,
	const char *text,
	unsigned mode)
{
	int error;

	error = rf_fake_put(host, path, text, strlen(text), mode, 1700000000);
	expect_number("put", error, 0);
}

/* A program's stat. */
static int
stat_of(
	struct rig *rig,
	const char *path,
	struct userfs_attr *attr)
{
	int error;

	error = fake_stat(rig->session, path, attr);
	return error;
}

/* Says whether a stat answers with want. */
static int
stat_is(
	struct rig *rig,
	const char *path,
	int want)
{
	struct userfs_attr attr;
	int error;

	error = fake_stat(rig->session, path, &attr);
	return error == want;
}

/* A stat and how long it took. */
static int64_t
stat_timed(
	struct rig *rig,
	const char *path,
	int *error)
{
	struct userfs_attr attr;
	int64_t began;

	began = now_ms();
	*error = fake_stat(rig->session, path, &attr);
	return now_ms() - began;
}

/* Finds a name in a list, or NULL. */
static const struct fake_entry *
entry_of(
	const struct fake_entry *entries,
	size_t count,
	const char *name)
{
	size_t index;

	for (index = 0; index < count; index++) {
		if (strcmp(entries[index].name, name) == 0)
			return &entries[index];
	}
	return NULL;
}

/* Has every connection from now on fail with error, or work with 0. */
static void
plan_open_error(
	const char *host,
	int error)
{
	struct rf_fake_plan plan;

	rf_fake_plain(&plan);
	plan.operation = "open";
	plan.error = error;
	rf_fake_set(host, &plan);
}

/* Has every answer of the server wait. */
static void
plan_delay(
	const char *host,
	int delay_ms)
{
	struct rf_fake_plan plan;

	rf_fake_plain(&plan);
	plan.delay_ms = delay_ms;
	rf_fake_set(host, &plan);
}

/* Has the server claim what it can do. */
static void
plan_can(
	const char *host,
	unsigned can)
{
	struct rf_fake_plan plan;

	rf_fake_plain(&plan);
	plan.can = can;
	rf_fake_set(host, &plan);
}

/* Lists the top once. */
static void *
lister_main(
	void *argument)
{
	struct lister *lister;
	struct fake_entry *entries;

	lister = argument;
	entries = NULL;
	lister->error = fake_list(lister->rig->session, "", &entries, &lister->count);
	free(entries);
	atomic_fetch_sub(&programs_asking, 1);
	return NULL;
}

/* Stats one name. */
static void *
stater_main(
	void *argument)
{
	struct lister *stater;
	struct userfs_attr attr;

	stater = argument;
	stater->error = fake_stat(stater->rig->session, "x", &attr);
	atomic_fetch_sub(&programs_asking, 1);
	return NULL;
}

/* The list of "big" is made up here, being too long for the fake's store. */
static int
big_list(
	void *server,
	struct rf_call *call,
	const char *path,
	int (*each)(void *context, const char *name, const struct rf_info *info),
	void *context)
{
	struct rf_info info;
	char name[32];
	unsigned index;
	int error;
	int differ;

	differ = strcmp(path, "big");
	if (differ != 0)
		return rf_fake_backend.list(server, call, path, each, context);

	for (index = 0; index < BIG_NAMES; index++) {
		memset(&info, 0, sizeof(info));
		info.kind = RF_KIND_FILE;
		info.known = RF_INFO_MODE | RF_INFO_MODIFIED;
		info.size = index;
		info.mode = 0644;
		info.modified.tv_sec = 1700000000;
		(void)snprintf(name, sizeof(name), "f%06u", index);
		error = each(context, name, &info);
		if (error != 0)
			return error;
	}
	return 0;
}

/* The top and its names; the mount table's words; a 13th mount is the kernel's test. */
static void
test_names(
	void)
{
	struct rig rig;
	struct fake_entry *entries;
	const struct fake_entry *entry;
	struct userfs_attr top;
	struct userfs_attr attr;
	size_t count;
	struct fake_file *file;
	int error;

	rf_fake_reset("names");
	put("names", "b.txt", "bee", 0644);
	put("names", "a dir/inside", "x", 0644);
	put("names", "\xc3\xa9t\xc3\xa9", "summer", 0600);
	rig_start(&rig, "names", 0);

	expect("the mount is read only", (mount_flags & USERFS_MOUNT_READONLY) != 0);

	/* The server here may be written, and a mount with no place for what is not sent still takes no write. */
	error = fake_open(rig.session, "b.txt", USERFS_OPEN_TRUNCATE, &file);
	expect_number("an open that empties is refused", error, EROFS);
	error = fake_open(rig.session, "b.txt", 0, &file);
	expect_number("an open", error, 0);
	if (file != NULL) {
		error = fake_write(file, 0, "x", 1);
		expect_number("a write through the mount is refused", error, EROFS);
		fake_close(file);
	}
	expect("the source is scheme:host", strcmp(mount_source, "fake:names") == 0);

	error = stat_of(&rig, "", &top);
	expect_number("stat of the top", error, 0);
	expect_number("the top is node 1", (long long)top.node, 1);
	expect("the top is a directory", S_ISDIR(top.mode));
	expect_number("the top has two links", top.nlink, 2);

	error = fake_list(rig.session, "", &entries, &count);
	expect_number("list of the top", error, 0);
	expect_number("three names", (long long)count, 3);
	entry = entry_of(entries, count, "a dir");
	expect("a dir is listed as a directory", entry != NULL && entry->type == S_IFDIR);
	entry = entry_of(entries, count, "b.txt");
	expect("b.txt is listed as a file", entry != NULL && entry->type == S_IFREG);
	entry = entry_of(entries, count, "\xc3\xa9t\xc3\xa9");
	expect("bytes past ASCII are carried", entry != NULL);
	free(entries);

	/* ".." of a folder is the folder above. */
	error = stat_of(&rig, "a dir/..", &attr);
	expect_number("..", error, 0);
	expect_number(".. of a dir is the top", (long long)attr.node, 1);
	error = stat_of(&rig, "a dir/../b.txt", &attr);
	expect_number("a name after ..", error, 0);
	expect_number("its size", (long long)attr.size, 3);

	error = fake_list(rig.session, "a dir", &entries, &count);
	expect_number("list of a dir", error, 0);
	expect_number("one name", (long long)count, 1);
	expect("the name inside", count == 1 && strcmp(entries[0].name, "inside") == 0);
	free(entries);

	expect("a name not there is ENOENT", stat_is(&rig, "nothing", ENOENT));
	expect("a file is not a folder", stat_is(&rig, "b.txt/x", ENOTDIR));

	/* Writing is the kernel's to refuse on a read-only mount (the flag above); the fake does not. */
	rig_close(&rig);
}

/* What a stat says of a file and a directory. */
static void
test_attributes(
	void)
{
	struct rig rig;
	struct userfs_attr attr;
	int error;

	rf_fake_reset("attributes");
	put("attributes", "group", "12345", 0640);
	put("attributes", "others", "x", 0004);
	put("attributes", "sealed", "x", 0400);
	put("attributes", "d/f", "x", 0644);
	rig_start(&rig, "attributes", 0);

	error = stat_of(&rig, "group", &attr);
	expect_number("stat", error, 0);
	expect_number("size", (long long)attr.size, 5);
	expect_number("blocks", (long long)attr.blocks, 1);
	expect_number("links of a file", attr.nlink, 1);
	expect_number("modification time", (long long)attr.mtime, 1700000000);
	expect_number("a mode the owner keeps", attr.mode & 07777, 0640);
	expect("a file", S_ISREG(attr.mode));

	/* What anybody may do, the user may. */
	error = stat_of(&rig, "others", &attr);
	expect_number("stat of others", error, 0);
	expect_number("others' read is the owner's", attr.mode & 07777, 0404);
	error = stat_of(&rig, "sealed", &attr);
	expect_number("stat of sealed", error, 0);
	expect_number("read only stays", attr.mode & 07777, 0400);

	error = stat_of(&rig, "d", &attr);
	expect_number("stat of a dir", error, 0);
	expect("a dir", S_ISDIR(attr.mode));
	expect_number("links of a dir", attr.nlink, 2);
	rig_close(&rig);
}

/* ls -l of forty directories asks the server once. */
static void
test_forty(
	void)
{
	struct rig rig;
	struct fake_entry *entries;
	struct userfs_attr attr;
	char path[64];
	size_t count;
	unsigned index;
	unsigned good;
	int error;

	rf_fake_reset("forty");
	for (index = 0; index < 40; index++) {
		(void)snprintf(path, sizeof(path), "d%02u/f", index);
		put("forty", path, "x", 0644);
	}
	rig_start(&rig, "forty", 0);

	error = fake_list(rig.session, "", &entries, &count);
	expect_number("list", error, 0);
	expect_number("forty names", (long long)count, 40);
	good = 0;
	for (index = 0; index < count; index++) {
		error = stat_of(&rig, entries[index].name, &attr);
		if (error == 0 && S_ISDIR(attr.mode) && attr.node == entries[index].node)
			good++;
	}
	expect_number("forty stats, each the node of the list", good, 40);
	expect_number("one list", rf_fake_calls("forty", "list"), 1);
	expect_number("no look", rf_fake_calls("forty", "look"), 0);
	free(entries);
	rig_close(&rig);
}

/* Five who list the same directory at once share one list. */
static void
test_five(
	void)
{
	struct rig rig;
	struct lister listers[5];
	unsigned index;
	int error;

	rf_fake_reset("five");
	put("five", "a", "x", 0644);
	put("five", "b", "x", 0644);
	rig_start(&rig, "five", 0);
	plan_delay("five", 200);

	for (index = 0; index < 5; index++) {
		listers[index].rig = &rig;
		atomic_fetch_add(&programs_asking, 1);
		error = pthread_create(&listers[index].thread, NULL, lister_main, &listers[index]);
		expect_number("thread", error, 0);
	}
	for (index = 0; index < 5; index++) {
		(void)pthread_join(listers[index].thread, NULL);
		expect_number("each list", listers[index].error, 0);
		expect_number("each has both names", (long long)listers[index].count, 2);
	}
	expect_number("one list for five", rf_fake_calls("five", "list"), 1);
	rig_close(&rig);
}

/* What another client adds shows in ls within a second and in stat within three. */
static void
test_new_file(
	void)
{
	struct rig rig;
	struct fake_entry *entries;
	size_t count;
	int64_t began;
	int64_t listed_ms;
	int64_t stated_ms;
	int seen;
	int error;

	rf_fake_reset("fresh");
	put("fresh", "old", "x", 0644);
	rig_start(&rig, "fresh", 0);

	error = fake_list(rig.session, "", &entries, &count);
	expect_number("first list", error, 0);
	free(entries);
	expect("the new name is not there yet", stat_is(&rig, "new", ENOENT));
	put("fresh", "new", "xx", 0644);
	began = now_ms();

	/* ls until the name is listed. */
	seen = 0;
	listed_ms = 0;
	while (seen == 0 && listed_ms < 3000) {
		error = fake_list(rig.session, "", &entries, &count);
		expect_number("list", error, 0);
		if (error != 0)
			break;
		seen = entry_of(entries, count, "new") != NULL;
		free(entries);
		listed_ms = now_ms() - began;
		if (seen == 0)
			sleep_ms(50);
	}
	expect("ls shows the new name within a second", seen != 0 && listed_ms <= 1500);

	while (stat_is(&rig, "new", 0) == 0 && now_ms() - began < 5000)
		sleep_ms(50);
	stated_ms = now_ms() - began;
	expect("stat shows the new name within three seconds", stated_ms <= 3500);
	rig_close(&rig);
}

/* A stat by node of what another client removed is stale. */
static void
test_vanished(
	void)
{
	struct rig rig;
	struct userfs_attr attr;
	int64_t began;
	uint64_t node;
	int error;

	rf_fake_reset("vanish");
	put("vanish", "d/f", "x", 0644);
	rig_start(&rig, "vanish", 0);

	error = stat_of(&rig, "d/f", &attr);
	expect_number("stat", error, 0);
	node = attr.node;
	error = rf_fake_take("vanish", "d/f");
	expect_number("take", error, 0);

	/* The attributes are trusted a while; then the server is asked and says no. */
	began = now_ms();
	do {
		error = fake_getattr(rig.session, node, &attr);
		if (error != 0)
			break;
		sleep_ms(50);
	} while (now_ms() - began < 5000);
	expect_number("getattr of a removed name", error, ESTALE);
	expect("the name is gone", stat_is(&rig, "d/f", ENOENT));
	rig_close(&rig);
}

/* A server whose names differ only in case is asked for the one spelling. */
static void
test_fold(
	void)
{
	struct rig rig;
	struct userfs_attr attr;

	rf_fake_reset("fold");
	plan_can("fold", RF_CAN_FOLD | RF_CAN_FOLLOW_LINK | RF_CAN_MODE);
	put("fold", "Readme", "x", 0644);
	rig_start(&rig, "fold", 0);

	expect("the spelling of the list", stat_of(&rig, "Readme", &attr) == 0);
	expect("another spelling is not there", stat_is(&rig, "readme", ENOENT));
	expect("nor in capitals", stat_is(&rig, "README", ENOENT));
	expect_number("no look on a folding server", rf_fake_calls("fold", "look"), 0);
	rig_close(&rig);
}

/* A device or what cannot be followed is not shown. */
static void
test_other(
	void)
{
	struct rig rig;
	struct fake_entry *entries;
	size_t count;
	int error;

	rf_fake_reset("other");
	plan_can("other", RF_CAN_MODE);
	put("other", "file", "x", 0644);
	error = rf_fake_link("other", "odd", "file");
	expect_number("link", error, 0);
	rig_start(&rig, "other", 0);

	error = fake_list(rig.session, "", &entries, &count);
	expect_number("list", error, 0);
	expect_number("only the file is listed", (long long)count, 1);
	free(entries);
	expect("lookup of the other is ENOENT", stat_is(&rig, "odd", ENOENT));
	rig_close(&rig);
}

/* Links show what they lead to; what would loop or lead nowhere is a file of nothing. */
static void
test_links(
	void)
{
	struct rig rig;
	struct userfs_attr attr;
	struct fake_entry *entries;
	const struct fake_entry *entry;
	char path[64];
	size_t count;
	size_t index;
	size_t files;
	int64_t began;
	unsigned n;
	int error;

	rf_fake_reset("links");
	put("links", "file", "0123456789", 0644);
	put("links", "dir/inside", "x", 0644);
	expect_number("filelink", rf_fake_link("links", "filelink", "file"), 0);
	expect_number("dirlink", rf_fake_link("links", "dirlink", "dir"), 0);
	expect_number("broken", rf_fake_link("links", "broken", "nowhere"), 0);
	expect_number("up", rf_fake_link("links", "dir/up", ".."), 0);
	expect_number("self", rf_fake_link("links", "self", "self"), 0);
	for (n = 1; n <= 5; n++) {
		(void)snprintf(path, sizeof(path), "n%u/keep", n);
		put("links", path, "x", 0644);
	}
	put("links", "n6/x", "x", 0644);
	for (n = 1; n <= 5; n++) {
		char target[32];

		(void)snprintf(path, sizeof(path), "n%u/n", n);
		(void)snprintf(target, sizeof(target), "../n%u", n + 1);
		expect_number("nest", rf_fake_link("links", path, target), 0);
	}
	put("links", "many/seed", "x", 0644);
	for (n = 0; n < 200; n++) {
		(void)snprintf(path, sizeof(path), "many/l%03u", n);
		expect_number("many links", rf_fake_link("links", path, "../file"), 0);
	}
	rig_start(&rig, "links", 0);

	error = stat_of(&rig, "filelink", &attr);
	expect_number("stat of a link to a file", error, 0);
	expect("it is a file", S_ISREG(attr.mode));
	expect_number("of the target's size", (long long)attr.size, 10);
	error = stat_of(&rig, "dirlink", &attr);
	expect_number("stat of a link to a dir", error, 0);
	expect("it is a directory", S_ISDIR(attr.mode));
	expect("and can be walked", stat_is(&rig, "dirlink/inside", 0));

	error = stat_of(&rig, "broken", &attr);
	expect_number("stat of a broken link", error, 0);
	expect("broken is a file of nothing", S_ISREG(attr.mode) && attr.size == 0 && (attr.mode & 07777) == 0);
	error = stat_of(&rig, "self", &attr);
	expect_number("stat of a link to itself", error, 0);
	expect("itself is a file of nothing", S_ISREG(attr.mode) && attr.size == 0 && (attr.mode & 07777) == 0);
	error = stat_of(&rig, "dir/up", &attr);
	expect_number("stat of a link to the folder above", error, 0);
	expect("above is a file of nothing", S_ISREG(attr.mode) && attr.size == 0 && (attr.mode & 07777) == 0);

	/* The list says the same as the stats. */
	error = fake_list(rig.session, "", &entries, &count);
	expect_number("list", error, 0);
	entry = entry_of(entries, count, "dirlink");
	expect("dirlink is listed as a directory", entry != NULL && entry->type == S_IFDIR);
	entry = entry_of(entries, count, "broken");
	expect("broken is listed as a file", entry != NULL && entry->type == S_IFREG);
	free(entries);

	/* Four folders reached through links are walked; a fifth link is not a folder. */
	error = stat_of(&rig, "n1/n/n/n/n", &attr);
	expect_number("stat at the fourth link", error, 0);
	expect("the fourth link is a directory", S_ISDIR(attr.mode));
	error = stat_of(&rig, "n1/n/n/n/n/n", &attr);
	expect_number("stat at the fifth link", error, 0);
	expect("the fifth link is a file of nothing", S_ISREG(attr.mode) && attr.size == 0 && (attr.mode & 07777) == 0);

	began = now_ms();
	error = fake_list(rig.session, "many", &entries, &count);
	expect_number("list of many links", error, 0);
	expect("within the links' budget", now_ms() - began <= 5000);
	expect_number("201 names", (long long)count, 201);
	files = 0;
	for (index = 0; index < count; index++) {
		if (entries[index].type == S_IFREG)
			files++;
	}
	expect_number("all files", (long long)files, 201);
	free(entries);
	error = stat_of(&rig, "many/l123", &attr);
	expect_number("stat of one of many", error, 0);
	expect_number("its target's size", (long long)attr.size, 10);
	rig_close(&rig);
}

/* A connection cut: the grace hides it; past it, the server is unreachable and no cache is shown. */
static void
test_cut(
	void)
{
	struct rig rig;
	int64_t took;
	int error;
	unsigned index;
	char path[8];

	rf_fake_reset("cut");
	for (index = 1; index <= 5; index++) {
		(void)snprintf(path, sizeof(path), "a%u", index);
		put("cut", path, "x", 0644);
	}
	rig_start(&rig, "cut", 0);

	expect("stat before the cut", stat_is(&rig, "a1", 0));
	rf_fake_cut("cut");
	expect("a stat within the grace succeeds", stat_is(&rig, "a2", 0));

	plan_open_error("cut", ECONNREFUSED);
	rf_fake_cut("cut");
	took = stat_timed(&rig, "a3", &error);
	expect_number("the grace runs out", error, ENETUNREACH);
	expect("after about the grace", took <= 2000);
	took = stat_timed(&rig, "a4", &error);
	expect_number("past the grace", error, ENETUNREACH);
	expect("at once", took <= 50);
	took = stat_timed(&rig, "a1", &error);
	expect_number("what was told before is not shown", error, ENETUNREACH);
	expect("at once too", took <= 50);

	plan_open_error("cut", 0);
	expect_number("reconnects", wait_phase(&rig, RF_PHASE_CONNECTED), 0);
	expect("a stat after it", stat_is(&rig, "a4", 0));
	rig_close(&rig);
}

/* A refused or unanswered sign-in: nothing until somebody says to try again. */
static void
test_refused(
	int open_error,
	enum rf_phase phase,
	const char *host)
{
	struct rig rig;
	int64_t took;
	int error;

	rf_fake_reset(host);
	put(host, "b1", "x", 0644);
	put(host, "b2", "x", 0644);
	rig_start(&rig, host, 0);

	plan_open_error(host, open_error);
	rf_fake_cut(host);
	took = stat_timed(&rig, "b1", &error);
	expect_number("the cut server", error, ENETUNREACH);
	expect("within the grace", took <= 2000);
	expect_number("the phase", wait_phase(&rig, phase), 0);
	took = stat_timed(&rig, "b2", &error);
	expect_number("still unreachable", error, ENETUNREACH);
	expect("at once or at the end of the grace", took <= 2000);

	plan_open_error(host, 0);
	rf_server_retry(rig.server);
	expect_number("reconnects when told", wait_phase(&rig, RF_PHASE_CONNECTED), 0);
	expect("a stat after it", stat_is(&rig, "b2", 0));
	rig_close(&rig);
}

/* After a sleep (the same as being told to check) a request waits for the check. */
static void
test_wake(
	void)
{
	struct rig rig;
	int64_t took;
	int error;

	rf_fake_reset("wake");
	put("wake", "c1", "x", 0644);
	put("wake", "c2", "x", 0644);
	rig_start(&rig, "wake", 0);

	rf_server_retry(rig.server);
	expect("a stat after the check", stat_is(&rig, "c1", 0));
	expect("the check looked at the top", rf_fake_calls("wake", "look") >= 2);

	rf_fake_stall("wake", 1);
	rf_server_retry(rig.server);
	took = stat_timed(&rig, "c2", &error);
	expect("a check that fails ends the request", error == ENETUNREACH || error == ETIMEDOUT);
	expect("within the check and the grace", took <= 2000);
	rf_fake_stall("wake", 0);
	expect_number("reconnects", wait_phase(&rig, RF_PHASE_CONNECTED), 0);
	expect("a stat after it", stat_is(&rig, "c2", 0));
	rig_close(&rig);
}

/* A server that says nothing for five seconds. */
static void
test_silence(
	void)
{
	struct rig rig;
	int64_t took;
	int64_t until;
	int error;
	int connected;

	rf_fake_reset("quiet");
	put("quiet", "x", "1", 0644);
	put("quiet", "y", "1", 0644);
	put("quiet", "z", "1", 0644);
	rig_start(&rig, "quiet", 5000);

	rf_fake_stall("quiet", 1);
	took = stat_timed(&rig, "x", &error);
	expect_number("a silent server", error, ETIMEDOUT);
	expect("after the five seconds", took >= 4500 && took <= 5500);
	took = stat_timed(&rig, "y", &error);
	expect_number("the next request", error, ETIMEDOUT);
	expect("at once", took <= 50);

	rf_fake_stall("quiet", 0);
	until = now_ms() + 3000;
	while (rf_server_ready(rig.server, &connected) != 0 && now_ms() < until)
		sleep_ms(5);
	took = stat_timed(&rig, "z", &error);
	expect_number("the server answers again", error, 0);
	rig_close(&rig);
}

/* Closing while programs wait on a silent server answers them all first. */
static void
test_close_asked(
	void)
{
	struct rig rig;
	struct lister lister;
	struct lister stater;
	int64_t until;
	int64_t began;
	int error;

	rf_fake_reset("closing");
	put("closing", "x", "1", 0644);
	rig_start(&rig, "closing", 0);
	rf_fake_stall("closing", 1);

	lister.rig = &rig;
	stater.rig = &rig;
	atomic_fetch_add(&programs_asking, 2);
	error = pthread_create(&lister.thread, NULL, lister_main, &lister);
	expect_number("thread", error, 0);
	error = pthread_create(&stater.thread, NULL, stater_main, &stater);
	expect_number("thread", error, 0);

	/* Waits until both questions are at the server. */
	until = now_ms() + 3000;
	while ((rf_fake_calls("closing", "list") == 0 || rf_fake_calls("closing", "look") == 0) && now_ms() < until)
		sleep_ms(2);

	began = now_ms();
	rig_close(&rig);
	expect("closing does not wait for the server", now_ms() - began <= 2000);
	(void)pthread_join(lister.thread, NULL);
	(void)pthread_join(stater.thread, NULL);
	expect_number("the waiting list", lister.error, ECANCELED);
	expect_number("the waiting stat", stater.error, ECANCELED);
	rf_fake_stall("closing", 0);
}

/* A mount taken away is told once. */
static void
test_gone(
	void)
{
	struct rig rig;
	int64_t until;

	rf_fake_reset("gone");
	rig_start(&rig, "gone", 0);
	fake_kill(rig.session);
	until = now_ms() + 3000;
	while (gone_times() == 0 && now_ms() < until)
		sleep_ms(2);
	expect_number("told once", gone_times(), 1);
	rig_close(&rig);
	expect_number("told once after closing", gone_times(), 1);
}

/* The directory a server is mounted on. */
static void
test_place(
	void)
{
	char home[512];
	char path[1024];
	char again[1024];
	char below[1100];
	struct stat status;
	FILE *file;
	int error;

	(void)snprintf(home, sizeof(home), "%s/home", scratch);
	expect("home", mkdir(home, 0700) == 0);

	error = rf_mount_place_make(home, "NAS", 0, path, sizeof(path));
	expect_number("made", error, 0);
	(void)snprintf(again, sizeof(again), "%s/Servers/NAS", home);
	expect("in Remote", strcmp(path, again) == 0);
	expect("a directory of 0500", stat(path, &status) == 0 && S_ISDIR(status.st_mode) && (status.st_mode & 0777) == 0500);
	error = rf_mount_place_make(home, "NAS", 0, path, sizeof(path));
	expect_number("an empty one is used again", error, 0);

	/* A file in it: not ours to mount over. */
	(void)snprintf(below, sizeof(below), "%s/kept", path);
	expect("chmod", chmod(path, 0700) == 0);
	file = fopen(below, "w");
	expect("a file", file != NULL);
	if (file != NULL)
		(void)fclose(file);
	error = rf_mount_place_make(home, "NAS", 0, path, sizeof(path));
	expect_number("not empty", error, EEXIST);
	error = rf_mount_place_make(home, "NAS", 1, path, sizeof(path));
	expect_number("not empty, though ours before", error, EEXIST);
	error = rf_mount_place_remove(path);
	expect_number("not removed with a file in it", error, ENOTEMPTY);

	error = rf_mount_place_make(home, "a/b", 0, path, sizeof(path));
	expect_number("a name is one name", error, EINVAL);
	error = rf_mount_place_make(home, "..", 0, path, sizeof(path));
	expect_number("not ..", error, EINVAL);

	(void)snprintf(below, sizeof(below), "%s/Servers/file", home);
	file = fopen(below, "w");
	expect("a file in Remote", file != NULL);
	if (file != NULL)
		(void)fclose(file);
	error = rf_mount_place_make(home, "file", 0, path, sizeof(path));
	expect_number("a file in the way", error, EEXIST);

	/* A Remote that is a link is not used. */
	(void)snprintf(home, sizeof(home), "%s/linked", scratch);
	expect("linked home", mkdir(home, 0700) == 0);
	(void)snprintf(below, sizeof(below), "%s/Servers", home);
	expect("symlink", symlink(scratch, below) == 0);
	error = rf_mount_place_make(home, "NAS", 0, path, sizeof(path));
	expect_number("a linked Remote", error, EEXIST);
}

/* A server never reached is not mounted. */
static void
test_never_connected(
	void)
{
	struct rf_server_options options;
	struct rf_mount_options mount;
	struct rf_server *server;
	struct rf_mount *mounted;
	int error;

	rf_fake_reset("never");
	plan_open_error("never", ECONNREFUSED);
	fill_options(&options, "never");
	error = rf_server_open(&options, &server);
	expect_number("server", error, 0);
	memset(&mount, 0, sizeof(mount));
	mount.server = server;
	mount.scheme = "fake";
	mount.host = "never";
	mount.directory = scratch;
	mount.lists = scratch;
	error = rf_mount_open(&mount, &mounted);
	expect_number("no mount before a connection", error, ENOTCONN);
	rf_server_stop(server);
	rf_server_close(server);
}

/* One list of 300,000 names: the time and the memory are told, not checked. */
static void
test_big(
	void)
{
	struct rf_server_options options;
	struct rig rig;
	struct fake_entry *entries;
	struct rusage usage;
	struct userfs_attr attr;
	size_t count;
	int64_t began;
	int64_t took;
	int error;

	rf_fake_reset("big");
	put("big", "big/keep", "x", 0644);
	memset(&rig, 0, sizeof(rig));
	(void)snprintf(rig.host, sizeof(rig.host), "big");
	fill_options(&options, rig.host);
	options.backend = &big_backend;
	options.silence_ms = 30000;
	error = rig_open(&rig, &options);
	expect_number("the rig opens", error, 0);
	if (error != 0)
		exit(1);

	began = now_ms();
	error = fake_list(rig.session, "big", &entries, &count);
	took = now_ms() - began;
	expect_number("list of 300000", error, 0);
	expect_number("all the names", (long long)count, BIG_NAMES);
	(void)getrusage(RUSAGE_SELF, &usage);
	(void)printf("big: %lu names in %lld ms, max RSS %ld KiB (the fake kernel's own copy included)\n",
	    (unsigned long)count, (long long)took, (long)usage.ru_maxrss);
	free(entries);

	/* A name of the list is found again after its node may have been let go of. */
	error = stat_of(&rig, "big/f000007", &attr);
	expect_number("stat of an early name", error, 0);
	expect_number("its size", (long long)attr.size, 7);
	rig_close(&rig);
}
