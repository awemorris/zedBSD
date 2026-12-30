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
#include "userland/desktop/libonline/db.h"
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

#define GOOGLE_LINE	ID_A "\t3\t4\t0\talice@example.com\talice\tTOK_SECRET_1\t3600\n"

#define MOVED		"Files Moved from OneDrive"

/* The refusal of the new content, and of any change, of the service's first file. */
#define RULE_KEEP_F1	"{\"method\":\"POST\",\"path\":\"/items/F1/\",\"count\":null,\"do\":{\"status\":403,\"reason\":\"accessDenied\"}}"
#define RULE_FIX(id)	"{\"method\":\"(PATCH|DELETE)\",\"path\":\"/items/" id "$\",\"count\":null,\"do\":{\"status\":403,\"reason\":\"accessDenied\"}}"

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

/* A row moved from another thread, through a watch of its own. */
struct press {
	struct stage stage;
	const char *key;
	int error;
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
static void make_account(struct stage *stage);
static void *save_later(void *argument);
static void test_kinds(void);
static void test_waiting(void);
static void test_strays(void);
static void test_newest(void);
static void test_opening(void);
static void test_lost(void);
static void test_full(void);
static void test_killed(void);
static void test_drop(void);
static void test_folder(void);
static void test_rename(void);
static void test_download(void);
static void test_unreadable(void);
static void test_nothing(void);
static void test_google(void);
static void test_changing(void);
static void test_sending(void);
static void test_name_there(void);
static void test_edited_there(void);
static void test_full_killed(void);
static void test_drop_killed(void);
static void test_service_file(void);
static void test_words(void);
static void *save_each(void *argument);
static void *press_move(void *argument);
static int wait_asked(const char *path);
static void *edit_there(void *argument);
static int cut_copy(const char *path, char *name, size_t room);
static void break_change(const struct stage *stage, uint64_t seq);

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
	if (wanted(only, "waiting"))
		test_waiting();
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
	if (wanted(only, "download"))
		test_download();
	if (wanted(only, "unreadable"))
		test_unreadable();
	if (wanted(only, "nothing"))
		test_nothing();
	if (wanted(only, "google"))
		test_google();
	if (wanted(only, "changing"))
		test_changing();
	if (wanted(only, "sending"))
		test_sending();
	if (wanted(only, "name-there"))
		test_name_there();
	if (wanted(only, "edited-there"))
		test_edited_there();
	if (wanted(only, "full-killed"))
		test_full_killed();
	if (wanted(only, "drop-killed"))
		test_drop_killed();
	if (wanted(only, "service-file"))
		test_service_file();
	if (wanted(only, "words"))
		test_words();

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

/*
 * A place whose account's own directory a daemon made and left, so that a test
 * can put bytes there before the next daemon starts.
 */
static void
make_account(
	struct stage *stage)
{
	seed_graph();
	make_place(&stage->place, "OneDrive", ACCOUNT_LINE);
	start(stage);
	finish(stage);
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

	/* A download that failed has nothing of ours. */
	(void)snprintf(path, sizeof(path), "%s/zq-b.txt", stage.place.mount);
	(void)snprintf(documents, sizeof(documents), "{\"path\":\"%s\"}", path);
	CHECK(control(stage.watch, OP_DOWNLOAD, documents, NULL) == 0);
	answer = wait_files(&stage, "failed", 1);
	row = row_named(answer, "zq-b.txt");
	CHECK(row != NULL && !can(row, "rename") && !can(row, "move") && !can(row, "discard"));
	(void)snprintf(key, sizeof(key), "%s", text_of(row, "key"));
	mj_free(answer);
	CHECK(key[0] == 'f');
	CHECK(move_row(&stage, key) == EINVAL);
	CHECK(drop_row(&stage, key) == EINVAL);
	finish(&stage);
}

/* A file is moved while the account's thread waits for a service that fails. */
static void
test_waiting(void)
{
	struct stage stage;
	struct ol_status status;
	int64_t started;
	int syncing;
	char path[600];
	char key[64];

	printf("== test_waiting\n");
	begin(&stage);
	plan(RULE_DENY("zq-w"));
	write_file(&stage, "zq-w.txt", "kept here");
	mj_free(wait_files(&stage, "failed", 1));
	key_of(&stage, "failed", "zq-w.txt", key, sizeof(key));

	/* The changes cannot be fetched: the round waits for the service between its tries. */
	plan("{\"method\":\"GET\",\"path\":\"/delta\",\"count\":null,\"do\":{\"status\":500}}");
	CHECK(control(stage.watch, OL_OP_SYNC, "{}", NULL) == 0);
	sleep_ms(1000);
	CHECK(control(stage.watch, OL_OP_SYNC, "{}", NULL) == 0);
	sleep_ms(500);
	memset(&status, 0, sizeof(status));
	(void)ol_watch_get(stage.watch, 0U, &status);
	syncing = status.count == 1U && strcmp(status.accounts[0].phase, "syncing") == 0;
	CHECK(syncing);

	/* The move does not wait with it. */
	started = mono_ms();
	CHECK(act(&stage, OP_MOVE, key, NULL, NULL) == 0);
	CHECK(mono_ms() - started <= 5000);
	moved_path(&stage, "zq-w.txt", path, sizeof(path));
	CHECK(holds(path, "kept here"));
	CHECK(gone_from(&stage, "failed", "zq-w.txt"));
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
	make_account(&stage);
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
	make_account(&stage);

	/* The table is lost, five payloads are still there. */
	account_path(&stage, "data.db", path, sizeof(path));
	write_text(path, "");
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

/* A download that failed: nothing of ours to move or give up. */
static void
test_download(void)
{
	struct stage stage;
	struct mj_value *answer;
	struct mj_value *row;
	char path[600];
	char request[700];
	char key[64];

	printf("== test_download\n");
	begin(&stage);
	plan("{\"method\":\"GET\",\"path\":\"^/dl/F2$\",\"count\":null,\"do\":{\"status\":403,\"reason\":\"accessDenied\"}}");
	(void)snprintf(path, sizeof(path), "%s/zq-b.txt", stage.place.mount);
	(void)snprintf(request, sizeof(request), "{\"path\":\"%s\"}", path);
	CHECK(control(stage.watch, OP_DOWNLOAD, request, NULL) == 0);
	answer = wait_files(&stage, "failed", 1);
	row = row_named(answer, "zq-b.txt");
	CHECK(row != NULL && !can(row, "rename") && !can(row, "move") && !can(row, "discard"));
	(void)snprintf(key, sizeof(key), "%s", text_of(row, "key"));
	mj_free(answer);
	CHECK(key[0] == 'f');
	CHECK(act(&stage, OP_MOVE, key, NULL, NULL) == EINVAL);
	CHECK(act(&stage, OP_DROP, key, NULL, NULL) == EINVAL);
	moved_path(&stage, "", path, sizeof(path));
	CHECK(entries(path) == 0);
	finish(&stage);
}

/*
 * A change whose record cannot be read any more is only given up; its bytes are
 * a row of their own, which moves.  The others are as they were.
 */
static void
test_unreadable(void)
{
	struct stage stage;
	struct mj_value *answer;
	struct mj_value *row;
	char path[600];
	char key[64];
	char bytes[64];
	char name[96];
	int differs;
	int at;

	printf("== test_unreadable\n");
	begin(&stage);
	plan(RULE_DENY("zq-u"));
	write_file(&stage, "zq-u1.txt", "cannot be read");
	write_file(&stage, "zq-u2.txt", "can be read");
	mj_free(wait_files(&stage, "failed", 2));
	key_of(&stage, "failed", "zq-u1.txt", key, sizeof(key));
	CHECK(key[0] == 'q');
	ol_watch_close(stage.watch);
	stop_daemon(&stage.child);
	break_change(&stage, strtoull(key + 2, NULL, 10));
	start_daemon(&stage.child, &stage.place, NULL);
	stage.watch = open_watch(&stage.place);
	wait_mounted(&stage.child, stage.place.mount);

	/* The record has no name and nothing to move, its bytes have no name. */
	answer = wait_files(&stage, "failed", 3);
	key[0] = '\0';
	bytes[0] = '\0';
	for (at = 0; at < 3; at++) {
		row = row_at(answer, at);
		differs = strcmp(text_of(row, "word"), "unreadable");
		if (differs == 0) {
			CHECK(strcmp(text_of(row, "name"), "") == 0);
			CHECK(!can(row, "move") && can(row, "discard") && !can(row, "rename"));
			(void)snprintf(key, sizeof(key), "%s", text_of(row, "key"));
		}
		differs = strcmp(text_of(row, "word"), "damaged");
		if (differs == 0) {
			CHECK(can(row, "move") && can(row, "discard") && !can(row, "rename"));
			(void)snprintf(bytes, sizeof(bytes), "%s", text_of(row, "key"));
		}
	}
	mj_free(answer);
	CHECK(move_row(&stage, key) == EINVAL);
	CHECK(drop_row(&stage, key) == 0);
	mj_free(wait_files(&stage, "failed", 2));
	CHECK(move_row(&stage, bytes) == 0);
	mj_free(wait_files(&stage, "failed", 1));
	(void)snprintf(name, sizeof(name), "Unnamed File %s", bytes[0] != '\0' ? bytes + 2 : "");
	moved_path(&stage, name, path, sizeof(path));
	CHECK(holds(path, "cannot be read"));
	key_of(&stage, "failed", "zq-u2.txt", key, sizeof(key));
	CHECK(move_row(&stage, key) == 0);
	moved_path(&stage, "zq-u2.txt", path, sizeof(path));
	CHECK(holds(path, "can be read"));
	finish(&stage);
}

/* A new name and a deletion the service refuses: no bytes to move, and given up they show what the service has. */
static void
test_nothing(void)
{
	struct stage stage;
	struct mj_value *answer;
	struct mj_value *row;
	char path[600];
	char renamed[64];
	char deleted[64];
	int at;

	printf("== test_nothing\n");
	begin(&stage);
	expect_cat(&stage.child, stage.place.mount, "zq-b.txt", "beta");
	plan(RULE_FIX("F1") "," RULE_FIX("F2"));
	CHECK(command(&stage.child, NULL, 0U, "rename\t%s\tzq-a.txt\tzq-other.txt", stage.place.mount) == 0);
	CHECK(command(&stage.child, NULL, 0U, "rm\t%s\tzq-b.txt", stage.place.mount) == 0);
	answer = wait_files(&stage, "failed", 2);
	for (at = 0; at < 2; at++) {
		row = row_at(answer, at);
		CHECK(!can(row, "move") && can(row, "discard"));
		if (strcmp(text_of(row, "name"), "zq-other.txt") == 0)
			(void)snprintf(renamed, sizeof(renamed), "%s", text_of(row, "key"));
		else
			(void)snprintf(deleted, sizeof(deleted), "%s", text_of(row, "key"));
	}
	mj_free(answer);
	CHECK(move_row(&stage, renamed) == EINVAL);
	CHECK(move_row(&stage, deleted) == EINVAL);
	moved_path(&stage, "", path, sizeof(path));
	CHECK(entries(path) == 0);
	mj_free(wait_files(&stage, "failed", 2));

	/* Given up: the old name, and the file again. */
	CHECK(drop_row(&stage, renamed) == 0);
	CHECK(drop_row(&stage, deleted) == 0);
	mj_free(wait_files(&stage, "failed", 0));
	expect_cat(&stage.child, stage.place.mount, "zq-a.txt", "alpha");
	expect_cat(&stage.child, stage.place.mount, "zq-b.txt", "beta");
	CHECK(command(&stage.child, NULL, 0U, "cat\t%s\tzq-other.txt", stage.place.mount) == ENOENT);
	finish(&stage);
}

/* The other service: its own folder, and the same moves and drops. */
static void
test_google(void)
{
	struct stage stage;
	char path[600];
	char key[64];

	printf("== test_google\n");
	seed_google();
	make_place(&stage.place, "Google Drive", GOOGLE_LINE);
	start(&stage);
	expect_cat(&stage.child, stage.place.mount, "zq-a.txt", "alpha");
	ctrl_post(google_ctrl, "/plan", "{\"rules\":[{\"method\":\"(POST|PUT|PATCH)\",\"path\":\"/upload/\",\"count\":null,\"do\":{\"status\":403,\"reason\":\"insufficientFilePermissions\",\"error_shape\":\"google\"}}]}");
	write_file(&stage, "zq-g1.txt", "to the home");
	write_file(&stage, "zq-a.txt", "given up");
	mj_free(wait_files(&stage, "failed", 2));
	key_of(&stage, "failed", "zq-g1.txt", key, sizeof(key));
	CHECK(move_row(&stage, key) == 0);
	(void)snprintf(path, sizeof(path), "%s/Documents/Files Moved from Google Drive/zq-g1.txt", stage.place.home);
	CHECK(holds(path, "to the home"));
	key_of(&stage, "failed", "zq-a.txt", key, sizeof(key));
	CHECK(drop_row(&stage, key) == 0);
	mj_free(wait_files(&stage, "failed", 0));
	expect_cat(&stage.child, stage.place.mount, "zq-a.txt", "alpha");
	CHECK(command(&stage.child, NULL, 0U, "cat\t%s\tzq-g1.txt", stage.place.mount) == ENOENT);
	finish(&stage);
	ctrl_post(google_ctrl, "/plan", "{\"rules\":[]}");
}

/*
 * The content changes under each of a move's tries: it gives up, nothing of it
 * is left in the home and the row stays with the last save.
 */
static void
test_changing(void)
{
	struct stage stage;
	struct save save;
	pthread_t thread;
	int64_t started;
	char path[600];
	char key[64];

	printf("== test_changing\n");
	begin(&stage);
	plan(RULE_DENY("zq-c"));
	write_file(&stage, "zq-ch.txt", "save 0");
	key_of(&stage, "failed", "zq-ch.txt", key, sizeof(key));
	CHECK(command(&stage.child, NULL, 0U, "pause\t%s\tlocal_copied\t3", stage.place.mount) == 0);
	save.stage = &stage;
	save.delay = 0;
	save.name = "zq-ch.txt";
	save.text = NULL;
	CHECK(pthread_create(&thread, NULL, save_each, &save) == 0);
	started = mono_ms();
	CHECK(act(&stage, OP_MOVE, key, NULL, NULL) == EBUSY);
	CHECK(mono_ms() - started >= 5000);
	CHECK(pthread_join(thread, NULL) == 0);
	moved_path(&stage, "", path, sizeof(path));
	CHECK(entries(path) == 0);
	expect_cat(&stage.child, stage.place.mount, "zq-ch.txt", "save 3");

	/* At rest it moves. */
	key_of(&stage, "failed", "zq-ch.txt", key, sizeof(key));
	CHECK(move_row(&stage, key) == 0);
	moved_path(&stage, "zq-ch.txt", path, sizeof(path));
	CHECK(holds(path, "save 3"));
	finish(&stage);
}

/*
 * A change that is being sent is not given up: refused, and the copy stays in
 * the home.  A move whose turn comes only after the sending ended just moves.
 */
static void
test_sending(void)
{
	struct stage stage;
	char path[600];
	char key[64];
	int error;

	printf("== test_sending\n");
	begin(&stage);
	plan("{\"method\":\"POST\",\"path\":\"zq-s\",\"count\":null,\"do\":{\"status\":403,\"reason\":\"accessDenied\",\"delay_ms\":6000}}");
	write_file(&stage, "zq-s.txt", "on its way");
	key_of(&stage, "moving", "zq-s.txt", key, sizeof(key));
	CHECK(key[0] == 'q');
	CHECK(wait_asked("zq-s.txt:/createUploadSession") == 1);
	CHECK(act(&stage, OP_DROP, key, NULL, NULL) == EBUSY);
	expect_cat(&stage.child, stage.place.mount, "zq-s.txt", "on its way");
	error = act(&stage, OP_MOVE, key, NULL, NULL);
	CHECK(error == EBUSY || error == 0);
	moved_path(&stage, "zq-s.txt", path, sizeof(path));
	CHECK(holds(path, "on its way"));

	/* Refused by the service, it moves: the copy there is the one. */
	if (error != 0) {
		key_of(&stage, "failed", "zq-s.txt", key, sizeof(key));
		CHECK(move_row(&stage, key) == 0);
	}
	mj_free(wait_files(&stage, "failed", 0));
	CHECK(holds(path, "on its way"));
	moved_path(&stage, "", path, sizeof(path));
	CHECK(entries(path) == 1);
	finish(&stage);
}

/* 1 once OneDrive has been asked for something of this path, which it may still be holding up. */
static int
wait_asked(
	const char *path)
{
	char *stats;
	int64_t deadline;
	int asked;

	deadline = mono_ms() + 60000;
	for (;;) {
		stats = ctrl_http(graph_ctrl, "GET", "/stats", NULL);
		asked = stats != NULL && strstr(stats, path) != NULL;
		free(stats);
		if (asked != 0)
			return 1;
		if (mono_ms() >= deadline)
			return 0;
		sleep_ms(20);
	}
}

/* A file of the user's at the same name is left, and one row pressed twice at once is one copy. */
static void
test_name_there(void)
{
	struct stage stage;
	struct press press;
	pthread_t thread;
	char path[600];
	char key[64];
	int error;

	printf("== test_name_there\n");
	begin(&stage);
	plan(RULE_DENY("zq-t"));
	write_file(&stage, "zq-t.txt", "the cloud's");
	key_of(&stage, "failed", "zq-t.txt", key, sizeof(key));
	(void)snprintf(path, sizeof(path), "%s/Documents", stage.place.home);
	CHECK(mkdir(path, 0700) == 0);
	moved_path(&stage, "", path, sizeof(path));
	CHECK(mkdir(path, 0700) == 0);
	moved_path(&stage, "zq-t.txt", path, sizeof(path));
	write_text(path, "the user's");

	/* Twice at once: one of the two moves it. */
	CHECK(command(&stage.child, NULL, 0U, "pause\t%s\tlocal_copied", stage.place.mount) == 0);
	press.stage = stage;
	press.stage.watch = open_watch(&stage.place);
	press.key = key;
	press.error = -1;
	CHECK(pthread_create(&thread, NULL, press_move, &press) == 0);
	error = act(&stage, OP_MOVE, key, NULL, NULL);
	CHECK(pthread_join(thread, NULL) == 0);
	ol_watch_close(press.stage.watch);
	CHECK((error == 0 && press.error == ENOENT) || (error == ENOENT && press.error == 0));
	CHECK(holds(path, "the user's"));
	moved_path(&stage, "zq-t (2).txt", path, sizeof(path));
	CHECK(holds(path, "the cloud's"));
	moved_path(&stage, "", path, sizeof(path));
	CHECK(entries(path) == 2);
	finish(&stage);
}

/*
 * The user changes the file just put in the home, while a program saves over
 * the one of the cloud: the move starts over, and the user's file is left.
 */
static void
test_edited_there(void)
{
	struct stage stage;
	struct save save;
	pthread_t thread;
	pthread_t editor;
	char path[600];
	char key[64];

	printf("== test_edited_there\n");
	begin(&stage);
	plan(RULE_DENY("zq-e"));
	write_file(&stage, "zq-e.txt", "the cloud's");
	key_of(&stage, "failed", "zq-e.txt", key, sizeof(key));
	moved_path(&stage, "zq-e.txt", path, sizeof(path));
	CHECK(command(&stage.child, NULL, 0U, "pause\t%s\tlocal_placed", stage.place.mount) == 0);
	save.stage = &stage;
	save.delay = 700;
	save.name = "zq-e.txt";
	save.text = "saved again";
	CHECK(pthread_create(&thread, NULL, save_later, &save) == 0);
	CHECK(pthread_create(&editor, NULL, edit_there, path) == 0);
	CHECK(act(&stage, OP_MOVE, key, NULL, NULL) == 0);
	CHECK(pthread_join(thread, NULL) == 0);
	CHECK(pthread_join(editor, NULL) == 0);
	CHECK(holds(path, "the user's own words"));
	moved_path(&stage, "zq-e (2).txt", path, sizeof(path));
	CHECK(holds(path, "saved again"));
	finish(&stage);
}

/* Changes a file as soon as it is there. */
static void *
edit_there(
	void *argument)
{
	const char *path;
	int64_t deadline;

	path = argument;
	deadline = mono_ms() + 30000;
	while (access(path, F_OK) != 0 && mono_ms() < deadline)
		sleep_ms(5);
	write_text(path, "the user's own words");
	return NULL;
}

/* Killed with a full disk, when the home has a second name of the store's file: still one content, whole. */
static void
test_full_killed(void)
{
	static const char *const tags[] = { "local_placed", "local_discard", "local_discarded" };
	struct stage stage;
	struct mj_value *answer;
	struct mj_value *row;
	char path[600];
	char directory[600];
	char payload[600];
	char key[64];
	size_t at;

	printf("== test_full_killed\n");
	for (at = 0; at < 3U; at++) {
		printf("   %s\n", tags[at]);
		begin(&stage);
		plan(RULE_DENY("zq-l"));
		write_file(&stage, "zq-l.txt", "linked");
		key_of(&stage, "failed", "zq-l.txt", key, sizeof(key));
		CHECK(command(&stage.child, NULL, 0U, "full\t%s\t1", stage.place.mount) == 0);
		CHECK(command(&stage.child, NULL, 0U, "stop\t%s\t%s", stage.place.mount, tags[at]) == 0);
		CHECK(act(&stage, OP_MOVE, key, NULL, NULL) != 0);
		moved_path(&stage, "", directory, sizeof(directory));
		CHECK(dir_holds(directory, "linked"));
		restart(&stage);
		CHECK(dir_holds(directory, "linked"));

		/* Asked again when the row is still there; the store's names go with it. */
		answer = files(&stage, "failed");
		row = row_named(answer, "zq-l.txt");
		if (row != NULL) {
			(void)snprintf(key, sizeof(key), "%s", text_of(row, "key"));
			CHECK(move_row(&stage, key) == 0);
		}
		CHECK(row != NULL || at == 2U);
		mj_free(answer);
		mj_free(wait_files(&stage, "failed", 0));
		moved_path(&stage, "zq-l.txt", path, sizeof(path));
		account_path(&stage, "payload", payload, sizeof(payload));
		CHECK(entries(payload) == 0);
		CHECK(dir_holds(directory, "linked"));
		CHECK(entries(directory) == 1);

		/* The user's change of it stays the user's. */
		write_text(path, "changed at home");
		CHECK(command(&stage.child, NULL, 0U, "cat\t%s\tzq-l.txt", stage.place.mount) == ENOENT);
		finish(&stage);
	}
}

/* Killed in the middle of a drop: the row is there to be given up again, or is gone, and the service's file is as it was. */
static void
test_drop_killed(void)
{
	static const char *const tags[] = { "local_discard", "local_discarded" };
	struct stage stage;
	struct mj_value *answer;
	struct mj_value *row;
	char path[600];
	char key[64];
	size_t at;

	printf("== test_drop_killed\n");
	for (at = 0; at < 2U; at++) {
		printf("   %s\n", tags[at]);
		begin(&stage);
		plan(RULE_KEEP_F1);
		write_file(&stage, "zq-a.txt", "given up");
		key_of(&stage, "failed", "zq-a.txt", key, sizeof(key));
		CHECK(command(&stage.child, NULL, 0U, "stop\t%s\t%s", stage.place.mount, tags[at]) == 0);
		CHECK(act(&stage, OP_DROP, key, NULL, NULL) != 0);
		restart(&stage);
		answer = files(&stage, "failed");
		row = row_named(answer, "zq-a.txt");
		CHECK((row != NULL) == (at == 0U));
		if (row != NULL) {
			(void)snprintf(key, sizeof(key), "%s", text_of(row, "key"));
			expect_cat(&stage.child, stage.place.mount, "zq-a.txt", "given up");
			CHECK(drop_row(&stage, key) == 0);
		}
		mj_free(answer);
		mj_free(wait_files(&stage, "failed", 0));
		mj_free(wait_files(&stage, "moving", 0));
		expect_cat(&stage.child, stage.place.mount, "zq-a.txt", "alpha");
		moved_path(&stage, "", path, sizeof(path));
		CHECK(entries(path) == 0);
		finish(&stage);
	}
}

/*
 * Files the service has, put into a folder it refuses.  With the folder moved
 * away they are where the service has them; only new content goes to the home.
 */
static void
test_service_file(void)
{
	struct stage stage;
	struct mj_value *answer;
	struct mj_value *row;
	struct mj_value *reply;
	char path[600];
	char key[64];

	printf("== test_service_file\n");
	begin(&stage);
	expect_cat(&stage.child, stage.place.mount, "zq-b.txt", "beta");
	plan(RULE_DENY("/children$") ",{\"method\":\"POST\",\"path\":\"/items/F2/\",\"count\":null,\"do\":{\"status\":403,\"reason\":\"accessDenied\"}}");
	CHECK(command(&stage.child, NULL, 0U, "mkdir\t%s\tzq-p", stage.place.mount) == 0);
	mj_free(wait_files(&stage, "failed", 1));
	write_file(&stage, "zq-b.txt", "beta changed");
	CHECK(command(&stage.child, NULL, 0U, "rename\t%s\tzq-a.txt\tzq-p/zq-a.txt", stage.place.mount) == 0);
	CHECK(command(&stage.child, NULL, 0U, "rename\t%s\tzq-b.txt\tzq-p/zq-b.txt", stage.place.mount) == 0);
	write_file(&stage, "zq-p/zq-new.txt", "new");
	sleep_ms(3000);
	answer = wait_files(&stage, "failed", 1);
	row = row_named(answer, "zq-p");
	(void)snprintf(key, sizeof(key), "%s", text_of(row, "key"));
	mj_free(answer);
	CHECK(act(&stage, OP_MOVE, key, NULL, &reply) == 0);
	CHECK(number_of(reply, "count") == 2);
	mj_free(reply);
	moved_path(&stage, "zq-p", path, sizeof(path));
	CHECK(entries(path) == 2);
	moved_path(&stage, "zq-p/zq-new.txt", path, sizeof(path));
	CHECK(holds(path, "new"));
	moved_path(&stage, "zq-p/zq-b.txt", path, sizeof(path));
	CHECK(holds(path, "beta changed"));
	mj_free(wait_files(&stage, "failed", 0));
	mj_free(wait_files(&stage, "moving", 0));
	expect_cat(&stage.child, stage.place.mount, "zq-a.txt", "alpha");
	expect_cat(&stage.child, stage.place.mount, "zq-b.txt", "beta");
	CHECK(command(&stage.child, NULL, 0U, "cat\t%s\tzq-p/zq-a.txt", stage.place.mount) == ENOENT);
	finish(&stage);
}

/* The other two words a new name answers: a path too long, and a name the service has though it does not show it. */
static void
test_words(void)
{
	struct stage stage;
	struct mj_value *answer;
	struct mj_value *row;
	char key[64];

	printf("== test_words\n");
	begin(&stage);
	plan("{\"method\":\"POST\",\"path\":\"zq-long\",\"count\":null,\"do\":{\"status\":400,\"reason\":\"long\"}},"
	     "{\"method\":\"POST\",\"path\":\"zq-taken\",\"count\":null,\"do\":{\"status\":409,\"reason\":\"nameAlreadyExists\"}}");
	write_file(&stage, "zq-long.txt", "too long");
	write_file(&stage, "zq-taken.txt", "twice");
	answer = wait_files(&stage, "failed", 2);
	row = row_named(answer, "zq-long.txt");
	CHECK(strcmp(text_of(row, "word"), "long") == 0 && can(row, "rename"));
	row = row_named(answer, "zq-taken.txt");
	CHECK(strcmp(text_of(row, "word"), "conflict") == 0 && can(row, "rename"));
	mj_free(answer);
	key_of(&stage, "failed", "zq-long.txt", key, sizeof(key));
	CHECK(act(&stage, OP_RENAME, key, "zq-short.txt", NULL) == 0);
	key_of(&stage, "failed", "zq-taken.txt", key, sizeof(key));
	CHECK(act(&stage, OP_RENAME, key, "zq-free.txt", NULL) == 0);
	CHECK(wait_server_file(graph_ctrl, 0, "zq-short.txt", 8, 40000) == 1);
	CHECK(wait_server_file(graph_ctrl, 0, "zq-free.txt", 5, 40000) == 1);
	mj_free(wait_files(&stage, "failed", 0));
	finish(&stage);
}

/* Saves "save 1", "save 2", "save 3", each while another copy of the file waits to be read back. */
static void *
save_each(
	void *argument)
{
	const struct save *save;
	char directory[600];
	char text[32];
	char name[256];
	char last[256];
	int64_t deadline;
	int found;
	int differs;
	int number;

	save = argument;
	moved_path(save->stage, "", directory, sizeof(directory));
	last[0] = '\0';
	for (number = 1; number <= 3; number++) {
		deadline = mono_ms() + 20000;
		for (;;) {
			found = cut_copy(directory, name, sizeof(name));
			differs = strcmp(name, last);
			if ((found != 0 && differs != 0) || mono_ms() >= deadline)
				break;
			sleep_ms(5);
		}
		(void)snprintf(last, sizeof(last), "%s", name);
		(void)snprintf(text, sizeof(text), "save %d", number);
		write_file(save->stage, save->name, text);
	}
	return NULL;
}

/* The name of a copy under way in a directory; 0 when there is none. */
static int
cut_copy(
	const char *path,
	char *name,
	size_t room)
{
	struct dirent *entry;
	DIR *directory;
	int found;
	int differs;

	name[0] = '\0';
	directory = opendir(path);
	if (directory == NULL)
		return 0;
	found = 0;
	for (entry = readdir(directory); entry != NULL && found == 0; entry = readdir(directory)) {
		differs = strncmp(entry->d_name, ".kl-move-", 9U);
		if (differs != 0)
			continue;
		(void)snprintf(name, room, "%s", entry->d_name);
		found = 1;
	}
	(void)closedir(directory);
	return found;
}

/* MOVE_LOCAL of a row, once. */
static void *
press_move(
	void *argument)
{
	struct press *press;

	press = argument;
	press->error = act(&press->stage, OP_MOVE, press->key, NULL, NULL);
	return NULL;
}

/* Spoils the record of a change in the table, while no daemon has it. */
static void
break_change(
	const struct stage *stage,
	uint64_t seq)
{
	struct ol_db *db;
	struct ol_batch *batch;
	char path[600];
	char name[64];
	void *value;
	size_t length;
	unsigned damaged;

	account_path(stage, "data.db", path, sizeof(path));
	db = NULL;
	damaged = 0U;
	CHECK(ol_db_open(path, OL_DB_WRITE, &db, &damaged) == 0);
	if (db == NULL)
		return;

	(void)snprintf(name, sizeof(name), "q/%020llu", (unsigned long long)seq);
	value = NULL;
	length = 0U;
	CHECK(ol_db_get(db, name, &value, &length) == 0);
	free(value);
	batch = NULL;
	CHECK(ol_batch_new(&batch) == 0);
	CHECK(ol_batch_put(batch, name, "not a record", 12U) == 0);
	CHECK(ol_db_commit(db, batch) == 0);
	ol_batch_free(batch);
	ol_db_close(db);
}
