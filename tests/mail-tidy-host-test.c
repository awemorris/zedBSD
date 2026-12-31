/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the daily removal of what an account of Mail no longer needs
 * (mailsync/tidy.c).
 *
 * Each case makes an account directory of its own with a table, a queue and
 * files, runs the pass at a time the test chooses, and looks at what is left.
 * What must not go is put next to what must, one thing of each kind.  Passes
 * are also stopped at every step between commits and removals, by ending the
 * process or by a disk that takes no more, and then made again.  No network
 * code is linked, so the pass can ask nothing of a service.
 */

#include "userland/desktop/mailsync/draft.h"
#include "userland/desktop/mailsync/stage.h"
#include "userland/desktop/mailsync/tidy.h"
#include "userland/desktop/mailsync/waiting.h"
#include "userland/desktop/libonline/sync.h"
#include "userland/desktop/libonline/tls.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

/* The time the passes are made at, and a day. */
#define NOW	1800000000LL
#define DAY	86400LL

/* The folders of the cases. */
#define F_A	"aaaaaaaaaaaaaaaa"
#define F_B	"bbbbbbbbbbbbbbbb"
#define F_C	"cccccccccccccccc"
#define F_D	"dddddddddddddddd"
#define F_E	"eeeeeeeeeeeeeeee"
#define F_GONE	"9999999999999999"

/* Room of a path of the test. */
#define TEST_PATH	1024

/* A table, its queue and the account directory they stand in. */
struct world {
	char directory[TEST_PATH];
	char table[TEST_PATH + 16];
	struct ol_db *db;
	struct ol_queue *queue;
	struct ol_batch *batch;
	unsigned pending;
};

/* What a send of the test queue answers. */
static unsigned test_send_kind = OL_DONE;

/* How many checks failed so far, and the directory the cases are made in. */
static int failures;
static const char *test_root;

/* The thread of bodies, as the pass holds it. */
static int test_held;
static int test_holds;
static uint64_t test_freed;

/* What a test point does. */
static void (*test_hook)(const char *point);
static struct world *test_world;
static int test_points;
static int test_stop_at;
static int test_done_once;

/* Writes left before the disk takes no more; -1: no limit. */
static long test_writes_left = -1;

#define CHECK(condition) test_check((condition) != 0, __LINE__, #condition)

static void test_check(int ok, int line, const char *text);
static void world_new(struct world *world, const char *name);
static void world_open(struct world *world);
static void world_close(struct world *world);
static void world_flush(struct world *world);
static void world_put(struct world *world, const char *key, const void *value, size_t length);
static void world_item(struct world *world, const char *stream, const char *id, int64_t date, char tag);
static void world_items(struct world *world, const char *stream, const char *prefix, int first, int last);
static void world_folder(struct world *world, const char *stream);
static void item_key(const char *stream, const char *id, char key[MB_KEY_ROOM]);
static void age_key(const char *stream, const char *prefix, int age, char key[MB_KEY_ROOM]);
static int there(struct world *world, const char *key);
static int age_there(struct world *world, const char *stream, const char *prefix, int age);
static int world_tidy(struct world *world, int64_t now);
static void change_add(struct world *world, struct ol_change *change, char uuid[37]);
static void change_read_add(struct world *world, const char *key, char uuid[37]);
static void send_add(struct world *world, const char *reply, const char *draft, char uuid[37]);
static void draft_add(struct world *world, const char *reply_key, const char *send_uuid, char uuid[37]);
static void body_add(struct world *world, const char *key, unsigned state, int64_t opened);
static void body_files(struct world *world, const char *key, int64_t age, size_t whole, size_t words);
static int body_there(struct world *world, const char *key);
static int file_there(struct world *world, const char *key, unsigned what);
static void file_make(const char *path, size_t length, int64_t age);
static int path_there(const char *path);
static void record_put_raw(struct world *world, const char *key, const char *value);
static void moved_add(struct world *world, const char *from, const char *to);
static int moved_there(struct world *world, const char *from);
static void sent_draft_add(struct world *world, const char *draft, const char *sender, int64_t at);
static unsigned ops_how(void *context, const struct ol_change *change);
static void ops_send(void *context, struct ol_change *change, const void *item, size_t length, struct ol_settle *settle, struct ol_outcome *outcome);
static unsigned ops_probe(void *context, struct ol_change *change, struct ol_settle *settle, struct ol_outcome *outcome);
static void ops_now(void *context, const struct ol_change *change, struct ol_settle *settle, struct ol_outcome *outcome);
static int ops_same(void *context, const struct ol_change *change, const struct ol_settle *settle);
static unsigned ops_conflict(void *context, struct ol_change *change, struct ol_settle *settle, struct ol_outcome *outcome);
static int ops_join(void *context, struct ol_change *earlier, const struct ol_change *later);
static void test_age(void);
static void test_waiting(void);
static void test_cap(void);
static void test_time(void);
static void test_bodies(void);
static void test_marks(void);
static void test_unreadable(void);
static void test_races(void);
static void hook_race_messages(const char *point);
static void hook_race_unreadable(const char *point);
static void incoming_damage(const char *uuid);
static void hook_race_bodies(const char *point);
static void hook_stop(const char *point);
static void stop_world(struct world *world);
static void stop_check(struct world *world, const char *waiting_key);
static void test_stop(void);
static void test_full(void);
static void test_large(void);

/* The queue of the test: what it sends is accepted at once. */
static const struct ol_queue_ops test_ops = {
	ops_how, ops_send, ops_probe, ops_now, ops_same, ops_conflict, ops_join, NULL
};

/* Runs the cases; MAIL_KEEP_MOST below its default runs the one of the cap alone. */
int
main(
	int argc,
	char **argv)
{
	/* The directory to work in comes from the script. */
	if (argc != 2) {
		printf("mail-tidy: FAIL (usage)\n");
		return 2;
	}
	test_root = argv[1];
	setvbuf(stdout, NULL, _IONBF, 0);

	if (MAIL_KEEP_MOST < 50000U) {
		test_cap();
	} else {
		test_age();
		test_waiting();
		test_time();
		test_bodies();
		test_marks();
		test_unreadable();
		test_races();
		test_stop();
		test_full();
		test_large();
	}

	/* Reports the failures. */
	if (failures != 0) {
		printf("mail-tidy: FAIL (%d)\n", failures);
		return 1;
	}

	/* Succeeded: every check held. */
	printf("mail-tidy: PASS\n");
	return 0;
}

/* Counts a failed check and says where it was. */
static void
test_check(
	int ok,
	int line,
	const char *text)
{
	if (ok != 0)
		return;

	failures++;
	if (failures <= 40)
		printf("FAIL line %d: %s\n", line, text);
}

/* Gives the pass nothing to stop for. */
int
ol_cancel_is_set(
	const struct ol_cancel *cancel)
{
	(void)cancel;

	return 0;
}

/* The queue clears what a send answered; the test's answers hold nothing. */
void
ol_outcome_clear(
	struct ol_outcome *outcome)
{
	if (outcome != NULL)
		memset(outcome, 0, sizeof(*outcome));
}

/* The thread of bodies of the test: counts the holds and what was freed. */
void
mail_fetch_bodies_hold(
	struct mail_fetch *fetch)
{
	(void)fetch;
	test_check(test_held == 0, __LINE__, "bodies held twice");
	test_held = 1;
	test_holds++;
}

/* The end of a hold. */
void
mail_fetch_bodies_release(
	struct mail_fetch *fetch,
	uint64_t freed)
{
	(void)fetch;
	test_check(test_held == 1, __LINE__, "bodies released while not held");
	test_held = 0;
	test_freed += freed;
}

/* The points of the pass lead to the hook of the case. */
void
mail_tidy_test_point(
	const char *point)
{
	if (test_hook != NULL)
		test_hook(point);
}

/* The disk of the table, which may stop taking writes. */
ssize_t
ol_db_test_pwrite(
	int fd,
	const void *buf,
	size_t count,
	off_t offset)
{
	if (test_writes_left == 0) {
		errno = ENOSPC;
		return -1;
	}
	if (test_writes_left > 0)
		test_writes_left--;

	return pwrite(fd, buf, count, offset);
}

/* The other calls of the table, as they are. */
int
ol_db_test_fsync(
	int fd)
{
	return fsync(fd);
}

int
ol_db_test_ftruncate(
	int fd,
	off_t length)
{
	return ftruncate(fd, length);
}

int
ol_db_test_rename(
	const char *old_path,
	const char *new_path)
{
	return rename(old_path, new_path);
}

void
ol_db_test_compact_stage(
	int stage)
{
	(void)stage;
}

/* Makes a new account directory and opens its table. */
static void
world_new(
	struct world *world,
	const char *name)
{
	char path[TEST_PATH + 16];
	int status;

	memset(world, 0, sizeof(*world));
	(void)snprintf(world->directory, sizeof(world->directory), "%s/%s.XXXXXX", test_root, name);
	if (mkdtemp(world->directory) == NULL)
		exit(2);
	(void)snprintf(world->table, sizeof(world->table), "%s/table", world->directory);
	(void)snprintf(path, sizeof(path), "%s/incoming", world->directory);
	status = mkdir(path, 0700);
	(void)snprintf(path, sizeof(path), "%s/body", world->directory);
	status |= mkdir(path, 0700);
	if (status != 0)
		exit(2);
	world_open(world);
}

/* Opens the table and the queue of a directory. */
static void
world_open(
	struct world *world)
{
	unsigned damaged;
	int error;

	error = ol_db_open(world->table, OL_DB_WRITE, &world->db, &damaged);
	if (error != 0)
		exit(2);
	error = ol_queue_open(world->db, world->directory, damaged, &test_ops, NULL, &world->queue);
	if (error != 0)
		exit(2);
}

/* Closes them. */
static void
world_close(
	struct world *world)
{
	world_flush(world);
	ol_queue_close(world->queue);
	ol_db_close(world->db);
	world->queue = NULL;
	world->db = NULL;
}

/* Commits the records gathered. */
static void
world_flush(
	struct world *world)
{
	int error;

	if (world->batch == NULL)
		return;
	error = ol_db_commit(world->db, world->batch);
	CHECK(error == 0);
	ol_batch_free(world->batch);
	world->batch = NULL;
	world->pending = 0U;
}

/* Puts one record, in commits of a thousand. */
static void
world_put(
	struct world *world,
	const char *key,
	const void *value,
	size_t length)
{
	int error;

	if (world->batch == NULL) {
		error = ol_batch_new(&world->batch);
		if (error != 0)
			exit(2);
	}
	error = ol_batch_put(world->batch, key, value, length);
	CHECK(error == 0);
	world->pending++;
	if (world->pending >= 1000U)
		world_flush(world);
}

/* Puts one message's record; tag 'L' or 'X'. */
static void
world_item(
	struct world *world,
	const char *stream,
	const char *id,
	int64_t date,
	char tag)
{
	struct mb_item item;
	char key[MB_KEY_ROOM];
	char *text;
	char *record;
	size_t length;
	int error;

	mb_item_init(&item);
	item.date = date;
	item.size = 100;
	text = NULL;
	length = 0U;
	error = mb_item_write(&item, &text, &length);
	if (error != 0)
		exit(2);
	record = malloc(length + 16U);
	if (record == NULL)
		exit(2);
	(void)snprintf(record, 13U, "%c0000000001\n", tag);
	memcpy(record + 12, text, length);
	item_key(stream, id, key);
	world_put(world, key, record, length + 12U);
	free(record);
	free(text);
}

/* Messages of a folder named after their age in days, from first to last. */
static void
world_items(
	struct world *world,
	const char *stream,
	const char *prefix,
	int first,
	int last)
{
	char id[64];
	int age;

	for (age = first; age <= last; age++) {
		(void)snprintf(id, sizeof(id), "%s%05d", prefix, age);
		world_item(world, stream, id, NOW - (int64_t)age * DAY, 'L');
	}
	world_flush(world);
}

/* The record of a folder. */
static void
world_folder(
	struct world *world,
	const char *stream)
{
	char key[64];

	(void)snprintf(key, sizeof(key), "k/folder/%s", stream);
	world_put(world, key, "{\"v\":1}", 7U);
	world_flush(world);
}

/* The key of a message. */
static void
item_key(
	const char *stream,
	const char *id,
	char key[MB_KEY_ROOM])
{
	int error;

	error = mb_key(stream, id, key);
	if (error != 0)
		exit(2);
}

/* The key of a message of world_items. */
static void
age_key(
	const char *stream,
	const char *prefix,
	int age,
	char key[MB_KEY_ROOM])
{
	char id[64];

	(void)snprintf(id, sizeof(id), "%s%05d", prefix, age);
	item_key(stream, id, key);
}

/* 1: the table has the key. */
static int
there(
	struct world *world,
	const char *key)
{
	void *value;
	size_t length;
	int error;

	value = NULL;
	length = 0U;
	error = ol_db_get(world->db, key, &value, &length);
	free(value);
	CHECK(error == 0 || error == ENOENT);

	return error == 0;
}

/* 1: the message of world_items is there. */
static int
age_there(
	struct world *world,
	const char *stream,
	const char *prefix,
	int age)
{
	char key[MB_KEY_ROOM];

	age_key(stream, prefix, age, key);

	return there(world, key);
}

/* One pass at now. */
static int
world_tidy(
	struct world *world,
	int64_t now)
{
	int error;

	world_flush(world);
	error = mail_tidy(world->db, world->queue, world->directory, NULL, now, NULL);
	CHECK(test_held == 0);

	return error;
}

/* Puts a change into the queue under a uuid of its own when it has none. */
static void
change_add(
	struct world *world,
	struct ol_change *change,
	char uuid[37])
{
	int error;

	if (change->uuid[0] == '\0') {
		error = mb_uuid_new(change->uuid);
		if (error != 0)
			exit(2);
	}
	if (uuid != NULL)
		memcpy(uuid, change->uuid, 37U);
	world_flush(world);
	error = ol_queue_add(world->queue, change, NULL);
	CHECK(error == 0);
	ol_change_clear(change);
}

/* A change that marks a message read. */
static void
change_read_add(
	struct world *world,
	const char *key,
	char uuid[37])
{
	struct ol_change change;
	int error;

	error = mb_change_read(key, 1, &change);
	if (error != 0)
		exit(2);
	change_add(world, &change, uuid);
}

/* A message to send that answers reply and was written in draft. */
static void
send_add(
	struct world *world,
	const char *reply,
	const char *draft,
	char uuid[37])
{
	static const char *const to[] = { "one@example.invalid" };
	struct mb_letter letter;
	struct ol_change change;
	int error;

	memset(&letter, 0, sizeof(letter));
	letter.message_id = "<test@example.invalid>";
	letter.from = "me@example.invalid";
	letter.to = to;
	letter.to_count = 1U;
	letter.subject = "s";
	letter.reply_key = reply;
	letter.draft = draft;
	error = mb_change_send(&letter, &change);
	if (error != 0)
		exit(2);
	change_add(world, &change, uuid);
}

/* A stored draft. */
static void
draft_add(
	struct world *world,
	const char *reply_key,
	const char *send_uuid,
	char uuid[37])
{
	struct mb_draft draft;
	int error;

	mb_draft_init(&draft);
	if (reply_key != NULL)
		draft.reply_key = strdup(reply_key);
	draft.body = strdup("words");
	if (send_uuid != NULL) {
		memcpy(draft.send_uuid, send_uuid, 37U);
		error = mb_uuid_new(draft.send_draft);
		CHECK(error == 0);
		draft.send_mark = 1U;
	}
	error = mb_draft_store(world->directory, &draft);
	CHECK(error == 0);
	if (uuid != NULL)
		memcpy(uuid, draft.uuid, 37U);
	mb_draft_clear(&draft);
}

/* The state record of a body. */
static void
body_add(
	struct world *world,
	const char *key,
	unsigned state,
	int64_t opened)
{
	struct ol_batch *batch;
	int error;

	world_flush(world);
	batch = NULL;
	error = ol_batch_new(&batch);
	if (error != 0)
		exit(2);
	error = mb_body_state_put(batch, key, state, "", opened);
	CHECK(error == 0);
	error = ol_db_commit(world->db, batch);
	CHECK(error == 0);
	ol_batch_free(batch);
}

/* The files of a body, written age seconds before NOW; 0 bytes: none of that kind. */
static void
body_files(
	struct world *world,
	const char *key,
	int64_t age,
	size_t whole,
	size_t words)
{
	char path[TEST_PATH + 16];
	char *slash;
	size_t lengths[2];
	unsigned what;
	int error;

	lengths[0] = whole;
	lengths[1] = words;
	for (what = MB_BODY_WHOLE; what <= MB_BODY_WORDS; what++) {
		if (lengths[what] == 0U)
			continue;
		error = mb_body_path(world->directory, key, what, path, sizeof(path));
		if (error != 0)
			exit(2);
		slash = strrchr(path, '/');
		*slash = '\0';
		(void)mkdir(path, 0700);
		*slash = '/';
		file_make(path, lengths[what], age);
	}
}

/* 1: the body's state record is there. */
static int
body_there(
	struct world *world,
	const char *key)
{
	char mark[MB_KEY_ROOM + 16];

	(void)snprintf(mark, sizeof(mark), "k/body/%s", key);

	return there(world, mark);
}

/* 1: a file of the body is there. */
static int
file_there(
	struct world *world,
	const char *key,
	unsigned what)
{
	char path[TEST_PATH + 16];
	int error;

	error = mb_body_path(world->directory, key, what, path, sizeof(path));
	if (error != 0)
		exit(2);

	return path_there(path);
}

/* A file of length bytes whose time of writing is age seconds before NOW. */
static void
file_make(
	const char *path,
	size_t length,
	int64_t age)
{
	struct timespec times[2];
	size_t at;
	int descriptor;

	descriptor = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
	if (descriptor < 0)
		exit(2);
	for (at = 0U; at < length; at++) {
		if (write(descriptor, "x", 1U) != 1)
			exit(2);
	}
	times[0].tv_sec = (time_t)(NOW - age);
	times[0].tv_nsec = 0;
	times[1] = times[0];
	if (futimens(descriptor, times) != 0)
		exit(2);
	(void)close(descriptor);
}

/* 1: the path is there. */
static int
path_there(
	const char *path)
{
	struct stat information;

	return lstat(path, &information) == 0;
}

/* One record written as it is. */
static void
record_put_raw(
	struct world *world,
	const char *key,
	const char *value)
{
	world_put(world, key, value, strlen(value));
	world_flush(world);
}

/* The mark of a move. */
static void
moved_add(
	struct world *world,
	const char *from,
	const char *to)
{
	struct ol_batch *batch;
	int error;

	world_flush(world);
	batch = NULL;
	error = ol_batch_new(&batch);
	if (error != 0)
		exit(2);
	error = mb_moved_put(batch, from, to);
	CHECK(error == 0);
	error = ol_db_commit(world->db, batch);
	CHECK(error == 0);
	ol_batch_free(batch);
}

/* 1: the mark from a key is there. */
static int
moved_there(
	struct world *world,
	const char *from)
{
	char mark[MB_KEY_ROOM + 16];

	(void)snprintf(mark, sizeof(mark), "k/moved/%s", from);

	return there(world, mark);
}

/* Which change sent a draft, and when. */
static void
sent_draft_add(
	struct world *world,
	const char *draft,
	const char *sender,
	int64_t at)
{
	struct ol_batch *batch;
	int error;

	world_flush(world);
	batch = NULL;
	error = ol_batch_new(&batch);
	if (error != 0)
		exit(2);
	error = mb_sent_draft_put(batch, draft, sender, at);
	CHECK(error == 0);
	error = ol_db_commit(world->db, batch);
	CHECK(error == 0);
	ol_batch_free(batch);
}

/* Every change may be sent again. */
static unsigned
ops_how(
	void *context,
	const struct ol_change *change)
{
	(void)context;
	(void)change;

	return OL_HOW_REPEAT;
}

/* The service takes it, or the test asks for no network. */
static void
ops_send(
	void *context,
	struct ol_change *change,
	const void *item,
	size_t length,
	struct ol_settle *settle,
	struct ol_outcome *outcome)
{
	(void)context;
	(void)change;
	(void)item;
	(void)length;
	(void)settle;
	outcome->kind = test_send_kind;
}

static unsigned
ops_probe(
	void *context,
	struct ol_change *change,
	struct ol_settle *settle,
	struct ol_outcome *outcome)
{
	(void)context;
	(void)change;
	(void)settle;
	outcome->kind = test_send_kind;

	return OL_PROBE_DONE;
}

static void
ops_now(
	void *context,
	const struct ol_change *change,
	struct ol_settle *settle,
	struct ol_outcome *outcome)
{
	(void)context;
	(void)change;
	(void)settle;
	outcome->kind = test_send_kind;
}

static int
ops_same(
	void *context,
	const struct ol_change *change,
	const struct ol_settle *settle)
{
	(void)context;
	(void)change;
	(void)settle;

	return 0;
}

static unsigned
ops_conflict(
	void *context,
	struct ol_change *change,
	struct ol_settle *settle,
	struct ol_outcome *outcome)
{
	(void)context;
	(void)change;
	(void)settle;
	(void)outcome;

	return OL_CONFLICT_DONE;
}

static int
ops_join(
	void *context,
	struct ol_change *earlier,
	const struct ol_change *later)
{
	(void)context;
	(void)earlier;
	(void)later;

	return 0;
}

/* Old messages go, the newest of each folder and the young stay. */
static void
test_age(void)
{
	struct world world;
	int age;
	int error;
	int wrong;

	/* 300 of the inbox from 1 to 300 days, 60 old ones, 10 old ones, and one of no date past the newest. */
	world_new(&world, "age");
	world_items(&world, F_A, "a", 1, 300);
	world_items(&world, F_B, "b", 201, 260);
	world_items(&world, F_C, "c", 300, 309);
	world_items(&world, F_D, "d", 1, 50);
	world_item(&world, F_D, "nodate", 0, 'L');
	error = world_tidy(&world, NOW);
	CHECK(error == 0);

	/* The inbox: up to 180 days (as old as the limit is not older). */
	CHECK(ol_db_count(world.db, "i/" F_A "/") == 180U);
	CHECK(age_there(&world, F_A, "a", 1));
	CHECK(age_there(&world, F_A, "a", 180));
	CHECK(!age_there(&world, F_A, "a", 181));
	CHECK(!age_there(&world, F_A, "a", 300));

	/* A folder of old ones keeps its 50 newest; a small one all. */
	CHECK(ol_db_count(world.db, "i/" F_B "/") == 50U);
	CHECK(age_there(&world, F_B, "b", 250));
	CHECK(!age_there(&world, F_B, "b", 251));
	CHECK(ol_db_count(world.db, "i/" F_C "/") == 10U);
	CHECK(ol_db_count(world.db, "i/" F_D "/") == 51U);
	wrong = 0;
	for (age = 1; age <= 50; age++)
		wrong += !age_there(&world, F_D, "d", age);
	CHECK(wrong == 0);
	CHECK(there(&world, "k/tidied"));
	world_close(&world);
}

/* A message a waiting change, a send or a draft points at stays however old. */
static void
test_waiting(void)
{
	struct world world;
	struct ol_change change;
	char old_key[MB_KEY_ROOM];
	char key[MB_KEY_ROOM];
	char uuid[37];
	int error;

	world_new(&world, "waiting");
	world_items(&world, F_A, "a", 1, 3);
	world_items(&world, F_D, "d", 500, 556);
	world_items(&world, F_D, "d", 558, 559);
	world_item(&world, F_D, "d00557", NOW - 557 * DAY, 'X');
	world_flush(&world);

	/* Read, move and remove of old ones. */
	age_key(F_D, "d", 550, key);
	change_read_add(&world, key, NULL);
	age_key(F_D, "d", 551, key);
	error = mb_change_move(key, F_D, F_A, &change);
	CHECK(error == 0);
	change_add(&world, &change, NULL);
	age_key(F_D, "d", 552, key);
	error = mb_change_remove(key, &change);
	CHECK(error == 0);
	change_add(&world, &change, NULL);

	/* A change that still names the key a message had before it moved. */
	item_key(F_E, "before", old_key);
	age_key(F_D, "d", 553, key);
	moved_add(&world, old_key, key);
	change_read_add(&world, old_key, NULL);

	/* The message a message to send answers, and the one a draft answers. */
	age_key(F_D, "d", 554, key);
	send_add(&world, key, NULL, NULL);
	age_key(F_D, "d", 555, key);
	draft_add(&world, key, NULL, NULL);

	/* One the window put and the queue has not taken. */
	age_key(F_D, "d", 558, key);
	error = mb_change_read(key, 1, &change);
	CHECK(error == 0);
	error = ol_incoming_put(world.directory, &change, -1, uuid);
	CHECK(error == 0);
	ol_change_clear(&change);

	error = world_tidy(&world, NOW);
	CHECK(error == 0);
	CHECK(age_there(&world, F_D, "d", 550));
	CHECK(age_there(&world, F_D, "d", 551));
	CHECK(age_there(&world, F_D, "d", 552));
	CHECK(age_there(&world, F_D, "d", 553));
	CHECK(age_there(&world, F_D, "d", 554));
	CHECK(age_there(&world, F_D, "d", 555));
	CHECK(age_there(&world, F_D, "d", 557));
	CHECK(age_there(&world, F_D, "d", 558));
	CHECK(!age_there(&world, F_D, "d", 556));
	CHECK(!age_there(&world, F_D, "d", 559));
	CHECK(moved_there(&world, old_key));
	world_close(&world);
}

/* The account's cap: the oldest past each folder's 50 go; built with MAIL_KEEP_MOST 200. */
static void
test_cap(void)
{
	static const char *const folders[] = { F_A, F_B, F_C, F_D, F_E };
	struct world world;
	char id[32];
	char key[MB_KEY_ROOM];
	size_t at;
	int age;
	int error;

	/* Five folders of 100 young ones: 50 each stay, which is over the cap. */
	world_new(&world, "cap-five");
	for (at = 0U; at < 5U; at++)
		world_items(&world, folders[at], "m", 1, 100);
	error = world_tidy(&world, NOW);
	CHECK(error == 0);
	CHECK(ol_db_count(world.db, "i/") == 250U);
	CHECK(age_there(&world, F_E, "m", 50));
	CHECK(!age_there(&world, F_E, "m", 51));
	world_close(&world);

	/* Two of 150 with one of no date: it goes first, then the oldest of both. */
	world_new(&world, "cap-two");
	world_items(&world, F_A, "a", 1, 150);
	for (age = 1; age <= 150; age++) {
		(void)snprintf(id, sizeof(id), "b%05d", age);
		world_item(&world, F_B, id, NOW - (int64_t)age * DAY - DAY / 2, 'L');
	}
	world_item(&world, F_A, "nodate", 0, 'L');
	error = world_tidy(&world, NOW);
	CHECK(error == 0);
	CHECK(ol_db_count(world.db, "i/") == 200U);
	CHECK(ol_db_count(world.db, "i/" F_A "/") == 100U);
	CHECK(age_there(&world, F_A, "a", 100));
	CHECK(!age_there(&world, F_A, "a", 101));
	CHECK(age_there(&world, F_B, "b", 100));
	CHECK(!age_there(&world, F_B, "b", 101));
	item_key(F_A, "nodate", key);
	CHECK(!there(&world, key));
	world_close(&world);
}

/* Once a day; a clock far ahead removes nothing; a clock set back waits for nothing. */
static void
test_time(void)
{
	struct world world;
	int error;

	world_new(&world, "time");
	world_items(&world, F_A, "a", 1, 50);
	world_items(&world, F_A, "a", 200, 200);
	error = world_tidy(&world, NOW);
	CHECK(error == 0);
	CHECK(!age_there(&world, F_A, "a", 200));

	/* Within the day nothing changes; a day later it does. */
	world_items(&world, F_A, "a", 210, 210);
	error = world_tidy(&world, NOW + 3600);
	CHECK(error == 0);
	CHECK(age_there(&world, F_A, "a", 210));
	error = world_tidy(&world, NOW + DAY);
	CHECK(error == 0);
	CHECK(!age_there(&world, F_A, "a", 210));

	/* A clock set back: not held back by the later time written. */
	world_items(&world, F_A, "a", 220, 220);
	error = world_tidy(&world, NOW - 100);
	CHECK(error == 0);
	CHECK(!age_there(&world, F_A, "a", 220));

	/* A year ahead of the newest message: nothing goes. */
	world_items(&world, F_A, "a", 230, 230);
	error = world_tidy(&world, NOW + 365 * DAY);
	CHECK(error == 0);
	CHECK(age_there(&world, F_A, "a", 230));
	CHECK(ol_db_count(world.db, "i/") == 51U);
	world_close(&world);
}

/* Bodies and the files under body/. */
static void
test_bodies(void)
{
	static const char found_record[] = "{\"v\":1}";
	struct world world;
	struct mb_found found;
	struct ol_batch *batch;
	char alive[MB_KEY_ROOM];
	char gone[MB_KEY_ROOM];
	char young[MB_KEY_ROOM];
	char told[MB_KEY_ROOM];
	char asked[MB_KEY_ROOM];
	char waiting[MB_KEY_ROOM];
	char old[MB_KEY_ROOM];
	char found_key[OL_DB_KEY_MAX + 1];
	char orphan[TEST_PATH + 128];
	char fresh[TEST_PATH + 128];
	char half[TEST_PATH + 128];
	char half_fresh[TEST_PATH + 128];
	char other[TEST_PATH + 128];
	static const char digest[] = "ab00000000000000000000000000000000000000000000000000000000000000";
	int error;

	world_new(&world, "bodies");
	world_items(&world, F_A, "a", 1, 50);
	world_items(&world, F_A, "a", 400, 400);
	item_key(F_A, "a00001", alive);
	item_key(F_B, "gone", gone);
	item_key(F_B, "young", young);
	item_key(F_B, "told", told);
	item_key(F_B, "asked", asked);
	item_key(F_B, "waiting", waiting);
	age_key(F_A, "a", 400, old);

	/* Records and files of each kind, all written long ago. */
	body_add(&world, alive, MB_BODY_THERE, NOW - 30 * DAY);
	body_add(&world, gone, MB_BODY_THERE, NOW - 30 * DAY);
	body_add(&world, young, MB_BODY_THERE, NOW - 3 * DAY);
	body_add(&world, told, MB_BODY_THERE, NOW - 30 * DAY);
	body_add(&world, asked, MB_BODY_ASKED, NOW - 30 * DAY);
	body_add(&world, waiting, MB_BODY_THERE, NOW - 30 * DAY);
	body_add(&world, old, MB_BODY_THERE, NOW - 30 * DAY);
	body_files(&world, alive, 2 * DAY, 20U, 0U);
	body_files(&world, gone, 2 * DAY, 100U, 10U);
	body_files(&world, young, 2 * DAY, 20U, 0U);
	body_files(&world, told, 2 * DAY, 20U, 0U);
	body_files(&world, asked, 2 * DAY, 20U, 0U);
	body_files(&world, waiting, 2 * DAY, 20U, 0U);
	body_files(&world, old, 2 * DAY, 20U, 0U);
	change_read_add(&world, waiting, NULL);

	/* The result of a search. */
	memset(&found, 0, sizeof(found));
	found.serial = 3;
	found.text = "q";
	found.done = 1;
	batch = NULL;
	error = ol_batch_new(&batch);
	CHECK(error == 0);
	error = mb_found_put(batch, &found);
	CHECK(error == 0);
	error = mb_found_key(3, told, found_key, sizeof(found_key));
	CHECK(error == 0);
	error = ol_batch_put(batch, found_key, found_record, sizeof(found_record) - 1U);
	CHECK(error == 0);
	error = ol_db_commit(world.db, batch);
	CHECK(error == 0);
	ol_batch_free(batch);

	/* Files no record speaks for. */
	(void)snprintf(orphan, sizeof(orphan), "%s/body/ab", world.directory);
	(void)mkdir(orphan, 0700);
	(void)snprintf(orphan, sizeof(orphan), "%s/body/ab/%s.eml", world.directory, digest);
	(void)snprintf(fresh, sizeof(fresh), "%s/body/ab/%s.txt", world.directory, digest);
	(void)snprintf(half, sizeof(half), "%s/body/ab/%s.eml.new", world.directory, digest);
	(void)snprintf(half_fresh, sizeof(half_fresh), "%s/body/ab/%s.txt.new", world.directory, digest);
	(void)snprintf(other, sizeof(other), "%s/body/ab/notes.txt", world.directory);
	file_make(orphan, 7U, 2 * DAY);
	file_make(fresh, 7U, 3600);
	file_make(half, 7U, 2 * DAY);
	file_make(half_fresh, 7U, 3600);
	file_make(other, 7U, 2 * DAY);

	test_freed = 0U;
	error = world_tidy(&world, NOW);
	CHECK(error == 0);
	CHECK(!there(&world, old));
	CHECK(body_there(&world, alive) && file_there(&world, alive, MB_BODY_WHOLE));
	CHECK(!body_there(&world, gone));
	CHECK(!file_there(&world, gone, MB_BODY_WHOLE) && !file_there(&world, gone, MB_BODY_WORDS));
	CHECK(body_there(&world, young) && file_there(&world, young, MB_BODY_WHOLE));
	CHECK(body_there(&world, told) && file_there(&world, told, MB_BODY_WHOLE));
	CHECK(body_there(&world, asked) && file_there(&world, asked, MB_BODY_WHOLE));
	CHECK(body_there(&world, waiting) && file_there(&world, waiting, MB_BODY_WHOLE));

	/* A message that went in this pass keeps its body until the next. */
	CHECK(body_there(&world, old) && file_there(&world, old, MB_BODY_WHOLE));
	CHECK(!path_there(orphan));
	CHECK(path_there(fresh));
	CHECK(!path_there(half));
	CHECK(path_there(half_fresh));
	CHECK(path_there(other));
	CHECK(test_freed == 117U);

	/* The next day its body goes too, and the young one stays within its week. */
	error = world_tidy(&world, NOW + DAY);
	CHECK(error == 0);
	CHECK(!body_there(&world, old) && !file_there(&world, old, MB_BODY_WHOLE));
	CHECK(body_there(&world, young));
	world_close(&world);
}

/* Marks of moves, records of sends and sent drafts, times of folders. */
static void
test_marks(void)
{
	struct world world;
	char one[MB_KEY_ROOM];
	char one_to[MB_KEY_ROOM];
	char both[MB_KEY_ROOM];
	char both_to[MB_KEY_ROOM];
	char named[MB_KEY_ROOM];
	char named_to[MB_KEY_ROOM];
	char first[MB_KEY_ROOM];
	char second[MB_KEY_ROOM];
	char third[MB_KEY_ROOM];
	char dead[MB_KEY_ROOM];
	char dead_to[MB_KEY_ROOM];
	char followed[MB_KEY_ROOM];
	char queued[37];
	char done[37];
	char discarded[37];
	char retried[37];
	char gone_draft[37];
	char kept_draft[37];
	char young_draft[37];
	char waiting_draft[37];
	char key[64];
	struct ol_change next;
	int64_t next_time;
	int again;
	int error;

	world_new(&world, "marks");
	world_items(&world, F_A, "a", 1, 3);
	world_folder(&world, F_A);
	world_folder(&world, F_B);

	/* A send that was made, one taken back and one still waiting. */
	send_add(&world, NULL, NULL, done);
	error = ol_queue_run(world.queue, NULL, &next_time, &again);
	CHECK(error == 0);
	send_add(&world, NULL, NULL, discarded);
	memset(&next, 0, sizeof(next));
	error = ol_queue_next(world.queue, NULL, 0U, &next);
	CHECK(error == 0);
	error = ol_queue_discard(world.queue, next.seq);
	CHECK(error == 0);
	ol_change_clear(&next);
	send_add(&world, NULL, NULL, retried);
	error = ol_queue_run(world.queue, NULL, &next_time, &again);
	CHECK(error == 0);
	send_add(&world, NULL, NULL, queued);
	CHECK(strcmp(done, discarded) != 0);

	/* Their k/send records, one for a uuid never queued, one a draft still names. */
	(void)snprintf(key, sizeof(key), "k/send/%s", done);
	record_put_raw(&world, key, "{\"v\":1}");
	(void)snprintf(key, sizeof(key), "k/send/%s", discarded);
	record_put_raw(&world, key, "{\"v\":1}");
	(void)snprintf(key, sizeof(key), "k/send/%s", queued);
	record_put_raw(&world, key, "{\"v\":1}");
	(void)snprintf(key, sizeof(key), "k/send/%s", retried);
	record_put_raw(&world, key, "{\"v\":1}");
	record_put_raw(&world, "k/send/11111111-1111-4111-8111-111111111111", "{\"v\":1}");
	draft_add(&world, NULL, retried, NULL);

	/* Sent drafts: old and gone, old with its draft, young, old whose send waits. */
	draft_add(&world, NULL, NULL, kept_draft);
	error = mb_uuid_new(gone_draft);
	CHECK(error == 0);
	error = mb_uuid_new(young_draft);
	CHECK(error == 0);
	error = mb_uuid_new(waiting_draft);
	CHECK(error == 0);
	sent_draft_add(&world, gone_draft, done, NOW - 31 * DAY);
	sent_draft_add(&world, kept_draft, done, NOW - 31 * DAY);
	sent_draft_add(&world, young_draft, done, NOW - 5 * DAY);
	sent_draft_add(&world, waiting_draft, queued, NOW - 31 * DAY);

	/* Times folders were looked at. */
	(void)snprintf(key, sizeof(key), "{\"v\":1,\"at\":%lld}", (long long)(NOW - 31 * DAY));
	record_put_raw(&world, "k/opened/" F_A, key);
	(void)snprintf(key, sizeof(key), "{\"v\":1,\"at\":%lld}", (long long)(NOW - DAY));
	record_put_raw(&world, "k/opened/" F_B, key);
	record_put_raw(&world, "k/opened/" F_GONE, key);

	/* Marks: to a message, with a record under the old key, named by a change, a chain, to nothing. */
	item_key(F_E, "one", one);
	age_key(F_A, "a", 1, one_to);
	moved_add(&world, one, one_to);
	age_key(F_A, "a", 2, both);
	age_key(F_A, "a", 3, both_to);
	moved_add(&world, both, both_to);
	item_key(F_E, "named", named);
	item_key(F_E, "named-to", named_to);
	moved_add(&world, named, named_to);
	change_read_add(&world, named, NULL);
	item_key(F_E, "first", first);
	item_key(F_E, "second", second);
	item_key(F_E, "third", third);
	moved_add(&world, first, second);
	moved_add(&world, second, third);
	change_read_add(&world, first, NULL);
	item_key(F_E, "dead", dead);
	item_key(F_E, "dead-to", dead_to);
	moved_add(&world, dead, dead_to);

	error = world_tidy(&world, NOW);
	CHECK(error == 0);
	(void)snprintf(key, sizeof(key), "k/send/%s", done);
	CHECK(!there(&world, key));
	(void)snprintf(key, sizeof(key), "k/send/%s", discarded);
	CHECK(!there(&world, key));
	(void)snprintf(key, sizeof(key), "k/send/%s", queued);
	CHECK(there(&world, key));
	(void)snprintf(key, sizeof(key), "k/send/%s", retried);
	CHECK(there(&world, key));
	CHECK(there(&world, "k/send/11111111-1111-4111-8111-111111111111"));
	(void)snprintf(key, sizeof(key), "k/sent-draft/%s", gone_draft);
	CHECK(!there(&world, key));
	(void)snprintf(key, sizeof(key), "k/sent-draft/%s", kept_draft);
	CHECK(there(&world, key));
	(void)snprintf(key, sizeof(key), "k/sent-draft/%s", young_draft);
	CHECK(there(&world, key));
	(void)snprintf(key, sizeof(key), "k/sent-draft/%s", waiting_draft);
	CHECK(there(&world, key));
	CHECK(!there(&world, "k/opened/" F_A));
	CHECK(there(&world, "k/opened/" F_B));
	CHECK(!there(&world, "k/opened/" F_GONE));

	/* The first pass notes the mark to a message; it is followed as before. */
	CHECK(moved_there(&world, one));
	error = mb_moved_follow(world.db, one, followed);
	CHECK(error == 0 && strcmp(followed, one_to) == 0);
	CHECK(moved_there(&world, both));
	CHECK(moved_there(&world, named));
	CHECK(moved_there(&world, first));
	CHECK(moved_there(&world, second));
	CHECK(!moved_there(&world, dead));

	error = world_tidy(&world, NOW + DAY);
	CHECK(error == 0);
	CHECK(!moved_there(&world, one));
	CHECK(moved_there(&world, both));
	CHECK(moved_there(&world, named));
	CHECK(moved_there(&world, first));
	CHECK(moved_there(&world, second));
	world_close(&world);
}

/* A draft or a change that cannot be read may point at anything: nothing goes. */
static void
test_unreadable(void)
{
	struct world world;
	struct ol_change change;
	struct dirent *entry;
	DIR *stream;
	char path[TEST_PATH + 512];
	char name[256];
	char key[MB_KEY_ROOM];
	char uuid[37];
	char body[MB_KEY_ROOM];
	int descriptor;
	int error;
	int round;

	/* round 0: a damaged draft; round 1: a damaged change. */
	for (round = 0; round < 2; round++) {
		world_new(&world, "unreadable");
		world_items(&world, F_A, "a", 1, 50);
		world_items(&world, F_A, "a", 400, 400);
		item_key(F_B, "gone", body);
		body_add(&world, body, MB_BODY_THERE, NOW - 30 * DAY);
		body_files(&world, body, 2 * DAY, 10U, 0U);
		(void)snprintf(path, sizeof(path), "{\"v\":1,\"at\":%lld}", (long long)(NOW - 31 * DAY));
		record_put_raw(&world, "k/opened/" F_A, path);
		if (round == 0) {
			draft_add(&world, NULL, NULL, uuid);
			(void)snprintf(path, sizeof(path), "%s/drafts/%s.json", world.directory, uuid);
		} else {
			age_key(F_A, "a", 1, key);
			error = mb_change_read(key, 1, &change);
			CHECK(error == 0);
			error = ol_incoming_put(world.directory, &change, -1, uuid);
			CHECK(error == 0);
			ol_change_clear(&change);
			(void)snprintf(path, sizeof(path), "%s/incoming", world.directory);
			name[0] = '\0';
			stream = opendir(path);
			CHECK(stream != NULL);
			while (stream != NULL && (entry = readdir(stream)) != NULL) {
				if (strstr(entry->d_name, ".json") != NULL)
					(void)snprintf(name, sizeof(name), "%s", entry->d_name);
			}
			(void)closedir(stream);
			CHECK(name[0] != '\0');
			(void)snprintf(path, sizeof(path), "%s/incoming/%s", world.directory, name);
		}
		descriptor = open(path, O_WRONLY | O_TRUNC);
		CHECK(descriptor >= 0);
		CHECK(write(descriptor, "{{", 2U) == 2);
		(void)close(descriptor);

		error = world_tidy(&world, NOW);
		CHECK(error == 0);
		CHECK(age_there(&world, F_A, "a", 400));
		CHECK(body_there(&world, body) && file_there(&world, body, MB_BODY_WHOLE));
		CHECK(!there(&world, "k/opened/" F_A));
		CHECK(there(&world, "k/tidied"));
		world_close(&world);
	}
}

/* The window puts a change and stores a draft after the messages to go are chosen. */
static void
hook_race_messages(
	const char *point)
{
	struct ol_change change;
	char key[MB_KEY_ROOM];
	char uuid[37];
	int error;

	if (strcmp(point, "chosen") != 0 || test_done_once != 0)
		return;
	test_done_once = 1;
	age_key(F_A, "a", 401, key);
	error = mb_change_read(key, 1, &change);
	CHECK(error == 0);
	error = ol_incoming_put(test_world->directory, &change, -1, uuid);
	CHECK(error == 0);
	ol_change_clear(&change);
	age_key(F_A, "a", 402, key);
	draft_add(test_world, key, NULL, NULL);
}

/* A change nobody can read appears after the messages to go are chosen. */
static void
hook_race_unreadable(
	const char *point)
{
	struct ol_change change;
	char key[MB_KEY_ROOM];
	char uuid[37];
	int differs;
	int error;

	differs = strcmp(point, "chosen");
	if (differs != 0 || test_done_once != 0)
		return;
	test_done_once = 1;
	age_key(F_A, "a", 1, key);
	error = mb_change_read(key, 1, &change);
	CHECK(error == 0);
	error = ol_incoming_put(test_world->directory, &change, -1, uuid);
	CHECK(error == 0);
	ol_change_clear(&change);
	incoming_damage(uuid);
}

/* Spoils the file of a change that waits in incoming/. */
static void
incoming_damage(
	const char *uuid)
{
	struct dirent *entry;
	DIR *stream;
	char path[TEST_PATH + 512];
	const char *json;
	const char *named;
	int descriptor;

	(void)snprintf(path, sizeof(path), "%s/incoming", test_world->directory);
	stream = opendir(path);
	CHECK(stream != NULL);
	if (stream == NULL)
		return;
	for (;;) {
		entry = readdir(stream);
		CHECK(entry != NULL);
		if (entry == NULL)
			break;
		named = strstr(entry->d_name, uuid);
		json = strstr(entry->d_name, ".json");
		if (named == NULL || json == NULL)
			continue;
		(void)snprintf(path, sizeof(path), "%s/incoming/%s", test_world->directory, entry->d_name);
		descriptor = open(path, O_WRONLY | O_TRUNC);
		CHECK(descriptor >= 0);
		CHECK(write(descriptor, "{{", 2U) == 2);
		(void)close(descriptor);
		break;
	}
	(void)closedir(stream);
}

/* The thread of bodies asks for one after the bodies to go are chosen. */
static void
hook_race_bodies(
	const char *point)
{
	char key[MB_KEY_ROOM];
	int differs;

	/* Records and files of bodies go only while the thread is held off. */
	differs = strcmp(point, "before_unlink");
	if (differs == 0)
		CHECK(test_held == 1);
	if (strcmp(point, "bodies_chosen") != 0 || test_done_once != 0)
		return;
	test_done_once = 1;
	CHECK(test_held == 0);
	item_key(F_B, "asked-late", key);
	body_add(test_world, key, MB_BODY_ASKED, NOW);
}

/* What changes while a pass runs stays. */
static void
test_races(void)
{
	struct world world;
	char late[MB_KEY_ROOM];
	char gone[MB_KEY_ROOM];
	int error;

	world_new(&world, "race-messages");
	world_items(&world, F_A, "a", 1, 50);
	world_items(&world, F_A, "a", 401, 403);
	test_world = &world;
	test_done_once = 0;
	test_hook = hook_race_messages;
	error = world_tidy(&world, NOW);
	test_hook = NULL;
	CHECK(error == 0);
	CHECK(test_done_once == 1);
	CHECK(age_there(&world, F_A, "a", 401));
	CHECK(age_there(&world, F_A, "a", 402));
	CHECK(!age_there(&world, F_A, "a", 403));
	world_close(&world);

	world_new(&world, "race-unreadable");
	world_items(&world, F_A, "a", 1, 50);
	world_items(&world, F_A, "a", 401, 403);
	test_world = &world;
	test_done_once = 0;
	test_hook = hook_race_unreadable;
	error = world_tidy(&world, NOW);
	test_hook = NULL;
	CHECK(error == 0);
	CHECK(test_done_once == 1);
	CHECK(age_there(&world, F_A, "a", 401));
	CHECK(age_there(&world, F_A, "a", 402));
	CHECK(age_there(&world, F_A, "a", 403));
	world_close(&world);

	world_new(&world, "race-bodies");
	world_items(&world, F_A, "a", 1, 50);
	item_key(F_B, "asked-late", late);
	item_key(F_B, "gone", gone);
	body_add(&world, late, MB_BODY_THERE, NOW - 30 * DAY);
	body_files(&world, late, 2 * DAY, 10U, 0U);
	body_add(&world, gone, MB_BODY_THERE, NOW - 30 * DAY);
	body_files(&world, gone, 2 * DAY, 10U, 0U);
	test_world = &world;
	test_done_once = 0;
	test_holds = 0;
	test_hook = hook_race_bodies;
	error = world_tidy(&world, NOW);
	test_hook = NULL;
	CHECK(error == 0);
	CHECK(test_done_once == 1);
	CHECK(test_holds > 0);
	CHECK(body_there(&world, late) && file_there(&world, late, MB_BODY_WHOLE));
	CHECK(!body_there(&world, gone) && !file_there(&world, gone, MB_BODY_WHOLE));
	world_close(&world);
}

/* Ends the process at the chosen point, as a loss of power would. */
static void
hook_stop(
	const char *point)
{
	(void)point;
	test_points++;
	if (test_points == test_stop_at)
		_exit(3);
}

/* An account with something of every kind to remove, and some to keep. */
static void
stop_world(
	struct world *world)
{
	char key[MB_KEY_ROOM];
	char old[MB_KEY_ROOM];
	char orphan[TEST_PATH + 128];
	static const char digest[] = "cd00000000000000000000000000000000000000000000000000000000000000";

	world_new(world, "stop");
	world_items(world, F_A, "a", 1, 50);
	world_items(world, F_A, "a", 200, 1300);
	age_key(F_A, "a", 300, key);
	change_read_add(world, key, NULL);
	item_key(F_B, "gone", old);
	body_add(world, old, MB_BODY_THERE, NOW - 30 * DAY);
	body_files(world, old, 2 * DAY, 10U, 10U);
	body_add(world, key, MB_BODY_THERE, NOW - 30 * DAY);
	body_files(world, key, 2 * DAY, 10U, 0U);
	(void)snprintf(orphan, sizeof(orphan), "%s/body/cd", world->directory);
	(void)mkdir(orphan, 0700);
	(void)snprintf(orphan, sizeof(orphan), "%s/body/cd/%s.eml", world->directory, digest);
	file_make(orphan, 5U, 2 * DAY);
	item_key(F_E, "stale", old);
	item_key(F_E, "stale-to", key);
	moved_add(world, old, key);
	record_put_raw(world, "k/opened/" F_GONE, "{\"v\":1,\"at\":1}");
}

/* After a stopped pass and the one that follows it: what is there. */
static void
stop_check(
	struct world *world,
	const char *waiting_key)
{
	char gone[MB_KEY_ROOM];
	struct ol_change change;
	int error;

	item_key(F_B, "gone", gone);
	CHECK(ol_db_count(world->db, "i/") == 51U);
	CHECK(there(world, waiting_key));
	CHECK(body_there(world, waiting_key) && file_there(world, waiting_key, MB_BODY_WHOLE));
	CHECK(!body_there(world, gone));
	CHECK(!file_there(world, gone, MB_BODY_WHOLE) && !file_there(world, gone, MB_BODY_WORDS));
	CHECK(!there(world, "k/opened/" F_GONE));

	/* The change still waits and can be sent. */
	memset(&change, 0, sizeof(change));
	error = ol_queue_next(world->queue, NULL, 0U, &change);
	CHECK(error == 0);
	CHECK(change.object != NULL && strcmp(change.object, waiting_key) == 0);
	ol_change_clear(&change);
}

/* Stopped at each step, the table is right and the next pass ends the work. */
static void
test_stop(void)
{
	struct world world;
	char waiting[MB_KEY_ROOM];
	int error;
	int status;
	int stop;
	int stopped;
	pid_t child;

	age_key(F_A, "a", 300, waiting);
	stopped = 0;
	for (stop = 1; stop < 200; stop++) {
		stop_world(&world);
		world_close(&world);
		child = fork();
		if (child < 0)
			exit(2);
		if (child == 0) {
			failures = 0;
			world_open(&world);
			test_points = 0;
			test_stop_at = stop;
			test_hook = hook_stop;
			(void)world_tidy(&world, NOW);
			_exit(failures != 0 ? 1 : 0);
		}
		if (waitpid(child, &status, 0) != child)
			exit(2);
		CHECK(WIFEXITED(status) && (WEXITSTATUS(status) == 0 || WEXITSTATUS(status) == 3));

		/* The next pass, a day later, and the one after it. */
		world_open(&world);
		CHECK(there(&world, waiting));
		error = world_tidy(&world, NOW + DAY);
		CHECK(error == 0);
		error = world_tidy(&world, NOW + 2 * DAY);
		CHECK(error == 0);
		stop_check(&world, waiting);
		world_close(&world);
		if (WEXITSTATUS(status) != 3)
			break;
		stopped++;
	}

	/* Messages in three commits, then the others: many places to stop at. */
	CHECK(stopped >= 8);
	printf("mail-tidy: stopped at %d points\n", stopped);
}

/* A disk that takes no more writes: the table stays right. */
static void
test_full(void)
{
	struct world world;
	char waiting[MB_KEY_ROOM];
	int error;
	int first;
	int writes;
	int failed;

	age_key(F_A, "a", 300, waiting);
	failed = 0;
	for (writes = 0; writes < 64; writes++) {
		stop_world(&world);
		world_flush(&world);
		test_writes_left = writes;
		first = mail_tidy(world.db, world.queue, world.directory, NULL, NOW, NULL);
		test_writes_left = -1;
		CHECK(test_held == 0);
		CHECK(first == 0 || first == ENOSPC || first == EIO);
		if (first != 0)
			failed++;
		world_close(&world);
		world_open(&world);
		CHECK(there(&world, waiting));
		error = world_tidy(&world, NOW + 2 * DAY);
		CHECK(error == 0);
		error = world_tidy(&world, NOW + 3 * DAY);
		CHECK(error == 0);
		stop_check(&world, waiting);
		world_close(&world);
		if (failed != 0 && first == 0)
			break;
	}
	CHECK(failed > 0);
	printf("mail-tidy: %d passes met a full disk\n", failed);
}

/* The time of a pass over 50,000 messages, told only. */
static void
test_large(void)
{
	struct world world;
	struct timespec before;
	struct timespec after;
	char stream[MB_STREAM_ROOM];
	char id[32];
	double seconds;
	int folder;
	int at;
	int error;

	world_new(&world, "large");
	for (folder = 0; folder < 10; folder++) {
		(void)snprintf(stream, sizeof(stream), "%016x", folder + 1);
		for (at = 0; at < 5000; at++) {
			(void)snprintf(id, sizeof(id), "m%05d", at);
			world_item(&world, stream, id, NOW - (int64_t)(at % 400) * DAY, 'L');
		}
	}
	world_flush(&world);
	(void)clock_gettime(CLOCK_MONOTONIC, &before);
	error = world_tidy(&world, NOW);
	(void)clock_gettime(CLOCK_MONOTONIC, &after);
	CHECK(error == 0);
	seconds = (double)(after.tv_sec - before.tv_sec) + (double)(after.tv_nsec - before.tv_nsec) / 1e9;

	/* Ages 0 to 180 days stay: 181 of each 400, and 12 full rounds with 200 left over in each folder. */
	CHECK(ol_db_count(world.db, "i/") == 23530U);
	printf("mail-tidy: 50000 messages in %.2f s\n", seconds);
	world_close(&world);
}
