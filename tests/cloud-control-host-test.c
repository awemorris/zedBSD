/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What the windows ask of the cloudsync daemon over its control socket, with
 * the daemon, the fake kernel, accountd-fake and the fake OneDrive of
 * tests/cloud-daemon-driver.c: the rows and their pages, the marks of a
 * folder, the service's trash, downloading, freeing and trying again.
 *
 * tests/cloud-control-host-test.sh starts it.
 */

#include "userland/desktop/libonline/control.h"
#include "userland/desktop/libonline/json.h"
#include "userland/desktop/mediastorage/json.h"

#include "tests/cloud-daemon-driver.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#define OP_FILES	(OL_OP_KIND_BASE + 0U)
#define OP_MARKS	(OL_OP_KIND_BASE + 1U)
#define OP_TRASH	(OL_OP_KIND_BASE + 3U)
#define OP_RENAME	(OL_OP_KIND_BASE + 4U)
#define OP_DOWNLOAD	(OL_OP_KIND_BASE + 6U)
#define OP_FREE		(OL_OP_KIND_BASE + 7U)
#define OP_AGAIN	(OL_OP_KIND_BASE + 8U)
#define OP_DROP		(OL_OP_KIND_BASE + 9U)

#define ACCOUNT_LINE	ID_A "\t1\t4\t0\talice@example.com\talice\tTOK_SECRET_1\t3600\n"
#define OP_LIMIT_MS	200

/* A daemon mounted over a seeded OneDrive, and the watch on it. */
struct stage {
	struct place place;
	struct child child;
	struct ol_watch *watch;
	pid_t accountd;
};

static int wanted(const char *only, const char *name);
static void begin(struct stage *stage);
static void finish(struct stage *stage);
static void plan(const char *rules);
static struct mj_value *files(struct stage *stage, const char *section, const char *after);
static struct mj_value *wait_files(struct stage *stage, const char *section, int count);
static int row_count(struct mj_value *answer);
static struct mj_value *row_at(struct mj_value *answer, int index);
static struct mj_value *row_named(struct mj_value *answer, const char *name);
static const char *text_of(struct mj_value *row, const char *key);
static int64_t number_of(struct mj_value *row, const char *key);
static int can_retry(struct mj_value *row);
static int path_op(struct stage *stage, unsigned op, const char *name, struct mj_value **answer);
static int trash(struct stage *stage, const char *names[], int count, char *done, size_t room, int *errors);
static int again(struct stage *stage, const char *key);
static int list_has(struct mj_value *answer, const char *list, const char *name);
static int data_holds(const char *name);
static void write_file(struct stage *stage, const char *name, const char *text);
static int wait_row_gone(struct stage *stage, const char *section, const char *name);
static void test_rows(void);
static void test_pages(void);
static void test_marks(void);
static void test_trash(void);
static void test_again(void);
static void check_progress(struct stage *stage);
static void test_quick(void);
static void test_ending(void);
static void begin_many(struct stage *stage, unsigned count);
static unsigned filled_copies(const struct stage *stage);
static unsigned wait_filled(struct stage *stage, unsigned want, int timeout_ms, long base_fds, long *most_fds, int64_t *worst);
static long daemon_fds(pid_t pid);
static long long cache_blocks(const struct stage *stage);
static int64_t status_took(struct stage *stage);
static int status_has(struct stage *stage, const char *text);
static int wait_status(struct stage *stage, const char *text, int wanted_there);
static void test_many(int folder);
static void test_room(void);
static unsigned asked_of_service(void);
static void note_copies(const struct stage *stage, char (*names)[32], unsigned *count, unsigned room);
static void test_midway(void);
static void test_paused(void);
static void test_offline(void);
static void test_two(void);
static void test_downloading(void);
static void down_many(struct stage *stage, unsigned count);
static uint32_t send_path(struct ol_watch *watch, const struct stage *stage, unsigned op, const char *name);
static int take_answer(struct ol_watch *watch, uint32_t request, int timeout_ms, struct mj_value **answer);
static void free_folder(struct stage *stage, const char *name, int64_t count, int64_t busy);
static unsigned cache_files(const struct stage *stage, off_t size);
static size_t snapshot(const struct stage *stage, const char *sub, char *bytes, size_t room);
static void expect_peek(struct stage *stage, const char *verb, const char *want);
static void test_free_large(void);
static void test_free_leave(void);
static void test_free_unsent(void);
static void test_free_open(void);
static void test_free_queued(void);
static void test_free_writing(void);
static void test_free_between(void);
static void test_free_queue(void);
static void test_free_beginning(void);
static void test_free_program(void);

/* Runs the daemon when told so, else the whole test. */
int
main(
	int argc,
	char **argv)
{
	struct rlimit limit;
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

	/* The daemon starts with the usual limit of open files, so that a queue that keeps a file open each is seen. */
	limit.rlim_cur = 1024U;
	limit.rlim_max = 1024U;
	CHECK(setrlimit(RLIMIT_NOFILE, &limit) == 0);

	/* One scenario alone when CLOUD_RUN_ONLY names it. */
	only = getenv("CLOUD_RUN_ONLY");
	if (wanted(only, "rows"))
		test_rows();
	if (wanted(only, "pages"))
		test_pages();
	if (wanted(only, "marks"))
		test_marks();
	if (wanted(only, "trash"))
		test_trash();
	if (wanted(only, "again"))
		test_again();
	if (wanted(only, "quick"))
		test_quick();
	if (wanted(only, "ending"))
		test_ending();
	if (wanted(only, "many")) {
		test_many(0);
		test_many(1);
	}
	if (wanted(only, "room"))
		test_room();
	if (wanted(only, "midway"))
		test_midway();
	if (wanted(only, "paused"))
		test_paused();
	if (wanted(only, "offline"))
		test_offline();
	if (wanted(only, "two"))
		test_two();
	if (wanted(only, "downloading"))
		test_downloading();
	if (wanted(only, "free-large"))
		test_free_large();
	if (wanted(only, "free-leave"))
		test_free_leave();
	if (wanted(only, "free-unsent"))
		test_free_unsent();
	if (wanted(only, "free-open"))
		test_free_open();
	if (wanted(only, "free-queued"))
		test_free_queued();
	if (wanted(only, "free-writing"))
		test_free_writing();
	if (wanted(only, "free-between"))
		test_free_between();
	if (wanted(only, "free-queue"))
		test_free_queue();
	if (wanted(only, "free-beginning"))
		test_free_beginning();
	if (wanted(only, "free-program"))
		test_free_program();

	if (failures != 0) {
		printf("cloud-control-test: FAIL (%d)\n", failures);
		return 1;
	}
	printf("cloud-control-test: PASS\n");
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
	stage->accountd = start_accountd(&stage->place);
	start_daemon(&stage->child, &stage->place, NULL);
	stage->watch = open_watch(&stage->place);
	wait_mounted(&stage->child, stage->place.mount);
	expect_cat(&stage->child, stage->place.mount, "zq-a.txt", "alpha");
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

/* Sets the fake OneDrive's rules: a list of rule objects, or "" for none. */
static void
plan(
	const char *rules)
{
	char body[4096];

	(void)snprintf(body, sizeof(body), "{\"rules\":[%s]}", rules);
	ctrl_post(graph_ctrl, "/plan", body);
}

/* The FILES answer of a section, after a key or from the top; the caller frees it. */
static struct mj_value *
files(
	struct stage *stage,
	const char *section,
	const char *after)
{
	struct mj_value *root;
	char request[256];
	char *answer;
	int error;

	(void)snprintf(request, sizeof(request), "{\"section\":\"%s\",\"after\":\"%s\"}", section, after != NULL ? after : "");
	answer = NULL;
	error = control(stage->watch, OP_FILES, request, &answer);
	CHECK(error == 0);
	root = NULL;
	if (answer != NULL)
		(void)ol_json_parse(answer, strlen(answer), &root);
	free(answer);
	return root;
}

/* FILES once the section holds count rows, or the last one after 100 s (a failing download takes some). */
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
		answer = files(stage, section, NULL);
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

/* How many rows an answer holds. */
static int
row_count(
	struct mj_value *answer)
{
	struct mj_value *list;
	struct mj_value *row;
	int count;

	list = ol_json_array(answer, "files");
	count = 0;
	for (row = list != NULL ? list->child : NULL; row != NULL; row = row->next)
		count++;
	return count;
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

/* 1 when the row may be tried again. */
static int
can_retry(
	struct mj_value *row)
{
	struct mj_value *can;

	can = row != NULL ? ol_json_array(row, "can") : NULL;
	if (can == NULL || can->child == NULL || can->child->text == NULL)
		return 0;
	return strcmp(can->child->text, "retry") == 0;
}

/* One operation on a path under the mount ("" the top); its error. */
static int
path_op(
	struct stage *stage,
	unsigned op,
	const char *name,
	struct mj_value **answer)
{
	char request[600];
	char *text;
	int error;

	(void)snprintf(request, sizeof(request), "{\"path\":\"%s%s%s\"}", stage->place.mount, name[0] != '\0' ? "/" : "", name);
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

/*
 * TRASH of paths: a name under the mount, "" the top, or a whole path.  done
 * gets the names taken, comma separated; errors one per name, 0 when taken.
 */
static int
trash(
	struct stage *stage,
	const char *names[],
	int count,
	char *done,
	size_t room,
	int *errors)
{
	char request[4096];
	char path[600];
	struct mj_value *root;
	struct mj_value *list;
	struct mj_value *item;
	const char *found;
	char *text;
	size_t used;
	int error;
	int i;

	used = (size_t)snprintf(request, sizeof(request), "{\"paths\":[");
	for (i = 0; i < count; i++) {
		if (names[i][0] == '/')
			(void)snprintf(path, sizeof(path), "%s", names[i]);
		else
			(void)snprintf(path, sizeof(path), "%s%s%s", stage->place.mount, names[i][0] != '\0' ? "/" : "", names[i]);
		used += (size_t)snprintf(request + used, sizeof(request) - used, "%s\"%s\"", i != 0 ? "," : "", path);
	}
	(void)snprintf(request + used, sizeof(request) - used, "]}");
	text = NULL;
	error = control(stage->watch, OP_TRASH, request, &text);
	root = NULL;
	if (text != NULL)
		(void)ol_json_parse(text, strlen(text), &root);
	free(text);

	/* Which went, and why the others did not. */
	used = 0U;
	done[0] = '\0';
	for (i = 0; i < count; i++)
		errors[i] = 0;
	list = root != NULL ? ol_json_array(root, "done") : NULL;
	for (item = list != NULL ? list->child : NULL; item != NULL; item = item->next) {
		found = strrchr(item->text != NULL ? item->text : "", '/');
		used += (size_t)snprintf(done + used, room - used, "%s%s", used != 0U ? "," : "", found != NULL ? found + 1 : "");
	}
	list = root != NULL ? ol_json_array(root, "refused") : NULL;
	for (item = list != NULL ? list->child : NULL; item != NULL; item = item->next) {
		found = text_of(item, "path");
		for (i = 0; i < count; i++) {
			if (names[i][0] == '/')
				(void)snprintf(path, sizeof(path), "%s", names[i]);
			else
				(void)snprintf(path, sizeof(path), "%s%s%s", stage->place.mount, names[i][0] != '\0' ? "/" : "", names[i]);
			if (strcmp(path, found) == 0)
				errors[i] = (int)number_of(item, "error");
		}
	}
	mj_free(root);
	return error;
}

/* AGAIN of one row, or of every row with NULL. */
static int
again(
	struct stage *stage,
	const char *key)
{
	char request[256];

	if (key != NULL)
		(void)snprintf(request, sizeof(request), "{\"account\":\"" ID_A "\",\"key\":\"%s\"}", key);
	else
		(void)snprintf(request, sizeof(request), "{\"account\":\"" ID_A "\"}");
	return control(stage->watch, OP_AGAIN, request, NULL);
}

/* 1 when a list of names in a MARKS answer holds one. */
static int
list_has(
	struct mj_value *answer,
	const char *list,
	const char *name)
{
	struct mj_value *array;
	struct mj_value *item;

	array = answer != NULL ? ol_json_array(answer, list) : NULL;
	for (item = array != NULL ? array->child : NULL; item != NULL; item = item->next) {
		if (item->text != NULL && strcmp(item->text, name) == 0)
			return 1;
	}
	return 0;
}

/* 1 when the service still has a thing of the name, in its trash or not. */
static int
data_holds(
	const char *name)
{
	struct mj_value *root;
	struct mj_value *items;
	struct mj_value *item;
	const char *found;
	char *text;
	int holds;

	text = ctrl_http(graph_ctrl, "GET", "/data", NULL);
	root = NULL;
	if (text != NULL)
		(void)ol_json_parse(text, strlen(text), &root);
	free(text);
	items = root != NULL ? ol_json_object(root, "items") : NULL;
	holds = 0;
	for (item = items != NULL ? items->child : NULL; item != NULL; item = item->next) {
		found = ol_json_text(item, "name");
		if (found != NULL && strcmp(found, name) == 0)
			holds = 1;
	}
	mj_free(root);
	return holds;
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
wait_row_gone(
	struct stage *stage,
	const char *section,
	const char *name)
{
	struct mj_value *answer;
	struct mj_value *row;
	int64_t deadline;

	deadline = mono_ms() + 40000;
	for (;;) {
		answer = files(stage, section, NULL);
		row = row_named(answer, name);
		mj_free(answer);
		if (row == NULL)
			return 1;
		if (mono_ms() >= deadline)
			return 0;
		sleep_ms(100);
	}
}

/*
 * A name the service refuses, no permission, a full service and a download
 * that fails three times each show as a row with its key, word and what may
 * be done.
 */
static void
test_rows(void)
{
	struct stage stage;
	struct mj_value *answer;
	struct mj_value *row;

	printf("== test_rows\n");
	begin(&stage);
	plan("{\"method\":\"POST\",\"path\":\"zq-denied\",\"count\":null,\"do\":{\"status\":403,\"reason\":\"accessDenied\"}},"
	     "{\"method\":\"POST\",\"path\":\"zq-full\",\"count\":null,\"do\":{\"status\":507,\"reason\":\"quotaLimitReached\"}},"
	     "{\"method\":\"GET\",\"path\":\"^/dl/F2$\",\"count\":null,\"do\":{\"status\":500}}");

	write_file(&stage, "zq-denied.txt", "one");
	mj_free(wait_files(&stage, "failed", 1));
	write_file(&stage, "zq-bad:name.txt", "two");
	mj_free(wait_files(&stage, "failed", 2));
	CHECK(path_op(&stage, OP_DOWNLOAD, "zq-b.txt", NULL) == 0);
	mj_free(wait_files(&stage, "failed", 3));
	write_file(&stage, "zq-full.txt", "three");
	answer = wait_files(&stage, "failed", 4);
	CHECK(row_count(answer) == 4);

	row = row_named(answer, "zq-denied.txt");
	CHECK(strncmp(text_of(row, "key"), "q:", 2U) == 0);
	CHECK(strcmp(text_of(row, "word"), "read_only") == 0);
	CHECK(can_retry(row));
	CHECK(number_of(row, "up") == 1 && number_of(row, "size") == 3);
	CHECK(strcmp(text_of(row, "account"), ID_A) == 0);
	CHECK(strcmp(text_of(row, "folder"), stage.place.mount) == 0);
	row = row_named(answer, "zq-bad:name.txt");
	CHECK(strncmp(text_of(row, "key"), "q:", 2U) == 0);
	CHECK(strcmp(text_of(row, "word"), "name") == 0);
	CHECK(can_retry(row));
	row = row_named(answer, "zq-full.txt");
	CHECK(strncmp(text_of(row, "key"), "q:", 2U) == 0);
	CHECK(strcmp(text_of(row, "word"), "full") == 0);
	CHECK(can_retry(row));
	row = row_named(answer, "zq-b.txt");
	CHECK(strncmp(text_of(row, "key"), "f:", 2U) == 0);
	CHECK(strcmp(text_of(row, "word"), "failing") == 0);
	CHECK(can_retry(row));
	CHECK(number_of(row, "old") > 0);

	/* Changes first, newest first, then the download. */
	CHECK(strcmp(text_of(row_at(answer, 0), "name"), "zq-full.txt") == 0);
	CHECK(strcmp(text_of(row_at(answer, 3), "name"), "zq-b.txt") == 0);
	mj_free(answer);
	finish(&stage);
}

/*
 * A page of 32, its last row and the next one going before the next page: no
 * row twice and none missed.  50 files in a folder that cannot be made are one
 * row.
 */
static void
test_pages(void)
{
	struct stage stage;
	struct mj_value *first;
	struct mj_value *second;
	struct mj_value *row;
	char name[64];
	char after[64];
	char last[64];
	char next[64];
	int seen[41];
	int number;
	int i;

	printf("== test_pages\n");
	begin(&stage);
	plan("{\"method\":\"POST\",\"path\":\"zq-p\",\"count\":null,\"do\":{\"status\":403,\"reason\":\"accessDenied\"}}");
	for (i = 1; i <= 40; i++) {
		(void)snprintf(name, sizeof(name), "zq-p%02d.txt", i);
		write_file(&stage, name, "page");
	}
	first = wait_files(&stage, "failed", 40);
	CHECK(row_count(first) == 32);
	CHECK(number_of(first, "more") == 1);
	memset(seen, 0, sizeof(seen));
	for (i = 0; i < 32; i++) {
		number = 0;
		(void)sscanf(text_of(row_at(first, i), "name"), "zq-p%d", &number);
		CHECK(number >= 1 && number <= 40 && seen[number] == 0);
		if (number >= 1 && number <= 40)
			seen[number] = 1;
	}

	/* The 32nd row and the one after it go: the rows are newest first. */
	row = row_at(first, 31);
	(void)snprintf(after, sizeof(after), "%s", text_of(row, "key"));
	(void)snprintf(last, sizeof(last), "%s", text_of(row, "name"));
	number = 0;
	(void)sscanf(last, "zq-p%d", &number);
	(void)snprintf(next, sizeof(next), "zq-p%02d.txt", number - 1);
	CHECK(command(&stage.child, NULL, 0U, "rm\t%s\t%s", stage.place.mount, last) == 0);
	CHECK(command(&stage.child, NULL, 0U, "rm\t%s\t%s", stage.place.mount, next) == 0);
	mj_free(wait_files(&stage, "failed", 38));
	second = files(&stage, "failed", after);
	CHECK(row_count(second) == 7);
	CHECK(number_of(second, "more") == 0);
	for (i = 0; i < row_count(second); i++) {
		number = 0;
		(void)sscanf(text_of(row_at(second, i), "name"), "zq-p%d", &number);
		CHECK(number >= 1 && number <= 40 && seen[number] == 0);
		if (number >= 1 && number <= 40)
			seen[number] = 1;
	}
	number = 0;
	for (i = 1; i <= 40; i++)
		number += seen[i];
	CHECK(number == 39);
	mj_free(first);
	mj_free(second);
	finish(&stage);

	/* A folder that cannot be made stands for what is inside it. */
	begin(&stage);
	plan("{\"method\":\"POST\",\"path\":\"/children$\",\"count\":null,\"do\":{\"status\":403,\"reason\":\"accessDenied\"}}");
	CHECK(command(&stage.child, NULL, 0U, "mkdir\t%s\tzq-folder", stage.place.mount) == 0);
	mj_free(wait_files(&stage, "failed", 1));
	for (i = 1; i <= 50; i++) {
		(void)snprintf(name, sizeof(name), "zq-folder/zq-in%02d.txt", i);
		write_file(&stage, name, "in");
	}
	sleep_ms(6000);
	first = wait_files(&stage, "failed", 1);
	row = row_at(first, 0);
	CHECK(strcmp(text_of(row, "name"), "zq-folder") == 0);
	CHECK(number_of(row, "count") == 50);
	CHECK(number_of(row, "dir") == 1);
	mj_free(first);
	first = files(&stage, "moving", NULL);
	CHECK(row_count(first) == 0);
	mj_free(first);
	finish(&stage);
}

/*
 * MARKS names a folder's children that are on their way or failed, and a
 * folder with a failed thing inside; another folder's things are not named.
 */
static void
test_marks(void)
{
	struct stage stage;
	struct mj_value *answer;

	printf("== test_marks\n");
	begin(&stage);
	plan("{\"method\":\"POST\",\"path\":\"zq-m-fail\",\"count\":null,\"do\":{\"status\":403,\"reason\":\"accessDenied\"}},"
	     "{\"method\":\"POST\",\"path\":\"zq-m-wait\",\"count\":null,\"do\":{\"delay_ms\":15000}}");
	CHECK(command(&stage.child, NULL, 0U, "mkdir\t%s\tzq-box", stage.place.mount) == 0);
	write_file(&stage, "zq-box/zq-m-fail2.txt", "inner");
	write_file(&stage, "zq-m-fail1.txt", "outer");
	mj_free(wait_files(&stage, "failed", 2));
	write_file(&stage, "zq-m-wait.txt", "slow");

	CHECK(path_op(&stage, OP_MARKS, "", &answer) == 0);
	CHECK(list_has(answer, "failed", "zq-m-fail1.txt"));
	CHECK(list_has(answer, "failed", "zq-box"));
	CHECK(list_has(answer, "moving", "zq-m-wait.txt"));
	CHECK(!list_has(answer, "moving", "zq-box"));
	CHECK(!list_has(answer, "failed", "zq-sub") && !list_has(answer, "moving", "zq-sub"));
	CHECK(!list_has(answer, "failed", "zq-a.txt") && !list_has(answer, "moving", "zq-a.txt"));
	mj_free(answer);
	CHECK(path_op(&stage, OP_MARKS, "zq-box", &answer) == 0);
	CHECK(list_has(answer, "failed", "zq-m-fail2.txt"));
	CHECK(!list_has(answer, "failed", "zq-m-fail1.txt"));
	mj_free(answer);
	CHECK(path_op(&stage, OP_MARKS, "zq-sub", &answer) == 0);
	CHECK(!list_has(answer, "failed", "zq-m-fail1.txt") && !list_has(answer, "moving", "zq-m-wait.txt"));
	mj_free(answer);
	CHECK(path_op(&stage, OP_MARKS, "zq-none", NULL) == ENOENT);
	finish(&stage);
}

/*
 * TRASH moves a file and a folder to the service's trash and refuses the top,
 * a path outside, a shortcut, a folder with something only here and a file a
 * program writes.
 */
static void
test_trash(void)
{
	static const char *names[] = { "zq-a.txt", "zq-sub", "", "/zq-outside", "zq-link.url" };
	static const char *waiting[] = { "zq-p" };
	static const char *written_file[] = { "zq-b.txt" };
	struct stage stage;
	char done[256];
	int errors[5];

	printf("== test_trash\n");
	begin(&stage);
	ctrl_post(graph_ctrl, "/change", "{\"op\":\"remote_item\",\"id\":\"S1\",\"parent\":\"R1\",\"name\":\"zq-link\","
		  "\"remoteItem\":{\"id\":\"X1\",\"name\":\"zq-link\",\"folder\":{\"childCount\":0},\"parentReference\":{\"driveId\":\"other\"}}}");
	mj_free(wait_files(&stage, "failed", 0));
	CHECK(command(&stage.child, NULL, 0U, "wait\t%s", stage.place.mount) == 0);
	CHECK(control(stage.watch, OL_OP_SYNC, "{}", NULL) == 0);
	sleep_ms(3000);
	expect_cat(&stage.child, stage.place.mount, "zq-sub/zq-c.txt", "charlie");

	CHECK(trash(&stage, names, 5, done, sizeof(done), errors) == 0);
	CHECK(strcmp(done, "zq-a.txt,zq-sub") == 0);
	CHECK(errors[2] == EINVAL);
	CHECK(errors[3] == EINVAL);
	CHECK(errors[4] == EPERM);
	CHECK(wait_server_gone(graph_ctrl, 0, "zq-a.txt", 20000) == 1);
	CHECK(wait_server_gone(graph_ctrl, 0, "zq-sub", 20000) == 1);
	CHECK(data_holds("zq-a.txt") && data_holds("zq-sub"));

	/* A folder with a file not at the service yet. */
	CHECK(command(&stage.child, NULL, 0U, "mkdir\t%s\tzq-p", stage.place.mount) == 0);
	CHECK(wait_server_file(graph_ctrl, 0, "zq-p", 0, 20000) == 1);
	cut_service(graph_ctrl, 1);
	write_file(&stage, "zq-p/zq-new.txt", "only here");
	CHECK(trash(&stage, waiting, 1, done, sizeof(done), errors) == 0);
	CHECK(errors[0] == ENOTEMPTY);

	/* A folder whose children cannot be listed is not taken for one with nothing only here. */
	CHECK(command(&stage.child, NULL, 0U, "fail-list\t%s\t1", stage.place.mount) == 0);
	CHECK(trash(&stage, waiting, 1, done, sizeof(done), errors) == 0);
	CHECK(errors[0] == ENOMEM);
	CHECK(done[0] == '\0');
	CHECK(command(&stage.child, NULL, 0U, "fail-list\t%s\t0", stage.place.mount) == 0);
	cut_service(graph_ctrl, 0);

	/* The file waiting goes once the service is back; then the rest is read. */
	CHECK(wait_server_file(graph_ctrl, 0, "zq-new.txt", 9, 90000) == 1);

	/* A file a program writes. */
	expect_cat(&stage.child, stage.place.mount, "zq-b.txt", "beta");
	CHECK(command(&stage.child, NULL, 0U, "hold\t%s\tzq-b.txt\twrite", stage.place.mount) == 0);
	CHECK(trash(&stage, written_file, 1, done, sizeof(done), errors) == 0);
	CHECK(errors[0] == EBUSY);
	CHECK(command(&stage.child, NULL, 0U, "drop\t%s", stage.place.mount) == 0);
	finish(&stage);
}

/*
 * AGAIN of a change, a download and a write each mends it; DOWNLOAD brings a
 * folder's files, FREE lets them go and refuses an open one.
 */
static void
test_again(void)
{
	struct stage stage;
	struct mj_value *answer;
	struct mj_value *count;
	char payload[600];
	char key[64];

	printf("== test_again\n");
	begin(&stage);

	/* A change refused, then allowed. */
	plan("{\"method\":\"POST\",\"path\":\"zq-r\",\"count\":null,\"do\":{\"status\":403,\"reason\":\"accessDenied\"}}");
	write_file(&stage, "zq-r1.txt", "again");
	write_file(&stage, "zq-r2.txt", "again");
	write_file(&stage, "zq-r3.txt", "again");
	answer = wait_files(&stage, "failed", 3);
	(void)snprintf(key, sizeof(key), "%s", text_of(row_named(answer, "zq-r1.txt"), "key"));
	mj_free(answer);
	plan("");
	CHECK(again(&stage, key) == 0);
	CHECK(wait_server_file(graph_ctrl, 0, "zq-r1.txt", 5, 30000) == 1);
	CHECK(wait_row_gone(&stage, "failed", "zq-r1.txt"));
	CHECK(again(&stage, "q:999999") == ENOENT);

	/* Every row that can. */
	CHECK(again(&stage, NULL) == 0);
	CHECK(wait_server_file(graph_ctrl, 0, "zq-r2.txt", 5, 30000) == 1);
	CHECK(wait_server_file(graph_ctrl, 0, "zq-r3.txt", 5, 30000) == 1);
	answer = wait_files(&stage, "failed", 0);
	mj_free(answer);
	answer = files(&stage, "recent", NULL);
	CHECK(row_named(answer, "zq-r1.txt") != NULL);
	mj_free(answer);

	/* A download that failed, then comes. */
	plan("{\"method\":\"GET\",\"path\":\"^/dl/F2$\",\"count\":null,\"do\":{\"status\":500}}");
	CHECK(path_op(&stage, OP_DOWNLOAD, "zq-b.txt", NULL) == 0);
	answer = wait_files(&stage, "failed", 1);
	(void)snprintf(key, sizeof(key), "%s", text_of(row_at(answer, 0), "key"));
	CHECK(key[0] == 'f');
	mj_free(answer);
	plan("");
	CHECK(again(&stage, key) == 0);
	mj_free(wait_files(&stage, "failed", 0));

	/* A folder downloaded is read with the service away; freed, its copies are gone. */
	CHECK(path_op(&stage, OP_DOWNLOAD, "zq-sub", NULL) == 0);
	sleep_ms(2000);
	cut_service(graph_ctrl, 1);
	expect_cat(&stage.child, stage.place.mount, "zq-b.txt", "beta");
	expect_cat(&stage.child, stage.place.mount, "zq-sub/zq-c.txt", "charlie");
	cut_service(graph_ctrl, 0);
	CHECK(path_op(&stage, OP_FREE, "zq-sub", &count) == 0);
	CHECK(number_of(count, "count") == 1);
	mj_free(count);
	CHECK(path_op(&stage, OP_FREE, "zq-sub", &count) == 0);
	CHECK(number_of(count, "count") == 0);
	mj_free(count);
	expect_cat(&stage.child, stage.place.mount, "zq-sub/zq-c.txt", "charlie");

	/* An open file is not freed. */
	CHECK(command(&stage.child, NULL, 0U, "hold\t%s\tzq-b.txt", stage.place.mount) == 0);
	CHECK(path_op(&stage, OP_FREE, "zq-b.txt", NULL) == EBUSY);
	CHECK(command(&stage.child, NULL, 0U, "drop\t%s", stage.place.mount) == 0);
	sleep_ms(1000);
	CHECK(path_op(&stage, OP_FREE, "zq-b.txt", &count) == 0);
	CHECK(number_of(count, "count") == 1);
	mj_free(count);

	/* A write that cannot be finished for want of permission, then can. */
	(void)snprintf(payload, sizeof(payload), "%s/.local/share/keiland/cloud/" ID_A "/payload", stage.place.home);
	CHECK(chmod(payload, 0500) == 0);
	write_file(&stage, "zq-w.txt", "kept");
	answer = wait_files(&stage, "failed", 1);
	(void)snprintf(key, sizeof(key), "%s", text_of(row_at(answer, 0), "key"));
	CHECK(key[0] == 'w');
	CHECK(strcmp(text_of(row_at(answer, 0), "name"), "zq-w.txt") == 0);
	CHECK(strcmp(text_of(row_at(answer, 0), "word"), "source") == 0);
	CHECK(can_retry(row_at(answer, 0)));
	mj_free(answer);
	CHECK(chmod(payload, 0700) == 0);
	CHECK(again(&stage, key) == 0);
	CHECK(wait_server_file(graph_ctrl, 0, "zq-w.txt", 4, 30000) == 1);
	CHECK(wait_row_gone(&stage, "failed", "zq-w.txt"));
	finish(&stage);
}

/* A row of an upload under way says how much of it the service has, and it grows. */
static void
check_progress(
	struct stage *stage)
{
	struct mj_value *answer;
	struct mj_value *row;
	int64_t first;
	int64_t done;
	int64_t deadline;

	deadline = mono_ms() + 60000;
	first = -1;
	done = 0;
	while (mono_ms() < deadline) {
		answer = files(stage, "moving", NULL);
		row = row_count(answer) > 0 ? row_at(answer, 0) : NULL;
		done = 0;
		if (row != NULL) {
			CHECK(number_of(row, "total") == 100 * 1024 * 1024);
			done = number_of(row, "done");
			CHECK(done >= 0 && done <= number_of(row, "total"));
		}
		mj_free(answer);
		if (first < 0 && done > 0)
			first = done;
		if (first >= 0 && done > first)
			break;
		sleep_ms(200);
	}
	CHECK(first > 0 && done > first);
}

/* During an upload of 100 MB every operation is answered within 200 ms. */
static void
test_quick(void)
{
	static const char *gone[] = { "zq-a.txt" };
	struct stage stage;
	struct mj_value *answer;
	char done[256];
	int errors[1];
	int64_t start;
	int64_t worst;
	int64_t taken;
	int round;
	int step;

	printf("== test_quick\n");
	begin(&stage);
	plan("{\"method\":\"PUT\",\"path\":\"^/up/\",\"count\":null,\"do\":{\"delay_ms\":1000}}");
	CHECK(command(&stage.child, NULL, 0U, "fill\t%s\tzq-big.bin\t100", stage.place.mount) == 0);
	sleep_ms(2000);
	check_progress(&stage);
	worst = 0;
	for (round = 0; round < 3; round++) {
		for (step = 0; step < 6; step++) {
			start = mono_ms();
			if (step == 0)
				mj_free(files(&stage, "moving", NULL));
			else if (step == 1)
				(void)path_op(&stage, OP_MARKS, "", NULL);
			else if (step == 2)
				(void)path_op(&stage, OP_DOWNLOAD, "zq-b.txt", NULL);
			else if (step == 3)
				(void)path_op(&stage, OP_FREE, "zq-b.txt", NULL);
			else if (step == 4)
				(void)again(&stage, NULL);
			else
				(void)trash(&stage, gone, 1, done, sizeof(done), errors);
			taken = mono_ms() - start;
			if (taken > worst)
				worst = taken;
		}
		sleep_ms(500);
	}
	printf("slowest operation: %lld ms\n", (long long)worst);
	CHECK(worst < OP_LIMIT_MS);
	answer = files(&stage, "moving", NULL);
	CHECK(row_named(answer, "zq-big.bin") != NULL);
	mj_free(answer);
	plan("");
	CHECK(wait_server_file(graph_ctrl, 0, "zq-big.bin", 100 * 1024 * 1024, 60000) == 1);
	finish(&stage);
}

/*
 * Operations while the account goes and comes back, and while the daemon ends:
 * a thousand and more, and nothing breaks.
 */
static void
test_ending(void)
{
	struct stage stage;
	struct stat status;
	char request[600];
	char account[600];
	int64_t deadline;
	int sent;
	int round;
	int i;

	printf("== test_ending\n");
	begin(&stage);
	(void)snprintf(account, sizeof(account), "%s/.local/share/keiland/cloud/" ID_A, stage.place.home);
	(void)snprintf(request, sizeof(request), "{\"path\":\"%s\"}", stage.place.mount);
	sent = 0;
	for (round = 0; round < 4; round++) {
		/* Gone while the operations come in. */
		write_text(stage.place.accounts, "");
		(void)kill(stage.accountd, SIGHUP);
		for (i = 0; i < 150; i++) {
			CHECK(control(stage.watch, OP_MARKS, request, NULL) >= 0);
			CHECK(control(stage.watch, OP_FILES, "{\"section\":\"failed\"}", NULL) == 0);
			sent += 2;
		}
		deadline = mono_ms() + 10000;
		while (stat(account, &status) == 0 && mono_ms() < deadline)
			sleep_ms(50);

		/* And back. */
		write_text(stage.place.accounts, ACCOUNT_LINE);
		(void)kill(stage.accountd, SIGHUP);
		wait_mounted(&stage.child, stage.place.mount);
	}
	CHECK(sent >= 1000);

	/* Ended while asked. */
	for (i = 0; i < 100; i++) {
		if (i == 50)
			(void)kill(stage.child.pid, SIGTERM);
		(void)ol_watch_send(stage.watch, 0U, OP_FILES, "{\"section\":\"failed\"}", NULL);
	}
	finish(&stage);
}

/*
 * A daemon with a folder "zq-many" of count small files (zq-m0000.txt holding
 * "m0000" and so on), all of them in the tree; none of them is downloaded.
 */
static void
begin_many(
	struct stage *stage,
	unsigned count)
{
	char body[512];
	char last[64];
	int64_t deadline;
	unsigned i;
	int error;

	seed_graph();
	ctrl_post(graph_ctrl, "/change", "{\"op\":\"put\",\"id\":\"DM\",\"parent\":\"R1\",\"name\":\"zq-many\",\"kind\":\"folder\"}");
	for (i = 0U; i < count; i++) {
		(void)snprintf(body, sizeof(body), "{\"op\":\"put\",\"id\":\"M%04u\",\"parent\":\"DM\",\"name\":\"zq-m%04u.txt\",\"content\":\"m%04u\"}", i, i, i);
		ctrl_post(graph_ctrl, "/change", body);
	}
	make_place(&stage->place, "OneDrive", ACCOUNT_LINE);
	stage->accountd = start_accountd(&stage->place);
	start_daemon(&stage->child, &stage->place, NULL);
	stage->watch = open_watch(&stage->place);
	wait_mounted(&stage->child, stage->place.mount);

	/* The last one listed: a look does not download. */
	(void)snprintf(last, sizeof(last), "zq-many/zq-m%04u.txt", count - 1U);
	deadline = mono_ms() + 60000;
	for (;;) {
		error = command(&stage->child, NULL, 0U, "node\t%s\t%s", stage->place.mount, last);
		if (error == 0 || mono_ms() >= deadline)
			break;
		sleep_ms(50);
	}
	CHECK(error == 0);
}

/* How many of the store's copies hold one of the small files whole. */
static unsigned
filled_copies(
	const struct stage *stage)
{
	struct dirent *entry;
	struct stat status;
	char directory[700];
	char path[1000];
	char bytes[8];
	DIR *list;
	ssize_t got;
	unsigned count;
	int descriptor;

	(void)snprintf(directory, sizeof(directory), "%s/.local/share/keiland/cloud/" ID_A "/cache", stage->place.home);
	list = opendir(directory);
	if (list == NULL)
		return 0U;
	count = 0U;
	while ((entry = readdir(list)) != NULL) {
		(void)snprintf(path, sizeof(path), "%s/%s", directory, entry->d_name);
		if (stat(path, &status) != 0 || !S_ISREG(status.st_mode) || status.st_size != 5)
			continue;
		descriptor = open(path, O_RDONLY | O_CLOEXEC);
		if (descriptor < 0)
			continue;
		got = read(descriptor, bytes, sizeof(bytes));
		(void)close(descriptor);
		if (got == 5 && bytes[0] == 'm')
			count++;
	}
	(void)closedir(list);
	return count;
}

/* Until want small files are whole (or the time is over), watching the daemon meanwhile. */
static unsigned
wait_filled(
	struct stage *stage,
	unsigned want,
	int timeout_ms,
	long base_fds,
	long *most_fds,
	int64_t *worst)
{
	int64_t deadline;
	int64_t taken;
	unsigned count;
	long open_now;

	deadline = mono_ms() + timeout_ms;
	for (;;) {
		open_now = daemon_fds(stage->child.pid);
		if (most_fds != NULL && open_now - base_fds > *most_fds)
			*most_fds = open_now - base_fds;
		taken = status_took(stage);
		if (worst != NULL && taken > *worst)
			*worst = taken;
		count = filled_copies(stage);
		if (count >= want || mono_ms() >= deadline)
			break;
		sleep_ms(100);
	}
	return count;
}

/* The disk blocks the store's copies take. */
static long long
cache_blocks(
	const struct stage *stage)
{
	struct dirent *entry;
	struct stat status;
	char directory[700];
	char path[1000];
	DIR *list;
	long long blocks;

	(void)snprintf(directory, sizeof(directory), "%s/.local/share/keiland/cloud/" ID_A "/cache", stage->place.home);
	list = opendir(directory);
	if (list == NULL)
		return 0LL;
	blocks = 0LL;
	while ((entry = readdir(list)) != NULL) {
		(void)snprintf(path, sizeof(path), "%s/%s", directory, entry->d_name);
		if (stat(path, &status) == 0 && S_ISREG(status.st_mode))
			blocks += (long long)status.st_blocks;
	}
	(void)closedir(list);
	return blocks;
}

/* How many files the daemon has open. */
static long
daemon_fds(
	pid_t pid)
{
	struct dirent *entry;
	char path[64];
	DIR *list;
	long count;

	(void)snprintf(path, sizeof(path), "/proc/%ld/fd", (long)pid);
	list = opendir(path);
	CHECK(list != NULL);
	if (list == NULL)
		return 0L;
	count = 0L;
	while ((entry = readdir(list)) != NULL) {
		if (entry->d_name[0] != '.')
			count++;
	}
	(void)closedir(list);
	return count;
}

/* How long a STATUS takes. */
static int64_t
status_took(
	struct stage *stage)
{
	int64_t start;

	start = mono_ms();
	CHECK(control(stage->watch, OL_OP_STATUS, "{}", NULL) == 0);
	return mono_ms() - start;
}

/* 1 when the STATUS answer holds text. */
static int
status_has(
	struct stage *stage,
	const char *text)
{
	char *answer;
	int has;

	answer = NULL;
	CHECK(control(stage->watch, OL_OP_STATUS, "{}", &answer) == 0);
	has = answer != NULL && strstr(answer, text) != NULL;
	free(answer);
	return has;
}

/* Waits until the STATUS does (wanted_there 1) or does not hold text. */
static int
wait_status(
	struct stage *stage,
	const char *text,
	int wanted_there)
{
	int64_t deadline;

	deadline = mono_ms() + 10000;
	while (status_has(stage, text) != wanted_there && mono_ms() < deadline)
		sleep_ms(100);
	return status_has(stage, text) == wanted_there;
}

/*
 * 1200 small files asked for one by one, and then as one folder: all come, no
 * more than the limit of open files is kept open (20 more than before), and
 * STATUS is answered within 200 ms meanwhile.
 */
static void
test_many(
	int folder)
{
	struct stage stage;
	char name[64];
	int64_t worst;
	long base;
	long most;
	unsigned i;

	printf("== test_many %s\n", folder != 0 ? "folder" : "one by one");
	begin_many(&stage, 1200U);
	sleep_ms(500);
	base = daemon_fds(stage.child.pid);
	most = 0L;
	worst = 0;
	if (folder != 0) {
		CHECK(path_op(&stage, OP_DOWNLOAD, "zq-many", NULL) == 0);
	} else {
		for (i = 0U; i < 1200U; i++) {
			(void)snprintf(name, sizeof(name), "zq-many/zq-m%04u.txt", i);
			CHECK(path_op(&stage, OP_DOWNLOAD, name, NULL) == 0);
			if (i % 50U == 0U) {
				int64_t taken;
				long open_now;

				taken = status_took(&stage);
				if (taken > worst)
					worst = taken;
				open_now = daemon_fds(stage.child.pid) - base;
				if (open_now > most)
					most = open_now;
			}
		}
	}
	CHECK(wait_filled(&stage, 1200U, 180000, base, &most, &worst) == 1200U);
	printf("most files open over the start: %ld, slowest STATUS: %lld ms\n", most, (long long)worst);
	CHECK(most <= 20L);
	CHECK(worst < OP_LIMIT_MS);

	/* Nothing failed, and the first and last are read with the service away. */
	mj_free(wait_files(&stage, "failed", 0));
	cut_service(graph_ctrl, 1);
	expect_cat(&stage.child, stage.place.mount, "zq-many/zq-m0000.txt", "m0000");
	expect_cat(&stage.child, stage.place.mount, "zq-many/zq-m1199.txt", "m1199");
	cut_service(graph_ctrl, 0);
	finish(&stage);
}

/*
 * A folder that does not fit is refused before anything begins; one that runs
 * short on the way stops, shows the disk, and STATUS says so until the next
 * download or a freeing.
 */
static void
test_room(void)
{
	struct stage stage;
	struct mj_value *answer;
	struct mj_value *count;
	int64_t deadline;
	int64_t total;
	int64_t before;
	long long blocks;
	unsigned filled;
	int i;

	printf("== test_room\n");
	begin_many(&stage, 30U);

	/* Nothing begins when the whole does not fit. */
	CHECK(command(&stage.child, NULL, 0U, "low\t%s\t1", stage.place.mount) == 0);
	CHECK(path_op(&stage, OP_DOWNLOAD, "zq-many", NULL) == ENOSPC);
	sleep_ms(500);
	CHECK(filled_copies(&stage) == 0U);
	CHECK(!status_has(&stage, "no_room"));
	CHECK(command(&stage.child, NULL, 0U, "low\t%s\t0", stage.place.mount) == 0);

	/* The disk runs short once the folder is queued: paused, so that none has begun. */
	CHECK(control(stage.watch, OL_OP_PAUSE, "{}", NULL) == 0);
	CHECK(wait_phase(stage.watch, ID_A, "paused", 5000) == 1);
	sleep_ms(500);
	CHECK(path_op(&stage, OP_DOWNLOAD, "zq-many", NULL) == 0);
	CHECK(command(&stage.child, NULL, 0U, "low\t%s\t1", stage.place.mount) == 0);
	blocks = cache_blocks(&stage);
	CHECK(control(stage.watch, OL_OP_RESUME, "{}", NULL) == 0);
	deadline = mono_ms() + 20000;
	total = 0;
	do {
		sleep_ms(1000);
		before = total;
		answer = files(&stage, "failed", NULL);
		total = number_of(answer, "total");
		mj_free(answer);
	} while ((total == 0 || total != before) && mono_ms() < deadline);

	/* The files that had begun (8 at most) show the disk; the others were taken back. */
	CHECK(total >= 1 && total <= 8);
	answer = files(&stage, "failed", NULL);
	for (i = 0; i < row_count(answer); i++)
		CHECK(strcmp(text_of(row_at(answer, i), "word"), "disk") == 0);
	mj_free(answer);
	CHECK(wait_status(&stage, "\"no_room\": 1", 1));

	/* Nothing was written into the space that stays free. */
	CHECK(cache_blocks(&stage) == blocks);

	/* With room again, nothing more comes of it. */
	CHECK(command(&stage.child, NULL, 0U, "low\t%s\t0", stage.place.mount) == 0);
	filled = filled_copies(&stage);
	CHECK(filled == 0U);
	sleep_ms(1500);
	CHECK(filled_copies(&stage) == filled);

	/* A freeing of one takes the word away. */
	expect_cat(&stage.child, stage.place.mount, "zq-b.txt", "beta");
	sleep_ms(1000);
	CHECK(status_has(&stage, "\"no_room\": 1"));
	CHECK(path_op(&stage, OP_FREE, "zq-b.txt", &count) == 0);
	CHECK(number_of(count, "count") == 1);
	mj_free(count);
	CHECK(wait_status(&stage, "no_room", 0));

	/* Short again, and then a download that begins takes it away. */
	CHECK(command(&stage.child, NULL, 0U, "low\t%s\t1", stage.place.mount) == 0);
	CHECK(control(stage.watch, OL_OP_PAUSE, "{}", NULL) == 0);
	CHECK(wait_phase(stage.watch, ID_A, "paused", 5000) == 1);
	sleep_ms(500);
	CHECK(command(&stage.child, NULL, 0U, "low\t%s\t0", stage.place.mount) == 0);
	CHECK(path_op(&stage, OP_DOWNLOAD, "zq-many", NULL) == 0);
	CHECK(command(&stage.child, NULL, 0U, "low\t%s\t1", stage.place.mount) == 0);
	CHECK(control(stage.watch, OL_OP_RESUME, "{}", NULL) == 0);
	CHECK(wait_status(&stage, "\"no_room\": 1", 1));
	CHECK(command(&stage.child, NULL, 0U, "low\t%s\t0", stage.place.mount) == 0);
	CHECK(path_op(&stage, OP_DOWNLOAD, "zq-many", NULL) == 0);
	CHECK(wait_status(&stage, "no_room", 0));
	CHECK(wait_filled(&stage, 30U, 30000, 0L, NULL, NULL) == 30U);
	finish(&stage);
}

/* How many of the small files the fake OneDrive was asked for. */
static unsigned
asked_of_service(void)
{
	const char *at;
	char *answer;
	unsigned count;

	answer = ctrl_http(graph_ctrl, "GET", "/stats", NULL);
	CHECK(answer != NULL);
	if (answer == NULL)
		return 0U;
	count = 0U;
	for (at = strstr(answer, "\"GET /dl/M"); at != NULL; at = strstr(at + 1, "\"GET /dl/M"))
		count++;
	free(answer);
	return count;
}

/*
 * Adds the names of the store's whole small copies not seen before: a copy
 * that is freed again later stays counted.
 */
static void
note_copies(
	const struct stage *stage,
	char (*names)[32],
	unsigned *count,
	unsigned room)
{
	struct dirent *entry;
	struct stat status;
	char directory[700];
	char path[1000];
	DIR *list;
	unsigned i;

	(void)snprintf(directory, sizeof(directory), "%s/.local/share/keiland/cloud/" ID_A "/cache", stage->place.home);
	list = opendir(directory);
	if (list == NULL)
		return;
	while ((entry = readdir(list)) != NULL) {
		(void)snprintf(path, sizeof(path), "%s/%s", directory, entry->d_name);
		if (stat(path, &status) != 0 || !S_ISREG(status.st_mode) || status.st_size != 5 || status.st_blocks == 0)
			continue;
		for (i = 0U; i < *count && strcmp(names[i], entry->d_name) != 0; i++)
			;
		if (i == *count && *count < room) {
			(void)snprintf(names[i], 32U, "%.31s", entry->d_name);
			(*count)++;
		}
	}
	(void)closedir(list);
}

/*
 * The disk runs short while a folder is coming: nothing more is asked of the
 * service or written, the queue empties, the disk shows, and a file a program
 * holds open is still read.
 */
static void
test_midway(void)
{
	struct stage stage;
	struct mj_value *answer;
	char text[64];
	char names[64][32];
	unsigned asked;
	unsigned count;
	unsigned before;
	int64_t total;
	int error;
	int i;

	printf("== test_midway\n");
	begin_many(&stage, 30U);
	expect_cat(&stage.child, stage.place.mount, "zq-b.txt", "beta");
	CHECK(command(&stage.child, NULL, 0U, "hold\t%s\tzq-b.txt", stage.place.mount) == 0);

	/* Each file takes a second, so that most still wait when the disk runs short. */
	plan("{\"method\":\"GET\",\"path\":\"^/dl/M\",\"count\":null,\"do\":{\"delay_ms\":1000}}");
	CHECK(path_op(&stage, OP_DOWNLOAD, "zq-many", NULL) == 0);
	CHECK(wait_filled(&stage, 3U, 30000, 0L, NULL, NULL) >= 3U);
	CHECK(command(&stage.child, NULL, 0U, "low\t%s\t1", stage.place.mount) == 0);
	asked = asked_of_service();
	count = 0U;
	note_copies(&stage, names, &count, 64U);
	before = count;

	/* The held file is read while the fetches stop; every copy that appears is noted. */
	expect_cat(&stage.child, stage.place.mount, "zq-b.txt", "beta");
	for (i = 0; i < 40; i++) {
		note_copies(&stage, names, &count, 64U);
		sleep_ms(100);
	}
	CHECK(wait_status(&stage, "\"no_room\": 1", 1));

	/* At most the two under way finish; nothing else is asked for or written. */
	CHECK(asked_of_service() <= asked + 2U);
	CHECK(count <= before + 2U);
	answer = files(&stage, "failed", NULL);
	total = number_of(answer, "total");
	CHECK(total >= 1 && total <= 8);
	for (i = 0; i < row_count(answer); i++)
		CHECK(strcmp(text_of(row_at(answer, i), "word"), "disk") == 0);
	mj_free(answer);
	expect_cat(&stage.child, stage.place.mount, "zq-b.txt", "beta");

	/* What a read that has to fetch answers meanwhile, for the record. */
	memset(text, 0, sizeof(text));
	error = command(&stage.child, text, sizeof(text), "cat\t%s\tzq-a.txt", stage.place.mount);
	printf("a read that has to fetch while short: error %d\n", error);

	/* With room again nothing more comes: the queue is empty. */
	CHECK(command(&stage.child, NULL, 0U, "low\t%s\t0", stage.place.mount) == 0);
	asked = asked_of_service();
	sleep_ms(3000);
	CHECK(asked_of_service() == asked);
	CHECK(command(&stage.child, NULL, 0U, "drop\t%s", stage.place.mount) == 0);
	finish(&stage);
}

/* A file or a folder asked of a paused account waits, and comes after the resume. */
static void
test_paused(void)
{
	struct stage stage;

	printf("== test_paused\n");
	begin_many(&stage, 30U);

	/* One file, asked at once after the pause. */
	CHECK(control(stage.watch, OL_OP_PAUSE, "{}", NULL) == 0);
	CHECK(wait_phase(stage.watch, ID_A, "paused", 5000) == 1);
	CHECK(path_op(&stage, OP_DOWNLOAD, "zq-many/zq-m0007.txt", NULL) == 0);
	sleep_ms(1500);
	CHECK(filled_copies(&stage) == 0U);
	CHECK(control(stage.watch, OL_OP_RESUME, "{}", NULL) == 0);
	CHECK(wait_filled(&stage, 1U, 30000, 0L, NULL, NULL) == 1U);

	/* The folder. */
	CHECK(control(stage.watch, OL_OP_PAUSE, "{}", NULL) == 0);
	CHECK(wait_phase(stage.watch, ID_A, "paused", 5000) == 1);
	sleep_ms(500);
	CHECK(path_op(&stage, OP_DOWNLOAD, "zq-many", NULL) == 0);
	sleep_ms(1500);
	CHECK(filled_copies(&stage) == 1U);
	CHECK(control(stage.watch, OL_OP_RESUME, "{}", NULL) == 0);
	CHECK(wait_filled(&stage, 30U, 30000, 0L, NULL, NULL) == 30U);
	finish(&stage);
}

/* A folder asked for without a network waits in the queue and comes once it is back. */
static void
test_offline(void)
{
	struct stage stage;
	int i;

	printf("== test_offline\n");
	begin_many(&stage, 30U);
	cut_service(graph_ctrl, 1);
	CHECK(path_op(&stage, OP_DOWNLOAD, "zq-many", NULL) == 0);

	/* A look for the network ends the session's wait, so that the fetches give up and are told offline. */
	for (i = 0; i < 8; i++) {
		sleep_ms(300);
		(void)control(stage.watch, OL_OP_SYNC, "{}", NULL);
	}
	CHECK(filled_copies(&stage) == 0U);
	mj_free(wait_files(&stage, "failed", 0));
	cut_service(graph_ctrl, 0);
	(void)control(stage.watch, OL_OP_SYNC, "{}", NULL);
	CHECK(wait_filled(&stage, 30U, 90000, 0L, NULL, NULL) == 30U);
	finish(&stage);
}

/* With two accounts, a path alone reaches the folder of either. */
static void
test_two(void)
{
	struct stage stage;
	char google[300];
	char request[600];
	int64_t deadline;

	printf("== test_two\n");
	seed_graph();
	seed_google();
	make_place(&stage.place, "OneDrive",
		   ID_A "\t1\t4\t0\talice@example.com\talice\tTOK_SECRET_1\t3600\n"
		   ID_B "\t3\t4\t0\tbob@example.com\tbob\tTOK_SECRET_2\t3600\n");
	(void)snprintf(google, sizeof(google), "%s/Cloud/Google Drive", stage.place.home);
	stage.accountd = start_accountd(&stage.place);
	start_daemon(&stage.child, &stage.place, NULL);
	stage.watch = open_watch(&stage.place);
	wait_mounted(&stage.child, stage.place.mount);
	wait_mounted(&stage.child, google);
	deadline = mono_ms() + 30000;
	while (command(&stage.child, NULL, 0U, "node\t%s\tzq-sub/zq-c.txt", google) != 0 && mono_ms() < deadline)
		sleep_ms(100);

	(void)snprintf(request, sizeof(request), "{\"path\":\"%s/zq-sub\"}", google);
	CHECK(control(stage.watch, OP_DOWNLOAD, request, NULL) == 0);
	CHECK(path_op(&stage, OP_DOWNLOAD, "zq-sub", NULL) == 0);
	sleep_ms(2000);
	cut_service(graph_ctrl, 1);
	cut_service(google_ctrl, 1);
	expect_cat(&stage.child, google, "zq-sub/zq-c.txt", "charlie");
	expect_cat(&stage.child, stage.place.mount, "zq-sub/zq-c.txt", "charlie");
	cut_service(graph_ctrl, 0);
	cut_service(google_ctrl, 0);
	finish(&stage);
}

/*
 * Files being downloaded are rows after the changes on their way, the earliest
 * asked first; the page goes on by their keys and they take no operation.
 */
static void
test_downloading(void)
{
	struct stage stage;
	struct mj_value *answer;
	struct mj_value *row;
	struct mj_value *can;
	char keys[3][64];
	char request[256];
	unsigned long long number;
	unsigned long long before;
	int i;

	printf("== test_downloading\n");
	begin_many(&stage, 3U);
	plan("{\"method\":\"GET\",\"path\":\"^/dl/M\",\"count\":null,\"do\":{\"delay_ms\":20000}},"
	     "{\"method\":\"POST\",\"path\":\"zq-d\",\"count\":null,\"do\":{\"delay_ms\":20000}}");
	CHECK(path_op(&stage, OP_DOWNLOAD, "zq-many", NULL) == 0);
	write_file(&stage, "zq-d.txt", "send");

	/* The change first, then the three downloads by the order asked. */
	answer = wait_files(&stage, "moving", 4);
	CHECK(text_of(row_at(answer, 0), "key")[0] == 'q' || text_of(row_at(answer, 0), "key")[0] == 'w');
	CHECK(strcmp(text_of(row_at(answer, 0), "name"), "zq-d.txt") == 0);
	CHECK(number_of(row_at(answer, 0), "up") == 1);
	before = 0ULL;
	for (i = 0; i < 3; i++) {
		row = row_at(answer, i + 1);
		(void)snprintf(keys[i], sizeof(keys[i]), "%s", text_of(row, "key"));
		number = 0ULL;
		CHECK(sscanf(keys[i], "d:%llu", &number) == 1);
		CHECK(number > before);
		before = number;
		CHECK(strncmp(text_of(row, "name"), "zq-m000", 7U) == 0);
		CHECK(strcmp(text_of(row, "place"), "zq-many") == 0);
		CHECK(number_of(row, "up") == 0);
		CHECK(number_of(row, "size") == 5);
		CHECK(number_of(row, "total") == 5);
		CHECK(number_of(row, "done") == 0);
		CHECK(number_of(row, "dir") == 0);
		can = row != NULL ? ol_json_array(row, "can") : NULL;
		CHECK(can != NULL && can->child == NULL);
	}
	mj_free(answer);

	/* The page after the second download holds the third alone. */
	answer = files(&stage, "moving", keys[1]);
	CHECK(row_count(answer) == 1);
	CHECK(strcmp(text_of(row_at(answer, 0), "key"), keys[2]) == 0);
	mj_free(answer);

	/* No operation takes a download's key. */
	CHECK(again(&stage, keys[0]) == EINVAL);
	(void)snprintf(request, sizeof(request), "{\"account\":\"" ID_A "\",\"key\":\"%s\"}", keys[0]);
	CHECK(control(stage.watch, OP_DROP, request, NULL) == EINVAL);
	(void)snprintf(request, sizeof(request), "{\"account\":\"" ID_A "\",\"key\":\"%s\",\"name\":\"zq-n.txt\"}", keys[0]);
	CHECK(control(stage.watch, OP_RENAME, request, NULL) == EINVAL);

	/* The failed list has none of them. */
	answer = files(&stage, "failed", NULL);
	CHECK(row_count(answer) == 0);
	mj_free(answer);
	finish(&stage);
}

/* A daemon with count small files in "zq-many", all of them here. */
static void
down_many(
	struct stage *stage,
	unsigned count)
{
	begin_many(stage, count);
	CHECK(path_op(stage, OP_DOWNLOAD, "zq-many", NULL) == 0);
	CHECK(wait_filled(stage, count, 120000, 0L, NULL, NULL) == count);
	sleep_ms(500);
}

/* Sends an operation on a path without waiting for its answer; the request's number. */
static uint32_t
send_path(
	struct ol_watch *watch,
	const struct stage *stage,
	unsigned op,
	const char *name)
{
	char text[600];
	uint32_t request;
	int64_t deadline;

	(void)snprintf(text, sizeof(text), "{\"path\":\"%s/%s\"}", stage->place.mount, name);
	request = 0U;
	deadline = mono_ms() + 10000;
	while (ol_watch_send(watch, 0U, op, text, &request) != 0 && mono_ms() < deadline)
		sleep_ms(20);
	CHECK(request != 0U);
	return request;
}

/* The answer to a sent request; its error, or -1 when none came in the time. */
static int
take_answer(
	struct ol_watch *watch,
	uint32_t request,
	int timeout_ms,
	struct mj_value **answer)
{
	uint32_t taken;
	int64_t deadline;
	size_t kind;
	char *text;
	int error;

	if (answer != NULL)
		*answer = NULL;
	deadline = mono_ms() + timeout_ms;
	for (;;) {
		while (ol_watch_answer(watch, &kind, &taken, &text) != 0) {
			if (taken != request) {
				free(text);
				continue;
			}
			error = control_error(text);
			if (answer != NULL && text != NULL)
				(void)ol_json_parse(text, strlen(text), answer);
			free(text);
			return error;
		}
		if (mono_ms() >= deadline)
			return -1;
		sleep_ms(10);
	}
}

/* Frees a folder: the answer says how many files went and how many stayed. */
static void
free_folder(
	struct stage *stage,
	const char *name,
	int64_t count,
	int64_t busy)
{
	struct mj_value *answer;
	int error;

	error = path_op(stage, OP_FREE, name, &answer);
	CHECK(error == 0);
	if (number_of(answer, "count") != count || number_of(answer, "busy") != busy)
		printf("a freeing: count %lld busy %lld, want %lld %lld\n", (long long)number_of(answer, "count"),
		       (long long)number_of(answer, "busy"), (long long)count, (long long)busy);
	CHECK(number_of(answer, "count") == count);
	CHECK(number_of(answer, "busy") == busy);
	mj_free(answer);
}

/* How many regular files the store's copies are, of the size (-1: any). */
static unsigned
cache_files(
	const struct stage *stage,
	off_t size)
{
	struct dirent *entry;
	struct stat status;
	char directory[700];
	char path[1000];
	DIR *list;
	unsigned count;

	(void)snprintf(directory, sizeof(directory), "%s/.local/share/keiland/cloud/" ID_A "/cache", stage->place.home);
	list = opendir(directory);
	if (list == NULL)
		return 0U;
	count = 0U;
	while ((entry = readdir(list)) != NULL) {
		(void)snprintf(path, sizeof(path), "%s/%s", directory, entry->d_name);
		if (stat(path, &status) != 0 || !S_ISREG(status.st_mode))
			continue;
		if (size < 0 || status.st_size == size)
			count++;
	}
	(void)closedir(list);
	return count;
}

/*
 * Every name, size and byte of the files in one of the account's directories,
 * in the order of their names; the length written.
 */
static size_t
snapshot(
	const struct stage *stage,
	const char *sub,
	char *bytes,
	size_t room)
{
	struct dirent **names;
	struct stat status;
	char directory[700];
	char path[1000];
	size_t used;
	ssize_t got;
	int descriptor;
	int found;
	int i;

	(void)snprintf(directory, sizeof(directory), "%s/.local/share/keiland/cloud/" ID_A "/%s", stage->place.home, sub);
	found = scandir(directory, &names, NULL, alphasort);
	CHECK(found >= 0);
	used = 0U;
	for (i = 0; i < found; i++) {
		(void)snprintf(path, sizeof(path), "%s/%s", directory, names[i]->d_name);
		if (stat(path, &status) == 0 && S_ISREG(status.st_mode) && used + 300U + (size_t)status.st_size < room) {
			used += (size_t)snprintf(bytes + used, room - used, "%s %lld:", names[i]->d_name, (long long)status.st_size);
			descriptor = open(path, O_RDONLY | O_CLOEXEC);
			CHECK(descriptor >= 0);
			got = descriptor >= 0 ? read(descriptor, bytes + used, (size_t)status.st_size) : -1;
			CHECK(got == (ssize_t)status.st_size);
			if (got > 0)
				used += (size_t)got;
			if (descriptor >= 0)
				(void)close(descriptor);
			bytes[used++] = '\n';
		}
		free(names[i]);
	}
	if (found >= 0)
		free(names);
	return used;
}

/* What the program that keeps a file open reads of it. */
static void
expect_peek(
	struct stage *stage,
	const char *verb,
	const char *want)
{
	char answer[LINE_ROOM];
	int error;

	error = command(&stage->child, answer, sizeof(answer), "%s\t%s", verb, stage->place.mount);
	if (error != 0 || strcmp(answer, want) != 0)
		printf("%s: error %d, got \"%s\", want \"%s\"\n", verb, error, answer, want);
	CHECK(error == 0 && strcmp(answer, want) == 0);
}

/*
 * 300 files freed while each removal takes 20 ms: STATUS and MOUNTS are
 * answered within 200 ms, another file is opened and read meanwhile, and one
 * kept open stays (count 299, busy 1); a second freeing finds nothing more.
 */
static void
test_free_large(void)
{
	struct stage stage;
	struct ol_watch *other;
	struct mj_value *answer;
	uint32_t request;
	int64_t start;
	int64_t worst;
	int64_t taken;
	int error;
	int i;

	printf("== test_free_large\n");
	down_many(&stage, 300U);
	expect_cat(&stage.child, stage.place.mount, "zq-b.txt", "beta");
	CHECK(command(&stage.child, NULL, 0U, "hold\t%s\tzq-many/zq-m0100.txt", stage.place.mount) == 0);
	CHECK(command(&stage.child, NULL, 0U, "slow-unlink\t%s\t20", stage.place.mount) == 0);
	other = open_watch(&stage.place);
	request = send_path(other, &stage, OP_FREE, "zq-many");
	sleep_ms(200);
	worst = 0;
	for (i = 0; i < 8; i++) {
		start = mono_ms();
		CHECK(control(stage.watch, OP_MOUNTS, "{}", NULL) == 0);
		taken = mono_ms() - start;
		if (taken > worst)
			worst = taken;
		taken = status_took(&stage);
		if (taken > worst)
			worst = taken;
		sleep_ms(100);
	}
	printf("slowest answer while freeing: %lld ms\n", (long long)worst);
	CHECK(worst < OP_LIMIT_MS);
	start = mono_ms();
	expect_cat(&stage.child, stage.place.mount, "zq-b.txt", "beta");
	taken = mono_ms() - start;
	printf("another file read while freeing: %lld ms\n", (long long)taken);
	CHECK(taken < 3000);

	/* The freeing was still under way when these were answered. */
	CHECK(take_answer(other, request, 0, NULL) == -1);
	error = take_answer(other, request, 60000, &answer);
	CHECK(error == 0);
	printf("count %lld busy %lld\n", (long long)number_of(answer, "count"), (long long)number_of(answer, "busy"));
	CHECK(number_of(answer, "count") == 299);
	CHECK(number_of(answer, "busy") == 1);
	mj_free(answer);
	ol_watch_close(other);
	expect_peek(&stage, "peek", "m0100");
	CHECK(command(&stage.child, NULL, 0U, "slow-unlink\t%s\t0", stage.place.mount) == 0);
	free_folder(&stage, "zq-many", 0, 1);
	CHECK(command(&stage.child, NULL, 0U, "drop\t%s", stage.place.mount) == 0);
	finish(&stage);
}

/*
 * The removal of the account does not wait for a long freeing: it ends with
 * EBUSY.
 */
static void
test_free_leave(void)
{
	struct stage stage;
	struct ol_watch *other;
	struct mj_value *answer;
	uint32_t request;
	int64_t start;
	int64_t taken;
	int error;

	printf("== test_free_leave\n");
	down_many(&stage, 300U);
	CHECK(command(&stage.child, NULL, 0U, "slow-unlink\t%s\t50", stage.place.mount) == 0);
	other = open_watch(&stage.place);
	request = send_path(other, &stage, OP_FREE, "zq-many");
	sleep_ms(500);
	start = mono_ms();
	CHECK(control(stage.watch, OL_OP_HOLD, "{\"account\":\"" ID_A "\",\"use\":0}", NULL) == 0);
	taken = mono_ms() - start;
	printf("held in %lld ms while freeing 300 files at 50 ms each\n", (long long)taken);
	CHECK(taken < 9000);
	error = take_answer(other, request, 30000, NULL);
	printf("the freeing answered %d\n", error);
	CHECK(error == EBUSY);
	ol_watch_close(other);

	/* Let go again, what stayed is freed. */
	CHECK(command(&stage.child, NULL, 0U, "slow-unlink\t%s\t0", stage.place.mount) == 0);
	CHECK(control(stage.watch, OL_OP_RELEASE, "{\"account\":\"" ID_A "\"}", NULL) == 0);
	CHECK(path_op(&stage, OP_FREE, "zq-many", &answer) == 0);
	CHECK(number_of(answer, "count") > 0);
	CHECK(number_of(answer, "busy") == 0);
	mj_free(answer);
	CHECK(filled_copies(&stage) == 0U);
	finish(&stage);
}

/*
 * (a) Changes not sent (the account is paused): a folder freed keeps every
 * byte of them, counts them busy, and they reach the service afterwards.
 */
static void
test_free_unsent(void)
{
	struct stage stage;

	printf("== test_free_unsent\n");
	down_many(&stage, 30U);
	CHECK(control(stage.watch, OL_OP_PAUSE, "{}", NULL) == 0);
	CHECK(wait_phase(stage.watch, ID_A, "paused", 5000) == 1);
	write_file(&stage, "zq-many/zq-m0003.txt", "changed-0003");
	write_file(&stage, "zq-many/zq-new.txt", "new-file");
	sleep_ms(1500);

	/* 29 of the 30 go; the changed one and the new one stay. */
	free_folder(&stage, "zq-many", 29, 2);
	cut_service(graph_ctrl, 1);
	expect_cat(&stage.child, stage.place.mount, "zq-many/zq-m0003.txt", "changed-0003");
	expect_cat(&stage.child, stage.place.mount, "zq-many/zq-new.txt", "new-file");
	cut_service(graph_ctrl, 0);
	CHECK(control(stage.watch, OL_OP_RESUME, "{}", NULL) == 0);
	CHECK(wait_server_file(graph_ctrl, 0, "zq-m0003.txt", 12, 30000) == 1);
	CHECK(wait_server_file(graph_ctrl, 0, "zq-new.txt", 8, 30000) == 1);

	/* Sent: they may go, and what is read again from the service is what was written. */
	sleep_ms(3000);
	free_folder(&stage, "zq-many", 2, 0);
	expect_cat(&stage.child, stage.place.mount, "zq-many/zq-m0003.txt", "changed-0003");
	expect_cat(&stage.child, stage.place.mount, "zq-many/zq-new.txt", "new-file");
	finish(&stage);
}

/* (b) A file a program reads and one it writes stay, whole, and what is written goes up. */
static void
test_free_open(void)
{
	struct stage stage;

	printf("== test_free_open\n");
	down_many(&stage, 30U);
	CHECK(command(&stage.child, NULL, 0U, "hold\t%s\tzq-many/zq-m0001.txt", stage.place.mount) == 0);
	CHECK(command(&stage.child, NULL, 0U, "hold2\t%s\tzq-many/zq-m0002.txt\twrite", stage.place.mount) == 0);
	cut_service(graph_ctrl, 1);
	free_folder(&stage, "zq-many", 28, 2);
	expect_peek(&stage, "peek", "m0001");
	expect_peek(&stage, "peek2", "x0002");
	cut_service(graph_ctrl, 0);
	CHECK(command(&stage.child, NULL, 0U, "drop2\t%s", stage.place.mount) == 0);
	CHECK(command(&stage.child, NULL, 0U, "drop\t%s", stage.place.mount) == 0);
	CHECK(wait_row_gone(&stage, "moving", "zq-m0002.txt"));
	sleep_ms(2000);

	/* The one read is freed now and the written one, sent; the text comes from the service. */
	free_folder(&stage, "zq-many", 2, 0);
	expect_cat(&stage.child, stage.place.mount, "zq-many/zq-m0002.txt", "x0002");
	finish(&stage);
}

/* (c) Files waiting to be sent, behind a slow one, stay and reach the service. */
static void
test_free_queued(void)
{
	struct stage stage;

	printf("== test_free_queued\n");
	down_many(&stage, 30U);
	plan("{\"method\":\"PUT\",\"path\":\".*\",\"count\":null,\"do\":{\"delay_ms\":3000}},"
	     "{\"method\":\"POST\",\"path\":\".*\",\"count\":null,\"do\":{\"delay_ms\":3000}}");
	write_file(&stage, "zq-many/zq-m0004.txt", "queued-0004");
	write_file(&stage, "zq-many/zq-m0005.txt", "queued-0005");
	write_file(&stage, "zq-many/zq-m0006.txt", "queued-0006");
	sleep_ms(500);
	free_folder(&stage, "zq-many", 27, 3);
	expect_cat(&stage.child, stage.place.mount, "zq-many/zq-m0004.txt", "queued-0004");
	expect_cat(&stage.child, stage.place.mount, "zq-many/zq-m0005.txt", "queued-0005");
	expect_cat(&stage.child, stage.place.mount, "zq-many/zq-m0006.txt", "queued-0006");
	plan("");
	CHECK(wait_server_file(graph_ctrl, 0, "zq-m0004.txt", 11, 60000) == 1);
	CHECK(wait_server_file(graph_ctrl, 0, "zq-m0005.txt", 11, 60000) == 1);
	CHECK(wait_server_file(graph_ctrl, 0, "zq-m0006.txt", 11, 60000) == 1);
	sleep_ms(3000);
	free_folder(&stage, "zq-many", 3, 0);
	expect_cat(&stage.child, stage.place.mount, "zq-many/zq-m0004.txt", "queued-0004");
	finish(&stage);
}

/*
 * (d) A write under way (a file in edit/) and a change not sent (a file in
 * payload/): the folder freed leaves both directories byte for byte.
 */
static void
test_free_writing(void)
{
	struct stage stage;
	static char edit_before[65536];
	static char edit_after[65536];
	static char payload_before[65536];
	static char payload_after[65536];
	size_t edit_length;
	size_t payload_length;

	printf("== test_free_writing\n");
	down_many(&stage, 30U);
	CHECK(control(stage.watch, OL_OP_PAUSE, "{}", NULL) == 0);
	CHECK(wait_phase(stage.watch, ID_A, "paused", 5000) == 1);
	write_file(&stage, "zq-many/zq-m0008.txt", "payload-0008");
	sleep_ms(1000);
	CHECK(command(&stage.child, NULL, 0U, "hold\t%s\tzq-many/zq-m0007.txt\tflush", stage.place.mount) == 0);
	sleep_ms(1000);
	edit_length = snapshot(&stage, "edit", edit_before, sizeof(edit_before));
	payload_length = snapshot(&stage, "payload", payload_before, sizeof(payload_before));
	CHECK(edit_length > 0U);
	CHECK(payload_length > 0U);
	free_folder(&stage, "zq-many", 28, 2);
	CHECK(snapshot(&stage, "edit", edit_after, sizeof(edit_after)) == edit_length);
	CHECK(snapshot(&stage, "payload", payload_after, sizeof(payload_after)) == payload_length);
	CHECK(memcmp(edit_before, edit_after, edit_length) == 0);
	CHECK(memcmp(payload_before, payload_after, payload_length) == 0);
	expect_peek(&stage, "peek", "x0007");
	expect_cat(&stage.child, stage.place.mount, "zq-many/zq-m0008.txt", "payload-0008");
	CHECK(command(&stage.child, NULL, 0U, "drop\t%s", stage.place.mount) == 0);
	CHECK(control(stage.watch, OL_OP_RESUME, "{}", NULL) == 0);
	CHECK(wait_server_file(graph_ctrl, 0, "zq-m0008.txt", 12, 30000) == 1);
	CHECK(wait_row_gone(&stage, "moving", "zq-m0007.txt"));
	finish(&stage);
}

/*
 * (e) Files opened and written between two batches of a freeing of 200 files
 * (the daemon waits 2 s after the first batch): they stay.
 */
static void
test_free_between(void)
{
	struct stage stage;
	struct ol_watch *other;
	struct mj_value *answer;
	uint32_t request;
	int64_t deadline;
	int error;

	printf("== test_free_between\n");
	down_many(&stage, 200U);
	CHECK(control(stage.watch, OL_OP_PAUSE, "{}", NULL) == 0);
	CHECK(wait_phase(stage.watch, ID_A, "paused", 5000) == 1);
	CHECK(command(&stage.child, NULL, 0U, "pause\t%s\tfree_between", stage.place.mount) == 0);
	other = open_watch(&stage.place);
	request = send_path(other, &stage, OP_FREE, "zq-many");
	deadline = mono_ms() + 10000;
	while (filled_copies(&stage) > 136U && mono_ms() < deadline)
		sleep_ms(20);
	CHECK(filled_copies(&stage) <= 136U);
	CHECK(command(&stage.child, NULL, 0U, "hold\t%s\tzq-many/zq-m0150.txt", stage.place.mount) == 0);
	write_file(&stage, "zq-many/zq-m0160.txt", "between-0160");
	CHECK(take_answer(other, request, 0, NULL) == -1);
	error = take_answer(other, request, 60000, &answer);
	CHECK(error == 0);
	printf("count %lld busy %lld\n", (long long)number_of(answer, "count"), (long long)number_of(answer, "busy"));
	CHECK(number_of(answer, "count") == 198);
	CHECK(number_of(answer, "busy") == 2);
	mj_free(answer);
	ol_watch_close(other);
	cut_service(graph_ctrl, 1);
	expect_peek(&stage, "peek", "m0150");
	expect_cat(&stage.child, stage.place.mount, "zq-many/zq-m0160.txt", "between-0160");
	cut_service(graph_ctrl, 0);
	CHECK(command(&stage.child, NULL, 0U, "drop\t%s", stage.place.mount) == 0);
	CHECK(control(stage.watch, OL_OP_RESUME, "{}", NULL) == 0);
	CHECK(wait_server_file(graph_ctrl, 0, "zq-m0160.txt", 12, 30000) == 1);
	finish(&stage);
}

/*
 * (f) A folder freed while its files wait in the queue and come: they stop, and
 * nothing more comes of them.  An empty folder freed takes nothing off the
 * queue.
 */
static void
test_free_queue(void)
{
	struct stage stage;
	unsigned asked;

	printf("== test_free_queue\n");
	begin_many(&stage, 30U);
	CHECK(command(&stage.child, NULL, 0U, "mkdir\t%s\tzq-empty", stage.place.mount) == 0);
	CHECK(control(stage.watch, OL_OP_PAUSE, "{}", NULL) == 0);
	CHECK(wait_phase(stage.watch, ID_A, "paused", 5000) == 1);
	sleep_ms(500);
	CHECK(path_op(&stage, OP_DOWNLOAD, "zq-many", NULL) == 0);
	free_folder(&stage, "zq-empty", 0, 0);
	CHECK(control(stage.watch, OL_OP_RESUME, "{}", NULL) == 0);
	CHECK(wait_filled(&stage, 30U, 30000, 0L, NULL, NULL) == 30U);
	free_folder(&stage, "zq-many", 30, 0);

	/* Now with each taking a second: the freeing stops what comes and what waits. */
	plan("{\"method\":\"GET\",\"path\":\"^/dl/M\",\"count\":null,\"do\":{\"delay_ms\":1000}}");
	CHECK(path_op(&stage, OP_DOWNLOAD, "zq-many", NULL) == 0);
	CHECK(wait_filled(&stage, 3U, 30000, 0L, NULL, NULL) >= 3U);
	CHECK(path_op(&stage, OP_FREE, "zq-many", NULL) == 0);
	asked = asked_of_service();
	sleep_ms(3000);
	CHECK(asked_of_service() == asked);
	CHECK(filled_copies(&stage) == 0U);
	CHECK(cache_files(&stage, -1) == 0U);
	CHECK(!status_has(&stage, "\"down\""));
	finish(&stage);
}

/*
 * (g) A freeing while one file of the queue is being begun waits for it, and
 * nothing of it is left after.
 */
static void
test_free_beginning(void)
{
	struct stage stage;
	int64_t start;
	int64_t taken;

	printf("== test_free_beginning\n");
	begin(&stage);
	plan("{\"method\":\"GET\",\"path\":\"^/dl/F3$\",\"count\":null,\"do\":{\"delay_ms\":3000}}");
	CHECK(command(&stage.child, NULL, 0U, "pause\t%s\tfetch_begin", stage.place.mount) == 0);
	CHECK(path_op(&stage, OP_DOWNLOAD, "zq-sub", NULL) == 0);
	sleep_ms(300);
	start = mono_ms();
	CHECK(path_op(&stage, OP_FREE, "zq-sub", NULL) == 0);
	taken = mono_ms() - start;
	printf("the freeing took %lld ms\n", (long long)taken);
	CHECK(taken >= 1000);
	sleep_ms(5000);
	CHECK(cache_files(&stage, 7) == 0U);
	CHECK(!status_has(&stage, "\"down\""));
	finish(&stage);
}

/* (h) A file being fetched that a program has open goes on, and the program reads it. */
static void
test_free_program(void)
{
	struct stage stage;
	struct mj_value *answer;
	int error;

	printf("== test_free_program\n");
	begin(&stage);
	plan("{\"method\":\"GET\",\"path\":\"^/dl/F3$\",\"count\":null,\"do\":{\"delay_ms\":3000}}");
	CHECK(path_op(&stage, OP_DOWNLOAD, "zq-sub", NULL) == 0);
	sleep_ms(1000);
	CHECK(command(&stage.child, NULL, 0U, "hold\t%s\tzq-sub/zq-c.txt", stage.place.mount) == 0);
	error = path_op(&stage, OP_FREE, "zq-sub", &answer);
	CHECK(error == 0);
	CHECK(number_of(answer, "count") == 0);
	CHECK(number_of(answer, "busy") == 1);
	mj_free(answer);
	expect_peek(&stage, "peek", "charlie");
	CHECK(command(&stage.child, NULL, 0U, "drop\t%s", stage.place.mount) == 0);
	finish(&stage);
}
