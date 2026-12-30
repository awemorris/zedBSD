/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the reading Mail's window does of an account the resident
 * keeps (mailer/account-read.c).
 *
 * The test plays the resident itself: it writes the folders, the messages (by
 * the sync of libonline), the marks and the files of the bodies into new
 * account directories, and it stores the window's changes the way the window
 * does, some of them taken into the queue and some not.  Every expected value
 * is worked out from the rules of the reading, not from what it gives.
 */

#include "userland/desktop/mailer/account-read.h"
#include "userland/desktop/libonline/sync.h"

#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

/* The ids of the folders of the test. */
#define TEST_INBOX_ID	"id-inbox"
#define TEST_ARCHIVE_ID	"id-archive"
#define TEST_TRASH_ID	"id-trash"

/* The most messages one call of the sync carries. */
#define TEST_PAGE_MAX	500U

#define CHECK(condition) test_check((condition) != 0, __LINE__, #condition)

/*
 * One message the test writes: its id, whether it was read, its date and its
 * subject.
 */
struct test_mail {
	const char *id;
	int read;
	int64_t date;
	const char *subject;
};

/*
 * One account of the test as the resident keeps it: its directory, the
 * writer's table and queue, the card and the streams of its three folders.
 */
struct test_account {
	char path[PATH_MAX];
	struct ol_db *db;
	struct ol_queue *queue;
	struct ol_card card;
	char inbox[MB_STREAM_ROOM];
	char archive[MB_STREAM_ROOM];
	char trash[MB_STREAM_ROOM];
};

/* The messages one call of the sync gives. */
struct test_feed {
	const struct test_mail *mails;
	size_t count;
	struct ol_item items[TEST_PAGE_MAX];
};

/* How many checks failed so far. */
static int failures;

/* The directory the accounts of the test are made in. */
static const char *test_directory;

static void test_check(int ok, int line, const char *text);
static unsigned test_how(void *context, const struct ol_change *change);
static void test_account_make(struct test_account *account, const char *name, long inbox_unread, long archive_unread, long trash_unread);
static void test_folder_fill(struct mb_folder *folder, const char *id, const char *name, enum mb_role role, long unread, char *stream);
static void test_account_close(struct test_account *account);
static void test_fetch(void *context, const char *mark, int whole, struct ol_page *page, struct ol_outcome *outcome);
static void test_put_mails(struct test_account *account, const char *stream, const struct test_mail *mails, size_t count);
static void test_put_one(struct test_account *account, const char *stream, const char *id, int read, int64_t date);
static void test_key(const char *stream, const char *id, char key[MB_KEY_ROOM]);
static void test_change_store(struct test_account *account, struct ol_change *change);
static void test_change_read(struct test_account *account, const char *key, int read);
static void test_change_move(struct test_account *account, const char *key, const char *from, const char *to);
static void test_change_remove(struct test_account *account, const char *key);
static void test_take(struct test_account *account);
static void test_moved(struct test_account *account, const char *old_key, const char *new_key);
static void test_body_state(struct test_account *account, const char *key, unsigned state, const char *word);
static void test_body_file(struct test_account *account, const char *key, unsigned what, const char *text);
static struct mr_reader *test_reader(struct test_account *account);
static struct mr_view *test_read(struct mr_reader *reader, const char *stream);
static const struct mr_line *test_line(const struct mr_view *view, const char *key);
static const struct mb_folder *test_folder(const struct mr_view *view, const char *stream);
static long test_unread(const struct mr_view *view, const char *stream);
static void test_example(void);
static void test_move(void);
static void test_move_refused(void);
static void test_remove(void);
static void test_read_again(void);
static void test_read_and_move(void);
static void test_moved_away(void);
static void test_moved_back(void);
static void test_unchanged(void);
static void test_odd_tables(void);
static void test_bodies(void);
static void test_many(void);

/*
 * libonline's sync calls these of its session and TLS parts, which need
 * OpenSSL; no case here reaches a service, so they are answered here.
 */
void
ol_outcome_clear(
	struct ol_outcome *outcome)
{
	if (outcome != NULL)
		memset(outcome, 0, sizeof(*outcome));
}

int64_t
ol_clock_ms(
	void)
{
	return 0;
}

int
ol_cancel_is_set(
	const struct ol_cancel *cancel)
{
	(void)cancel;
	return 0;
}

/* Runs every part and tells how many checks failed. */
int
main(
	int argc,
	char **argv)
{
	/* The directory to work in comes from the script. */
	if (argc != 2) {
		printf("mailer-account-read: FAIL (usage)\n");
		return 2;
	}
	test_directory = argv[1];

	/* Runs the parts one after another. */
	test_example();
	test_move();
	test_move_refused();
	test_remove();
	test_read_again();
	test_read_and_move();
	test_moved_away();
	test_moved_back();
	test_unchanged();
	test_odd_tables();
	test_bodies();
	test_many();

	/* Reports the failures. */
	if (failures != 0) {
		printf("mailer-account-read: FAIL (%d)\n", failures);
		return 1;
	}

	/* Succeeded: every check held. */
	printf("mailer-account-read: PASS\n");
	return 0;
}

/* Counts a failed check and says where it was. */
static void
test_check(
	int ok,
	int line,
	const char *text)
{
	/* A held check is silent. */
	if (ok != 0)
		return;

	failures++;
	if (failures <= 40)
		printf("FAIL line %d: %s\n", line, text);
}

/* Tells the queue that sending a change again is harmless; no case sends. */
static unsigned
test_how(
	void *context,
	const struct ol_change *change)
{
	(void)context;
	(void)change;

	return OL_HOW_REPEAT;
}

/* Makes an account with an inbox, an archive and a trash of the unread numbers given. */
static void
test_account_make(
	struct test_account *account,
	const char *name,
	long inbox_unread,
	long archive_unread,
	long trash_unread)
{
	struct ol_queue_ops operations;
	struct mb_folder folders[3];
	struct ol_batch *batch;
	char table[PATH_MAX + 16];
	int made;
	int error;

	memset(account, 0, sizeof(*account));
	(void)snprintf(account->path, sizeof(account->path), "%s/%s", test_directory, name);
	made = mkdir(account->path, 0700);
	CHECK(made == 0);
	(void)snprintf(account->card.id, sizeof(account->card.id), "%s", name);
	account->card.service = 1U;
	(void)snprintf(account->card.address, sizeof(account->card.address), "%s@example.com", name);

	/* The daemon's table and queue, which make incoming/. */
	(void)snprintf(table, sizeof(table), "%s/data.db", account->path);
	error = ol_db_open(table, OL_DB_WRITE, &account->db, NULL);
	CHECK(error == 0);
	memset(&operations, 0, sizeof(operations));
	operations.how = test_how;
	error = ol_queue_open(account->db, account->path, 0U, &operations, NULL, &account->queue);
	CHECK(error == 0);

	/* The folders and what the service can do. */
	test_folder_fill(&folders[0], TEST_INBOX_ID, "Inbox", MB_ROLE_INBOX, inbox_unread, account->inbox);
	test_folder_fill(&folders[1], TEST_ARCHIVE_ID, "Archive", MB_ROLE_ARCHIVE, archive_unread, account->archive);
	test_folder_fill(&folders[2], TEST_TRASH_ID, "Trash", MB_ROLE_TRASH, trash_unread, account->trash);
	error = ol_batch_new(&batch);
	CHECK(error == 0);
	error = mb_folders_put(account->db, batch, folders, 3U);
	CHECK(error == 0);
	error = mb_can_put(batch, MB_CAN_REMOVE | MB_CAN_MOVE);
	CHECK(error == 0);
	error = ol_db_commit(account->db, batch);
	CHECK(error == 0);
	ol_batch_free(batch);
}

/* Fills one folder's record and gives its stream. */
static void
test_folder_fill(
	struct mb_folder *folder,
	const char *id,
	const char *name,
	enum mb_role role,
	long unread,
	char *stream)
{
	int error;

	memset(folder, 0, sizeof(*folder));
	error = mb_stream(id, folder->stream);
	CHECK(error == 0);
	memcpy(stream, folder->stream, MB_STREAM_ROOM);
	folder->id = (char *)id;
	folder->name = (char *)name;
	folder->role = role;
	folder->unread = unread;
}

/* Closes an account. */
static void
test_account_close(
	struct test_account *account)
{
	ol_queue_close(account->queue);
	ol_db_close(account->db);
}

/* Gives the sync one page holding the messages of the feed. */
static void
test_fetch(
	void *context,
	const char *mark,
	int whole,
	struct ol_page *page,
	struct ol_outcome *outcome)
{
	struct test_feed *feed;
	struct mb_item item;
	size_t at;
	int error;

	(void)mark;
	(void)whole;
	feed = context;

	/* Writes each message's record. */
	for (at = 0U; at < feed->count; at++) {
		mb_item_init(&item);
		item.from.name = "Sender";
		item.from.address = "sender@example.com";
		item.subject = (char *)feed->mails[at].subject;
		item.preview = "first words";
		item.date = feed->mails[at].date;
		item.read = feed->mails[at].read;
		feed->items[at].id = (char *)feed->mails[at].id;
		feed->items[at].gone = 0;
		error = mb_item_write(&item, (char **)&feed->items[at].value, &feed->items[at].length);
		CHECK(error == 0);
	}
	page->items = feed->items;
	page->count = feed->count;
	page->done = "done";
	outcome->kind = OL_DONE;
}

/* Writes messages into a folder as the resident's sync does. */
static void
test_put_mails(
	struct test_account *account,
	const char *stream,
	const struct test_mail *mails,
	size_t count)
{
	static struct test_feed feed;
	struct ol_outcome outcome;
	size_t done;
	size_t at;
	int again;
	int error;

	for (done = 0U; done < count; done += feed.count) {
		feed.mails = mails + done;
		feed.count = count - done;
		if (feed.count > TEST_PAGE_MAX)
			feed.count = TEST_PAGE_MAX;

		memset(&outcome, 0, sizeof(outcome));
		again = 0;
		error = ol_sync_run(account->db, NULL, stream, "all", test_fetch, &feed, NULL, &again, &outcome);
		CHECK(error == 0);
		CHECK(outcome.kind == OL_DONE);
		for (at = 0U; at < feed.count; at++)
			free(feed.items[at].value);
	}
}

/* Writes one message with its id as its subject. */
static void
test_put_one(
	struct test_account *account,
	const char *stream,
	const char *id,
	int read,
	int64_t date)
{
	struct test_mail mail;

	mail.id = id;
	mail.read = read;
	mail.date = date;
	mail.subject = id;
	test_put_mails(account, stream, &mail, 1U);
}

/* Makes the key of a message. */
static void
test_key(
	const char *stream,
	const char *id,
	char key[MB_KEY_ROOM])
{
	int error;

	error = mb_key(stream, id, key);
	CHECK(error == 0);
}

/* Stores a change as the window does and releases it. */
static void
test_change_store(
	struct test_account *account,
	struct ol_change *change)
{
	char uuid[37];
	int error;

	uuid[0] = '\0';
	change->added = 1000;
	error = ol_incoming_put(account->path, change, -1, uuid);
	CHECK(error == 0);
	ol_change_clear(change);
}

/* Stores a change of marking a message read or unread. */
static void
test_change_read(
	struct test_account *account,
	const char *key,
	int read)
{
	struct ol_change change;
	int error;

	error = mb_change_read(key, read, &change);
	CHECK(error == 0);
	test_change_store(account, &change);
}

/* Stores a change of moving a message from one folder to another. */
static void
test_change_move(
	struct test_account *account,
	const char *key,
	const char *from,
	const char *to)
{
	struct ol_change change;
	int error;

	error = mb_change_move(key, from, to, &change);
	CHECK(error == 0);
	test_change_store(account, &change);
}

/* Stores a change of removing a message for good. */
static void
test_change_remove(
	struct test_account *account,
	const char *key)
{
	struct ol_change change;
	int error;

	error = mb_change_remove(key, &change);
	CHECK(error == 0);
	test_change_store(account, &change);
}

/* Lets the daemon take what waits in incoming/. */
static void
test_take(
	struct test_account *account)
{
	unsigned taken;
	int error;

	taken = 0U;
	error = ol_queue_take(account->queue, &taken);
	CHECK(error == 0);
}

/* Marks that a message now stands under another key. */
static void
test_moved(
	struct test_account *account,
	const char *old_key,
	const char *new_key)
{
	struct ol_batch *batch;
	int error;

	error = ol_batch_new(&batch);
	CHECK(error == 0);
	error = mb_moved_put(batch, old_key, new_key);
	CHECK(error == 0);
	error = ol_db_commit(account->db, batch);
	CHECK(error == 0);
	ol_batch_free(batch);
}

/* Marks how far a message's body is. */
static void
test_body_state(
	struct test_account *account,
	const char *key,
	unsigned state,
	const char *word)
{
	struct ol_batch *batch;
	int error;

	error = ol_batch_new(&batch);
	CHECK(error == 0);
	error = mb_body_state_put(batch, key, state, word, 0);
	CHECK(error == 0);
	error = ol_db_commit(account->db, batch);
	CHECK(error == 0);
	ol_batch_free(batch);
}

/* Writes a file of a message's body, making body/ and its subdirectory. */
static void
test_body_file(
	struct test_account *account,
	const char *key,
	unsigned what,
	const char *text)
{
	char path[PATH_MAX];
	char folder[PATH_MAX + 16];
	char *slash;
	FILE *file;
	size_t length;
	size_t written;
	int error;
	int made;
	int closed;

	error = mb_body_path(account->path, key, what, path, sizeof(path));
	CHECK(error == 0);
	(void)snprintf(folder, sizeof(folder), "%s/body", account->path);
	made = mkdir(folder, 0700);
	CHECK(made == 0 || errno == EEXIST);
	(void)snprintf(folder, sizeof(folder), "%s", path);
	slash = strrchr(folder, '/');
	CHECK(slash != NULL);
	*slash = '\0';
	made = mkdir(folder, 0700);
	CHECK(made == 0 || errno == EEXIST);

	file = fopen(path, "wb");
	CHECK(file != NULL);
	length = strlen(text);
	written = fwrite(text, 1U, length, file);
	CHECK(written == length);
	closed = fclose(file);
	CHECK(closed == 0);
}

/* Opens a reader of an account. */
static struct mr_reader *
test_reader(
	struct test_account *account)
{
	struct mr_reader *reader;
	int error;

	reader = NULL;
	error = mr_reader_open(account->path, &account->card, &reader);
	CHECK(error == 0);
	return reader;
}

/* Reads a folder, which must give a view. */
static struct mr_view *
test_read(
	struct mr_reader *reader,
	const char *stream)
{
	struct mr_view *view;
	int error;

	view = NULL;
	error = mr_reader_read(reader, stream, &view);
	CHECK(error == 0);
	CHECK(view != NULL);
	if (view == NULL)
		exit(1);
	return view;
}

/* Gives the line of a key, or NULL. */
static const struct mr_line *
test_line(
	const struct mr_view *view,
	const char *key)
{
	size_t at;

	for (at = 0U; at < view->count; at++) {
		if (strcmp(view->lines[at].key, key) == 0)
			return &view->lines[at];
	}
	return NULL;
}

/* Gives the folder of a stream, or NULL. */
static const struct mb_folder *
test_folder(
	const struct mr_view *view,
	const char *stream)
{
	size_t at;

	for (at = 0U; at < view->folder_count; at++) {
		if (strcmp(view->folders[at].stream, stream) == 0)
			return &view->folders[at];
	}
	return NULL;
}

/* Gives a folder's unread number, or -100. */
static long
test_unread(
	const struct mr_view *view,
	const char *stream)
{
	const struct mb_folder *folder;

	folder = test_folder(view, stream);
	if (folder == NULL)
		return -100;
	return (long)folder->unread;
}

/*
 * The example: the inbox is told 3 unread; M1 (unread), M2 (read) and M3
 * (unread) are in it.  M1 waits to be marked read (taken into the queue) and
 * M2 to be moved to the archive (still in incoming/).
 *
 * The inbox then shows M1 (read, waiting) and M3, newest first, with 3 - 1 = 2
 * unread; the archive shows M2 with 0 unread, since M2 was read.
 */
static void
test_example(void)
{
	struct test_account account;
	struct mr_reader *reader;
	struct mr_view *view;
	const struct mr_line *line;
	char m1[MB_KEY_ROOM];
	char m2[MB_KEY_ROOM];
	char m3[MB_KEY_ROOM];

	test_account_make(&account, "example", 3, 0, 0);
	test_put_one(&account, account.inbox, "M1", 0, 3000);
	test_put_one(&account, account.inbox, "M2", 1, 2000);
	test_put_one(&account, account.inbox, "M3", 0, 1000);
	test_key(account.inbox, "M1", m1);
	test_key(account.inbox, "M2", m2);
	test_key(account.inbox, "M3", m3);
	test_change_read(&account, m1, 1);
	test_take(&account);
	test_change_move(&account, m2, account.inbox, account.archive);

	reader = test_reader(&account);
	view = test_read(reader, account.inbox);
	CHECK(strcmp(view->card.id, "example") == 0);
	CHECK(strcmp(view->stream, account.inbox) == 0);
	CHECK(view->can == (MB_CAN_REMOVE | MB_CAN_MOVE));
	CHECK(view->refused == 0U);
	CHECK(view->count == 2U);
	CHECK(strcmp(view->lines[0].key, m1) == 0);
	CHECK(strcmp(view->lines[1].key, m3) == 0);
	CHECK(view->lines[0].marks == MR_WAITING);
	CHECK(view->lines[0].item.read == 1);
	CHECK(view->lines[1].marks == 0U);
	CHECK(view->lines[1].item.read == 0);
	CHECK(test_unread(view, account.inbox) == 2);
	CHECK(test_unread(view, account.archive) == 0);
	mr_view_free(view);

	view = test_read(reader, account.archive);
	CHECK(view->count == 1U);
	line = test_line(view, m2);
	CHECK(line != NULL);
	if (line != NULL) {
		CHECK(line->marks == MR_WAITING);
		CHECK(line->item.read == 1);
	}
	CHECK(test_unread(view, account.inbox) == 2);
	CHECK(test_unread(view, account.archive) == 0);
	mr_view_free(view);

	/* A folder the account no longer has shows no message. */
	view = test_read(reader, "0123456789abcdef");
	CHECK(view->count == 0U);
	CHECK(strcmp(view->stream, "0123456789abcdef") == 0);
	mr_view_free(view);

	/* No folder asked: the folders alone. */
	view = test_read(reader, "");
	CHECK(view->count == 0U);
	CHECK(view->folder_count == 3U);
	mr_view_free(view);

	mr_reader_close(reader);
	test_account_close(&account);
}

/* A move that waits takes the message and its unread number to the other folder. */
static void
test_move(void)
{
	struct test_account account;
	struct mr_reader *reader;
	struct mr_view *view;
	char key[MB_KEY_ROOM];

	test_account_make(&account, "move", 1, 0, 0);
	test_put_one(&account, account.inbox, "M", 0, 100);
	test_key(account.inbox, "M", key);
	test_change_move(&account, key, account.inbox, account.archive);

	reader = test_reader(&account);
	view = test_read(reader, account.inbox);
	CHECK(view->count == 0U);
	CHECK(test_unread(view, account.inbox) == 0);
	CHECK(test_unread(view, account.archive) == 1);
	mr_view_free(view);
	view = test_read(reader, account.archive);
	CHECK(view->count == 1U);
	CHECK(view->lines[0].marks == MR_WAITING);
	CHECK(strcmp(view->lines[0].key, key) == 0);
	mr_view_free(view);
	mr_reader_close(reader);
	test_account_close(&account);
}

/* A move the service refused leaves the message where the service has it. */
static void
test_move_refused(void)
{
	struct test_account account;
	struct mr_reader *reader;
	struct mr_view *view;
	char key[MB_KEY_ROOM];
	int error;

	test_account_make(&account, "refused", 1, 0, 0);
	test_put_one(&account, account.inbox, "M", 0, 100);
	test_key(account.inbox, "M", key);
	test_change_move(&account, key, account.inbox, account.archive);
	test_take(&account);
	error = ol_queue_hold(account.queue, "account");
	CHECK(error == 0);

	reader = test_reader(&account);
	view = test_read(reader, account.inbox);
	CHECK(view->count == 1U);
	CHECK(view->lines[0].marks == MR_REFUSED);
	CHECK(view->refused == 1U);
	CHECK(test_unread(view, account.inbox) == 1);
	CHECK(test_unread(view, account.archive) == 0);
	mr_view_free(view);
	view = test_read(reader, account.archive);
	CHECK(view->count == 0U);
	mr_view_free(view);
	mr_reader_close(reader);
	test_account_close(&account);
}

/* A removal for good that waits leaves the message in no folder. */
static void
test_remove(void)
{
	struct test_account account;
	struct mr_reader *reader;
	struct mr_view *view;
	char key[MB_KEY_ROOM];

	test_account_make(&account, "remove", 0, 0, 1);
	test_put_one(&account, account.trash, "M", 0, 100);
	test_key(account.trash, "M", key);
	test_change_remove(&account, key);

	reader = test_reader(&account);
	view = test_read(reader, account.trash);
	CHECK(view->count == 0U);
	CHECK(test_unread(view, account.trash) == 0);
	CHECK(test_unread(view, account.inbox) == 0);
	mr_view_free(view);
	view = test_read(reader, account.inbox);
	CHECK(view->count == 0U);
	mr_view_free(view);
	view = test_read(reader, account.archive);
	CHECK(view->count == 0U);
	mr_view_free(view);
	mr_reader_close(reader);
	test_account_close(&account);
}

/* Marked read and unread again: unread, waiting, and the number as before. */
static void
test_read_again(void)
{
	struct test_account account;
	struct mr_reader *reader;
	struct mr_view *view;
	char key[MB_KEY_ROOM];

	test_account_make(&account, "again", 1, 0, 0);
	test_put_one(&account, account.inbox, "M", 0, 100);
	test_key(account.inbox, "M", key);
	test_change_read(&account, key, 1);
	test_take(&account);
	test_change_read(&account, key, 0);

	reader = test_reader(&account);
	view = test_read(reader, account.inbox);
	CHECK(view->count == 1U);
	CHECK(view->lines[0].item.read == 0);
	CHECK(view->lines[0].marks == MR_WAITING);
	CHECK(test_unread(view, account.inbox) == 1);
	mr_view_free(view);
	mr_reader_close(reader);
	test_account_close(&account);
}

/* Read and moved: in the other folder, read, and no number keeps it. */
static void
test_read_and_move(void)
{
	struct test_account account;
	struct mr_reader *reader;
	struct mr_view *view;
	char key[MB_KEY_ROOM];

	test_account_make(&account, "both", 1, 0, 0);
	test_put_one(&account, account.inbox, "M", 0, 100);
	test_key(account.inbox, "M", key);
	test_change_read(&account, key, 1);
	test_change_move(&account, key, account.inbox, account.archive);

	reader = test_reader(&account);
	view = test_read(reader, account.archive);
	CHECK(view->count == 1U);
	CHECK(view->lines[0].item.read == 1);
	CHECK(view->lines[0].marks == MR_WAITING);
	CHECK(test_unread(view, account.inbox) == 0);
	CHECK(test_unread(view, account.archive) == 0);
	mr_view_free(view);
	mr_reader_close(reader);
	test_account_close(&account);
}

/*
 * The service moved M to the archive under a new key, and the inbox's
 * changes have not been read from it yet: M is in the archive once and not in
 * the inbox.  While the new message is not there, M stays in the inbox.
 */
static void
test_moved_away(void)
{
	struct test_account account;
	struct mr_reader *reader;
	struct mr_view *view;
	char old_key[MB_KEY_ROOM];
	char new_key[MB_KEY_ROOM];

	test_account_make(&account, "moved", 0, 1, 0);
	test_put_one(&account, account.inbox, "M", 0, 100);
	test_key(account.inbox, "M", old_key);
	test_key(account.archive, "Mn", new_key);

	/* The mark is there, the new message is not yet. */
	test_moved(&account, old_key, new_key);
	reader = test_reader(&account);
	view = test_read(reader, account.inbox);
	CHECK(view->count == 1U);
	mr_view_free(view);

	/* The new message arrives. */
	test_put_one(&account, account.archive, "Mn", 0, 100);
	view = test_read(reader, account.inbox);
	CHECK(view->count == 0U);
	mr_view_free(view);
	view = test_read(reader, account.archive);
	CHECK(view->count == 1U);
	CHECK(strcmp(view->lines[0].key, new_key) == 0);
	mr_view_free(view);

	/* A move still in the queue adds no second copy, and counts nothing twice. */
	test_change_move(&account, old_key, account.inbox, account.archive);
	test_take(&account);
	view = test_read(reader, account.archive);
	CHECK(view->count == 1U);
	CHECK(test_unread(view, account.archive) == 1);
	CHECK(test_unread(view, account.inbox) == 0);
	mr_view_free(view);
	view = test_read(reader, account.inbox);
	CHECK(view->count == 0U);
	mr_view_free(view);

	mr_reader_close(reader);
	test_account_close(&account);
}

/* Moved to the archive and back: in the inbox once, and nowhere else. */
static void
test_moved_back(void)
{
	struct test_account account;
	struct mr_reader *reader;
	struct mr_view *view;
	char key[MB_KEY_ROOM];

	test_account_make(&account, "back", 1, 0, 0);
	test_put_one(&account, account.inbox, "M", 0, 100);
	test_key(account.inbox, "M", key);
	test_change_move(&account, key, account.inbox, account.archive);
	test_take(&account);
	test_change_move(&account, key, account.archive, account.inbox);

	reader = test_reader(&account);
	view = test_read(reader, account.inbox);
	CHECK(view->count == 1U);
	CHECK(view->lines[0].marks == MR_WAITING);
	CHECK(test_unread(view, account.inbox) == 1);
	CHECK(test_unread(view, account.archive) == 0);
	mr_view_free(view);
	view = test_read(reader, account.archive);
	CHECK(view->count == 0U);
	mr_view_free(view);
	mr_reader_close(reader);
	test_account_close(&account);
}

/* A second reading of the same is nothing; a folder, a message or a change makes a view. */
static void
test_unchanged(void)
{
	struct test_account account;
	struct mr_reader *reader;
	struct mr_view *view;
	char key[MB_KEY_ROOM];
	int error;

	test_account_make(&account, "unchanged", 1, 0, 0);
	test_put_one(&account, account.inbox, "M", 0, 100);
	test_key(account.inbox, "M", key);

	reader = test_reader(&account);
	view = test_read(reader, account.inbox);
	mr_view_free(view);
	view = NULL;
	error = mr_reader_read(reader, account.inbox, &view);
	CHECK(error == 0);
	CHECK(view == NULL);

	view = test_read(reader, account.archive);
	mr_view_free(view);
	view = test_read(reader, account.inbox);
	CHECK(view->count == 1U);
	mr_view_free(view);

	test_put_one(&account, account.inbox, "N", 0, 200);
	view = test_read(reader, account.inbox);
	CHECK(view->count == 2U);
	CHECK(strcmp(view->lines[0].item.subject, "N") == 0);
	mr_view_free(view);

	/* A change the window stored is seen, though the table did not move. */
	test_change_read(&account, key, 1);
	view = test_read(reader, account.inbox);
	CHECK(view->count == 2U);
	mr_view_free(view);
	error = mr_reader_read(reader, account.inbox, &view);
	CHECK(error == 0);
	CHECK(view == NULL);

	mr_reader_close(reader);
	test_account_close(&account);
}

/*
 * A folder the service numbers nothing of is counted; a broken record hides
 * only itself; no table, a newer table and a newer record are refused.
 */
static void
test_odd_tables(void)
{
	struct test_account account;
	struct ol_card card;
	struct mr_reader *reader;
	struct mr_view *view;
	struct ol_batch *batch;
	char path[PATH_MAX];
	char table[PATH_MAX + 16];
	char broken[MB_KEY_ROOM];
	FILE *file;
	int error;
	int made;

	test_account_make(&account, "odd", -1, 0, 0);
	test_put_one(&account, account.inbox, "A", 0, 100);
	test_put_one(&account, account.inbox, "B", 0, 200);
	test_put_one(&account, account.inbox, "C", 1, 300);

	/* A record with the head of an item and no sense in it. */
	test_key(account.inbox, "Z", broken);
	error = ol_batch_new(&batch);
	CHECK(error == 0);
	error = ol_batch_put(batch, broken, "L0000000001\nnot json", 20U);
	CHECK(error == 0);
	error = ol_db_commit(account.db, batch);
	CHECK(error == 0);
	ol_batch_free(batch);

	reader = test_reader(&account);
	view = test_read(reader, account.inbox);
	CHECK(view->count == 3U);
	CHECK(test_unread(view, account.inbox) == 2);
	CHECK(strcmp(view->lines[0].item.subject, "C") == 0);
	CHECK(strcmp(view->lines[2].item.subject, "A") == 0);
	mr_view_free(view);

	/* A folder's record of a newer version refuses the whole reading. */
	(void)snprintf(path, sizeof(path), "k/folder/%s", account.inbox);
	error = ol_batch_new(&batch);
	CHECK(error == 0);
	error = ol_batch_put(batch, path, "{\"v\":99}", 8U);
	CHECK(error == 0);
	error = ol_db_commit(account.db, batch);
	CHECK(error == 0);
	ol_batch_free(batch);
	view = NULL;
	error = mr_reader_read(reader, account.inbox, &view);
	CHECK(error == ENOTSUP);
	CHECK(view == NULL);
	mr_reader_close(reader);
	test_account_close(&account);

	/* An account the resident has not written yet. */
	memset(&card, 0, sizeof(card));
	(void)snprintf(path, sizeof(path), "%s/empty", test_directory);
	made = mkdir(path, 0700);
	CHECK(made == 0);
	reader = NULL;
	error = mr_reader_open(path, &card, &reader);
	CHECK(error == ENOENT);
	CHECK(reader == NULL);

	/* A table of a newer version is refused and left as it is. */
	(void)snprintf(table, sizeof(table), "%s/data.db", path);
	file = fopen(table, "wb");
	CHECK(file != NULL);
	if (file != NULL) {
		(void)fputs("OLDB0002nonce123OLDB0002nonce123", file);
		(void)fclose(file);
	}
	error = mr_reader_open(path, &card, &reader);
	CHECK(error == ENOTSUP);
	CHECK(reader == NULL);
}

/*
 * The bodies: a whole message with a Japanese subject, its words and one
 * attached file; words alone; a failure; a file that is gone; a
 * message that was moved.
 */
static void
test_bodies(void)
{
	static const char message[] =
		"From: =?UTF-8?B?5pel5pys6Kqe?= <sender@example.com>\r\n"
		"To: to@example.com\r\n"
		"Subject: =?UTF-8?B?5pel5pys6Kqe?=\r\n"
		"MIME-Version: 1.0\r\n"
		"Content-Type: multipart/mixed; boundary=\"b1\"\r\n"
		"\r\n"
		"--b1\r\n"
		"Content-Type: text/plain; charset=utf-8\r\n"
		"Content-Transfer-Encoding: 8bit\r\n"
		"\r\n"
		"\xe6\x9c\xac\xe6\x96\x87 of the message\r\n"
		"--b1\r\n"
		"Content-Type: text/plain; name=\"report.txt\"\r\n"
		"Content-Disposition: attachment; filename=\"report.txt\"\r\n"
		"Content-Transfer-Encoding: base64\r\n"
		"\r\n"
		"aGVsbG8=\r\n"
		"--b1--\r\n";
	struct test_account account;
	struct mr_reader *reader;
	struct mr_view *view;
	struct mr_body body;
	char whole[MB_KEY_ROOM];
	char words[MB_KEY_ROOM];
	char failed[MB_KEY_ROOM];
	char gone[MB_KEY_ROOM];
	char old_key[MB_KEY_ROOM];
	char new_key[MB_KEY_ROOM];
	int error;

	test_account_make(&account, "bodies", 0, 0, 0);
	test_put_one(&account, account.inbox, "W", 1, 100);
	test_put_one(&account, account.inbox, "T", 1, 100);
	test_put_one(&account, account.inbox, "F", 1, 100);
	test_put_one(&account, account.inbox, "G", 1, 100);
	test_put_one(&account, account.inbox, "O", 1, 100);
	test_put_one(&account, account.archive, "New", 1, 100);
	test_key(account.inbox, "W", whole);
	test_key(account.inbox, "T", words);
	test_key(account.inbox, "F", failed);
	test_key(account.inbox, "G", gone);
	test_key(account.inbox, "O", old_key);
	test_key(account.archive, "New", new_key);

	test_body_file(&account, whole, MB_BODY_WHOLE, message);
	test_body_state(&account, whole, MB_BODY_THERE, "");
	test_body_file(&account, words, MB_BODY_WORDS, "only the words\n");
	test_body_state(&account, words, MB_BODY_TEXT, "");
	test_body_state(&account, failed, MB_BODY_FAILED, "gone");
	test_body_state(&account, gone, MB_BODY_THERE, "");
	test_moved(&account, old_key, new_key);
	test_body_file(&account, new_key, MB_BODY_WORDS, "moved words");
	test_body_state(&account, new_key, MB_BODY_TEXT, "");

	reader = test_reader(&account);
	view = test_read(reader, account.inbox);
	mr_view_free(view);

	error = mr_reader_body(reader, whole, &body);
	CHECK(error == 0);
	CHECK(body.state == MB_BODY_THERE);
	CHECK(strcmp(body.parsed.subject, "\xe6\x97\xa5\xe6\x9c\xac\xe8\xaa\x9e") == 0);
	CHECK(body.parsed.body != NULL && strstr(body.parsed.body, "\xe6\x9c\xac\xe6\x96\x87 of the message") != NULL);
	CHECK(strcmp(body.parsed.file_name, "report.txt") == 0);
	/* The size is estimated from the 8 encoded characters: 8 / 4 * 3. */
	CHECK(body.parsed.file_size == 6U);
	mr_body_clear(&body);
	CHECK(body.parsed.body == NULL);

	error = mr_reader_body(reader, words, &body);
	CHECK(error == 0);
	CHECK(body.state == MB_BODY_TEXT);
	CHECK(body.parsed.body != NULL && strcmp(body.parsed.body, "only the words\n") == 0);
	mr_body_clear(&body);

	error = mr_reader_body(reader, failed, &body);
	CHECK(error == 0);
	CHECK(body.state == MB_BODY_FAILED);
	CHECK(strcmp(body.word, "gone") == 0);
	mr_body_clear(&body);

	error = mr_reader_body(reader, gone, &body);
	CHECK(error == 0);
	CHECK(body.state == MB_BODY_NOT_ASKED);
	CHECK(body.parsed.body == NULL);
	mr_body_clear(&body);

	error = mr_reader_body(reader, old_key, &body);
	CHECK(error == 0);
	CHECK(body.state == MB_BODY_TEXT);
	CHECK(body.parsed.body != NULL && strcmp(body.parsed.body, "moved words") == 0);
	mr_body_clear(&body);

	/* A message nothing was asked of. */
	error = mr_reader_body(reader, "i/0123456789abcdef/none", &body);
	CHECK(error == 0);
	CHECK(body.state == MB_BODY_NOT_ASKED);
	mr_body_clear(&body);

	mr_reader_close(reader);
	test_account_close(&account);
}

/* Reads a folder of 5,000 messages and prints how long it took. */
static void
test_many(void)
{
	static struct test_mail mails[5000];
	static char ids[5000][16];
	struct test_account account;
	struct mr_reader *reader;
	struct mr_view *view;
	struct timespec start;
	struct timespec end;
	long milliseconds;
	size_t at;

	for (at = 0U; at < 5000U; at++) {
		(void)snprintf(ids[at], sizeof(ids[at]), "N%05zu", at);
		mails[at].id = ids[at];
		mails[at].read = 0;
		mails[at].date = (int64_t)at;
		mails[at].subject = "one of many";
	}
	test_account_make(&account, "many", 5000, 0, 0);
	test_put_mails(&account, account.inbox, mails, 5000U);

	reader = test_reader(&account);
	(void)clock_gettime(CLOCK_MONOTONIC, &start);
	view = test_read(reader, account.inbox);
	(void)clock_gettime(CLOCK_MONOTONIC, &end);
	milliseconds = (long)(end.tv_sec - start.tv_sec) * 1000L + (end.tv_nsec - start.tv_nsec) / 1000000L;
	printf("account-read: 5000 messages read in %ld ms\n", milliseconds);
	CHECK(view->count == 5000U);
	CHECK(strcmp(view->lines[0].item.subject, "one of many") == 0);
	CHECK(view->lines[0].item.date == 4999);
	mr_view_free(view);
	mr_reader_close(reader);
	test_account_close(&account);
}
