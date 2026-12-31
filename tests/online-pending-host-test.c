/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of libonline's reading for applications (pending.[ch]).
 *
 * The test plays both sides: it is the daemon (a writing table and queue) and
 * the application (a reading table), and it checks which changes and which
 * account directories the application's side tells.
 *
 *   online-pending-host-test DIRECTORY
 *
 * DIRECTORY must be empty; the test builds account directories in it.
 */

#include "userland/desktop/libonline/db.h"
#include "userland/desktop/libonline/json.h"
#include "userland/desktop/libonline/pending.h"
#include "userland/desktop/libonline/queue.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#define CHECK(condition) do { \
	if (!(condition)) { \
		fprintf(stderr, "CHECK failed at %s:%d: %s\n", __FILE__, __LINE__, #condition); \
		exit(1); \
	} \
} while (0)

/* How many changes the running test moves while the other side reads. */
#define MOVE_COUNT	300

/*
 * One account as the test keeps it: the directory, the daemon's table and
 * queue, and the application's reading handle of the same table.
 */
struct account {
	char path[512];
	char incoming[560];
	struct ol_db *writer;
	struct ol_queue *queue;
	struct ol_db *reader;
};

/*
 * What the moving thread and the reading loop share.  placed counts the
 * changes whose put has returned; the mutex guards placed and done, and the
 * uuids below placed never change.
 */
struct mover {
	struct account *account;
	pthread_mutex_t lock;
	char uuids[MOVE_COUNT][37];
	int placed;
	int done;
};

static unsigned account_how(void *context, const struct ol_change *change);
static void account_make(struct account *account, const char *base, const char *name);
static void account_close(struct account *account);
static void account_put(struct account *account, const char *object, unsigned op, const char *patch, const char *base, const char *after, char uuid[37]);
static void account_take(struct account *account, unsigned expected);
static void account_read(struct account *account, struct ol_pending *pending);
static void account_stash(struct account *account, const char *uuid, const char *stash);
static void account_restore(struct account *account, const char *uuid, const char *stash);
static void account_patch_text(const struct ol_change *change, char *text, size_t room);
static void account_write_file(const char *path, const char *text);
static void card_make(const char *kind, const char *name, const char *text);
static void *mover_run(void *argument);
static void test_read(const char *base);
static void test_twice(const char *base);
static void test_moving(const char *base);
static void test_same(const char *base);
static void test_cards(const char *base);
static void test_new_names(const char *base);

/*
 * Runs every case in its own directory under the one named.
 */
int
main(
	int argc,
	char **argv)
{
	/* Refuses a run without the directory to work in. */
	if (argc != 2) {
		fprintf(stderr, "usage: %s DIRECTORY\n", argv[0]);
		return 2;
	}

	test_read(argv[1]);
	test_twice(argv[1]);
	test_moving(argv[1]);
	test_same(argv[1]);
	test_cards(argv[1]);
	test_new_names(argv[1]);

	/* Succeeded: every case passed. */
	return 0;
}

/* Tells the queue that sending again is harmless; no case sends. */
static unsigned
account_how(
	void *context,
	const struct ol_change *change)
{
	(void)context;
	(void)change;

	return OL_HOW_REPEAT;
}

/* Builds an account directory with a daemon side and an application side. */
static void
account_make(
	struct account *account,
	const char *base,
	const char *name)
{
	struct ol_queue_ops operations;
	char table[560];
	int made;
	int error;

	/* Names the directory and its spool. */
	(void)snprintf(account->path, sizeof(account->path), "%s/%s", base, name);
	(void)snprintf(account->incoming, sizeof(account->incoming), "%s/incoming", account->path);
	(void)snprintf(table, sizeof(table), "%s/data.db", account->path);
	made = mkdir(account->path, 0700);
	CHECK(made == 0);

	/* Opens the daemon's table and queue, which make incoming/. */
	error = ol_db_open(table, OL_DB_WRITE, &account->writer, NULL);
	CHECK(error == 0);
	memset(&operations, 0, sizeof(operations));
	operations.how = account_how;
	error = ol_queue_open(account->writer, account->path, 0U, &operations, NULL, &account->queue);
	CHECK(error == 0);

	/* Opens the application's reading handle. */
	error = ol_db_open(table, 0U, &account->reader, NULL);
	CHECK(error == 0);
}

/* Closes both sides of an account. */
static void
account_close(
	struct account *account)
{
	ol_db_close(account->reader);
	ol_queue_close(account->queue);
	ol_db_close(account->writer);
}

/* Puts one change in incoming/ as an application does. */
static void
account_put(
	struct account *account,
	const char *object,
	unsigned op,
	const char *patch,
	const char *base,
	const char *after,
	char uuid[37])
{
	struct ol_change change;
	int error;

	memset(&change, 0, sizeof(change));
	change.object = (char *)object;
	change.op = op;
	change.added = 1000;
	if (base != NULL)
		change.base = (char *)base;
	if (after != NULL)
		(void)snprintf(change.after[0], sizeof(change.after[0]), "%s", after);

	/* Reads the patch text into the tree the change carries. */
	if (patch != NULL) {
		error = ol_json_parse(patch, strlen(patch), &change.patch);
		CHECK(error == 0);
	}

	uuid[0] = '\0';
	error = ol_incoming_put(account->path, &change, -1, uuid);
	CHECK(error == 0);
	mj_free(change.patch);
}

/* Lets the daemon take what waits in incoming/. */
static void
account_take(
	struct account *account,
	unsigned expected)
{
	unsigned taken;
	int error;

	error = ol_queue_take(account->queue, &taken);
	CHECK(error == 0);
	CHECK(taken == expected);
}

/* Reads the application's view and checks that the read succeeded. */
static void
account_read(
	struct account *account,
	struct ol_pending *pending)
{
	int error;

	error = ol_pending_read(account->reader, account->path, pending);
	CHECK(error == 0);
}

/* Keeps a second name of an incoming file, so it can come back later. */
static void
account_stash(
	struct account *account,
	const char *uuid,
	const char *stash)
{
	DIR *directory;
	struct dirent *entry;
	char from[1024];
	char to[1024];
	int made;
	int found;

	made = mkdir(stash, 0700);
	CHECK(made == 0 || errno == EEXIST);

	/* Links the change file of this uuid under the stash directory. */
	directory = opendir(account->incoming);
	CHECK(directory != NULL);
	found = 0;
	for (;;) {
		entry = readdir(directory);
		if (entry == NULL)
			break;
		if (strstr(entry->d_name, uuid) == NULL)
			continue;
		(void)snprintf(from, sizeof(from), "%s/%s", account->incoming, entry->d_name);
		(void)snprintf(to, sizeof(to), "%s/%s", stash, entry->d_name);
		made = link(from, to);
		CHECK(made == 0);
		found++;
	}
	(void)closedir(directory);
	CHECK(found == 1);
}

/* Moves a stashed file back into incoming/. */
static void
account_restore(
	struct account *account,
	const char *uuid,
	const char *stash)
{
	DIR *directory;
	struct dirent *entry;
	char from[1024];
	char to[1024];
	int moved;
	int found;

	/* Finds the stashed file of this uuid and puts it where it was. */
	directory = opendir(stash);
	CHECK(directory != NULL);
	found = 0;
	for (;;) {
		entry = readdir(directory);
		if (entry == NULL)
			break;
		if (strstr(entry->d_name, uuid) == NULL)
			continue;
		(void)snprintf(from, sizeof(from), "%s/%s", stash, entry->d_name);
		(void)snprintf(to, sizeof(to), "%s/%s", account->incoming, entry->d_name);
		moved = rename(from, to);
		CHECK(moved == 0);
		found++;
	}
	(void)closedir(directory);
	CHECK(found == 1);
}

/* Writes a change's patch as text, or nothing for a change without one. */
static void
account_patch_text(
	const struct ol_change *change,
	char *text,
	size_t room)
{
	char *written;
	size_t length;
	int error;

	text[0] = '\0';
	if (change->patch == NULL)
		return;

	written = NULL;
	length = 0U;
	error = ol_json_write(change->patch, &written, &length);
	CHECK(error == 0);
	CHECK(length < room);
	memcpy(text, written, length);
	text[length] = '\0';
	free(written);
}

/* Creates a file holding the given text. */
static void
account_write_file(
	const char *path,
	const char *text)
{
	FILE *file;
	size_t length;
	size_t written;
	int closed;

	file = fopen(path, "w");
	CHECK(file != NULL);
	length = strlen(text);
	written = fwrite(text, 1U, length, file);
	CHECK(written == length);
	closed = fclose(file);
	CHECK(closed == 0);
}

/* Reads two changes of q/ and one of incoming/ with every field intact. */
static void
test_read(
	const char *base)
{
	struct account account;
	struct ol_pending pending;
	char first[37];
	char second[37];
	char third[37];
	char patch[512];

	account_make(&account, base, "read");

	/* Two are taken into q/, the third stays in incoming/. */
	account_put(&account, "i/s/1", 1U, "{\"title\":\"one\"}", "etag-one", NULL, first);
	account_put(&account, "i/s/2", 2U, NULL, NULL, NULL, second);
	account_take(&account, 2U);
	account_put(&account, "i/s/3", 3U, "{\"title\":\"three\",\"all\":true}", "etag-three", first, third);

	account_read(&account, &pending);
	CHECK(pending.count == 3U);
	CHECK(pending.serial != 0U);

	/* The first of the queue. */
	CHECK(strcmp(pending.changes[0].uuid, first) == 0);
	CHECK(strcmp(pending.changes[0].object, "i/s/1") == 0);
	CHECK(pending.changes[0].op == 1U);
	CHECK(pending.changes[0].seq != 0U);
	CHECK(pending.changes[0].state == OL_CHANGE_WAITING);
	CHECK(strcmp(pending.changes[0].base, "etag-one") == 0);
	CHECK(pending.changes[0].added == 1000);
	account_patch_text(&pending.changes[0], patch, sizeof(patch));
	CHECK(strstr(patch, "\"one\"") != NULL);

	/* The second has neither a patch nor a base. */
	CHECK(strcmp(pending.changes[1].uuid, second) == 0);
	CHECK(strcmp(pending.changes[1].object, "i/s/2") == 0);
	CHECK(pending.changes[1].op == 2U);
	CHECK(pending.changes[1].patch == NULL);
	CHECK(pending.changes[1].base == NULL);
	CHECK(pending.changes[1].seq > pending.changes[0].seq);

	/* The third is not yet taken: no number, waiting, everything else as put. */
	CHECK(strcmp(pending.changes[2].uuid, third) == 0);
	CHECK(strcmp(pending.changes[2].object, "i/s/3") == 0);
	CHECK(pending.changes[2].op == 3U);
	CHECK(pending.changes[2].seq == 0U);
	CHECK(pending.changes[2].state == OL_CHANGE_WAITING);
	CHECK(strcmp(pending.changes[2].base, "etag-three") == 0);
	CHECK(strcmp(pending.changes[2].after[0], first) == 0);
	CHECK(pending.changes[2].after[1][0] == '\0');
	CHECK(pending.changes[2].added == 1000);
	account_patch_text(&pending.changes[2], patch, sizeof(patch));
	CHECK(strstr(patch, "\"three\"") != NULL);
	CHECK(strstr(patch, "\"all\"") != NULL);

	ol_pending_clear(&pending);
	CHECK(pending.count == 0U);
	CHECK(pending.changes == NULL);
	account_close(&account);
}

/* A change seen on both sides is told once, and a finished one not at all. */
static void
test_twice(
	const char *base)
{
	struct account account;
	struct ol_pending pending;
	struct ol_change change;
	char stash[640];
	char moved[640];
	char garbage[1024];
	char waiting[37];
	char both[37];
	char done[37];
	int error;
	int renamed;

	account_make(&account, base, "twice");
	(void)snprintf(stash, sizeof(stash), "%s/stash", account.path);

	/* One is taken while its incoming file survives. */
	account_put(&account, "i/s/1", 1U, NULL, NULL, NULL, both);
	account_stash(&account, both, stash);
	account_take(&account, 1U);
	account_restore(&account, both, stash);
	account_read(&account, &pending);
	CHECK(pending.count == 1U);
	CHECK(strcmp(pending.changes[0].uuid, both) == 0);
	CHECK(pending.changes[0].seq != 0U);
	ol_pending_clear(&pending);

	/* One is taken and finished, but its incoming file is still there. */
	account_put(&account, "i/s/2", 1U, NULL, NULL, NULL, done);
	account_stash(&account, done, stash);
	account_take(&account, 1U);
	memset(&change, 0, sizeof(change));
	error = ol_queue_next(account.queue, "i/s/2", 0U, &change);
	CHECK(error == 0);
	error = ol_queue_discard(account.queue, change.seq);
	CHECK(error == 0);
	ol_change_clear(&change);
	account_restore(&account, done, stash);
	account_read(&account, &pending);
	CHECK(pending.count == 1U);
	CHECK(strcmp(pending.changes[0].uuid, both) == 0);
	ol_pending_clear(&pending);

	/* A file that cannot be read hides nothing else. */
	(void)snprintf(garbage, sizeof(garbage), "%s/00000000000000000001-11111111-1111-4111-8111-111111111111.json", account.incoming);
	account_write_file(garbage, "{not json");
	account_put(&account, "i/s/3", 1U, NULL, NULL, NULL, waiting);
	account_read(&account, &pending);
	CHECK(pending.count == 2U);
	CHECK(strcmp(pending.changes[1].uuid, waiting) == 0);
	ol_pending_clear(&pending);

	/* Without incoming/, the queue alone is told. */
	(void)snprintf(moved, sizeof(moved), "%s/incoming.away", account.path);
	renamed = rename(account.incoming, moved);
	CHECK(renamed == 0);
	account_read(&account, &pending);
	CHECK(pending.count == 1U);
	CHECK(strcmp(pending.changes[0].uuid, both) == 0);
	ol_pending_clear(&pending);
	renamed = rename(moved, account.incoming);
	CHECK(renamed == 0);

	/* Arguments that cannot be used are refused and leave nothing. */
	error = ol_pending_read(NULL, account.path, &pending);
	CHECK(error == EINVAL);
	CHECK(pending.count == 0U);
	account_close(&account);
}

/* Puts and takes MOVE_COUNT changes, one after the other. */
static void *
mover_run(
	void *argument)
{
	struct mover *mover;
	char object[32];
	char uuid[37];
	int index;

	mover = argument;

	/* Puts each change, says it is placed, then lets the daemon take it. */
	for (index = 0; index < MOVE_COUNT; index++) {
		(void)snprintf(object, sizeof(object), "i/s/%d", index);
		account_put(mover->account, object, 1U, "{\"n\":1}", NULL, NULL, uuid);

		(void)pthread_mutex_lock(&mover->lock);
		(void)snprintf(mover->uuids[index], sizeof(mover->uuids[index]), "%s", uuid);
		mover->placed = index + 1;
		(void)pthread_mutex_unlock(&mover->lock);

		account_take(mover->account, 1U);
	}

	(void)pthread_mutex_lock(&mover->lock);
	mover->done = 1;
	(void)pthread_mutex_unlock(&mover->lock);

	return NULL;
}

/* Every change already placed is told exactly once while the daemon takes. */
static void
test_moving(
	const char *base)
{
	static struct mover mover;
	struct account account;
	struct ol_pending pending;
	pthread_t thread;
	size_t found;
	size_t at;
	int placed;
	int done;
	int index;
	int rounds;
	int error;

	account_make(&account, base, "moving");
	mover.account = &account;
	mover.placed = 0;
	mover.done = 0;
	error = pthread_mutex_init(&mover.lock, NULL);
	CHECK(error == 0);
	error = pthread_create(&thread, NULL, mover_run, &mover);
	CHECK(error == 0);

	/* Reads until the mover is done, then once more. */
	rounds = 0;
	done = 0;
	while (done == 0) {
		(void)pthread_mutex_lock(&mover.lock);
		placed = mover.placed;
		done = mover.done;
		(void)pthread_mutex_unlock(&mover.lock);

		account_read(&account, &pending);
		for (index = 0; index < placed; index++) {
			found = 0U;
			for (at = 0U; at < pending.count; at++) {
				if (strcmp(pending.changes[at].uuid, mover.uuids[index]) == 0)
					found++;
			}
			CHECK(found == 1U);
		}
		ol_pending_clear(&pending);
		rounds++;
	}

	error = pthread_join(thread, NULL);
	CHECK(error == 0);
	(void)pthread_mutex_destroy(&mover.lock);
	CHECK(rounds > 1);

	account_read(&account, &pending);
	CHECK(pending.count == (size_t)MOVE_COUNT);
	ol_pending_clear(&pending);
	account_close(&account);
}

/* Two reads of an unchanged account are the same, any change makes them differ. */
static void
test_same(
	const char *base)
{
	struct account account;
	struct ol_pending first;
	struct ol_pending second;
	char uuid[37];
	int same;
	int error;

	account_make(&account, base, "same");
	account_put(&account, "i/s/1", 1U, NULL, NULL, NULL, uuid);
	account_take(&account, 1U);

	account_read(&account, &first);
	account_read(&account, &second);
	same = ol_pending_same(&first, &second);
	CHECK(same == 1);
	ol_pending_clear(&second);

	/* A change that became blocked differs. */
	error = ol_queue_hold(account.queue, "account");
	CHECK(error == 0);
	account_read(&account, &second);
	CHECK(second.count == 1U);
	CHECK(second.changes[0].state == OL_CHANGE_BLOCKED);
	same = ol_pending_same(&first, &second);
	CHECK(same == 0);
	ol_pending_clear(&first);

	/* A change that was put differs, although the table has not moved. */
	account_read(&account, &first);
	same = ol_pending_same(&first, &second);
	CHECK(same == 1);
	ol_pending_clear(&second);
	account_put(&account, "i/s/2", 1U, NULL, NULL, NULL, uuid);
	account_read(&account, &second);
	CHECK(second.serial == first.serial);
	same = ol_pending_same(&first, &second);
	CHECK(same == 0);

	ol_pending_clear(&first);
	ol_pending_clear(&second);
	account_close(&account);
}

/* Makes <kind>/<name>/account.json holding text; NULL text makes no file. */
static void
card_make(
	const char *kind,
	const char *name,
	const char *text)
{
	char path[1024];
	int made;

	(void)snprintf(path, sizeof(path), "%s/%s", kind, name);
	made = mkdir(path, 0700);
	CHECK(made == 0);
	if (text == NULL)
		return;

	(void)snprintf(path, sizeof(path), "%s/%s/account.json", kind, name);
	account_write_file(path, text);
}

/* Lists only the account directories that are whole, by id, at most 64. */
static void
test_cards(
	const char *base)
{
	struct ol_card *cards;
	char kind[512];
	char path[640];
	char name[64];
	char text[256];
	size_t count;
	int index;
	int made;
	int error;

	(void)snprintf(kind, sizeof(kind), "%s/kind", base);
	made = mkdir(kind, 0700);
	CHECK(made == 0);

	card_make(kind, "bbbb", "{\"id\":\"bbbb\",\"service\":3,\"address\":\"b@example.com\",\"uses\":1,\"extra\":true}");
	card_make(kind, "aaaa", "{\"id\":\"aaaa\",\"service\":1,\"address\":\"a@example.com\",\"uses\":1,\"extra\":false}");
	card_make(kind, "tmp-1", "{\"id\":\"tmp-1\",\"service\":1}");
	card_make(kind, "purge-x", "{\"id\":\"purge-x\",\"service\":1}");
	card_make(kind, "gone-y", "{\"id\":\"gone-y\",\"service\":1}");
	card_make(kind, ".x", "{\"id\":\".x\",\"service\":1}");
	card_make(kind, "0123456789012345678901234567890ab", "{\"id\":\"0123456789012345678901234567890ab\",\"service\":1}");
	card_make(kind, "cccc", NULL);
	card_make(kind, "dddd", "{\"id\":\"other\",\"service\":1}");
	card_make(kind, "eeee", "{\"id\":\"eeee\"");
	card_make(kind, "ffff", "");
	card_make(kind, "gggg", "{\"id\":\"gggg\"}");
	(void)snprintf(path, sizeof(path), "%s/plain", kind);
	account_write_file(path, "a file, not a directory");

	error = ol_cards_read(kind, &cards, &count);
	CHECK(error == 0);
	CHECK(count == 2U);
	CHECK(strcmp(cards[0].id, "aaaa") == 0);
	CHECK(cards[0].service == 1U);
	CHECK(cards[0].extra == 0);
	CHECK(strcmp(cards[0].address, "a@example.com") == 0);
	CHECK(strcmp(cards[1].id, "bbbb") == 0);
	CHECK(cards[1].service == 3U);
	CHECK(cards[1].extra == 1);
	CHECK(strcmp(cards[1].address, "b@example.com") == 0);
	free(cards);

	/* A kind that has no directory yet has no accounts. */
	(void)snprintf(path, sizeof(path), "%s/none", base);
	error = ol_cards_read(path, &cards, &count);
	CHECK(error == 0);
	CHECK(count == 0U);
	CHECK(cards == NULL);

	/* The first 64 by id are told when there are more. */
	(void)snprintf(kind, sizeof(kind), "%s/many", base);
	made = mkdir(kind, 0700);
	CHECK(made == 0);
	for (index = 0; index < 66; index++) {
		(void)snprintf(name, sizeof(name), "n%03d", index);
		(void)snprintf(text, sizeof(text), "{\"id\":\"%s\",\"service\":1}", name);
		card_make(kind, name, text);
	}
	error = ol_cards_read(kind, &cards, &count);
	CHECK(error == 0);
	CHECK(count == 64U);
	CHECK(strcmp(cards[0].id, "n000") == 0);
	CHECK(strcmp(cards[63].id, "n063") == 0);
	free(cards);
}

/* A change of a temporary name whose object was made is told by its key now. */
static void
test_new_names(
	const char *base)
{
	static const char made[] = "i/0123456789abcdef/new-9a0b1c2d-3e4f-4a5b-8c6d-7e8f9a0b1c2d";
	static const char waiting[] = "i/0123456789abcdef/new-1a2b3c4d-5e6f-4a7b-8c9d-0e1f2a3b4c5d";
	static const char real[] = "i/0123456789abcdef/abc";
	struct account account;
	struct ol_pending pending;
	struct ol_batch *batch;
	char key[640];
	char first[37];
	char second[37];
	char third[37];
	int error;

	account_make(&account, base, "new");

	/* The daemon has made the first object and remembers its key. */
	(void)snprintf(key, sizeof(key), "a/%s", made);
	error = ol_batch_new(&batch);
	CHECK(error == 0);
	error = ol_batch_put(batch, key, real, strlen(real));
	CHECK(error == 0);
	error = ol_db_commit(account.writer, batch);
	CHECK(error == 0);
	ol_batch_free(batch);

	/* Two changes are taken into q/, one stays in incoming/. */
	account_put(&account, made, 1U, NULL, NULL, NULL, first);
	account_put(&account, waiting, 1U, NULL, NULL, NULL, second);
	account_take(&account, 2U);
	account_put(&account, made, 1U, NULL, NULL, NULL, third);

	account_read(&account, &pending);
	CHECK(pending.count == 3U);
	CHECK(strcmp(pending.changes[0].object, real) == 0);
	CHECK(strcmp(pending.changes[1].object, waiting) == 0);
	CHECK(strcmp(pending.changes[2].object, real) == 0);
	CHECK(strcmp(pending.changes[2].uuid, third) == 0);
	ol_pending_clear(&pending);

	account_close(&account);
}
