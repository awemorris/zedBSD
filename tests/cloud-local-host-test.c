/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The files not synced, dealt with from the window: moved into the home with
 * their folders' shape, dropped, or renamed (local.c, control.c), with the
 * daemon, the fake kernel, accountd-fake and the fake OneDrive of
 * tests/cloud-daemon-driver.c.
 *
 * tests/cloud-local-host-test.sh starts it.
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
#define OP_RENAME	(OL_OP_KIND_BASE + 4U)
#define OP_MOVE		(OL_OP_KIND_BASE + 5U)
#define OP_DOWNLOAD	(OL_OP_KIND_BASE + 6U)
#define OP_DROP		(OL_OP_KIND_BASE + 9U)

#define ACCOUNT_LINE	ID_A "\t1\t4\t0\talice@example.com\talice\tTOK_SECRET_1\t3600\n"

#define MOVED		"Files Moved from OneDrive"

#define RULE_DENY(path)	"{\"method\":\"POST\",\"path\":\"" path "\",\"count\":null,\"do\":{\"status\":403,\"reason\":\"accessDenied\"}}"

/* A daemon mounted over a seeded OneDrive, and the watch on it. */
struct stage {
	struct place place;
	struct child child;
	struct ol_watch *watch;
	pid_t accountd;
};

/* A save made while the daemon pauses in a move, or that pauses it. */
struct save {
	struct stage *stage;
	int delay;			/* ms before it */
	const char *name;
	const char *text;
};

static int wanted(const char *only, const char *name);
static void begin(struct stage *stage);
static void start(struct stage *stage);
static void finish(struct stage *stage);
static void restart(struct stage *stage);
static void plan(const char *rules);
static struct mj_value *files(struct stage *stage, const char *section);
static struct mj_value *wait_files(struct stage *stage, const char *section, int count);
static struct mj_value *row_at(struct mj_value *answer, int index);
static struct mj_value *row_named(struct mj_value *answer, const char *name);
static const char *text_of(struct mj_value *row, const char *key);
static int64_t number_of(struct mj_value *row, const char *key);
static int can(struct mj_value *row, const char *what);
static void key_of(struct stage *stage, const char *section, const char *name, char *key, size_t room);
static int act(struct stage *stage, unsigned op, const char *key, const char *name, struct mj_value **answer);
static int move_row(struct stage *stage, const char *key);
static int drop_row(struct stage *stage, const char *key);
static void write_file(struct stage *stage, const char *name, const char *text);
static int gone_from(struct stage *stage, const char *section, const char *name);
static void moved_path(const struct stage *stage, const char *name, char *path, size_t room);
static void account_path(const struct stage *stage, const char *name, char *path, size_t room);
static int holds(const char *path, const char *text);
static int entries(const char *path);
static int dir_holds(const char *path, const char *text);
static void make_private(const struct stage *stage, const char *name);
static void *save_later(void *argument);
static void test_kinds(void);
static void test_strays(void);
static void test_newest(void);
static void test_opening(void);
static void test_lost(void);
static void test_full(void);
static void test_killed(void);
static void test_drop(void);
static void test_folder(void);
static void test_rename(void);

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
	if (wanted(only, "kinds"))
		test_kinds();
	if (wanted(only, "strays"))
		test_strays();
	if (wanted(only, "newest"))
		test_newest();
	if (wanted(only, "opening"))
		test_opening();
	if (wanted(only, "lost"))
		test_lost();
	if (wanted(only, "full"))
		test_full();
	if (wanted(only, "killed"))
		test_killed();
	if (wanted(only, "drop"))
		test_drop();
	if (wanted(only, "folder"))
		test_folder();
	if (wanted(only, "rename"))
		test_rename();

	if (failures != 0) {
		printf("cloud-local-test: FAIL (%d)\n", failures);
		return 1;
	}
	printf("cloud-local-test: PASS\n");
	return 0;
}

/* 1 when a scenario is to run: all of them, or the one named. */
static int
wanted(
	const char *only,
	const char *name)
{
	return only == NULL || only[0] == '\0' || strcmp(only, name) == 0;
}

/* A daemon with one OneDrive account, mounted. */
static void
begin(
	struct stage *stage)
{
	seed_graph();
	make_place(&stage->place, "OneDrive", ACCOUNT_LINE);
	start(stage);
	expect_cat(&stage->child, stage->place.mount, "zq-a.txt", "alpha");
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

/* Sets the fake OneDrive's rules: a list of rule objects, or "" for none. */
static void
plan(
	const char *rules)
{
	char body[4096];

	(void)snprintf(body, sizeof(body), "{\"rules\":[%s]}", rules);
	ctrl_post(graph_ctrl, "/plan", body);
}

/* The FILES answer of a section; the caller frees it. */
static struct mj_value *
files(
	struct stage *stage,
	const char *section)
{
	struct mj_value *root;
	char request[256];
	char *answer;
	int error;

	(void)snprintf(request, sizeof(request), "{\"section\":\"%s\",\"after\":\"\"}", section);
	answer = NULL;
	error = control(stage->watch, OP_FILES, request, &answer);
	CHECK(error == 0);
	root = NULL;
	if (answer != NULL)
		(void)ol_json_parse(answer, strlen(answer), &root);
	free(answer);
	return root;
}

/* FILES once the section holds count rows, or the last one after 100 s. */
static struct mj_value *
wait_files(
	struct stage *stage,
	const char *section,
	int count)
{
	struct mj_value *answer;
	int64_t deadline;
	int64_t total;

	deadline = mono_ms() + 100000;
	for (;;) {
		answer = files(stage, section);
		total = number_of(answer, "total");
		if (total == count || mono_ms() >= deadline)
			break;
		mj_free(answer);
		sleep_ms(100);
	}
	if (total != count)
		printf("%s rows: %lld, wanted %d\n", section, (long long)total, count);
	CHECK(total == count);
	return answer;
}

/* A row by its place in the answer. */
static struct mj_value *
row_at(
	struct mj_value *answer,
	int index)
{
	struct mj_value *list;
	struct mj_value *row;

	list = ol_json_array(answer, "files");
	for (row = list != NULL ? list->child : NULL; row != NULL && index > 0; row = row->next)
		index--;
	return row;
}

/* The row of a name, or NULL. */
static struct mj_value *
row_named(
	struct mj_value *answer,
	const char *name)
{
	struct mj_value *list;
	struct mj_value *row;
	const char *found;
	int differs;

	list = ol_json_array(answer, "files");
	for (row = list != NULL ? list->child : NULL; row != NULL; row = row->next) {
		found = text_of(row, "name");
		differs = strcmp(found, name);
		if (differs == 0)
			return row;
	}
	return NULL;
}

/* A row's text, "" when it has none. */
static const char *
text_of(
	struct mj_value *row,
	const char *key)
{
	const char *text;

	text = row != NULL ? ol_json_text(row, key) : NULL;
	return text != NULL ? text : "";
}

/* A row's number, -1 when it has none. */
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

/* 1 when the row may have what done to it. */
static int
can(
	struct mj_value *row,
	const char *what)
{
	struct mj_value *array;
	struct mj_value *item;

	array = row != NULL ? ol_json_array(row, "can") : NULL;
	for (item = array != NULL ? array->child : NULL; item != NULL; item = item->next) {
		if (item->text != NULL && strcmp(item->text, what) == 0)
			return 1;
	}
	return 0;
}

/* The key of a section's row of a name, once it shows. */
static void
key_of(
	struct stage *stage,
	const char *section,
	const char *name,
	char *key,
	size_t room)
{
	struct mj_value *answer;
	struct mj_value *row;
	int64_t deadline;

	deadline = mono_ms() + 60000;
	for (;;) {
		answer = files(stage, section);
		row = row_named(answer, name);
		if (row != NULL || mono_ms() >= deadline)
			break;
		mj_free(answer);
		sleep_ms(100);
	}
	CHECK(row != NULL);
	(void)snprintf(key, room, "%s", text_of(row, "key"));
	mj_free(answer);
}

/* One operation on a row; its error, and its answer when asked for. */
static int
act(
	struct stage *stage,
	unsigned op,
	const char *key,
	const char *name,
	struct mj_value **answer)
{
	char request[512];
	char *text;
	int error;

	if (name != NULL)
		(void)snprintf(request, sizeof(request), "{\"account\":\"" ID_A "\",\"key\":\"%s\",\"name\":\"%s\"}", key, name);
	else
		(void)snprintf(request, sizeof(request), "{\"account\":\"" ID_A "\",\"key\":\"%s\"}", key);
	text = NULL;
	error = control(stage->watch, op, request, &text);
	if (answer != NULL) {
		*answer = NULL;
		if (text != NULL)
			(void)ol_json_parse(text, strlen(text), answer);
	}
	free(text);
	return error;
}

/* MOVE_LOCAL of a row, tried again while it is being sent. */
static int
move_row(
	struct stage *stage,
	const char *key)
{
	int64_t deadline;
	int error;

	deadline = mono_ms() + 30000;
	for (;;) {
		error = act(stage, OP_MOVE, key, NULL, NULL);
		if (error != EBUSY || mono_ms() >= deadline)
			return error;
		sleep_ms(200);
	}
}

/* DROP of a row, tried again while it is being sent. */
static int
drop_row(
	struct stage *stage,
	const char *key)
{
	int64_t deadline;
	int error;

	deadline = mono_ms() + 30000;
	for (;;) {
		error = act(stage, OP_DROP, key, NULL, NULL);
		if (error != EBUSY || mono_ms() >= deadline)
			return error;
		sleep_ms(200);
	}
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

/* 1 once a section has no row of the name, within 40 s. */
static int
gone_from(
	struct stage *stage,
	const char *section,
	const char *name)
{
	struct mj_value *answer;
	struct mj_value *row;
	int64_t deadline;

	deadline = mono_ms() + 40000;
	for (;;) {
		answer = files(stage, section);
		row = row_named(answer, name);
		mj_free(answer);
		if (row == NULL)
			return 1;
		if (mono_ms() >= deadline)
			return 0;
		sleep_ms(100);
	}
}

/* A path under the folder the files are moved to. */
static void
moved_path(
	const struct stage *stage,
	const char *name,
	char *path,
	size_t room)
{
	(void)snprintf(path, room, "%s/Documents/" MOVED "%s%s", stage->place.home, name[0] != '\0' ? "/" : "", name);
}

/* A path in the account's own directory. */
static void
account_path(
	const struct stage *stage,
	const char *name,
	char *path,
	size_t room)
{
	(void)snprintf(path, room, "%s/.local/share/keiland/cloud/" ID_A "/%s", stage->place.home, name);
}

/* 1 when a file holds exactly the text, under one name only. */
static int
holds(
	const char *path,
	const char *text)
{
	struct stat status;
	char buffer[4096];
	ssize_t got;
	int descriptor;

	descriptor = open(path, O_RDONLY);
	if (descriptor < 0)
		return 0;
	got = read(descriptor, buffer, sizeof(buffer) - 1U);
	if (got < 0 || fstat(descriptor, &status) != 0) {
		(void)close(descriptor);
		return 0;
	}
	(void)close(descriptor);
	buffer[got] = '\0';
	return strcmp(buffer, text) == 0 && status.st_nlink == 1;
}

/* How many things a directory holds but hidden ones (a copy cut short); 0 when there is none. */
static int
entries(
	const char *path)
{
	struct dirent *entry;
	DIR *directory;
	int count;

	directory = opendir(path);
	if (directory == NULL)
		return 0;
	count = 0;
	for (entry = readdir(directory); entry != NULL; entry = readdir(directory)) {
		if (entry->d_name[0] != '.')
			count++;
	}
	(void)closedir(directory);
	return count;
}

/* 1 when some file of a directory holds exactly the text. */
static int
dir_holds(
	const char *path,
	const char *text)
{
	struct dirent *entry;
	DIR *directory;
	char name[4096];
	char buffer[4096];
	ssize_t got;
	int descriptor;
	int found;

	directory = opendir(path);
	if (directory == NULL)
		return 0;
	found = 0;
	for (entry = readdir(directory); entry != NULL && found == 0; entry = readdir(directory)) {
		(void)snprintf(name, sizeof(name), "%s/%s", path, entry->d_name);
		descriptor = open(name, O_RDONLY);
		if (descriptor < 0)
			continue;
		got = read(descriptor, buffer, sizeof(buffer) - 1U);
		(void)close(descriptor);
		if (got < 0)
			continue;
		buffer[got] = '\0';
		found = strcmp(buffer, text) == 0;
	}
	(void)closedir(directory);
	return found;
}

/* Makes the account's own directory, with one of its directories, before the daemon starts. */
static void
make_private(
	const struct stage *stage,
	const char *name)
{
	static const char *const parts[] = { ".local", ".local/share", ".local/share/keiland", ".local/share/keiland/cloud",
					     ".local/share/keiland/cloud/" ID_A };
	char path[1024];
	size_t at;

	for (at = 0; at < 5U; at++) {
		(void)snprintf(path, sizeof(path), "%s/%s", stage->place.home, parts[at]);
		(void)mkdir(path, 0700);
	}
	account_path(stage, name, path, sizeof(path));
	CHECK(mkdir(path, 0700) == 0);
}

/* Writes a file a while after the daemon was asked to move it. */
static void *
save_later(
	void *argument)
{
	const struct save *save;

	save = argument;
	sleep_ms(save->delay);
	write_file(save->stage, save->name, save->text);
	return NULL;
}

/*
 * Every kind of row, moved or dropped: a change the service refuses, a name it
 * does not take, a full service, a write that could not be finished, one a
 * program still writes, and a download that failed (nothing of ours).
 */
static void
test_kinds(void)
{
	struct stage stage;
	struct mj_value *answer;
	struct mj_value *row;
	struct mj_value *reply;
	char path[600];
	char documents[700];
	char payload[600];
	char key[64];

	printf("== test_kinds\n");
	begin(&stage);
	plan(RULE_DENY("zq-denied") ","
	     RULE_DENY("zq-busy") ","
	     "{\"method\":\"POST\",\"path\":\"zq-full\",\"count\":null,\"do\":{\"status\":507,\"reason\":\"quotaLimitReached\"}},"
	     "{\"method\":\"GET\",\"path\":\"^/dl/F2$\",\"count\":null,\"do\":{\"status\":500}}");
	write_file(&stage, "zq-denied.txt", "denied");
	write_file(&stage, "zq-bad:name.txt", "badname");
	write_file(&stage, "zq-busy.txt", "first");
	mj_free(wait_files(&stage, "failed", 3));

	/* The full service last: from its answer on, no other content is sent. */
	write_file(&stage, "zq-full.txt", "full up");
	answer = wait_files(&stage, "failed", 4);

	/* What may be done to each. */
	row = row_named(answer, "zq-denied.txt");
	CHECK(can(row, "retry") && can(row, "move") && can(row, "discard") && !can(row, "rename"));
	row = row_named(answer, "zq-bad:name.txt");
	CHECK(can(row, "rename") && can(row, "move") && can(row, "discard"));
	mj_free(answer);

	/* Moved: the answer names the folder and how many. */
	key_of(&stage, "failed", "zq-denied.txt", key, sizeof(key));
	CHECK(act(&stage, OP_MOVE, key, NULL, &reply) == 0);
	moved_path(&stage, "", documents, sizeof(documents));
	CHECK(strcmp(text_of(reply, "path"), documents) == 0);
	CHECK(number_of(reply, "count") == 1);
	mj_free(reply);
	moved_path(&stage, "zq-denied.txt", path, sizeof(path));
	CHECK(holds(path, "denied"));
	CHECK(gone_from(&stage, "failed", "zq-denied.txt"));
	CHECK(move_row(&stage, key) == ENOENT);
	CHECK(entries(documents) == 1);

	/* A name not taken is dropped, a full service's file moved. */
	key_of(&stage, "failed", "zq-bad:name.txt", key, sizeof(key));
	CHECK(drop_row(&stage, key) == 0);
	CHECK(gone_from(&stage, "failed", "zq-bad:name.txt"));
	key_of(&stage, "failed", "zq-full.txt", key, sizeof(key));
	CHECK(move_row(&stage, key) == 0);
	moved_path(&stage, "zq-full.txt", path, sizeof(path));
	CHECK(holds(path, "full up"));

	/* A file a program writes is not touched. */
	key_of(&stage, "failed", "zq-busy.txt", key, sizeof(key));
	CHECK(command(&stage.child, NULL, 0U, "hold\t%s\tzq-busy.txt\tflush", stage.place.mount) == 0);
	CHECK(act(&stage, OP_MOVE, key, NULL, NULL) == EBUSY);
	CHECK(act(&stage, OP_DROP, key, NULL, NULL) == EBUSY);
	moved_path(&stage, "zq-busy.txt", path, sizeof(path));
	CHECK(access(path, F_OK) != 0);
	CHECK(command(&stage.child, NULL, 0U, "drop\t%s", stage.place.mount) == 0);

	/* Closed, it moves with its last byte, whether the write is a change yet or not. */
	CHECK(move_row(&stage, key) == 0);
	CHECK(holds(path, "xirst"));

	/* A write that cannot be finished: moved, then another dropped. */
	account_path(&stage, "payload", payload, sizeof(payload));
	CHECK(chmod(payload, 0500) == 0);
	write_file(&stage, "zq-w1.txt", "unsettled");
	write_file(&stage, "zq-w2.txt", "let go");
	key_of(&stage, "failed", "zq-w1.txt", key, sizeof(key));
	CHECK(key[0] == 'w');
	CHECK(move_row(&stage, key) == 0);
	moved_path(&stage, "zq-w1.txt", path, sizeof(path));
	CHECK(holds(path, "unsettled"));
	CHECK(gone_from(&stage, "failed", "zq-w1.txt"));
	answer = wait_files(&stage, "failed", 1);
	row = row_named(answer, "zq-w2.txt");
	CHECK(can(row, "move") && can(row, "discard") && !can(row, "rename"));
	(void)snprintf(key, sizeof(key), "%s", text_of(row, "key"));
	mj_free(answer);
	CHECK(drop_row(&stage, key) == 0);
	CHECK(gone_from(&stage, "failed", "zq-w2.txt"));
	CHECK(chmod(payload, 0700) == 0);
	account_path(&stage, "edit", payload, sizeof(payload));
	CHECK(entries(payload) == 0);
	CHECK(command(&stage.child, NULL, 0U, "cat\t%s\tzq-w2.txt", stage.place.mount) == ENOENT);

	/*
	 * A download that failed has nothing of ours.  It is the last: its
	 * failures make the account's thread, which answers MOVE_LOCAL, wait
	 * for the service, so a key of its kind is refused before it.
	 */
	CHECK(move_row(&stage, "f:1") == EINVAL);
	(void)snprintf(path, sizeof(path), "%s/zq-b.txt", stage.place.mount);
	(void)snprintf(documents, sizeof(documents), "{\"path\":\"%s\"}", path);
	CHECK(control(stage.watch, OP_DOWNLOAD, documents, NULL) == 0);
	answer = wait_files(&stage, "failed", 1);
	row = row_named(answer, "zq-b.txt");
	CHECK(row != NULL && !can(row, "rename") && !can(row, "move") && !can(row, "discard"));
	(void)snprintf(key, sizeof(key), "%s", text_of(row, "key"));
	mj_free(answer);
	CHECK(key[0] == 'f');
	CHECK(drop_row(&stage, key) == EINVAL);
	finish(&stage);
}

/*
 * Bytes left without a record, with a full disk so that they stay: moved by a
 * second name, never the store's own, and dropped.
 */
static void
test_strays(void)
{
	struct stage stage;
	struct mj_value *answer;
	struct mj_value *row;
	char path[600];
	char edit[600];
	char keys[2][64];
	int i;

	printf("== test_strays\n");
	seed_graph();
	make_place(&stage.place, "OneDrive", ACCOUNT_LINE);
	make_private(&stage, "edit");
	account_path(&stage, "edit/00000000000000a1", path, sizeof(path));
	write_text(path, "stray one");
	account_path(&stage, "edit/00000000000000a2", path, sizeof(path));
	write_text(path, "stray two");
	(void)setenv("CLOUD_RUN_FULL", "1", 1);
	start(&stage);
	(void)unsetenv("CLOUD_RUN_FULL");

	answer = wait_files(&stage, "failed", 2);
	for (i = 0; i < 2; i++) {
		row = row_at(answer, i);
		CHECK(can(row, "move") && can(row, "discard") && can(row, "retry") && !can(row, "rename"));
		(void)snprintf(keys[i], sizeof(keys[i]), "%s", text_of(row, "key"));
		CHECK(keys[i][0] == 'w');
	}
	mj_free(answer);
	CHECK(move_row(&stage, keys[0]) == 0);
	moved_path(&stage, "Unnamed File 161", path, sizeof(path));
	CHECK(holds(path, "stray one"));
	CHECK(drop_row(&stage, keys[1]) == 0);
	account_path(&stage, "edit", edit, sizeof(edit));
	CHECK(entries(edit) == 0);
	mj_free(wait_files(&stage, "failed", 0));
	finish(&stage);
}

/*
 * The newest content goes: a save over a refused change, a write not finished
 * over it, and a save made while the copy is under way.
 */
static void
test_newest(void)
{
	struct stage stage;
	struct save save;
	pthread_t thread;
	char path[600];
	char payload[600];
	char key[64];

	printf("== test_newest\n");
	begin(&stage);
	plan(RULE_DENY("zq-n") ",{\"method\":\"POST\",\"path\":\"/items/F1/\",\"count\":null,\"do\":{\"status\":403,\"reason\":\"accessDenied\"}}");

	/* Saved twice while refused. */
	write_file(&stage, "zq-n1.txt", "old bytes");
	mj_free(wait_files(&stage, "failed", 1));
	write_file(&stage, "zq-n1.txt", "new bytes");
	sleep_ms(2000);
	key_of(&stage, "failed", "zq-n1.txt", key, sizeof(key));
	CHECK(move_row(&stage, key) == 0);
	moved_path(&stage, "zq-n1.txt", path, sizeof(path));
	CHECK(holds(path, "new bytes"));

	/* A write not finished over a change the service refuses: by the change's row. */
	write_file(&stage, "zq-a.txt", "queued one");
	key_of(&stage, "failed", "zq-a.txt", key, sizeof(key));
	account_path(&stage, "payload", payload, sizeof(payload));
	CHECK(chmod(payload, 0500) == 0);
	write_file(&stage, "zq-a.txt", "the newest");
	sleep_ms(2000);
	CHECK(move_row(&stage, key) == 0);
	moved_path(&stage, "zq-a.txt", path, sizeof(path));
	CHECK(holds(path, "the newest"));
	CHECK(chmod(payload, 0700) == 0);
	mj_free(wait_files(&stage, "failed", 0));
	expect_cat(&stage.child, stage.place.mount, "zq-a.txt", "alpha");

	/* A save while the copy is under way: copied again. */
	write_file(&stage, "zq-n2.txt", "before");
	key_of(&stage, "failed", "zq-n2.txt", key, sizeof(key));
	CHECK(command(&stage.child, NULL, 0U, "pause\t%s\tlocal_copied", stage.place.mount) == 0);
	save.stage = &stage;
	save.delay = 700;
	save.name = "zq-n2.txt";
	save.text = "during the copy";
	CHECK(pthread_create(&thread, NULL, save_later, &save) == 0);
	CHECK(act(&stage, OP_MOVE, key, NULL, NULL) == 0);
	CHECK(pthread_join(thread, NULL) == 0);
	moved_path(&stage, "zq-n2.txt", path, sizeof(path));
	CHECK(holds(path, "during the copy"));
	moved_path(&stage, "zq-n2 (2).txt", path, sizeof(path));
	CHECK(access(path, F_OK) != 0);
	mj_free(wait_files(&stage, "failed", 0));
	finish(&stage);
}

/*
 * A program saves over a refused file, and its OPEN has emptied the file but
 * is not answered yet: the row is not dropped, and what is moved is what the
 * program saves, never the empty file and never nothing.
 */
static void
test_opening(void)
{
	struct stage stage;
	struct save save;
	pthread_t thread;
	int64_t deadline;
	char path[600];
	char edit[600];
	char key[64];
	int moves;

	printf("== test_opening\n");
	begin(&stage);
	plan(RULE_DENY("zq-o"));
	account_path(&stage, "edit", edit, sizeof(edit));
	save.stage = &stage;
	save.delay = 0;
	save.name = "zq-o.txt";
	for (moves = 0; moves < 2; moves++) {
		write_file(&stage, "zq-o.txt", "saved before");
		key_of(&stage, "failed", "zq-o.txt", key, sizeof(key));
		CHECK(command(&stage.child, NULL, 0U, "pause\t%s\topen_emptied", stage.place.mount) == 0);
		save.text = moves != 0 ? "saved while moved" : "saved while dropped";
		CHECK(pthread_create(&thread, NULL, save_later, &save) == 0);

		/* The emptied file is there while the OPEN is held up. */
		deadline = mono_ms() + 30000;
		while (entries(edit) == 0 && mono_ms() < deadline)
			sleep_ms(5);
		CHECK(entries(edit) == 1);
		if (moves == 0)
			CHECK(act(&stage, OP_DROP, key, NULL, NULL) == EBUSY);
		else
			CHECK(move_row(&stage, key) == 0);
		CHECK(pthread_join(thread, NULL) == 0);
		if (moves == 0)
			expect_cat(&stage.child, stage.place.mount, "zq-o.txt", save.text);
	}
	moved_path(&stage, "zq-o.txt", path, sizeof(path));
	CHECK(holds(path, "saved while moved"));
	moved_path(&stage, "", path, sizeof(path));
	CHECK(entries(path) == 1);
	finish(&stage);
}

/*
 * Five changes whose records were lost are five files: one moved leaves four,
 * one dropped three.
 */
static void
test_lost(void)
{
	struct stage stage;
	struct mj_value *answer;
	struct mj_value *row;
	char path[600];
	char name[600];
	char text[32];
	char key[64];
	int found;
	int i;

	printf("== test_lost\n");
	seed_graph();
	make_place(&stage.place, "OneDrive", ACCOUNT_LINE);
	make_private(&stage, "payload");
	for (i = 1; i <= 5; i++) {
		(void)snprintf(name, sizeof(name), "payload/1111111%d-2222-4333-8444-555555555555", i);
		account_path(&stage, name, path, sizeof(path));
		(void)snprintf(text, sizeof(text), "lost %d", i);
		write_text(path, text);
	}
	start(&stage);

	answer = wait_files(&stage, "failed", 5);
	for (i = 0; i < 5; i++) {
		row = row_at(answer, i);
		CHECK(strcmp(text_of(row, "word"), "damaged") == 0);
		CHECK(can(row, "move") && can(row, "discard") && !can(row, "rename") && !can(row, "retry"));
	}
	(void)snprintf(key, sizeof(key), "%s", text_of(row_at(answer, 0), "key"));
	CHECK(key[0] == 'q');
	mj_free(answer);
	CHECK(move_row(&stage, key) == 0);
	mj_free(wait_files(&stage, "failed", 4));

	/* The moved one is one of the five, under a name that says it has none. */
	(void)snprintf(name, sizeof(name), "Unnamed File %s", key + 2);
	moved_path(&stage, name, path, sizeof(path));
	found = 0;
	for (i = 1; i <= 5; i++) {
		(void)snprintf(text, sizeof(text), "lost %d", i);
		found += holds(path, text);
	}
	CHECK(found == 1);
	account_path(&stage, "payload", path, sizeof(path));
	CHECK(entries(path) == 4);

	answer = files(&stage, "failed");
	(void)snprintf(key, sizeof(key), "%s", text_of(row_at(answer, 0), "key"));
	mj_free(answer);
	CHECK(drop_row(&stage, key) == 0);
	mj_free(wait_files(&stage, "failed", 3));
	CHECK(entries(path) == 3);
	finish(&stage);
}

/* A full disk: the file is given its second name instead of a copy, and the store keeps none. */
static void
test_full(void)
{
	struct stage stage;
	char path[600];
	char directory[600];
	char key[64];

	printf("== test_full\n");
	begin(&stage);
	plan(RULE_DENY("zq-f"));
	write_file(&stage, "zq-f.txt", "no room to copy");
	key_of(&stage, "failed", "zq-f.txt", key, sizeof(key));
	CHECK(command(&stage.child, NULL, 0U, "full\t%s\t1", stage.place.mount) == 0);
	CHECK(move_row(&stage, key) == 0);
	CHECK(command(&stage.child, NULL, 0U, "full\t%s\t0", stage.place.mount) == 0);
	moved_path(&stage, "zq-f.txt", path, sizeof(path));
	CHECK(holds(path, "no room to copy"));
	account_path(&stage, "payload", directory, sizeof(directory));
	CHECK(entries(directory) == 0);
	account_path(&stage, "edit", directory, sizeof(directory));
	CHECK(entries(directory) == 0);
	account_path(&stage, "cache", directory, sizeof(directory));
	CHECK(!dir_holds(directory, "no room to copy"));
	mj_free(wait_files(&stage, "failed", 0));
	finish(&stage);
}

/* Killed at each step of a move: the content is in the home or still in the store. */
static void
test_killed(void)
{
	static const char *const tags[] = { "local_copied", "local_verified", "local_placed", "local_discard", "local_discarded" };
	struct stage stage;
	struct mj_value *answer;
	char path[600];
	char payload[600];
	char key[64];
	int kept;
	size_t at;

	printf("== test_killed\n");
	for (at = 0; at < 5U; at++) {
		printf("   %s\n", tags[at]);
		begin(&stage);
		plan(RULE_DENY("zq-k"));
		write_file(&stage, "zq-k.txt", "never lost");
		key_of(&stage, "failed", "zq-k.txt", key, sizeof(key));
		CHECK(command(&stage.child, NULL, 0U, "stop\t%s\t%s", stage.place.mount, tags[at]) == 0);
		CHECK(act(&stage, OP_MOVE, key, NULL, NULL) != 0);
		moved_path(&stage, "zq-k.txt", path, sizeof(path));
		account_path(&stage, "payload", payload, sizeof(payload));
		kept = holds(path, "never lost") || dir_holds(payload, "never lost");
		CHECK(kept);
		restart(&stage);
		answer = files(&stage, "failed");
		kept = holds(path, "never lost") || row_named(answer, "zq-k.txt") != NULL;
		CHECK(kept);

		/* Asked again, it is one copy. */
		if (row_named(answer, "zq-k.txt") != NULL) {
			(void)snprintf(key, sizeof(key), "%s", text_of(row_named(answer, "zq-k.txt"), "key"));
			CHECK(move_row(&stage, key) == 0);
		}
		mj_free(answer);
		CHECK(holds(path, "never lost"));
		moved_path(&stage, "", path, sizeof(path));
		CHECK(entries(path) == 1);
		finish(&stage);
	}
}

/* A change dropped shows what the service has. */
static void
test_drop(void)
{
	struct stage stage;
	char path[600];
	char key[64];

	printf("== test_drop\n");
	begin(&stage);
	plan("{\"method\":\"POST\",\"path\":\"/items/F1/\",\"count\":null,\"do\":{\"status\":403,\"reason\":\"accessDenied\"}}");
	write_file(&stage, "zq-a.txt", "not for the service");
	key_of(&stage, "failed", "zq-a.txt", key, sizeof(key));
	expect_cat(&stage.child, stage.place.mount, "zq-a.txt", "not for the service");
	CHECK(drop_row(&stage, key) == 0);
	mj_free(wait_files(&stage, "failed", 0));
	mj_free(wait_files(&stage, "moving", 0));
	expect_cat(&stage.child, stage.place.mount, "zq-a.txt", "alpha");
	moved_path(&stage, "", path, sizeof(path));
	CHECK(access(path, F_OK) != 0);
	finish(&stage);
}

/* A folder that could not be made: everything in it moved in its shape, or dropped. */
static void
test_folder(void)
{
	struct stage stage;
	struct mj_value *answer;
	struct mj_value *row;
	struct mj_value *reply;
	char name[64];
	char path[600];
	char text[32];
	char key[64];
	int i;

	printf("== test_folder\n");
	begin(&stage);
	plan(RULE_DENY("/children$"));
	CHECK(command(&stage.child, NULL, 0U, "mkdir\t%s\tzq-p", stage.place.mount) == 0);
	mj_free(wait_files(&stage, "failed", 1));
	CHECK(command(&stage.child, NULL, 0U, "mkdir\t%s\tzq-p/zq-deep", stage.place.mount) == 0);
	CHECK(command(&stage.child, NULL, 0U, "mkdir\t%s\tzq-p/zq-empty", stage.place.mount) == 0);
	for (i = 1; i <= 8; i++) {
		(void)snprintf(name, sizeof(name), "zq-p/zq-in%d.txt", i);
		(void)snprintf(text, sizeof(text), "in %d", i);
		write_file(&stage, name, text);
	}
	write_file(&stage, "zq-p/zq-deep/zq-d1.txt", "deep 1");
	write_file(&stage, "zq-p/zq-deep/zq-d2.txt", "deep 2");
	sleep_ms(3000);
	answer = wait_files(&stage, "failed", 1);
	row = row_at(answer, 0);
	CHECK(strcmp(text_of(row, "name"), "zq-p") == 0);
	CHECK(number_of(row, "count") == 12);
	CHECK(can(row, "move") && can(row, "discard"));
	(void)snprintf(key, sizeof(key), "%s", text_of(row, "key"));
	mj_free(answer);
	CHECK(act(&stage, OP_MOVE, key, NULL, &reply) == 0);
	CHECK(number_of(reply, "count") == 10);
	mj_free(reply);
	for (i = 1; i <= 8; i++) {
		(void)snprintf(name, sizeof(name), "zq-p/zq-in%d.txt", i);
		(void)snprintf(text, sizeof(text), "in %d", i);
		moved_path(&stage, name, path, sizeof(path));
		CHECK(holds(path, text));
	}
	moved_path(&stage, "zq-p/zq-deep/zq-d1.txt", path, sizeof(path));
	CHECK(holds(path, "deep 1"));
	moved_path(&stage, "zq-p/zq-deep/zq-d2.txt", path, sizeof(path));
	CHECK(holds(path, "deep 2"));
	moved_path(&stage, "zq-p/zq-empty", path, sizeof(path));
	CHECK(access(path, F_OK) == 0);
	mj_free(wait_files(&stage, "failed", 0));
	mj_free(wait_files(&stage, "moving", 0));
	CHECK(command(&stage.child, NULL, 0U, "cat\t%s\tzq-p/zq-in1.txt", stage.place.mount) == ENOENT);

	/* The same, dropped: nothing left of it, nowhere. */
	CHECK(command(&stage.child, NULL, 0U, "mkdir\t%s\tzq-q", stage.place.mount) == 0);
	mj_free(wait_files(&stage, "failed", 1));
	write_file(&stage, "zq-q/zq-gone.txt", "gone");
	sleep_ms(3000);
	answer = wait_files(&stage, "failed", 1);
	(void)snprintf(key, sizeof(key), "%s", text_of(row_at(answer, 0), "key"));
	mj_free(answer);
	CHECK(drop_row(&stage, key) == 0);
	mj_free(wait_files(&stage, "failed", 0));
	mj_free(wait_files(&stage, "moving", 0));
	moved_path(&stage, "zq-q", path, sizeof(path));
	CHECK(access(path, F_OK) != 0);
	CHECK(command(&stage.child, NULL, 0U, "cat\t%s\tzq-q/zq-gone.txt", stage.place.mount) == ENOENT);
	finish(&stage);
}

/* A name the service does not take: another refused, one in use refused, a good one arrives. */
static void
test_rename(void)
{
	struct stage stage;
	struct mj_value *reply;
	char key[64];

	printf("== test_rename\n");
	begin(&stage);
	write_file(&stage, "zq-bad:name.txt", "renamed");
	key_of(&stage, "failed", "zq-bad:name.txt", key, sizeof(key));
	CHECK(act(&stage, OP_RENAME, key, "zq-also:bad", &reply) == EINVAL);
	CHECK(strcmp(text_of(reply, "word"), "name") == 0);
	mj_free(reply);
	CHECK(act(&stage, OP_RENAME, key, "zq-a.txt", NULL) == EEXIST);
	CHECK(act(&stage, OP_RENAME, key, "zq-good.txt", NULL) == 0);
	CHECK(wait_server_file(graph_ctrl, 0, "zq-good.txt", 7, 40000) == 1);
	CHECK(gone_from(&stage, "failed", "zq-good.txt"));
	CHECK(gone_from(&stage, "failed", "zq-bad:name.txt"));

	/* A file the service has, whose new content is refused. */
	plan("{\"method\":\"POST\",\"path\":\"/items/F1/\",\"count\":null,\"do\":{\"status\":403,\"reason\":\"accessDenied\"}}");
	write_file(&stage, "zq-a.txt", "refused");
	key_of(&stage, "failed", "zq-a.txt", key, sizeof(key));
	CHECK(act(&stage, OP_RENAME, key, "zq-again.txt", NULL) == 0);
	expect_cat(&stage.child, stage.place.mount, "zq-again.txt", "refused");
	key_of(&stage, "failed", "zq-again.txt", key, sizeof(key));
	finish(&stage);
}
