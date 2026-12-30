/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * An account taken away while files have not reached the service (leave.c):
 * counted, the account stopped, the files kept in a folder of the home, and
 * the account forgotten, with the daemon, the fake kernel, accountd-fake and
 * the fake OneDrive of tests/cloud-daemon-driver.c.
 *
 * tests/cloud-leave-host-test.sh starts it.
 */

#include "userland/desktop/libonline/control.h"
#include "userland/desktop/libonline/json.h"
#include "userland/desktop/mediastorage/json.h"

#include "tests/cloud-daemon-driver.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#define OP_FILES	(OL_OP_KIND_BASE + 0U)
#define OP_MOVE		(OL_OP_KIND_BASE + 5U)

#define ACCOUNT_LINE	ID_A "\t1\t4\t0\talice@example.com\talice\tTOK_SECRET_1\t3600\n"
#define ACCOUNT_JSON	"{\"account\":\"" ID_A "\"}"

/* The start of the kept folder's name; the date follows. */
#define KEPT		"OneDrive Not Synced "

/* The refusal of the new content of every file of a name. */
#define RULE_DENY(path)	"{\"method\":\"POST\",\"path\":\"" path "\",\"count\":null,\"do\":{\"status\":403,\"reason\":\"accessDenied\"}}"

/* A daemon mounted over a seeded OneDrive, and the watch on it. */
struct stage {
	struct place place;
	struct child child;
	struct ol_watch *watch;
	pid_t accountd;
};

/* What an UNSENT answer said. */
struct unsent {
	int64_t through;
	int64_t copy;
	int64_t lost;
	int64_t bytes;
	int64_t new_copied;
	int64_t changed_copied;
	int64_t changed_lost;
	int64_t renamed;
	int64_t moved;
	int64_t removed;
	int64_t damaged;
};

/* A row moved from another thread, through a watch of its own. */
struct press {
	struct stage stage;
	const char *key;
	int error;
};

int ol_keep_test_fail_hook(const char *point);

static int wanted(const char *only, const char *name);
static void begin(struct stage *stage);
static void start(struct stage *stage);
static void finish(struct stage *stage);
static void restart(struct stage *stage);
static void gone(struct stage *stage);
static void plan(const char *rules);
static int ask(struct stage *stage, unsigned op, const char *json, struct mj_value **answer);
static int hold(struct stage *stage);
static int release(struct stage *stage);
static void count(struct stage *stage, struct unsent *found);
static int keep(struct stage *stage, char *name, size_t room, int64_t *copied);
static int forget(struct stage *stage, int64_t through);
static int64_t number_of(struct mj_value *row, const char *key);
static void write_file(struct stage *stage, const char *name, const char *text);
static int run(struct stage *stage, const char *verb, const char *name, const char *text);
static void home_path(const struct stage *stage, const char *name, char *path, size_t room);
static void account_path(const struct stage *stage, const char *name, char *path, size_t room);
static void kept_path(const struct stage *stage, const char *folder, const char *name, char *path, size_t room);
static int holds(const char *path, const char *text);
static int entries(const char *path);
static int copies(const char *path, const char *text);
static int kept_folders(const struct stage *stage);
static int gone_within(const char *path, int timeout_ms);
static void key_of(struct stage *stage, const char *name, char *key, size_t room);
static void *press_move(void *argument);
static void room_for(const struct stage *stage, int files);
static void test_words(void);
static void test_strays(void);
static void test_refused(void);
static void test_kept(void);
static void test_full(void);
static void test_moved(void);
static void test_killed(void);
static void test_reading(void);
static void test_missing(void);
static void test_never(void);
static void test_damaged(void);
static void test_slow(void);
static void test_busy(void);

/*
 * Runs every scenario, or one when CLOUD_RUN_ONLY names it; with --daemon it
 * is the daemon.
 */
int
main(
	int argc,
	char **argv)
{
	const char *only;
	int differs;

	differs = argc == 2 ? strcmp(argv[1], "--daemon") : 1;
	if (differs == 0) {
		daemon_script();
		return cloudsync_main(1, argv);
	}
	if (argc != 8) {
		fprintf(stderr, "usage: %s ACCT_FAKE HOMES CA GRAPH_PORT GRAPH_CTRL GOOGLE_PORT GOOGLE_CTRL\n", argv[0]);
		return 2;
	}
	self_path = argv[0];
	fake_acct_path = argv[1];
	homes_path = argv[2];
	ca_path = argv[3];
	graph_port = (unsigned)atoi(argv[4]);
	graph_ctrl = (unsigned)atoi(argv[5]);
	google_port = (unsigned)atoi(argv[6]);
	google_ctrl = (unsigned)atoi(argv[7]);
	(void)signal(SIGPIPE, SIG_IGN);
	(void)setvbuf(stdout, NULL, _IOLBF, 0);

	/* One scenario alone when CLOUD_RUN_ONLY names it. */
	only = getenv("CLOUD_RUN_ONLY");
	if (wanted(only, "words"))
		test_words();
	if (wanted(only, "strays"))
		test_strays();
	if (wanted(only, "refused"))
		test_refused();
	if (wanted(only, "kept"))
		test_kept();
	if (wanted(only, "full"))
		test_full();
	if (wanted(only, "moved"))
		test_moved();
	if (wanted(only, "killed"))
		test_killed();
	if (wanted(only, "reading"))
		test_reading();
	if (wanted(only, "missing"))
		test_missing();
	if (wanted(only, "never"))
		test_never();
	if (wanted(only, "damaged"))
		test_damaged();
	if (wanted(only, "slow"))
		test_slow();
	if (wanted(only, "busy"))
		test_busy();

	if (failures != 0) {
		printf("cloud-leave-test: FAIL (%d)\n", failures);
		return 1;
	}
	printf("cloud-leave-test: PASS\n");
	return 0;
}

/*
 * The copy's writes fail with no space once as many as ~/.zq-keep-room says
 * have been made; with no file they all succeed.
 */
int
ol_keep_test_fail_hook(
	const char *point)
{
	static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
	static int done;
	char path[600];
	char text[32];
	const char *home;
	ssize_t got;
	int descriptor;
	int differs;
	int failing;

	differs = strcmp(point, "file_write");
	if (differs != 0)
		return 0;
	home = getenv("HOME");
	(void)snprintf(path, sizeof(path), "%s/.zq-keep-room", home);
	descriptor = open(path, O_RDONLY);
	if (descriptor < 0)
		return 0;
	got = read(descriptor, text, sizeof(text) - 1U);
	(void)close(descriptor);
	if (got <= 0)
		return 0;
	text[got] = '\0';
	(void)pthread_mutex_lock(&lock);
	failing = atoi(text) >= 0 && done >= atoi(text);
	done++;
	if (atoi(text) < 0)
		done = 0;
	(void)pthread_mutex_unlock(&lock);
	return failing;
}

/* 1 when a scenario is to run: all of them, or the one named. */
static int
wanted(
	const char *only,
	const char *name)
{
	return only == NULL || only[0] == '\0' || strcmp(only, name) == 0;
}

/* A daemon with one OneDrive account, mounted, its files read once. */
static void
begin(
	struct stage *stage)
{
	seed_graph();
	make_place(&stage->place, "OneDrive", ACCOUNT_LINE);
	start(stage);
	expect_cat(&stage->child, stage->place.mount, "zq-a.txt", "alpha");
	expect_cat(&stage->child, stage->place.mount, "zq-b.txt", "beta");
	expect_cat(&stage->child, stage->place.mount, "zq-sub/zq-c.txt", "charlie");
}

/* Starts accountd and the daemon over a place made before. */
static void
start(
	struct stage *stage)
{
	stage->accountd = start_accountd(&stage->place);
	start_daemon(&stage->child, &stage->place, NULL);
	stage->watch = open_watch(&stage->place);
	wait_mounted(&stage->child, stage->place.mount);
}

/* Ends the daemon and accountd of a stage. */
static void
finish(
	struct stage *stage)
{
	ol_watch_close(stage->watch);
	stop_daemon(&stage->child);
	(void)kill(stage->accountd, SIGTERM);
	(void)waitpid(stage->accountd, NULL, 0);
	cut_service(graph_ctrl, 0);
	plan("");
}

/* A new daemon over the same place, after one was killed. */
static void
restart(
	struct stage *stage)
{
	ol_watch_close(stage->watch);
	kill_daemon(&stage->child);
	(void)close(stage->child.from);
	start_daemon(&stage->child, &stage->place, NULL);
	stage->watch = open_watch(&stage->place);
	wait_mounted(&stage->child, stage->place.mount);
}

/* The account is no longer listed: its directory goes. */
static void
gone(
	struct stage *stage)
{
	char path[600];

	write_text(stage->place.accounts, "");
	(void)kill(stage->accountd, SIGHUP);
	account_path(stage, "", path, sizeof(path));
	CHECK(gone_within(path, 20000) == 1);
}

/* Sets the fake OneDrive's rules: a list of rule objects, or "" for none. */
static void
plan(
	const char *rules)
{
	char body[4096];

	(void)snprintf(body, sizeof(body), "{\"rules\":[%s]}", rules);
	ctrl_post(graph_ctrl, "/plan", body);
}

/* One control request; its error, and its answer when asked for. */
static int
ask(
	struct stage *stage,
	unsigned op,
	const char *json,
	struct mj_value **answer)
{
	char *text;
	int error;

	text = NULL;
	error = control(stage->watch, op, json, &text);
	if (answer != NULL) {
		*answer = NULL;
		if (text != NULL)
			(void)ol_json_parse(text, strlen(text), answer);
	}
	free(text);
	return error;
}

/* HOLD for the removal of the account. */
static int
hold(
	struct stage *stage)
{
	return ask(stage, OL_OP_HOLD, "{\"account\":\"" ID_A "\",\"use\":0}", NULL);
}

/* RELEASE: the account goes on. */
static int
release(
	struct stage *stage)
{
	return ask(stage, OL_OP_RELEASE, ACCOUNT_JSON, NULL);
}

/* UNSENT, read into found. */
static void
count(
	struct stage *stage,
	struct unsent *found)
{
	struct mj_value *root;
	struct mj_value *array;
	struct mj_value *item;
	const char *word;
	int64_t number;
	int64_t copied;

	memset(found, 0, sizeof(*found));
	CHECK(ask(stage, OL_OP_UNSENT, ACCOUNT_JSON, &root) == 0);
	found->through = number_of(root, "through");
	found->copy = number_of(root, "copy");
	found->lost = number_of(root, "lost");
	found->bytes = number_of(root, "bytes");
	array = root != NULL ? ol_json_array(root, "items") : NULL;
	for (item = array != NULL ? array->child : NULL; item != NULL; item = item->next) {
		word = ol_json_text(item, "word");
		number = number_of(item, "count");
		copied = number_of(item, "copy");
		if (word == NULL)
			continue;
		if (strcmp(word, "new") == 0 && copied == 1)
			found->new_copied += number;
		else if (strcmp(word, "changed") == 0 && copied == 1)
			found->changed_copied += number;
		else if (strcmp(word, "changed") == 0)
			found->changed_lost += number;
		else if (strcmp(word, "renamed") == 0 && copied == 0)
			found->renamed += number;
		else if (strcmp(word, "moved") == 0 && copied == 0)
			found->moved += number;
		else if (strcmp(word, "removed") == 0 && copied == 0)
			found->removed += number;
		else if (strcmp(word, "damaged") == 0)
			found->damaged += number;
		else
			CHECK(0);
	}
	mj_free(root);
}

/* KEEP; name gets the folder's name, copied how many it says. */
static int
keep(
	struct stage *stage,
	char *name,
	size_t room,
	int64_t *copied)
{
	struct mj_value *root;
	const char *text;
	int error;

	error = ask(stage, OL_OP_KEEP, ACCOUNT_JSON, &root);
	text = root != NULL ? ol_json_text(root, "name") : NULL;
	(void)snprintf(name, room, "%s", text != NULL ? text : "");
	if (copied != NULL)
		*copied = number_of(root, "count");
	mj_free(root);
	return error;
}

/* FORGET of what was counted up to through. */
static int
forget(
	struct stage *stage,
	int64_t through)
{
	char request[256];

	(void)snprintf(request, sizeof(request), "{\"account\":\"" ID_A "\",\"through\":%lld,\"stay\":\"\"}", (long long)through);
	return ask(stage, OL_OP_FORGET, request, NULL);
}

/* An answer's number, -1 when it has none. */
static int64_t
number_of(
	struct mj_value *row,
	const char *key)
{
	int64_t number;

	number = -1;
	if (row != NULL)
		(void)ol_json_integer(row, key, &number);
	return number;
}

/* A program writes a file under the mount and closes it. */
static void
write_file(
	struct stage *stage,
	const char *name,
	const char *text)
{
	CHECK(command(&stage->child, NULL, 0U, "write\t%s\t%s\t%s", stage->place.mount, name, text) == 0);
}

/* One operation of a program under the mount; its error. */
static int
run(
	struct stage *stage,
	const char *verb,
	const char *name,
	const char *text)
{
	return command(&stage->child, NULL, 0U, "%s\t%s\t%s%s%s", verb, stage->place.mount, name,
		       text != NULL ? "\t" : "", text != NULL ? text : "");
}

/* A path in the home. */
static void
home_path(
	const struct stage *stage,
	const char *name,
	char *path,
	size_t room)
{
	(void)snprintf(path, room, "%s/%s", stage->place.home, name);
}

/* A path in the account's own directory. */
static void
account_path(
	const struct stage *stage,
	const char *name,
	char *path,
	size_t room)
{
	(void)snprintf(path, room, "%s/.local/share/keiland/cloud/" ID_A "%s%s", stage->place.home, name[0] != '\0' ? "/" : "", name);
}

/* A path in a kept folder. */
static void
kept_path(
	const struct stage *stage,
	const char *folder,
	const char *name,
	char *path,
	size_t room)
{
	(void)snprintf(path, room, "%s/Documents/%s/%s", stage->place.home, folder, name);
}

/* 1 when a file holds exactly the text. */
static int
holds(
	const char *path,
	const char *text)
{
	char buffer[4096];
	ssize_t got;
	int descriptor;

	descriptor = open(path, O_RDONLY);
	if (descriptor < 0)
		return 0;
	got = read(descriptor, buffer, sizeof(buffer) - 1U);
	(void)close(descriptor);
	if (got < 0)
		return 0;
	buffer[got] = '\0';
	return strcmp(buffer, text) == 0;
}

/* How many things a directory holds, hidden ones too; 0 when there is none. */
static int
entries(
	const char *path)
{
	struct dirent *entry;
	DIR *directory;
	int count;
	int dot;
	int dot_dot;

	directory = opendir(path);
	if (directory == NULL)
		return 0;
	count = 0;
	for (entry = readdir(directory); entry != NULL; entry = readdir(directory)) {
		dot = strcmp(entry->d_name, ".");
		dot_dot = strcmp(entry->d_name, "..");
		if (dot != 0 && dot_dot != 0)
			count++;
	}
	(void)closedir(directory);
	return count;
}

/* How many files under a directory hold exactly the text. */
static int
copies(
	const char *path,
	const char *text)
{
	struct dirent *entry;
	struct stat status;
	DIR *directory;
	char name[4096];
	int count;
	int dot;
	int dot_dot;

	directory = opendir(path);
	if (directory == NULL)
		return 0;
	count = 0;
	for (entry = readdir(directory); entry != NULL; entry = readdir(directory)) {
		dot = strcmp(entry->d_name, ".");
		dot_dot = strcmp(entry->d_name, "..");
		if (dot == 0 || dot_dot == 0)
			continue;
		(void)snprintf(name, sizeof(name), "%s/%s", path, entry->d_name);
		if (lstat(name, &status) != 0)
			continue;
		if (S_ISDIR(status.st_mode))
			count += copies(name, text);
		else
			count += holds(name, text);
	}
	(void)closedir(directory);
	return count;
}

/* How many things of ~/Documents are kept folders or their staging. */
static int
kept_folders(
	const struct stage *stage)
{
	struct dirent *entry;
	DIR *directory;
	char path[600];
	int count;

	home_path(stage, "Documents", path, sizeof(path));
	directory = opendir(path);
	if (directory == NULL)
		return 0;
	count = 0;
	for (entry = readdir(directory); entry != NULL; entry = readdir(directory)) {
		if (strstr(entry->d_name, KEPT) != NULL)
			count++;
	}
	(void)closedir(directory);
	return count;
}

/* 1 once a path is gone. */
static int
gone_within(
	const char *path,
	int timeout_ms)
{
	struct stat status;
	int64_t deadline;

	deadline = mono_ms() + timeout_ms;
	while (lstat(path, &status) == 0 && mono_ms() < deadline)
		sleep_ms(50);
	return lstat(path, &status) != 0;
}

/* The key of the failed row of a name, once it shows. */
static void
key_of(
	struct stage *stage,
	const char *name,
	char *key,
	size_t room)
{
	struct mj_value *answer;
	struct mj_value *list;
	struct mj_value *row;
	struct mj_value *found;
	const char *text;
	int64_t deadline;

	deadline = mono_ms() + 60000;
	key[0] = '\0';
	for (;;) {
		found = NULL;
		(void)ask(stage, OP_FILES, "{\"section\":\"failed\",\"after\":\"\"}", &answer);
		list = answer != NULL ? ol_json_array(answer, "files") : NULL;
		for (row = list != NULL ? list->child : NULL; row != NULL; row = row->next) {
			text = ol_json_text(row, "name");
			if (text != NULL && strcmp(text, name) == 0)
				found = row;
		}
		text = found != NULL ? ol_json_text(found, "key") : NULL;
		if (text != NULL)
			(void)snprintf(key, room, "%s", text);
		mj_free(answer);
		if (key[0] != '\0' || mono_ms() >= deadline)
			break;
		sleep_ms(100);
	}
	CHECK(key[0] != '\0');
}

/* MOVE_LOCAL on a thread of its own. */
static void *
press_move(
	void *argument)
{
	struct press *press;
	char request[256];

	press = argument;
	(void)snprintf(request, sizeof(request), "{\"account\":\"" ID_A "\",\"key\":\"%s\"}", press->key);
	press->error = ask(&press->stage, OP_MOVE, request, NULL);
	return NULL;
}

/* Lets the copy make files writes, then none; -1: every one again. */
static void
room_for(
	const struct stage *stage,
	int files)
{
	char path[600];
	char text[32];

	home_path(stage, ".zq-keep-room", path, sizeof(path));
	(void)snprintf(text, sizeof(text), "%d", files);
	write_text(path, text);
}

/*
 * Every word of UNSENT: new files and folders, a change, a rename, a move and
 * a removal, and a write that could not be finished.
 */
static void
test_words(void)
{
	struct stage stage;
	struct unsent found;
	char name[256];
	char path[700];
	int64_t copied;

	printf("== test_words\n");
	begin(&stage);
	write_file(&stage, "zq-gone.txt", "to go");
	CHECK(wait_server_file(graph_ctrl, 0, "zq-gone.txt", 5, 20000) == 1);
	sleep_ms(1000);
	cut_service(graph_ctrl, 1);
	write_file(&stage, "zq-a.txt", "changed a");
	CHECK(run(&stage, "rename", "zq-b.txt", "zq-b2.txt") == 0);
	CHECK(run(&stage, "rename", "zq-sub/zq-c.txt", "zq-c.txt") == 0);
	CHECK(run(&stage, "mkdir", "zq-dir", NULL) == 0);
	write_file(&stage, "zq-dir/zq-in.txt", "inside");
	write_file(&stage, "zq-new.txt", "one");
	write_file(&stage, "zq-new.txt", "new text");
	CHECK(run(&stage, "rm", "zq-gone.txt", NULL) == 0);
	CHECK(run(&stage, "full", "1", NULL) == 0);
	write_file(&stage, "zq-held.txt", "unsettled");
	sleep_ms(300);

	/* Before the hold, for the question. */
	count(&stage, &found);
	CHECK(found.new_copied == 4);
	CHECK(found.changed_copied == 1);
	CHECK(found.renamed == 1);
	CHECK(found.moved == 1);
	CHECK(found.removed == 1);
	CHECK(found.changed_lost == 0 && found.damaged == 0);
	CHECK(found.copy == 5);
	CHECK(found.lost == 3);
	CHECK(run(&stage, "full", "0", NULL) == 0);

	/* The same once stopped. */
	CHECK(hold(&stage) == 0);
	count(&stage, &found);
	CHECK(found.new_copied == 4 && found.changed_copied == 1 && found.renamed == 1 && found.moved == 1 && found.removed == 1);
	CHECK(found.copy == 5 && found.lost == 3);
	CHECK(found.bytes == 9 + 8 + 6 + 9);

	/* And what is kept is each file with something to copy, in its folders. */
	CHECK(keep(&stage, name, sizeof(name), &copied) == 0);
	CHECK(copied == 5);
	CHECK(strncmp(name, KEPT, strlen(KEPT)) == 0);
	kept_path(&stage, name, "zq-a.txt", path, sizeof(path));
	CHECK(holds(path, "changed a"));
	kept_path(&stage, name, "zq-new.txt", path, sizeof(path));
	CHECK(holds(path, "new text"));
	kept_path(&stage, name, "zq-dir/zq-in.txt", path, sizeof(path));
	CHECK(holds(path, "inside"));
	kept_path(&stage, name, "zq-held.txt", path, sizeof(path));
	CHECK(holds(path, "unsettled"));
	kept_path(&stage, name, "", path, sizeof(path));
	CHECK(entries(path) == 4);
	CHECK(release(&stage) == 0);
	finish(&stage);
}

/* Bytes nothing refers to are counted and copied under a name of their own. */
static void
test_strays(void)
{
	struct stage stage;
	struct unsent found;
	char name[256];
	char path[700];

	printf("== test_strays\n");
	seed_graph();
	make_place(&stage.place, "OneDrive", ACCOUNT_LINE);
	start(&stage);
	finish(&stage);
	account_path(&stage, "edit/00000000000000a1", path, sizeof(path));
	write_text(path, "stray one");
	(void)setenv("CLOUD_RUN_FULL", "1", 1);
	start(&stage);
	(void)unsetenv("CLOUD_RUN_FULL");

	CHECK(hold(&stage) == 0);
	count(&stage, &found);
	CHECK(found.new_copied == 1 && found.copy == 1 && found.lost == 0 && found.bytes == 9);
	CHECK(keep(&stage, name, sizeof(name), NULL) == 0);
	kept_path(&stage, name, "Unnamed File 161", path, sizeof(path));
	CHECK(holds(path, "stray one"));
	CHECK(forget(&stage, found.through) == 0);
	gone(&stage);
	CHECK(holds(path, "stray one"));
	finish(&stage);
}

/*
 * A file open for writing refuses the hold and nothing changes; a write made
 * between the count and the hold is counted; while held nothing is written and
 * what is here is still read; released, all is as before.
 */
static void
test_refused(void)
{
	struct stage stage;
	struct unsent before;
	struct unsent after;

	printf("== test_refused\n");
	begin(&stage);
	write_file(&stage, "zq-w.txt", "");
	CHECK(wait_server_file(graph_ctrl, 0, "zq-w.txt", 0, 20000) == 1);
	CHECK(run(&stage, "hold", "zq-w.txt", "write") == 0);
	CHECK(hold(&stage) == EBUSY);
	write_file(&stage, "zq-after.txt", "after");
	CHECK(wait_server_file(graph_ctrl, 0, "zq-after.txt", 5, 20000) == 1);
	CHECK(command(&stage.child, NULL, 0U, "drop\t%s", stage.place.mount) == 0);
	CHECK(wait_server_file(graph_ctrl, 0, "zq-w.txt", 1, 20000) == 1);
	sleep_ms(1000);
	cut_service(graph_ctrl, 1);
	write_file(&stage, "zq-u.txt", "unsent");
	count(&stage, &before);
	write_file(&stage, "zq-mid.txt", "between");
	CHECK(hold(&stage) == 0);
	count(&stage, &after);
	CHECK(after.copy == before.copy + 1);

	CHECK(run(&stage, "write", "zq-late.txt", "late") == EROFS);
	CHECK(run(&stage, "write", "zq-a.txt", "late") == EROFS);
	CHECK(run(&stage, "mkdir", "zq-late", NULL) == EROFS);
	CHECK(run(&stage, "rm", "zq-b.txt", NULL) == EROFS);
	CHECK(run(&stage, "rename", "zq-b.txt", "zq-late.txt") == EROFS);
	expect_cat(&stage.child, stage.place.mount, "zq-b.txt", "beta");
	expect_cat(&stage.child, stage.place.mount, "zq-u.txt", "unsent");

	CHECK(release(&stage) == 0);
	write_file(&stage, "zq-late.txt", "late");
	cut_service(graph_ctrl, 0);
	CHECK(wait_server_file(graph_ctrl, 0, "zq-late.txt", 4, 90000) == 1);
	CHECK(wait_server_file(graph_ctrl, 0, "zq-mid.txt", 7, 90000) == 1);
	expect_cat(&stage.child, stage.place.mount, "zq-w.txt", "x");
	finish(&stage);
}

/* Kept, forgotten and gone; the kept files stay, once each. */
static void
test_kept(void)
{
	struct stage stage;
	struct unsent found;
	char name[256];
	char again[256];
	char documents[600];
	int64_t copied;

	printf("== test_kept\n");
	begin(&stage);
	cut_service(graph_ctrl, 1);
	write_file(&stage, "zq-a.txt", "kept a");
	CHECK(run(&stage, "mkdir", "zq-dir", NULL) == 0);
	write_file(&stage, "zq-dir/zq-in.txt", "kept in");
	CHECK(hold(&stage) == 0);
	count(&stage, &found);
	CHECK(keep(&stage, name, sizeof(name), &copied) == 0);
	CHECK(copied == 3);
	CHECK(keep(&stage, again, sizeof(again), NULL) == 0);
	CHECK(strcmp(again, name) == 0);
	CHECK(forget(&stage, found.through) == 0);
	gone(&stage);
	home_path(&stage, "Documents", documents, sizeof(documents));
	CHECK(copies(documents, "kept a") == 1);
	CHECK(copies(documents, "kept in") == 1);
	CHECK(kept_folders(&stage) == 1);
	finish(&stage);
}

/*
 * No room for the copy: nothing half made, every byte still here, and the
 * account is not forgotten, after a restart neither.
 */
static void
test_full(void)
{
	struct stage stage;
	struct unsent found;
	char name[256];
	char documents[600];
	char path[600];
	int payloads;

	printf("== test_full\n");
	begin(&stage);
	cut_service(graph_ctrl, 1);
	write_file(&stage, "zq-f1.txt", "full one");
	write_file(&stage, "zq-f2.txt", "full two");
	CHECK(hold(&stage) == 0);
	count(&stage, &found);
	CHECK(found.copy == 2);
	account_path(&stage, "payload", path, sizeof(path));
	payloads = entries(path);
	room_for(&stage, 1);
	CHECK(keep(&stage, name, sizeof(name), NULL) == ENOSPC);
	CHECK(kept_folders(&stage) == 0);
	CHECK(forget(&stage, found.through) == EAGAIN);
	CHECK(entries(path) == payloads);

	/* The mark of the failed copy outlives the daemon. */
	restart(&stage);
	CHECK(hold(&stage) == 0);
	CHECK(forget(&stage, found.through) == EAGAIN);
	count(&stage, &found);
	CHECK(found.copy == 2);
	room_for(&stage, -1);
	CHECK(keep(&stage, name, sizeof(name), NULL) == 0);
	home_path(&stage, "Documents", documents, sizeof(documents));
	CHECK(copies(documents, "full one") == 1);
	CHECK(copies(documents, "full two") == 1);
	CHECK(forget(&stage, found.through) == 0);
	gone(&stage);
	finish(&stage);
}

/*
 * "Move to This Computer" against the hold: one at work refuses the hold, and
 * none runs while held; no byte is lost or kept twice.
 */
static void
test_moved(void)
{
	struct stage stage;
	struct unsent found;
	struct press press;
	pthread_t thread;
	char name[256];
	char documents[600];
	char first[64];
	char second[64];
	char request[256];

	printf("== test_moved\n");
	begin(&stage);
	plan(RULE_DENY("zq-m"));
	write_file(&stage, "zq-m1.txt", "moving one");
	write_file(&stage, "zq-m2.txt", "moving two");
	key_of(&stage, "zq-m1.txt", first, sizeof(first));
	key_of(&stage, "zq-m2.txt", second, sizeof(second));

	CHECK(run(&stage, "pause", "local_placed", NULL) == 0);
	press.stage = stage;
	press.stage.watch = open_watch(&stage.place);
	press.key = first;
	press.error = -1;
	CHECK(pthread_create(&thread, NULL, press_move, &press) == 0);
	sleep_ms(500);
	CHECK(hold(&stage) == EBUSY);
	CHECK(pthread_join(thread, NULL) == 0);
	CHECK(press.error == 0);
	ol_watch_close(press.stage.watch);

	CHECK(hold(&stage) == 0);
	(void)snprintf(request, sizeof(request), "{\"account\":\"" ID_A "\",\"key\":\"%s\"}", second);
	CHECK(ask(&stage, OP_MOVE, request, NULL) == EBUSY);
	count(&stage, &found);
	CHECK(found.copy == 1);
	CHECK(keep(&stage, name, sizeof(name), NULL) == 0);
	CHECK(ask(&stage, OP_MOVE, request, NULL) == EBUSY);
	home_path(&stage, "Documents", documents, sizeof(documents));
	CHECK(copies(documents, "moving one") == 1);
	CHECK(copies(documents, "moving two") == 1);
	CHECK(forget(&stage, found.through) == 0);
	CHECK(ask(&stage, OP_MOVE, request, NULL) != 0);
	CHECK(copies(documents, "moving two") == 1);
	gone(&stage);
	finish(&stage);
}

/*
 * The daemon dies at each point of the copy and of the forgetting: every byte
 * stays somewhere, and FORGET does not go on from a copy cut short.
 */
static void
test_killed(void)
{
	static const char *const points[] = { "leave_keep_marked", "leave_keep_file", "leave_keep_finished" };
	struct stage stage;
	struct unsent found;
	char name[256];
	char documents[600];
	char path[600];
	size_t at;

	printf("== test_killed\n");
	begin(&stage);
	cut_service(graph_ctrl, 1);
	write_file(&stage, "zq-k1.txt", "kill one");
	write_file(&stage, "zq-k2.txt", "kill two");
	home_path(&stage, "Documents", documents, sizeof(documents));
	for (at = 0U; at < sizeof(points) / sizeof(points[0]); at++) {
		CHECK(run(&stage, "stop", points[at], NULL) == 0);
		CHECK(hold(&stage) == 0);
		count(&stage, &found);
		CHECK(found.copy == 2);
		CHECK(keep(&stage, name, sizeof(name), NULL) != 0);
		restart(&stage);
		CHECK(forget(&stage, found.through) == EPERM);
		CHECK(hold(&stage) == 0);
		CHECK(forget(&stage, found.through) == EAGAIN);
		count(&stage, &found);
		CHECK(found.copy == 2);
		CHECK(release(&stage) == 0);
		expect_cat(&stage.child, stage.place.mount, "zq-k1.txt", "kill one");
		expect_cat(&stage.child, stage.place.mount, "zq-k2.txt", "kill two");
	}

	/* Killed as the forgetting is checked, the account then removed. */
	CHECK(hold(&stage) == 0);
	count(&stage, &found);
	CHECK(keep(&stage, name, sizeof(name), NULL) == 0);
	CHECK(copies(documents, "kill one") >= 1);
	CHECK(run(&stage, "stop", "leave_forget_checked", NULL) == 0);
	CHECK(forget(&stage, found.through) != 0);
	write_text(stage.place.accounts, "");
	(void)kill(stage.accountd, SIGHUP);
	ol_watch_close(stage.watch);
	kill_daemon(&stage.child);
	(void)close(stage.child.from);
	start_daemon(&stage.child, &stage.place, NULL);
	stage.watch = open_watch(&stage.place);
	account_path(&stage, "", path, sizeof(path));
	CHECK(gone_within(path, 30000) == 1);
	CHECK(copies(documents, "kill one") >= 1);
	CHECK(copies(documents, "kill two") >= 1);
	finish(&stage);
}

/* A file open for reading does not stop the removal. */
static void
test_reading(void)
{
	struct stage stage;
	struct unsent found;
	char name[256];
	char documents[600];

	printf("== test_reading\n");
	begin(&stage);
	cut_service(graph_ctrl, 1);
	write_file(&stage, "zq-r.txt", "read me");
	CHECK(run(&stage, "hold", "zq-b.txt", NULL) == 0);
	CHECK(hold(&stage) == 0);
	count(&stage, &found);
	CHECK(keep(&stage, name, sizeof(name), NULL) == 0);
	CHECK(forget(&stage, found.through) == 0);
	gone(&stage);
	home_path(&stage, "Documents", documents, sizeof(documents));
	CHECK(copies(documents, "read me") == 1);
	finish(&stage);
}

/*
 * An account accountd no longer lists, found at a start: never begun, it is
 * counted, kept and forgotten from its files alone.
 */
static void
test_missing(void)
{
	struct stage stage;
	struct unsent found;
	char name[256];
	char documents[600];
	char path[700];

	printf("== test_missing\n");
	begin(&stage);
	cut_service(graph_ctrl, 1);
	write_file(&stage, "zq-x.txt", "absent content");
	CHECK(run(&stage, "mkdir", "zq-xd", NULL) == 0);
	sleep_ms(300);
	finish(&stage);
	cut_service(graph_ctrl, 1);
	write_text(stage.place.accounts, "");
	stage.accountd = start_accountd(&stage.place);
	start_daemon(&stage.child, &stage.place, NULL);
	stage.watch = open_watch(&stage.place);
	CHECK(wait_phase(stage.watch, ID_A, "missing", 20000) == 1);
	CHECK(hold(&stage) == 0);
	count(&stage, &found);
	CHECK(found.new_copied == 2 && found.copy == 2);
	CHECK(keep(&stage, name, sizeof(name), NULL) == 0);
	kept_path(&stage, name, "zq-x.txt", path, sizeof(path));
	CHECK(holds(path, "absent content"));
	kept_path(&stage, name, "zq-xd", path, sizeof(path));
	CHECK(access(path, F_OK) == 0);
	CHECK(forget(&stage, found.through) == 0);
	account_path(&stage, "", path, sizeof(path));
	CHECK(gone_within(path, 20000) == 1);
	home_path(&stage, "Documents", documents, sizeof(documents));
	CHECK(copies(documents, "absent content") == 1);
	finish(&stage);
}

/* An account that never mounted is removed, with nothing to keep. */
static void
test_never(void)
{
	struct stage stage;
	struct unsent found;
	char name[256];
	int64_t copied;

	printf("== test_never\n");
	seed_graph();
	make_place(&stage.place, "OneDrive", ACCOUNT_LINE);
	stage.accountd = start_accountd(&stage.place);
	start_daemon(&stage.child, &stage.place, "1000000");
	stage.watch = open_watch(&stage.place);
	sleep_ms(2000);
	CHECK(hold(&stage) == 0);
	count(&stage, &found);
	CHECK(found.copy == 0 && found.lost == 0);
	CHECK(keep(&stage, name, sizeof(name), &copied) == 0);
	CHECK(name[0] == '\0' && copied == 0);
	CHECK(forget(&stage, found.through) == 0);
	gone(&stage);
	finish(&stage);
}

/* A damaged table: the content it left behind is counted and copied. */
static void
test_damaged(void)
{
	struct stage stage;
	struct unsent found;
	char name[256];
	char path[600];
	char file[600];
	char text[32];
	char documents[600];
	int i;

	printf("== test_damaged\n");
	seed_graph();
	make_place(&stage.place, "OneDrive", ACCOUNT_LINE);
	start(&stage);
	finish(&stage);
	account_path(&stage, "data.db", path, sizeof(path));
	write_text(path, "");
	for (i = 1; i <= 3; i++) {
		(void)snprintf(file, sizeof(file), "payload/1111111%d-2222-4333-8444-555555555555", i);
		account_path(&stage, file, path, sizeof(path));
		(void)snprintf(text, sizeof(text), "damaged %d", i);
		write_text(path, text);
	}
	start(&stage);
	CHECK(hold(&stage) == 0);
	count(&stage, &found);
	CHECK(found.new_copied == 3 && found.copy == 3);
	CHECK(keep(&stage, name, sizeof(name), NULL) == 0);
	home_path(&stage, "Documents", documents, sizeof(documents));
	for (i = 1; i <= 3; i++) {
		(void)snprintf(text, sizeof(text), "damaged %d", i);
		CHECK(copies(documents, text) == 1);
	}
	CHECK(forget(&stage, found.through) == 0);
	gone(&stage);
	finish(&stage);
}

/* A stop that outlasts the daemon's wait for it: the copy after it is not refused. */
static void
test_slow(void)
{
	struct stage stage;
	struct unsent found;
	char name[256];
	char path[700];

	printf("== test_slow\n");
	begin(&stage);
	cut_service(graph_ctrl, 1);
	CHECK(run(&stage, "pause", "finish_before_hash", "1") == 0);
	write_file(&stage, "zq-slow.txt", "slow one");
	CHECK(hold(&stage) == 0);
	count(&stage, &found);
	CHECK(found.copy == 1);
	CHECK(keep(&stage, name, sizeof(name), NULL) == 0);
	kept_path(&stage, name, "zq-slow.txt", path, sizeof(path));
	CHECK(holds(path, "slow one"));
	CHECK(release(&stage) == 0);
	finish(&stage);
}

/*
 * A stop refused after longer than the daemon waits for one (a program holds a
 * file open for writing): the account's work goes on with no release sent.
 */
static void
test_busy(void)
{
	struct stage stage;
	int64_t started;

	printf("== test_busy\n");
	begin(&stage);
	write_file(&stage, "zq-w.txt", "");
	CHECK(wait_server_file(graph_ctrl, 0, "zq-w.txt", 0, 20000) == 1);
	CHECK(run(&stage, "hold", "zq-w.txt", "write") == 0);
	started = mono_ms();
	CHECK(hold(&stage) == EBUSY);
	CHECK(mono_ms() - started >= 500);

	/* Only a round after the refusal can bring this. */
	ctrl_post(graph_ctrl, "/change",
		  "{\"op\":\"put\",\"id\":\"N1\",\"parent\":\"R1\",\"name\":\"zq-new.txt\",\"content\":\"fresh\"}");
	expect_cat(&stage.child, stage.place.mount, "zq-new.txt", "fresh");
	finish(&stage);
}
