/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The daily removal of what an account no longer needs (tidy.h).
 *
 * The account's own thread runs it at the end of a good round, so no sync and
 * no change of the queue runs beside it.  Two others do.  The thread of
 * bodies is held off each body while it is looked at again and removed.
 * Mail's window may put a change into incoming/ or store a draft at any
 * moment, so what it points at is gathered again right before each commit.
 * A change or a draft that cannot be read may point at anything: then no
 * message, body or mark goes that day.
 *
 * A record goes before its file, in commits of at most TIDY_BATCH, so that
 * stopping at any point leaves a table that is right and the rest is done the
 * next time.
 */

#include "userland/desktop/mailsync/tidy.h"

#include "userland/desktop/libonline/json.h"
#include "userland/desktop/libonline/sync.h"
#include "userland/desktop/libonline/tls.h"
#include "userland/desktop/mailsync/draft.h"
#include "userland/desktop/mailsync/mailbox.h"
#include "userland/desktop/mailsync/stage.h"
#include "userland/desktop/mailsync/waiting.h"

#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <syslog.h>
#include <unistd.h>

/* The records this file reads and writes, and their versions. */
#define TIDY_DONE_KEY		"k/tidied"
#define TIDY_DONE_VERSION	1
#define TIDY_MOVED_PREFIX	"k/moved/"
#define TIDY_BODY_PREFIX	"k/body/"
#define TIDY_FOUND_PREFIX	"k/found/"
#define TIDY_SENT_DRAFT_PREFIX	"k/sent-draft/"
#define TIDY_SEND_PREFIX	"k/send/"
#define TIDY_OPENED_PREFIX	"k/opened/"
#define TIDY_FOLDER_PREFIX	"k/folder/"
#define TIDY_MARK_VERSION	1

/* How often a pass runs, and how old the things that go are, in seconds. */
#define TIDY_DAY_S		(24LL * 3600LL)
#define TIDY_BODY_S		(7LL * TIDY_DAY_S)
#define TIDY_SENT_DRAFT_S	(30LL * TIDY_DAY_S)
#define TIDY_OPENED_S		(30LL * TIDY_DAY_S)

/* The most things one commit removes. */
#define TIDY_BATCH		500U

/* The most marks of moves followed from one key. */
#define TIDY_MARK_STEPS		64U

/* Room of a path below the account's directory, and the letters of a digest. */
#define TIDY_PATH_ROOM		1024U
#define TIDY_DIGEST		64U

/* A test stops or meets the pass at these points. */
#ifdef MAIL_TIDY_TEST_HOOKS
#define TIDY_POINT(point)	mail_tidy_test_point(point)
#else
#define TIDY_POINT(point)	((void)0)
#endif

/* A set of texts: added in any order, sorted when first asked. */
struct tidy_set {
	char **texts;
	size_t count;
	size_t room;
	int sorted;
};

/* What waits or is being written points at, gathered at one moment. */
struct tidy_held {
	struct tidy_set keys;		/* messages, under every key they have had */
	struct tidy_set drafts;		/* uuids of drafts whose sent mark stays */
	struct tidy_set sends;		/* uuids of changes whose send record stays */
	int unreadable;			/* a change or a draft could not be read */
};

/* One message's record that may go. */
struct tidy_message {
	size_t key;			/* where its key starts in the text */
	int64_t date;
	uint32_t stream;		/* the number of its folder, from 0 */
	unsigned char newest;		/* one of the newest of its folder */
	unsigned char out;		/* to be removed */
};

/* The messages of an account, with their keys joined into one text. */
struct tidy_messages {
	struct tidy_message *items;
	size_t count;
	size_t room;
	char *text;
	size_t used;
	size_t size;
	size_t unreadable;		/* records that cannot be read: kept */
	uint32_t streams;
	char stream[MB_STREAM_ROOM];	/* of the last one added */
};

/* A batch of the smaller records, committed as it fills. */
struct tidy_batch {
	struct ol_batch *batch;
	size_t count;
};

/* One mark of a move. */
struct tidy_mark {
	char from[MB_KEY_ROOM];
	char to[MB_KEY_ROOM];
	int seen;			/* found served the time before */
	int keep;
	int gone;			/* no record anywhere along the way it leads */
};

/* What one pass works with. */
struct tidy {
	struct ol_db *db;
	struct ol_queue *queue;
	const char *directory;
	struct mail_fetch *fetch;
	struct ol_cancel *cancel;
	int64_t now;
	struct tidy_held held;
	struct tidy_set found;		/* keys of the results of searches */
	struct tidy_set removed;	/* messages whose records went in this pass */
};

/* What ol_incoming_each is given. */
struct tidy_incoming {
	struct ol_db *db;
	struct tidy_held *held;
	int error;
};

static int tidy_due(struct ol_db *db, int64_t now, int *due);
static int tidy_mark_done(struct ol_db *db, int64_t now);
static int tidy_work(struct tidy *tidy);
static int tidy_cancelled(const struct tidy *tidy);
static int held_collect(struct tidy *tidy, struct tidy_held *held);
static int held_again(struct tidy *tidy);
static int held_change(struct ol_db *db, struct tidy_held *held, const struct ol_change *change);
static int held_incoming(void *context, const struct ol_change *change);
static int held_drafts(struct tidy *tidy, struct tidy_held *held);
static int held_key(struct ol_db *db, struct tidy_held *held, const char *key);
static void held_clear(struct tidy_held *held);
static int found_collect(struct tidy *tidy);
static int mark_read(struct ol_db *db, const char *key, char to[MB_KEY_ROOM], int *seen);
static int item_there(struct ol_db *db, const char *key, int *there);
static int messages_collect(struct tidy *tidy, struct tidy_messages *messages);
static int messages_add(struct tidy_messages *messages, const char *stream, const char *key, int64_t date);
static int messages_clock_ahead(const struct tidy *tidy, const struct tidy_messages *messages);
static int messages_choose(struct tidy *tidy, struct tidy_messages *messages);
static int message_folder_order(const void *left, const void *right);
static int message_age_order(const void *left, const void *right);
static int messages_remove(struct tidy *tidy, struct tidy_messages *messages);
static void messages_free(struct tidy_messages *messages);
static int bodies_remove(struct tidy *tidy);
static int bodies_candidates(struct tidy *tidy, struct tidy_set *keys);
static int body_goes(struct tidy *tidy, const char *key, int64_t serial, int *goes);
static int bodies_remove_some(struct tidy *tidy, const struct tidy_set *keys, size_t from, size_t to);
static void body_unlink(const struct tidy *tidy, const char *key, uint64_t *freed);
static int files_remove(struct tidy *tidy);
static int files_digests(struct tidy *tidy, struct tidy_set *digests);
static int digest_add(const struct tidy *tidy, struct tidy_set *digests, const char *key);
static int files_collect(struct tidy *tidy, struct tidy_set *digests, struct tidy_set *paths);
static int files_part(struct tidy *tidy, const char *part, struct tidy_set *digests, struct tidy_set *paths);
static int file_stale(const struct tidy *tidy, const char *path, uint64_t *size);
static void files_unlink(struct tidy *tidy, const struct tidy_set *paths);
static int moved_remove(struct tidy *tidy);
static int moved_collect(struct tidy *tidy, struct tidy_mark **marks, size_t *count);
static int moved_keep(struct tidy *tidy, struct tidy_mark *marks, size_t count);
static int moved_gone(struct tidy *tidy, struct tidy_mark *marks, size_t count);
static struct tidy_mark *moved_find(struct tidy_mark *marks, size_t count, const char *from);
static int moved_order(const void *left, const void *right);
static int moved_write(struct tidy *tidy, struct tidy_batch *batch, const struct tidy_mark *mark);
static int sent_drafts_remove(struct tidy *tidy);
static int sends_remove(struct tidy *tidy);
static int opened_remove(struct tidy *tidy);
static int record_number(struct ol_db *db, const char *key, const char *name, int64_t *number);
static int batch_delete(struct tidy *tidy, struct tidy_batch *batch, const char *key);
static int batch_put(struct tidy *tidy, struct tidy_batch *batch, const char *key, const void *value, size_t length);
static int batch_commit(struct tidy *tidy, struct tidy_batch *batch);
static void batch_free(struct tidy_batch *batch);
static int set_add(struct tidy_set *set, const char *text);
static int set_has(struct tidy_set *set, const char *text);
static void set_free(struct tidy_set *set);
static int set_order(const void *left, const void *right);

/*
 * Takes away what the account no longer needs, once a day.
 *
 * A pass that fails is logged and left for the next day; one stopped by
 * cancel is taken up again after the next round.  The caller's round is not
 * changed by either.
 */
int
mail_tidy(
	struct ol_db *db,
	struct ol_queue *queue,
	const char *directory,
	struct mail_fetch *fetch,
	int64_t now,
	struct ol_cancel *cancel)
{
	struct tidy tidy;
	int due;
	int marked;
	int error;

	/* Refuses a missing part. */
	if (db == NULL || queue == NULL || directory == NULL)
		return EINVAL;

	/* Once a day is enough. */
	error = tidy_due(db, now, &due);
	if (error != 0)
		return error;
	if (due == 0)
		return 0;

	memset(&tidy, 0, sizeof(tidy));
	tidy.db = db;
	tidy.queue = queue;
	tidy.directory = directory;
	tidy.fetch = fetch;
	tidy.now = now;
	tidy.cancel = cancel;

	/* The steps, each looking first at what the window has put. */
	error = tidy_work(&tidy);
	held_clear(&tidy.held);
	set_free(&tidy.found);
	set_free(&tidy.removed);

	/* A stopped pass goes on after the next round. */
	if (error == ECANCELED)
		return 0;

	/* A failed one waits a day too, so that it does not fail every round. */
	marked = tidy_mark_done(db, now);
	if (error != 0) {
		syslog(LOG_WARNING, "mail tidy: failed, errno=%d", error);
		return error;
	}
	if (marked != 0)
		return marked;

	/* Succeeded: done until tomorrow. */
	return 0;
}

/* 1 in due: the last pass is a day old, or its time is not to be believed. */
static int
tidy_due(
	struct ol_db *db,
	int64_t now,
	int *due)
{
	int64_t at;
	int error;

	/* No record, or one that cannot be read, is a pass never made. */
	*due = 1;
	error = record_number(db, TIDY_DONE_KEY, "at", &at);
	if (error == ENOENT || error == EINVAL)
		return 0;
	if (error != 0)
		return error;

	/* A time from the future is a clock set back: no day is waited for it. */
	if (at > now)
		return 0;
	if (now - at >= TIDY_DAY_S)
		return 0;

	/* Succeeded: not yet. */
	*due = 0;
	return 0;
}

/* Records when the pass was made. */
static int
tidy_mark_done(
	struct ol_db *db,
	int64_t now)
{
	struct ol_batch *batch;
	char value[64];
	int length;
	int error;

	length = snprintf(value, sizeof(value), "{\"v\":%d,\"at\":%lld}", TIDY_DONE_VERSION, (long long)now);
	batch = NULL;
	error = ol_batch_new(&batch);
	if (error != 0)
		return error;
	error = ol_batch_put(batch, TIDY_DONE_KEY, value, (size_t)length);
	if (error == 0)
		error = ol_db_commit(db, batch);
	ol_batch_free(batch);
	if (error != 0)
		return error;

	/* Succeeded: the next pass is a day later. */
	return 0;
}

/* Runs the steps of a pass in their order. */
static int
tidy_work(
	struct tidy *tidy)
{
	struct tidy_messages messages;
	int ahead;
	int error;

	/* The messages, and whether the clock can be believed. */
	memset(&messages, 0, sizeof(messages));
	error = messages_collect(tidy, &messages);
	if (error != 0) {
		messages_free(&messages);
		return error;
	}
	ahead = messages_clock_ahead(tidy, &messages);
	if (ahead != 0) {
		messages_free(&messages);
		return 0;
	}

	/* What is pointed at; with something unreadable, only the times of folders go. */
	error = held_collect(tidy, &tidy->held);
	if (error == 0)
		error = found_collect(tidy);
	if (error == 0 && tidy->held.unreadable != 0)
		syslog(LOG_INFO, "mail tidy: a change or a draft cannot be read, mail is kept");

	/* The old messages. */
	if (error == 0 && tidy->held.unreadable == 0)
		error = messages_choose(tidy, &messages);
	if (error == 0 && tidy->held.unreadable == 0)
		error = messages_remove(tidy, &messages);
	messages_free(&messages);

	/* Their bodies, the files left and the marks, as what is pointed at is now. */
	if (error == 0)
		error = held_again(tidy);
	if (error == 0 && tidy->held.unreadable == 0)
		error = bodies_remove(tidy);
	if (error == 0 && tidy->held.unreadable == 0)
		error = files_remove(tidy);
	if (error == 0)
		error = held_again(tidy);
	if (error == 0 && tidy->held.unreadable == 0)
		error = moved_remove(tidy);
	if (error == 0 && tidy->held.unreadable == 0)
		error = sent_drafts_remove(tidy);
	if (error == 0 && tidy->held.unreadable == 0)
		error = sends_remove(tidy);
	if (error == 0)
		error = opened_remove(tidy);
	if (error != 0)
		return error;

	/* Succeeded: all that could go has gone. */
	return 0;
}

/* 1: the account's thread is asked to stop. */
static int
tidy_cancelled(
	const struct tidy *tidy)
{
	int cancelled;

	cancelled = ol_cancel_is_set(tidy->cancel);
	if (cancelled != 0)
		return 1;

	/* Succeeded: go on. */
	return 0;
}

/* Gathers what the changes that wait and the drafts point at. */
static int
held_collect(
	struct tidy *tidy,
	struct tidy_held *held)
{
	struct tidy_incoming incoming;
	struct ol_change change;
	uint64_t after;
	int error;

	memset(held, 0, sizeof(*held));

	/*
	 * What the window has put is taken into the queue first, where a change
	 * that cannot be read is told from none; ol_incoming_each passes over it.
	 */
	error = ol_queue_take(tidy->queue, NULL);
	if (error != 0)
		return error;

	/* The changes of the queue, in their order. */
	after = 0U;
	for (;;) {
		error = ol_queue_next(tidy->queue, NULL, after, &change);
		if (error == ENOENT)
			break;
		if (error != 0)
			return error;
		after = change.seq;
		error = held_change(tidy->db, held, &change);
		ol_change_clear(&change);
		if (error != 0)
			return error;
	}

	/* Those the window has put since. */
	incoming.db = tidy->db;
	incoming.held = held;
	incoming.error = 0;
	error = ol_incoming_each(tidy->directory, held_incoming, &incoming);
	if (incoming.error != 0)
		return incoming.error;
	if (error != 0)
		return error;

	/* The drafts. */
	error = held_drafts(tidy, held);
	if (error != 0)
		return error;

	/* Succeeded: what is pointed at now. */
	return 0;
}

/* Gathers again, in place of what was gathered before. */
static int
held_again(
	struct tidy *tidy)
{
	struct tidy_held fresh;
	int unreadable;
	int error;

	error = held_collect(tidy, &fresh);
	if (error != 0) {
		held_clear(&fresh);
		return error;
	}

	/* What could not be read once stays so for the pass. */
	unreadable = tidy->held.unreadable;
	held_clear(&tidy->held);
	tidy->held = fresh;
	if (unreadable != 0)
		tidy->held.unreadable = 1;

	/* Succeeded: the newest look. */
	return 0;
}

/* Holds what one change points at. */
static int
held_change(
	struct ol_db *db,
	struct tidy_held *held,
	const struct ol_change *change)
{
	const char *reply;
	const char *draft;
	char *now_object;
	int error;

	/* The queue gives a change it cannot read with no object. */
	if (change->object == NULL || change->object[0] == '\0') {
		held->unreadable = 1;
		return 0;
	}

	/* Its own send record, and the message it changes, under each name it has. */
	error = set_add(&held->sends, change->uuid);
	if (error != 0)
		return error;
	error = held_key(db, held, change->object);
	if (error != 0)
		return error;
	now_object = ol_queue_resolve_object(db, change->object);
	if (now_object == NULL)
		return ENOMEM;
	error = held_key(db, held, now_object);
	free(now_object);
	if (error != 0)
		return error;

	/* A message to send points at the one it answers and at its draft. */
	reply = NULL;
	draft = NULL;
	if (change->patch != NULL && change->patch->type == MJ_OBJECT) {
		reply = ol_json_text(change->patch, "reply");
		draft = ol_json_text(change->patch, "draft");
	}
	if (reply != NULL) {
		error = held_key(db, held, reply);
		if (error != 0)
			return error;
	}
	if (draft != NULL) {
		error = set_add(&held->drafts, draft);
		if (error != 0)
			return error;
	}

	/* Succeeded: held. */
	return 0;
}

/* Holds what a change in incoming/ points at. */
static int
held_incoming(
	void *context,
	const struct ol_change *change)
{
	struct tidy_incoming *incoming;
	int error;

	incoming = context;
	error = held_change(incoming->db, incoming->held, change);
	if (error != 0) {
		incoming->error = error;
		return 1;
	}

	/* Succeeded: the next one. */
	return 0;
}

/* Holds what the drafts point at. */
static int
held_drafts(
	struct tidy *tidy,
	struct tidy_held *held)
{
	struct mb_draft *drafts;
	const struct mb_draft *draft;
	size_t count;
	size_t damaged;
	size_t at;
	int error;

	drafts = NULL;
	count = 0U;
	damaged = 0U;
	error = mb_drafts_read(tidy->directory, &drafts, &count, &damaged);
	if (error != 0)
		return error;
	if (damaged != 0U)
		held->unreadable = 1;

	/* The message each answers, and the sends it was or may have been in. */
	for (at = 0U; at < count && error == 0; at++) {
		draft = &drafts[at];
		error = set_add(&held->drafts, draft->uuid);
		if (error == 0 && draft->reply_key != NULL)
			error = held_key(tidy->db, held, draft->reply_key);
		if (error == 0 && draft->from_change[0] != '\0')
			error = set_add(&held->sends, draft->from_change);
		if (error == 0 && draft->send_uuid[0] != '\0')
			error = set_add(&held->sends, draft->send_uuid);
		if (error == 0 && draft->send_draft[0] != '\0')
			error = set_add(&held->drafts, draft->send_draft);
	}
	mb_drafts_free(drafts, count);
	if (error != 0)
		return error;

	/* Succeeded: held. */
	return 0;
}

/* Holds a message's key and every key its marks of moves lead to. */
static int
held_key(
	struct ol_db *db,
	struct tidy_held *held,
	const char *key)
{
	char now[MB_KEY_ROOM];
	char next[MB_KEY_ROOM];
	size_t length;
	unsigned step;
	int differs;
	int seen;
	int error;

	/* Only a message's key is held. */
	length = strlen(key);
	differs = strncmp(key, "i/", 2U);
	if (differs != 0 || length >= sizeof(now))
		return 0;
	error = set_add(&held->keys, key);
	if (error != 0)
		return error;

	/* Each step of the way it went, whether the message is still there or not. */
	memcpy(now, key, length + 1U);
	for (step = 0U; step < TIDY_MARK_STEPS; step++) {
		error = mark_read(db, now, next, &seen);
		if (error == ENOENT || error == EINVAL)
			break;
		if (error != 0)
			return error;
		error = set_add(&held->keys, next);
		if (error != 0)
			return error;
		length = strlen(next);
		memcpy(now, next, length + 1U);
	}

	/* Succeeded: held. */
	return 0;
}

/* Releases what was gathered. */
static void
held_clear(
	struct tidy_held *held)
{
	set_free(&held->keys);
	set_free(&held->drafts);
	set_free(&held->sends);
	held->unreadable = 0;
}

/* Gathers the keys of the results of searches, with those they moved to. */
static int
found_collect(
	struct tidy *tidy)
{
	char key[OL_DB_KEY_MAX + 1U];
	char previous[OL_DB_KEY_MAX + 1U];
	char now[MB_KEY_ROOM];
	const char *after;
	const char *slash;
	int error;

	after = NULL;
	for (;;) {
		error = ol_db_next(tidy->db, TIDY_FOUND_PREFIX, after, key, sizeof(key));
		if (error == ENOENT)
			break;
		if (error != 0)
			return error;
		(void)snprintf(previous, sizeof(previous), "%s", key);
		after = previous;

		/* k/found/<serial>/<key>. */
		slash = strchr(key + strlen(TIDY_FOUND_PREFIX), '/');
		if (slash == NULL)
			continue;
		error = set_add(&tidy->found, slash + 1);
		if (error != 0)
			return error;
		error = mb_moved_follow(tidy->db, slash + 1, now);
		if (error == EINVAL)
			continue;
		if (error != 0)
			return error;
		error = set_add(&tidy->found, now);
		if (error != 0)
			return error;
	}

	/* Succeeded: their keys. */
	return 0;
}

/* Reads the mark of a move from key: where to, and whether it was found served before. */
static int
mark_read(
	struct ol_db *db,
	const char *key,
	char to[MB_KEY_ROOM],
	int *seen)
{
	char mark[sizeof(TIDY_MOVED_PREFIX) + MB_KEY_ROOM];
	struct mj_value *root;
	const char *target;
	void *value;
	size_t length;
	int64_t version;
	int64_t number;
	int differs;
	int error;

	*seen = 0;
	to[0] = '\0';
	(void)snprintf(mark, sizeof(mark), TIDY_MOVED_PREFIX "%s", key);
	value = NULL;
	length = 0U;
	error = ol_db_get(db, mark, &value, &length);
	if (error != 0)
		return error;
	root = NULL;
	error = ol_json_parse(value, length, &root);
	free(value);
	if (error == ENOMEM)
		return error;
	if (error != 0)
		return EINVAL;

	/* The same shape as waiting.c reads: a version and a message's key. */
	version = 0;
	error = ol_json_integer(root, "v", &version);
	target = NULL;
	if (error == 0 && version == TIDY_MARK_VERSION)
		target = ol_json_text(root, "to");
	differs = 1;
	if (target != NULL)
		differs = strncmp(target, "i/", 2U);
	length = 0U;
	if (differs == 0)
		length = strlen(target);
	if (differs != 0 || length >= MB_KEY_ROOM) {
		mj_free(root);
		return EINVAL;
	}
	memcpy(to, target, length + 1U);
	number = 0;
	error = ol_json_integer(root, "seen", &number);
	if (error == 0 && number == 1)
		*seen = 1;
	mj_free(root);

	/* Succeeded: the mark. */
	return 0;
}

/* 1 in there: the table has a record under the key, live or waiting. */
static int
item_there(
	struct ol_db *db,
	const char *key,
	int *there)
{
	void *value;
	size_t length;
	int gone;
	int error;

	*there = 1;
	value = NULL;
	length = 0U;
	gone = 0;
	error = ol_item_get(db, key, &value, &length, &gone);
	if (error == ENOENT) {
		*there = 0;
		return 0;
	}
	if (error != 0)
		return error;
	free(value);

	/* Succeeded: it is there. */
	return 0;
}

/* Gathers the live messages of all folders, with their dates. */
static int
messages_collect(
	struct tidy *tidy,
	struct tidy_messages *messages)
{
	char key[OL_DB_KEY_MAX + 1U];
	char previous[OL_DB_KEY_MAX + 1U];
	char stream[MB_STREAM_ROOM];
	char id[MB_KEY_ROOM];
	struct mb_item item;
	const char *after;
	void *value;
	size_t length;
	size_t looked;
	int cancelled;
	int gone;
	int error;

	after = NULL;
	looked = 0U;
	for (;;) {
		/* The thread may be asked to stop. */
		if (looked % TIDY_BATCH == 0U) {
			cancelled = tidy_cancelled(tidy);
			if (cancelled != 0)
				return ECANCELED;
		}
		looked++;

		error = ol_db_next(tidy->db, "i/", after, key, sizeof(key));
		if (error == ENOENT)
			break;
		if (error != 0)
			return error;
		(void)snprintf(previous, sizeof(previous), "%s", key);
		after = previous;

		/* A key of another shape is left alone. */
		error = mb_key_split(key, stream, id, sizeof(id));
		if (error != 0)
			continue;
		value = NULL;
		length = 0U;
		gone = 0;
		error = ol_item_get(tidy->db, key, &value, &length, &gone);
		if (error == ENOENT)
			continue;
		if (error != 0)
			return error;

		/* One gone at the service waits for its change; the queue removes it. */
		if (gone != 0) {
			free(value);
			continue;
		}

		/* One that cannot be read is kept. */
		mb_item_init(&item);
		error = mb_item_read(value, length, &item);
		free(value);
		if (error == ENOMEM)
			return error;
		if (error != 0) {
			messages->unreadable++;
			continue;
		}
		error = messages_add(messages, stream, key, item.date);
		mb_item_clear(&item);
		if (error != 0)
			return error;
	}

	/* Succeeded: every message. */
	return 0;
}

/* Adds one message; the keys come in order, so a folder's are together. */
static int
messages_add(
	struct tidy_messages *messages,
	const char *stream,
	const char *key,
	int64_t date)
{
	struct tidy_message *items;
	struct tidy_message *entry;
	char *text;
	size_t length;
	size_t room;
	int differs;

	/* Room for the entry and its key. */
	if (messages->count == messages->room) {
		room = messages->room * 2U + 256U;
		items = realloc(messages->items, room * sizeof(*items));
		if (items == NULL)
			return ENOMEM;
		messages->items = items;
		messages->room = room;
	}
	length = strlen(key) + 1U;
	if (messages->used + length > messages->size) {
		room = messages->size * 2U + length + 4096U;
		text = realloc(messages->text, room);
		if (text == NULL)
			return ENOMEM;
		messages->text = text;
		messages->size = room;
	}

	/* A new folder takes the next number. */
	differs = strcmp(messages->stream, stream);
	if (differs != 0) {
		(void)snprintf(messages->stream, sizeof(messages->stream), "%s", stream);
		messages->streams++;
	}

	entry = &messages->items[messages->count];
	memset(entry, 0, sizeof(*entry));
	entry->key = messages->used;
	entry->date = date;
	entry->stream = messages->streams;
	memcpy(messages->text + messages->used, key, length);
	messages->used += length;
	messages->count++;

	/* Succeeded: added. */
	return 0;
}

/*
 * 1: the clock is half a year or more past the newest message, which it could
 * be set wrong by; nothing goes on such a day.  Messages dated later than
 * tomorrow do not count as the newest.
 */
static int
messages_clock_ahead(
	const struct tidy *tidy,
	const struct tidy_messages *messages)
{
	int64_t newest;
	int64_t date;
	size_t at;

	newest = 0;
	for (at = 0U; at < messages->count; at++) {
		date = messages->items[at].date;
		if (date > newest && date <= tidy->now + TIDY_DAY_S)
			newest = date;
	}

	/* No dated message says nothing about the clock. */
	if (newest == 0)
		return 0;
	if (tidy->now - newest >= (int64_t)MAIL_KEEP_DAYS * TIDY_DAY_S)
		return 1;

	/* Succeeded: the clock is believed. */
	return 0;
}

/*
 * Marks what goes: in each folder, past its newest, what is older than
 * MAIL_KEEP_DAYS; then, while the account holds more than MAIL_KEEP_MOST,
 * the oldest past the newest.  What is pointed at stays.
 */
static int
messages_choose(
	struct tidy *tidy,
	struct tidy_messages *messages)
{
	struct tidy_message **candidates;
	struct tidy_message *entry;
	const char *key;
	int64_t boundary;
	size_t count;
	size_t total;
	size_t over;
	size_t rank;
	size_t at;
	uint32_t stream;
	int held;

	if (messages->count == 0U)
		return 0;

	/* Folder by folder, the newest first; a date not known is the oldest. */
	qsort(messages->items, messages->count, sizeof(*messages->items), message_folder_order);
	boundary = tidy->now - (int64_t)MAIL_KEEP_DAYS * TIDY_DAY_S;
	stream = 0U;
	rank = 0U;
	total = messages->count + messages->unreadable;
	for (at = 0U; at < messages->count; at++) {
		entry = &messages->items[at];
		if (entry->stream != stream) {
			stream = entry->stream;
			rank = 0U;
		}
		rank++;
		if (rank <= MAIL_KEEP_NEWEST) {
			entry->newest = 1U;
			continue;
		}
		if (entry->date == 0 || entry->date >= boundary)
			continue;
		key = messages->text + entry->key;
		held = set_has(&tidy->held.keys, key);
		if (held != 0)
			continue;
		entry->out = 1U;
		total--;
	}
	if (total <= MAIL_KEEP_MOST)
		return 0;

	/* Still too many: the oldest of what may go. */
	candidates = calloc(messages->count, sizeof(*candidates));
	if (candidates == NULL)
		return ENOMEM;
	count = 0U;
	for (at = 0U; at < messages->count; at++) {
		entry = &messages->items[at];
		if (entry->out != 0U || entry->newest != 0U)
			continue;
		key = messages->text + entry->key;
		held = set_has(&tidy->held.keys, key);
		if (held != 0)
			continue;
		candidates[count] = entry;
		count++;
	}
	if (count > 1U)
		qsort(candidates, count, sizeof(*candidates), message_age_order);
	over = total - MAIL_KEEP_MOST;
	for (at = 0U; at < count && at < over; at++)
		candidates[at]->out = 1U;
	free(candidates);

	/* Succeeded: what goes is marked. */
	return 0;
}

/* Orders messages by folder, then from the newest. */
static int
message_folder_order(
	const void *left,
	const void *right)
{
	const struct tidy_message *first;
	const struct tidy_message *second;

	first = left;
	second = right;
	if (first->stream != second->stream) {
		if (first->stream < second->stream)
			return -1;
		return 1;
	}
	if (first->date != second->date) {
		if (first->date > second->date)
			return -1;
		return 1;
	}

	/* The same moment: by key, so that the choice is the same each time. */
	if (first->key < second->key)
		return -1;
	if (first->key > second->key)
		return 1;

	return 0;
}

/* Orders pointers to messages from the oldest. */
static int
message_age_order(
	const void *left,
	const void *right)
{
	const struct tidy_message *first;
	const struct tidy_message *second;

	first = *(struct tidy_message *const *)left;
	second = *(struct tidy_message *const *)right;
	if (first->date != second->date) {
		if (first->date < second->date)
			return -1;
		return 1;
	}
	if (first->key < second->key)
		return -1;
	if (first->key > second->key)
		return 1;

	return 0;
}

/*
 * Removes the marked records, a commit at a time, looking again right before
 * each at what the window may have pointed at since.
 */
static int
messages_remove(
	struct tidy *tidy,
	struct tidy_messages *messages)
{
	const char *keys[TIDY_BATCH];
	struct ol_batch *batch;
	size_t count;
	size_t kept;
	size_t at;
	size_t each;
	int cancelled;
	int held;
	int error;

	at = 0U;
	while (at < messages->count) {
		/* The thread may be asked to stop. */
		cancelled = tidy_cancelled(tidy);
		if (cancelled != 0)
			return ECANCELED;

		/* The next marked ones. */
		count = 0U;
		for (; at < messages->count && count < TIDY_BATCH; at++) {
			if (messages->items[at].out == 0U)
				continue;
			keys[count] = messages->text + messages->items[at].key;
			count++;
		}
		if (count == 0U)
			break;

		/* What is pointed at now stays; something unreadable stops it all. */
		TIDY_POINT("chosen");
		error = held_again(tidy);
		if (error != 0)
			return error;
		if (tidy->held.unreadable != 0)
			return 0;

		batch = NULL;
		error = ol_batch_new(&batch);
		if (error != 0)
			return error;
		kept = 0U;
		for (each = 0U; each < count && error == 0; each++) {
			held = set_has(&tidy->held.keys, keys[each]);
			if (held != 0)
				continue;
			error = ol_batch_delete(batch, keys[each]);
			keys[kept] = keys[each];
			kept++;
		}
		if (error == 0 && kept != 0U) {
			TIDY_POINT("before_commit");
			error = ol_db_commit(tidy->db, batch);
			TIDY_POINT("after_commit");
		}
		ol_batch_free(batch);
		if (error != 0)
			return error;

		/* Their bodies are not looked at until another pass. */
		for (each = 0U; each < kept; each++) {
			error = set_add(&tidy->removed, keys[each]);
			if (error != 0)
				return error;
		}
	}

	/* Succeeded: the old messages are gone. */
	return 0;
}

/* Releases the messages gathered. */
static void
messages_free(
	struct tidy_messages *messages)
{
	free(messages->items);
	free(messages->text);
	memset(messages, 0, sizeof(*messages));
}

/*
 * Removes the bodies of messages the table no longer has and no search told,
 * not opened for a week: the record, then the files.
 */
static int
bodies_remove(
	struct tidy *tidy)
{
	struct tidy_set keys;
	size_t from;
	size_t to;
	int cancelled;
	int error;

	memset(&keys, 0, sizeof(keys));
	error = bodies_candidates(tidy, &keys);
	for (from = 0U; from < keys.count && error == 0; from = to) {
		cancelled = tidy_cancelled(tidy);
		if (cancelled != 0) {
			error = ECANCELED;
			break;
		}
		to = from + TIDY_BATCH;
		if (to > keys.count)
			to = keys.count;
		TIDY_POINT("bodies_chosen");
		error = bodies_remove_some(tidy, &keys, from, to);
	}
	set_free(&keys);
	if (error != 0)
		return error;

	/* Succeeded: those bodies are gone. */
	return 0;
}

/* Gathers the keys of the body records that look as if they may go. */
static int
bodies_candidates(
	struct tidy *tidy,
	struct tidy_set *keys)
{
	char mark[OL_DB_KEY_MAX + 1U];
	char previous[OL_DB_KEY_MAX + 1U];
	const char *key;
	const char *after;
	int goes;
	int error;

	after = NULL;
	for (;;) {
		error = ol_db_next(tidy->db, TIDY_BODY_PREFIX, after, mark, sizeof(mark));
		if (error == ENOENT)
			break;
		if (error != 0)
			return error;
		(void)snprintf(previous, sizeof(previous), "%s", mark);
		after = previous;
		key = mark + strlen(TIDY_BODY_PREFIX);

		error = body_goes(tidy, key, -1, &goes);
		if (error != 0)
			return error;
		if (goes == 0)
			continue;
		error = set_add(keys, key);
		if (error != 0)
			return error;
	}

	/* Succeeded: the candidates. */
	return 0;
}

/*
 * 1 in goes: the body of key may be removed.  serial: that of the search now,
 * to look for the key among its results too; -1: not looked for.
 */
static int
body_goes(
	struct tidy *tidy,
	const char *key,
	int64_t serial,
	int *goes)
{
	char found_key[OL_DB_KEY_MAX + 1U];
	char word[33];
	void *value;
	size_t length;
	unsigned state;
	int64_t opened;
	int held;
	int there;
	int error;

	/* Pointed at, removed in this pass or among the results of a search. */
	*goes = 0;
	held = set_has(&tidy->held.keys, key);
	if (held != 0)
		return 0;
	held = set_has(&tidy->removed, key);
	if (held != 0)
		return 0;
	held = set_has(&tidy->found, key);
	if (held != 0)
		return 0;
	if (serial >= 0) {
		error = mb_found_key(serial, key, found_key, sizeof(found_key));
		if (error == EINVAL || error == EMSGSIZE)
			return 0;
		if (error != 0)
			return error;
		value = NULL;
		length = 0U;
		error = ol_db_get(tidy->db, found_key, &value, &length);
		free(value);
		if (error == 0)
			return 0;
		if (error != ENOENT)
			return error;
	}

	/* The table still has its message. */
	error = item_there(tidy->db, key, &there);
	if (error != 0)
		return error;
	if (there != 0)
		return 0;

	/* One being fetched, or one that cannot be read, stays. */
	error = mb_body_state_read(tidy->db, key, &state, word, &opened);
	if (error == EINVAL || error == EMSGSIZE || error == ENOTSUP)
		return 0;
	if (error != 0)
		return error;
	if (state == MB_BODY_ASKED || state == MB_BODY_TEXT || state == MB_BODY_NOT_ASKED)
		return 0;
	if (tidy->now - opened <= TIDY_BODY_S)
		return 0;

	/* Succeeded: it may go. */
	*goes = 1;
	return 0;
}

/* Removes the records and files of keys[from..to), with the thread of bodies held off. */
static int
bodies_remove_some(
	struct tidy *tidy,
	const struct tidy_set *keys,
	size_t from,
	size_t to)
{
	const char *gone[TIDY_BATCH];
	struct mb_found found;
	struct ol_batch *batch;
	uint64_t freed;
	int64_t serial;
	size_t count;
	size_t at;
	int goes;
	int error;

	batch = NULL;
	error = ol_batch_new(&batch);
	if (error != 0)
		return error;
	mail_fetch_bodies_hold(tidy->fetch);

	/* The search as it is now. */
	serial = -1;
	memset(&found, 0, sizeof(found));
	error = mb_found_read(tidy->db, &found);
	if (error == 0 && found.text != NULL)
		serial = found.serial;
	mb_found_clear(&found);
	if (error == EINVAL || error == EMSGSIZE || error == ENOTSUP)
		error = 0;

	/* Each is looked at again: it may have been asked for since. */
	count = 0U;
	for (at = from; at < to && error == 0; at++) {
		error = body_goes(tidy, keys->texts[at], serial, &goes);
		if (error != 0 || goes == 0)
			continue;
		error = mb_body_state_put(batch, keys->texts[at], MB_BODY_NOT_ASKED, NULL, 0);
		gone[count] = keys->texts[at];
		count++;
	}
	if (error == 0 && count != 0U) {
		TIDY_POINT("before_commit");
		error = ol_db_commit(tidy->db, batch);
		TIDY_POINT("after_commit");
	}
	ol_batch_free(batch);

	/* The files go once the records are gone. */
	freed = 0U;
	for (at = 0U; at < count && error == 0; at++) {
		TIDY_POINT("before_unlink");
		body_unlink(tidy, gone[at], &freed);
	}
	mail_fetch_bodies_release(tidy->fetch, freed);
	if (error != 0)
		return error;

	/* Succeeded: these are gone. */
	return 0;
}

/* Removes both files of a body; one that cannot be removed is left. */
static void
body_unlink(
	const struct tidy *tidy,
	const char *key,
	uint64_t *freed)
{
	char path[TIDY_PATH_ROOM];
	struct stat information;
	unsigned what;
	int status;
	int error;

	for (what = MB_BODY_WHOLE; what <= MB_BODY_WORDS; what++) {
		error = mb_body_path(tidy->directory, key, what, path, sizeof(path));
		if (error != 0)
			continue;
		status = lstat(path, &information);
		if (status != 0 || !S_ISREG(information.st_mode))
			continue;
		status = unlink(path);
		if (status == 0)
			*freed += (uint64_t)information.st_size;
	}
}

/*
 * Removes the files under body/ no record names, and the half-written ones,
 * once they are a day old.
 */
static int
files_remove(
	struct tidy *tidy)
{
	struct tidy_set digests;
	struct tidy_set paths;
	int error;

	memset(&digests, 0, sizeof(digests));
	memset(&paths, 0, sizeof(paths));
	error = files_digests(tidy, &digests);
	if (error == 0)
		error = files_collect(tidy, &digests, &paths);
	if (error == 0) {
		TIDY_POINT("files_chosen");
		files_unlink(tidy, &paths);
	}
	set_free(&digests);
	set_free(&paths);
	if (error != 0)
		return error;

	/* Succeeded: the files left behind are gone. */
	return 0;
}

/* Gathers the names of the files that are spoken for. */
static int
files_digests(
	struct tidy *tidy,
	struct tidy_set *digests)
{
	char mark[OL_DB_KEY_MAX + 1U];
	char previous[OL_DB_KEY_MAX + 1U];
	const char *after;
	size_t at;
	int error;

	/* Every body with a record. */
	after = NULL;
	for (;;) {
		error = ol_db_next(tidy->db, TIDY_BODY_PREFIX, after, mark, sizeof(mark));
		if (error == ENOENT)
			break;
		if (error != 0)
			return error;
		(void)snprintf(previous, sizeof(previous), "%s", mark);
		after = previous;
		error = digest_add(tidy, digests, mark + strlen(TIDY_BODY_PREFIX));
		if (error != 0)
			return error;
	}

	/* What is pointed at and what a search told, record or none. */
	for (at = 0U; at < tidy->held.keys.count; at++) {
		error = digest_add(tidy, digests, tidy->held.keys.texts[at]);
		if (error != 0)
			return error;
	}
	for (at = 0U; at < tidy->found.count; at++) {
		error = digest_add(tidy, digests, tidy->found.texts[at]);
		if (error != 0)
			return error;
	}

	/* Succeeded: the names. */
	return 0;
}

/* Adds the digest a key's files are named after. */
static int
digest_add(
	const struct tidy *tidy,
	struct tidy_set *digests,
	const char *key)
{
	char path[TIDY_PATH_ROOM];
	char digest[TIDY_DIGEST + 1U];
	const char *slash;
	size_t length;
	int error;

	error = mb_body_path(tidy->directory, key, MB_BODY_WHOLE, path, sizeof(path));
	if (error != 0)
		return error;
	slash = strrchr(path, '/');
	if (slash == NULL)
		return EINVAL;
	length = strlen(slash + 1);
	if (length < TIDY_DIGEST)
		return EINVAL;
	memcpy(digest, slash + 1, TIDY_DIGEST);
	digest[TIDY_DIGEST] = '\0';
	error = set_add(digests, digest);
	if (error != 0)
		return error;

	/* Succeeded: added. */
	return 0;
}

/* Gathers the files under body/ that may go. */
static int
files_collect(
	struct tidy *tidy,
	struct tidy_set *digests,
	struct tidy_set *paths)
{
	char root[TIDY_PATH_ROOM];
	char part[TIDY_PATH_ROOM];
	struct dirent *entry;
	DIR *bodies;
	int cancelled;
	int written;
	int error;

	written = snprintf(root, sizeof(root), "%s/body", tidy->directory);
	if (written < 0 || (size_t)written >= sizeof(root))
		return ENAMETOOLONG;
	bodies = opendir(root);
	if (bodies == NULL) {
		if (errno == ENOENT)
			return 0;
		return errno;
	}

	/* One directory of two letters after another. */
	error = 0;
	while (error == 0) {
		entry = readdir(bodies);
		if (entry == NULL)
			break;
		if (entry->d_name[0] == '.')
			continue;
		cancelled = tidy_cancelled(tidy);
		if (cancelled != 0) {
			error = ECANCELED;
			break;
		}
		written = snprintf(part, sizeof(part), "%s/%s", root, entry->d_name);
		if (written < 0 || (size_t)written >= sizeof(part))
			continue;
		error = files_part(tidy, part, digests, paths);
	}
	(void)closedir(bodies);
	if (error != 0)
		return error;

	/* Succeeded: the candidates. */
	return 0;
}

/* Gathers the files of one directory of bodies that may go. */
static int
files_part(
	struct tidy *tidy,
	const char *part,
	struct tidy_set *digests,
	struct tidy_set *paths)
{
	char path[TIDY_PATH_ROOM];
	char digest[TIDY_DIGEST + 1U];
	struct dirent *entry;
	const char *suffix;
	uint64_t size;
	DIR *stream;
	size_t span;
	int whole;
	int words;
	int half_whole;
	int half_words;
	int named;
	int stale;
	int written;
	int error;

	stream = opendir(part);
	if (stream == NULL)
		return 0;
	error = 0;
	while (error == 0) {
		entry = readdir(stream);
		if (entry == NULL)
			break;

		/* Only the names this program gives its files are touched. */
		span = strspn(entry->d_name, "0123456789abcdef");
		if (span != TIDY_DIGEST)
			continue;
		suffix = entry->d_name + TIDY_DIGEST;
		whole = strcmp(suffix, ".eml");
		words = strcmp(suffix, ".txt");
		half_whole = strcmp(suffix, ".eml.new");
		half_words = strcmp(suffix, ".txt.new");
		if (whole != 0 && words != 0 && half_whole != 0 && half_words != 0)
			continue;

		/* A whole file a record speaks for stays. */
		memcpy(digest, entry->d_name, TIDY_DIGEST);
		digest[TIDY_DIGEST] = '\0';
		named = 0;
		if (half_whole != 0 && half_words != 0)
			named = set_has(digests, digest);
		if (named != 0)
			continue;
		written = snprintf(path, sizeof(path), "%s/%s", part, entry->d_name);
		if (written < 0 || (size_t)written >= sizeof(path))
			continue;
		stale = file_stale(tidy, path, &size);
		if (stale != 0)
			error = set_add(paths, path);
	}
	(void)closedir(stream);
	if (error != 0)
		return error;

	/* Succeeded: added. */
	return 0;
}

/* 1: a plain file not written for a day; size gets its bytes. */
static int
file_stale(
	const struct tidy *tidy,
	const char *path,
	uint64_t *size)
{
	struct stat information;
	int status;

	*size = 0U;
	status = lstat(path, &information);
	if (status != 0 || !S_ISREG(information.st_mode))
		return 0;
	if (tidy->now - (int64_t)information.st_mtime <= TIDY_DAY_S)
		return 0;

	/* Succeeded: old enough. */
	*size = (uint64_t)information.st_size;
	return 1;
}

/* Removes the chosen files, looking at each once more with the thread of bodies held off. */
static void
files_unlink(
	struct tidy *tidy,
	const struct tidy_set *paths)
{
	uint64_t freed;
	uint64_t size;
	size_t length;
	size_t at;
	int half;
	int stale;
	int status;

	for (at = 0U; at < paths->count; at++) {
		freed = 0U;
		mail_fetch_bodies_hold(tidy->fetch);

		/* One written anew meanwhile is young again and stays. */
		stale = file_stale(tidy, paths->texts[at], &size);
		if (stale != 0) {
			TIDY_POINT("before_unlink");
			status = unlink(paths->texts[at]);
			length = strlen(paths->texts[at]);
			half = 1;
			if (length > 4U)
				half = strcmp(paths->texts[at] + length - 4U, ".new");
			if (status == 0 && half != 0)
				freed = size;
		}
		mail_fetch_bodies_release(tidy->fetch, freed);
	}
}

/*
 * Removes the marks of moves that no longer serve: nothing under the old key,
 * nothing pointing at it.  One that leads to no message goes at once; the
 * others are noted first and go a day later, so that a window looking at the
 * old key has time to read again.
 */
static int
moved_remove(
	struct tidy *tidy)
{
	struct tidy_mark *marks;
	struct tidy_mark *mark;
	struct tidy_batch batch;
	char key[sizeof(TIDY_MOVED_PREFIX) + MB_KEY_ROOM];
	size_t count;
	size_t at;
	int cancelled;
	int error;

	marks = NULL;
	count = 0U;
	error = moved_collect(tidy, &marks, &count);
	if (error == 0)
		error = moved_keep(tidy, marks, count);
	if (error == 0)
		error = moved_gone(tidy, marks, count);
	memset(&batch, 0, sizeof(batch));
	for (at = 0U; at < count && error == 0; at++) {
		if (at % TIDY_BATCH == 0U) {
			cancelled = tidy_cancelled(tidy);
			if (cancelled != 0) {
				error = ECANCELED;
				break;
			}
		}
		mark = &marks[at];
		if (mark->keep == 0 && (mark->seen != 0 || mark->gone != 0)) {
			(void)snprintf(key, sizeof(key), TIDY_MOVED_PREFIX "%s", mark->from);
			error = batch_delete(tidy, &batch, key);
			continue;
		}

		/* Noted, or the note taken back from one that serves again. */
		if ((mark->keep == 0 && mark->seen == 0) || (mark->keep != 0 && mark->seen != 0))
			error = moved_write(tidy, &batch, mark);
	}
	if (error == 0)
		error = batch_commit(tidy, &batch);
	batch_free(&batch);
	free(marks);
	if (error != 0)
		return error;

	/* Succeeded: the marks are done. */
	return 0;
}

/* Reads all the marks of moves, in the order of their old keys. */
static int
moved_collect(
	struct tidy *tidy,
	struct tidy_mark **marks,
	size_t *count)
{
	char key[OL_DB_KEY_MAX + 1U];
	char previous[OL_DB_KEY_MAX + 1U];
	struct tidy_mark *list;
	struct tidy_mark *grown;
	struct tidy_mark *mark;
	const char *after;
	const char *from;
	size_t used;
	size_t room;
	size_t length;
	int error;

	list = NULL;
	used = 0U;
	room = 0U;
	after = NULL;
	for (;;) {
		error = ol_db_next(tidy->db, TIDY_MOVED_PREFIX, after, key, sizeof(key));
		if (error == ENOENT)
			break;
		if (error != 0)
			goto failed;
		(void)snprintf(previous, sizeof(previous), "%s", key);
		after = previous;
		from = key + strlen(TIDY_MOVED_PREFIX);
		length = strlen(from);
		if (length >= MB_KEY_ROOM)
			continue;
		if (used == room) {
			room = room * 2U + 64U;
			grown = realloc(list, room * sizeof(*list));
			if (grown == NULL) {
				error = ENOMEM;
				goto failed;
			}
			list = grown;
		}
		mark = &list[used];
		memset(mark, 0, sizeof(*mark));
		memcpy(mark->from, from, length + 1U);
		error = mark_read(tidy->db, from, mark->to, &mark->seen);
		if (error == ENOENT || error == EINVAL)
			continue;
		if (error != 0)
			goto failed;
		used++;
	}
	if (used > 1U)
		qsort(list, used, sizeof(*list), moved_order);

	/* Succeeded: the caller frees them. */
	*marks = list;
	*count = used;
	return 0;

failed:
	free(list);
	return error;
}

/* Keeps the marks something is under or points at, and those they lead to. */
static int
moved_keep(
	struct tidy *tidy,
	struct tidy_mark *marks,
	size_t count)
{
	struct tidy_mark *next;
	size_t at;
	int held;
	int found;
	int there;
	int error;

	for (at = 0U; at < count; at++) {
		held = set_has(&tidy->held.keys, marks[at].from);
		found = set_has(&tidy->found, marks[at].from);
		error = item_there(tidy->db, marks[at].from, &there);
		if (error != 0)
			return error;
		if (held != 0 || found != 0 || there != 0)
			marks[at].keep = 1;
	}

	/* The way from a kept one is kept to its end. */
	for (at = 0U; at < count; at++) {
		if (marks[at].keep == 0)
			continue;
		next = moved_find(marks, count, marks[at].to);
		while (next != NULL && next->keep == 0) {
			next->keep = 1;
			next = moved_find(marks, count, next->to);
		}
	}

	/* Succeeded: those that stay are marked. */
	return 0;
}

/* Marks those that lead to no message, however far they are followed. */
static int
moved_gone(
	struct tidy *tidy,
	struct tidy_mark *marks,
	size_t count)
{
	const struct tidy_mark *hop;
	size_t at;
	unsigned step;
	int there;
	int error;

	for (at = 0U; at < count; at++) {
		if (marks[at].keep != 0)
			continue;
		hop = &marks[at];
		there = 0;
		for (step = 0U; step < TIDY_MARK_STEPS && hop != NULL && there == 0; step++) {
			error = item_there(tidy->db, hop->to, &there);
			if (error != 0)
				return error;
			hop = moved_find(marks, count, hop->to);
		}
		if (there == 0)
			marks[at].gone = 1;
	}

	/* Succeeded: the dead ends are marked. */
	return 0;
}

/* The mark from a key, or NULL. */
static struct tidy_mark *
moved_find(
	struct tidy_mark *marks,
	size_t count,
	const char *from)
{
	struct tidy_mark wanted;
	struct tidy_mark *mark;
	size_t length;

	length = strlen(from);
	if (length >= MB_KEY_ROOM)
		return NULL;
	memset(&wanted, 0, sizeof(wanted));
	memcpy(wanted.from, from, length + 1U);
	mark = bsearch(&wanted, marks, count, sizeof(*marks), moved_order);

	/* Succeeded: it, or none. */
	return mark;
}

/* Orders marks by the key they are from. */
static int
moved_order(
	const void *left,
	const void *right)
{
	const struct tidy_mark *first;
	const struct tidy_mark *second;
	int order;

	first = left;
	second = right;
	order = strcmp(first->from, second->from);

	return order;
}

/* Writes a mark again, noted as served when nothing keeps it. */
static int
moved_write(
	struct tidy *tidy,
	struct tidy_batch *batch,
	const struct tidy_mark *mark)
{
	char key[sizeof(TIDY_MOVED_PREFIX) + MB_KEY_ROOM];
	struct mj_value *root;
	char *value;
	size_t length;
	int error;

	root = mj_new(MJ_OBJECT);
	if (root == NULL)
		return ENOMEM;
	value = NULL;
	length = 0U;
	error = ol_json_set_integer(root, "v", TIDY_MARK_VERSION);
	if (error == 0)
		error = ol_json_set_text(root, "to", mark->to);
	if (error == 0 && mark->keep == 0)
		error = ol_json_set_integer(root, "seen", 1);
	if (error == 0)
		error = ol_json_write(root, &value, &length);
	mj_free(root);
	if (error != 0)
		return error;

	(void)snprintf(key, sizeof(key), TIDY_MOVED_PREFIX "%s", mark->from);
	error = batch_put(tidy, batch, key, value, length);
	free(value);
	if (error != 0)
		return error;

	/* Succeeded: in the batch. */
	return 0;
}

/*
 * Removes the marks of which change sent a draft once a month old, while no
 * draft of that name is left and no change waits for it: without the mark a
 * draft left behind would look unsent.
 */
static int
sent_drafts_remove(
	struct tidy *tidy)
{
	char key[OL_DB_KEY_MAX + 1U];
	char previous[OL_DB_KEY_MAX + 1U];
	char path[TIDY_PATH_ROOM];
	char sender[37];
	struct tidy_batch batch;
	struct stat information;
	const char *draft;
	const char *after;
	unsigned record;
	int64_t at;
	int shaped;
	int held;
	int status;
	int written;
	int error;

	memset(&batch, 0, sizeof(batch));
	after = NULL;
	for (;;) {
		error = ol_db_next(tidy->db, TIDY_SENT_DRAFT_PREFIX, after, key, sizeof(key));
		if (error == ENOENT) {
			error = 0;
			break;
		}
		if (error != 0)
			break;
		(void)snprintf(previous, sizeof(previous), "%s", key);
		after = previous;
		draft = key + strlen(TIDY_SENT_DRAFT_PREFIX);
		shaped = mail_stage_uuid_shaped(draft);
		if (shaped == 0)
			continue;

		/* Young, or one that cannot be read, stays. */
		error = mb_sent_draft_read(tidy->db, draft, sender, &at);
		if (error == ENOENT || error == EINVAL || error == EMSGSIZE || error == ENOTSUP)
			continue;
		if (error != 0)
			break;
		if (tidy->now - at <= TIDY_SENT_DRAFT_S)
			continue;

		/* A change still to be made of it, or a draft still there, keeps it. */
		held = set_has(&tidy->held.drafts, draft);
		if (held != 0)
			continue;
		error = ol_queue_record(tidy->db, sender, &record);
		if (error != 0)
			break;
		if (record == OL_RECORD_QUEUED)
			continue;
		written = snprintf(path, sizeof(path), "%s/drafts/%s.json", tidy->directory, draft);
		if (written < 0 || (size_t)written >= sizeof(path))
			continue;
		status = lstat(path, &information);
		if (status == 0 || errno != ENOENT)
			continue;
		error = batch_delete(tidy, &batch, key);
		if (error != 0)
			break;
	}
	if (error == 0)
		error = batch_commit(tidy, &batch);
	batch_free(&batch);
	if (error != 0)
		return error;

	/* Succeeded: the old marks are gone. */
	return 0;
}

/* Removes the records of sends that are over and that nothing points at. */
static int
sends_remove(
	struct tidy *tidy)
{
	char key[OL_DB_KEY_MAX + 1U];
	char previous[OL_DB_KEY_MAX + 1U];
	struct tidy_batch batch;
	const char *uuid;
	const char *after;
	unsigned record;
	int shaped;
	int held;
	int error;

	memset(&batch, 0, sizeof(batch));
	after = NULL;
	for (;;) {
		error = ol_db_next(tidy->db, TIDY_SEND_PREFIX, after, key, sizeof(key));
		if (error == ENOENT) {
			error = 0;
			break;
		}
		if (error != 0)
			break;
		(void)snprintf(previous, sizeof(previous), "%s", key);
		after = previous;
		uuid = key + strlen(TIDY_SEND_PREFIX);
		shaped = mail_stage_uuid_shaped(uuid);
		if (shaped == 0)
			continue;
		held = set_has(&tidy->held.sends, uuid);
		if (held != 0)
			continue;

		/* Without a word that it is over, the record says it may have arrived. */
		error = ol_queue_record(tidy->db, uuid, &record);
		if (error != 0)
			break;
		if (record != OL_RECORD_DONE && record != OL_RECORD_DISCARDED)
			continue;
		error = batch_delete(tidy, &batch, key);
		if (error != 0)
			break;
	}
	if (error == 0)
		error = batch_commit(tidy, &batch);
	batch_free(&batch);
	if (error != 0)
		return error;

	/* Succeeded: the finished sends are forgotten. */
	return 0;
}

/* Removes the times folders were looked at, a month old or of a folder that is gone. */
static int
opened_remove(
	struct tidy *tidy)
{
	char key[OL_DB_KEY_MAX + 1U];
	char previous[OL_DB_KEY_MAX + 1U];
	char folder[OL_DB_KEY_MAX + 1U];
	struct tidy_batch batch;
	const char *after;
	const char *stream;
	void *value;
	size_t length;
	int64_t at;
	int folders;
	int gone;
	int written;
	int error;

	/* Before the folders are listed, none is gone. */
	error = ol_db_next(tidy->db, TIDY_FOLDER_PREFIX, NULL, folder, sizeof(folder));
	if (error != 0 && error != ENOENT)
		return error;
	folders = error == 0;

	memset(&batch, 0, sizeof(batch));
	after = NULL;
	for (;;) {
		error = ol_db_next(tidy->db, TIDY_OPENED_PREFIX, after, key, sizeof(key));
		if (error == ENOENT) {
			error = 0;
			break;
		}
		if (error != 0)
			break;
		(void)snprintf(previous, sizeof(previous), "%s", key);
		after = previous;
		stream = key + strlen(TIDY_OPENED_PREFIX);

		gone = 0;
		written = snprintf(folder, sizeof(folder), TIDY_FOLDER_PREFIX "%s", stream);
		if (folders != 0 && written > 0 && (size_t)written < sizeof(folder)) {
			value = NULL;
			length = 0U;
			error = ol_db_get(tidy->db, folder, &value, &length);
			free(value);
			if (error != 0 && error != ENOENT)
				break;
			gone = error == ENOENT;
		}
		if (gone == 0) {
			error = record_number(tidy->db, key, "at", &at);
			if (error == EINVAL || error == ENOENT)
				continue;
			if (error != 0)
				break;
			if (tidy->now - at <= TIDY_OPENED_S)
				continue;
		}
		error = batch_delete(tidy, &batch, key);
		if (error != 0)
			break;
	}
	if (error == 0)
		error = batch_commit(tidy, &batch);
	batch_free(&batch);
	if (error != 0)
		return error;

	/* Succeeded: the old times are gone. */
	return 0;
}

/* Reads a number of a record of the table.  EINVAL: not to be read. */
static int
record_number(
	struct ol_db *db,
	const char *key,
	const char *name,
	int64_t *number)
{
	struct mj_value *root;
	void *value;
	size_t length;
	int error;

	*number = 0;
	value = NULL;
	length = 0U;
	error = ol_db_get(db, key, &value, &length);
	if (error != 0)
		return error;
	root = NULL;
	error = ol_json_parse(value, length, &root);
	free(value);
	if (error == ENOMEM)
		return error;
	if (error != 0)
		return EINVAL;
	error = ol_json_integer(root, name, number);
	mj_free(root);
	if (error != 0)
		return EINVAL;

	/* Succeeded: the number. */
	return 0;
}

/* Adds a removal to a batch, committing it when full. */
static int
batch_delete(
	struct tidy *tidy,
	struct tidy_batch *batch,
	const char *key)
{
	int error;

	if (batch->batch == NULL) {
		error = ol_batch_new(&batch->batch);
		if (error != 0)
			return error;
	}
	error = ol_batch_delete(batch->batch, key);
	if (error != 0)
		return error;
	batch->count++;
	if (batch->count >= TIDY_BATCH) {
		error = batch_commit(tidy, batch);
		if (error != 0)
			return error;
	}

	/* Succeeded: added. */
	return 0;
}

/* Adds a record to a batch, committing it when full. */
static int
batch_put(
	struct tidy *tidy,
	struct tidy_batch *batch,
	const char *key,
	const void *value,
	size_t length)
{
	int error;

	if (batch->batch == NULL) {
		error = ol_batch_new(&batch->batch);
		if (error != 0)
			return error;
	}
	error = ol_batch_put(batch->batch, key, value, length);
	if (error != 0)
		return error;
	batch->count++;
	if (batch->count >= TIDY_BATCH) {
		error = batch_commit(tidy, batch);
		if (error != 0)
			return error;
	}

	/* Succeeded: added. */
	return 0;
}

/* Commits what a batch holds and empties it. */
static int
batch_commit(
	struct tidy *tidy,
	struct tidy_batch *batch)
{
	int error;

	if (batch->count == 0U)
		return 0;
	TIDY_POINT("before_commit");
	error = ol_db_commit(tidy->db, batch->batch);
	TIDY_POINT("after_commit");
	batch_free(batch);
	if (error != 0)
		return error;

	/* Succeeded: committed. */
	return 0;
}

/* Releases a batch and empties it. */
static void
batch_free(
	struct tidy_batch *batch)
{
	ol_batch_free(batch->batch);
	batch->batch = NULL;
	batch->count = 0U;
}

/* Adds a copy of a text to a set; twice is no harm. */
static int
set_add(
	struct tidy_set *set,
	const char *text)
{
	char **texts;
	char *copy;
	size_t room;

	if (set->count == set->room) {
		room = set->room * 2U + 64U;
		texts = realloc(set->texts, room * sizeof(*texts));
		if (texts == NULL)
			return ENOMEM;
		set->texts = texts;
		set->room = room;
	}
	copy = strdup(text);
	if (copy == NULL)
		return ENOMEM;
	set->texts[set->count] = copy;
	set->count++;
	set->sorted = 0;

	/* Succeeded: added. */
	return 0;
}

/* 1: the set has the text. */
static int
set_has(
	struct tidy_set *set,
	const char *text)
{
	char **found;

	if (set->count == 0U)
		return 0;
	if (set->sorted == 0) {
		qsort(set->texts, set->count, sizeof(*set->texts), set_order);
		set->sorted = 1;
	}
	found = bsearch(&text, set->texts, set->count, sizeof(*set->texts), set_order);
	if (found == NULL)
		return 0;

	/* Succeeded: it is there. */
	return 1;
}

/* Releases a set and empties it. */
static void
set_free(
	struct tidy_set *set)
{
	size_t at;

	for (at = 0U; at < set->count; at++)
		free(set->texts[at]);
	free(set->texts);
	memset(set, 0, sizeof(*set));
}

/* Orders the texts of a set. */
static int
set_order(
	const void *left,
	const void *right)
{
	const char *const *first;
	const char *const *second;
	int order;

	first = left;
	second = right;
	order = strcmp(*first, *second);

	return order;
}
