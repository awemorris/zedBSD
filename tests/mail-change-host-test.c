/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of how the changes of Mail reach a service (mailsync/change.c),
 * with the real table and the real queue and a service made of C functions.
 *
 * The service keeps one message (folder, read flag, id) and counts its
 * requests in files, so that a child process may die at any step.  "What the
 * window shows" is the live items of all folders, their keys followed through
 * the marks of moves.
 *
 * C1 to C10 are the cases of the changes; K1 kills a move at every step.
 * No name of a real account or server is used.
 */

#include "userland/desktop/libonline/db.h"
#include "userland/desktop/libonline/queue.h"
#include "userland/desktop/libonline/sync.h"
#include "userland/desktop/mailsync/change.h"
#include "userland/desktop/mailsync/send.h"
#include "userland/desktop/mailsync/waiting.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#define PATH_ROOM	1024U
#define TEST_EPOCH	1700000000LL
#define MAIL_ID		"M1"
#define NEW_ID		"M1-moved"
#define BODY_TEXT	"Subject: test\r\n\r\nbody\r\n"

/* What the next request of a kind does, once. */
#define NEXT_OK		0
#define NEXT_CUT_DONE	1	/* made, and the answer is cut */
#define NEXT_CUT_LOST	2	/* cut, and not made */
#define NEXT_MISSING	3
#define NEXT_CONFLICT	4
#define NEXT_REFUSED	5
#define NEXT_OFFLINE	6

/* The folders of the account. */
enum { INBOX, ARCHIVE, TRASH, SENT, FOLDERS };

/* What the service has of the message. */
struct server_mail {
	int folder;
	int read;
	int exists;
	char id[32];
};

/* The service of one scenario. */
struct fake {
	char directory[PATH_ROOM];
	int next_read;
	int next_move;
	int next_remove;
	int next_where;
	int later_move;		/* every move after the first, when not NEXT_OK */
	int new_ids;		/* a moved message gets a new id */
	int send_copy_offline;	/* the first copy of a send finds no network */
};

/* One account being tested. */
struct account {
	char directory[PATH_ROOM];
	struct ol_db *db;
	struct ol_queue *queue;
	struct mail_change change;
};

static int failures;
static struct fake service;
static const char *test_root;
static int scenario_number;
static int step_count;
static int crash_at;
static int64_t test_time = TEST_EPOCH;
static char streams[FOLDERS][MB_STREAM_ROOM];
static const char *const folder_ids[FOLDERS] = { "folder-inbox", "folder-archive", "folder-trash", "folder-sent" };
static char touched_log[4096];

#define CHECK(condition) do { \
	if (!(condition)) { \
		failures++; \
		fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition); \
	} \
} while (0)

static void
step(
	void)
{
	step_count++;
	if (crash_at != 0 && step_count == crash_at)
		_exit(7);
}

void
mail_send_test_stop(
	const char *tag)
{
	(void)tag;
	step();
}

void
mail_change_test_stop(
	const char *tag)
{
	(void)tag;
	step();
}

void
ol_test_stop_hook(
	const char *tag)
{
	(void)tag;
	step();
}

/* ----- the service's state ----- */

static void
server_path(
	const char *name,
	char path[PATH_ROOM + 64])
{
	snprintf(path, PATH_ROOM + 64, "%s/%s", service.directory, name);
}

static void
server_load(
	struct server_mail *mail)
{
	char path[PATH_ROOM + 64];
	int fd;

	server_path("mail", path);
	fd = open(path, O_RDONLY);
	if (fd < 0 || read(fd, mail, sizeof(*mail)) != (ssize_t)sizeof(*mail))
		exit(2);
	close(fd);
}

static void
server_save(
	const struct server_mail *mail)
{
	char path[PATH_ROOM + 64];
	int fd;

	server_path("mail", path);
	fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
	if (fd < 0 || write(fd, mail, sizeof(*mail)) != (ssize_t)sizeof(*mail))
		exit(2);
	close(fd);
}

static void
note(
	const char *name)
{
	char path[PATH_ROOM + 64];
	int fd;

	server_path(name, path);
	fd = open(path, O_WRONLY | O_CREAT | O_APPEND, 0600);
	if (fd < 0 || write(fd, "x\n", 2U) != 2)
		exit(2);
	close(fd);
}

static int
count(
	const char *name)
{
	char path[PATH_ROOM + 64];
	struct stat st;

	server_path(name, path);
	if (stat(path, &st) != 0)
		return 0;
	return (int)(st.st_size / 2);
}

/* Takes what the next request does, once. */
static int
take(
	int *next)
{
	int what;

	what = *next;
	*next = NEXT_OK;
	return what;
}

/* The answers that make no change; 0: the request goes on. */
static int
answer(
	int what,
	struct ol_outcome *outcome)
{
	switch (what) {
	case NEXT_MISSING:
		outcome->kind = OL_MISSING;
		return 1;
	case NEXT_CONFLICT:
		outcome->kind = OL_CONFLICT;
		outcome->status = 409;
		return 1;
	case NEXT_REFUSED:
		outcome->kind = OL_REFUSED;
		snprintf(outcome->word, sizeof(outcome->word), "read_only");
		return 1;
	case NEXT_OFFLINE:
		outcome->kind = OL_OFFLINE;
		return 1;
	case NEXT_CUT_LOST:
		outcome->kind = OL_UNKNOWN;
		outcome->reply.sent = 1;
		return 1;
	default:
		return 0;
	}
}

static int
found_mail(
	const char *id,
	struct server_mail *mail,
	struct ol_outcome *outcome)
{
	server_load(mail);
	if (mail->exists == 0 || strcmp(mail->id, id) != 0) {
		outcome->kind = OL_MISSING;
		return 0;
	}
	return 1;
}

static void
fake_read(
	struct mail_line *line,
	const char *stream,
	const char *id,
	int flag,
	struct ol_outcome *outcome)
{
	struct server_mail mail;
	int what;

	(void)line;
	(void)stream;
	step();
	note("read");
	what = take(&service.next_read);
	if (answer(what, outcome) != 0 || found_mail(id, &mail, outcome) == 0)
		return;
	mail.read = flag;
	server_save(&mail);
	outcome->kind = what == NEXT_CUT_DONE ? OL_UNKNOWN : OL_DONE;
	step();
}

static void
fake_move(
	struct mail_line *line,
	const char *stream,
	const char *id,
	const struct mb_folder *to,
	char **new_id,
	struct ol_outcome *outcome)
{
	struct server_mail mail;
	int what;
	int folder;

	(void)line;
	(void)stream;
	step();
	note("move");
	what = take(&service.next_move);
	if (what == NEXT_OK)
		what = service.later_move;
	if (answer(what, outcome) != 0 || found_mail(id, &mail, outcome) == 0)
		return;
	for (folder = 0; folder < FOLDERS; folder++) {
		if (strcmp(to->stream, streams[folder]) == 0)
			mail.folder = folder;
	}
	if (service.new_ids != 0) {
		snprintf(mail.id, sizeof(mail.id), "%s", NEW_ID);
		*new_id = strdup(NEW_ID);
	}
	server_save(&mail);
	outcome->kind = what == NEXT_CUT_DONE ? OL_UNKNOWN : OL_DONE;
	step();
}

static void
fake_remove(
	struct mail_line *line,
	const char *stream,
	const char *id,
	struct ol_outcome *outcome)
{
	struct server_mail mail;
	int what;

	(void)line;
	(void)stream;
	step();
	note("remove");
	what = take(&service.next_remove);
	if (answer(what, outcome) != 0 || found_mail(id, &mail, outcome) == 0)
		return;
	mail.exists = 0;
	server_save(&mail);
	outcome->kind = what == NEXT_CUT_DONE ? OL_UNKNOWN : OL_DONE;
	step();
}

static void
fake_where(
	struct mail_line *line,
	const char *stream,
	const char *id,
	char now[MB_STREAM_ROOM],
	struct ol_outcome *outcome)
{
	struct server_mail mail;

	(void)line;
	(void)stream;
	step();
	note("where");
	if (answer(take(&service.next_where), outcome) != 0 || found_mail(id, &mail, outcome) == 0)
		return;
	memcpy(now, streams[mail.folder], MB_STREAM_ROOM);
	outcome->kind = OL_DONE;
}

/* ----- the service's sending ----- */

static unsigned
fake_deliver(
	void *context,
	struct mail_sending *sending,
	const struct ol_change *change,
	const char *payload,
	const struct mail_stage *stage,
	struct ol_outcome *outcome)
{
	(void)context;
	(void)change;
	(void)payload;
	(void)stage;
	if (mail_send_commit(sending) != 0)
		return MAIL_DELIVER_NOT_ASKED;
	note("deliver");
	outcome->status = 202;
	outcome->kind = OL_DONE;
	return MAIL_DELIVER_ACCEPTED;
}

static unsigned
fake_arrived(
	void *context,
	const struct ol_change *change,
	const struct mail_stage *stage,
	struct ol_outcome *outcome)
{
	(void)context;
	(void)change;
	(void)stage;
	outcome->kind = OL_DONE;
	return MAIL_NO_PROOF;
}

static void
fake_copy(
	void *context,
	const struct ol_change *change,
	const char *payload,
	struct ol_outcome *outcome)
{
	(void)context;
	(void)change;
	(void)payload;
	note("copy");
	outcome->kind = OL_DONE;
	if (service.send_copy_offline != 0) {
		service.send_copy_offline = 0;
		outcome->kind = OL_OFFLINE;
	}
}

static const struct mail_sender fake_sender = {
	NULL, fake_deliver, fake_arrived, fake_copy, NULL, 1
};

static const struct mail_remote writable = {
	"fake", NULL, NULL, NULL, "s", NULL, NULL, NULL,
	fake_read, fake_move, fake_remove, fake_where, &fake_sender
};

static const struct mail_remote unwritable = {
	"fake", NULL, NULL, NULL, "s", NULL, NULL, NULL,
	NULL, NULL, NULL, NULL, NULL
};

/* ----- the account ----- */

static int64_t
test_clock(
	void)
{
	return test_time;
}

static void
fake_touched(
	void *context,
	const char *stream)
{
	(void)context;
	strcat(touched_log, "[");
	strcat(touched_log, stream);
	strcat(touched_log, "]");
}

static int
was_touched(
	const char *stream)
{
	char mark[32];

	snprintf(mark, sizeof(mark), "[%s]", stream);
	return strstr(touched_log, mark) != NULL;
}

static const struct ol_queue_ops queue_ops = {
	mail_change_how, mail_change_send, mail_change_probe, mail_change_now,
	mail_change_same, mail_change_conflict, mail_change_join, NULL
};

static void
account_open(
	struct account *account,
	const struct mail_remote *remote)
{
	char path[PATH_ROOM + 64];
	unsigned damaged;

	snprintf(path, sizeof(path), "%s/data.db", account->directory);
	if (ol_db_open(path, OL_DB_WRITE, &account->db, &damaged) != 0)
		exit(2);
	memset(&account->change, 0, sizeof(account->change));
	if (ol_queue_open(account->db, account->directory, 0U, &queue_ops, &account->change, &account->queue) != 0)
		exit(2);
	account->change.line.db = account->db;
	account->change.line.directory = account->directory;
	account->change.line.now = test_clock;
	account->change.remote = remote;
	account->change.touched = fake_touched;
}

static void
account_close(
	struct account *account)
{
	ol_queue_close(account->queue);
	ol_db_close(account->db);
}

/* A new account with its four folders and an empty service. */
static void
scenario(
	struct account *account,
	const struct mail_remote *remote)
{
	static const enum mb_role roles[FOLDERS] = { MB_ROLE_INBOX, MB_ROLE_ARCHIVE, MB_ROLE_TRASH, MB_ROLE_SENT };
	struct mb_folder folders[FOLDERS];
	struct ol_batch *batch;
	char path[PATH_ROOM + 64];
	int at;

	scenario_number++;
	memset(&service, 0, sizeof(service));
	memset(account, 0, sizeof(*account));
	step_count = 0;
	crash_at = 0;
	touched_log[0] = '\0';
	snprintf(account->directory, sizeof(account->directory), "%s/a%d", test_root, scenario_number);
	snprintf(service.directory, sizeof(service.directory), "%s/s%d", test_root, scenario_number);
	if (mkdir(account->directory, 0700) != 0 || mkdir(service.directory, 0700) != 0)
		exit(2);
	snprintf(path, sizeof(path), "%s/incoming", account->directory);
	if (mkdir(path, 0700) != 0)
		exit(2);
	snprintf(path, sizeof(path), "%s/payload", account->directory);
	if (mkdir(path, 0700) != 0)
		exit(2);
	account_open(account, remote);

	memset(folders, 0, sizeof(folders));
	for (at = 0; at < FOLDERS; at++) {
		if (mb_stream(folder_ids[at], streams[at]) != 0)
			exit(2);
		memcpy(folders[at].stream, streams[at], MB_STREAM_ROOM);
		folders[at].id = (char *)folder_ids[at];
		folders[at].name = (char *)folder_ids[at];
		folders[at].role = roles[at];
		folders[at].unread = -1;
	}
	if (ol_batch_new(&batch) != 0 || mb_folders_put(account->db, batch, folders, FOLDERS) != 0)
		exit(2);
	if (ol_db_commit(account->db, batch) != 0)
		exit(2);
	ol_batch_free(batch);
}

/* One page holding the one message, as the sync of a folder gives it. */
static void
give_page(
	void *context,
	const char *mark,
	int whole,
	struct ol_page *page,
	struct ol_outcome *outcome)
{
	struct mb_item item;
	char *value;
	size_t length;

	(void)context;
	(void)mark;
	(void)whole;
	mb_item_init(&item);
	item.subject = strdup("test");
	item.size = -1;
	if (mb_item_write(&item, &value, &length) != 0)
		exit(2);
	mb_item_clear(&item);
	page->items = calloc(1U, sizeof(*page->items));
	page->items[0].id = strdup(MAIL_ID);
	page->items[0].value = value;
	page->items[0].length = length;
	page->count = 1U;
	page->done = strdup("done");
	outcome->kind = OL_DONE;
}

/* Puts the message into the table and the service, in one folder. */
static void
put_mail(
	struct account *account,
	int folder,
	char key[MB_KEY_ROOM])
{
	struct server_mail mail;
	struct ol_outcome outcome;
	int again;

	memset(&mail, 0, sizeof(mail));
	mail.folder = folder;
	mail.exists = 1;
	snprintf(mail.id, sizeof(mail.id), "%s", MAIL_ID);
	server_save(&mail);
	memset(&outcome, 0, sizeof(outcome));
	CHECK(ol_sync_run(account->db, account->queue, streams[folder], "s", give_page, NULL, NULL, &again, &outcome) == 0);
	CHECK(outcome.kind == OL_DONE);
	CHECK(mb_key(streams[folder], MAIL_ID, key) == 0);
}

static void
add_change(
	struct account *account,
	struct ol_change *change)
{
	uint64_t seq;

	CHECK(mb_uuid_new(change->uuid) == 0);
	CHECK(ol_queue_add(account->queue, change, &seq) == 0);
	ol_change_clear(change);
}

static void
add_read(
	struct account *account,
	const char *key,
	int flag)
{
	struct ol_change change;

	CHECK(mb_change_read(key, flag, &change) == 0);
	add_change(account, &change);
}

static void
add_move(
	struct account *account,
	const char *key,
	int from,
	int to)
{
	struct ol_change change;

	CHECK(mb_change_move(key, streams[from], streams[to], &change) == 0);
	add_change(account, &change);
}

static void
add_remove(
	struct account *account,
	const char *key)
{
	struct ol_change change;

	CHECK(mb_change_remove(key, &change) == 0);
	add_change(account, &change);
}

static void
add_send(
	struct account *account)
{
	static const char *const receivers[] = { "someone@example.invalid" };
	struct mb_letter letter;
	struct ol_change change;
	char path[PATH_ROOM + 64];
	char uuid[37];
	unsigned taken;
	int fd;

	memset(&letter, 0, sizeof(letter));
	letter.message_id = "<one@example.invalid>";
	letter.from = "me@example.invalid";
	letter.to = receivers;
	letter.to_count = 1U;
	CHECK(mb_change_send(&letter, &change) == 0);
	snprintf(path, sizeof(path), "%s/letter", account->directory);
	fd = open(path, O_RDWR | O_CREAT | O_TRUNC, 0600);
	if (fd < 0 || write(fd, "x", 1U) != 1 || lseek(fd, 0, SEEK_SET) != 0)
		exit(2);
	change.payload_size = 1U;
	uuid[0] = '\0';
	CHECK(ol_incoming_put(account->directory, &change, fd, uuid) == 0);
	close(fd);
	ol_change_clear(&change);
	taken = 0U;
	CHECK(ol_queue_take(account->queue, &taken) == 0);
}

static void
run(
	struct account *account)
{
	int64_t next;
	int again;

	CHECK(ol_queue_run(account->queue, NULL, &next, &again) == 0);
}

/* The changes left in the queue. */
static int
left(
	struct account *account,
	const char *word)
{
	struct ol_change change;
	uint64_t after;
	int number;

	number = 0;
	after = 0U;
	while (ol_queue_next(account->queue, NULL, after, &change) == 0) {
		after = change.seq;
		if (word == NULL || strcmp(change.error, word) == 0)
			number++;
		ol_change_clear(&change);
	}
	return number;
}

/* Runs until nothing waits, starting the resident again in between. */
static void
drive(
	struct account *account,
	const struct mail_remote *remote)
{
	int turn;

	for (turn = 0; turn < 8; turn++) {
		run(account);
		if (left(account, NULL) == 0)
			return;
		account_close(account);
		account_open(account, remote);
	}
}

/* The item of a key: 1 there and live. */
static int
item_there(
	struct account *account,
	const char *key,
	struct mb_item *item)
{
	void *value;
	size_t length;
	int gone;
	int there;

	value = NULL;
	there = ol_item_get(account->db, key, &value, &length, &gone) == 0 && gone == 0;
	if (there != 0 && item != NULL) {
		mb_item_init(item);
		CHECK(mb_item_read(value, length, item) == 0);
	}
	free(value);
	return there;
}

static int
item_read_flag(
	struct account *account,
	const char *key)
{
	struct mb_item item;
	int flag;

	if (item_there(account, key, &item) == 0)
		return -1;
	flag = item.read;
	mb_item_clear(&item);
	return flag;
}

/* How many messages the window shows, and the key of the last. */
static int
visible(
	struct account *account,
	char shown[MB_KEY_ROOM])
{
	char seen[8][MB_KEY_ROOM];
	char key[OL_DB_KEY_MAX + 1U];
	char after[OL_DB_KEY_MAX + 1U];
	char now[MB_KEY_ROOM];
	const char *from;
	int number;
	int at;
	int known;

	number = 0;
	from = NULL;
	while (ol_db_next(account->db, "i/", from, key, sizeof(key)) == 0) {
		memcpy(after, key, sizeof(key));
		from = after;
		if (item_there(account, key, NULL) == 0)
			continue;
		CHECK(mb_moved_follow(account->db, key, now) == 0);
		known = 0;
		for (at = 0; at < number; at++) {
			if (strcmp(seen[at], now) == 0)
				known = 1;
		}
		if (known == 0 && number < 8) {
			memcpy(seen[number], now, MB_KEY_ROOM);
			number++;
		}
	}
	shown[0] = '\0';
	if (number > 0)
		memcpy(shown, seen[number - 1], MB_KEY_ROOM);
	return number;
}

/* ----- the cases ----- */

static void
test_c1_c2(
	void)
{
	struct account account;
	struct server_mail mail;
	char key[MB_KEY_ROOM];
	char moved[MB_KEY_ROOM];
	char now[MB_KEY_ROOM];
	int new_ids;

	for (new_ids = 0; new_ids < 2; new_ids++) {
		scenario(&account, &writable);
		service.new_ids = new_ids;
		put_mail(&account, INBOX, key);
		add_read(&account, key, 1);
		add_move(&account, key, INBOX, ARCHIVE);
		drive(&account, &writable);
		CHECK(left(&account, NULL) == 0);
		CHECK(count("read") == 1 && count("move") == 1);
		CHECK(mb_key(streams[ARCHIVE], new_ids != 0 ? NEW_ID : MAIL_ID, moved) == 0);
		CHECK(mb_moved_follow(account.db, key, now) == 0);
		CHECK(strcmp(now, moved) == 0);
		CHECK(item_read_flag(&account, moved) == 1);
		CHECK(visible(&account, now) == 1 && strcmp(now, moved) == 0);
		CHECK(was_touched(streams[INBOX]) && was_touched(streams[ARCHIVE]) && was_touched(""));

		/* A change made of the old key lands on the new one. */
		add_read(&account, key, 0);
		drive(&account, &writable);
		CHECK(left(&account, NULL) == 0);
		CHECK(count("read") == 2);
		CHECK(item_read_flag(&account, moved) == 0);
		server_load(&mail);
		CHECK(mail.read == 0 && mail.folder == ARCHIVE);
		account_close(&account);
	}
}

/* Writes a body for a key and says it is there. */
static void
give_body(
	struct account *account,
	const char *key)
{
	struct ol_batch *batch;
	char path[PATH_ROOM];
	char parent[PATH_ROOM + 64];
	char *slash;
	int fd;

	CHECK(mb_body_path(account->directory, key, MB_BODY_WHOLE, path, sizeof(path)) == 0);
	snprintf(parent, sizeof(parent), "%s/body", account->directory);
	(void)mkdir(parent, 0700);
	snprintf(parent, sizeof(parent), "%s", path);
	slash = strrchr(parent, '/');
	*slash = '\0';
	(void)mkdir(parent, 0700);
	fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
	if (fd < 0 || write(fd, BODY_TEXT, sizeof(BODY_TEXT) - 1U) != (ssize_t)(sizeof(BODY_TEXT) - 1U))
		exit(2);
	close(fd);
	CHECK(ol_batch_new(&batch) == 0);
	CHECK(mb_body_state_put(batch, key, MB_BODY_THERE, "", 42) == 0);
	CHECK(ol_db_commit(account->db, batch) == 0);
	ol_batch_free(batch);
}

/* 1 when the key's body file holds the message. */
static int
body_there(
	struct account *account,
	const char *key)
{
	char path[PATH_ROOM];
	char text[256];
	ssize_t length;
	int fd;

	CHECK(mb_body_path(account->directory, key, MB_BODY_WHOLE, path, sizeof(path)) == 0);
	fd = open(path, O_RDONLY);
	if (fd < 0)
		return 0;
	length = read(fd, text, sizeof(text) - 1U);
	close(fd);
	return length == (ssize_t)(sizeof(BODY_TEXT) - 1U) && memcmp(text, BODY_TEXT, (size_t)length) == 0;
}

static unsigned
body_state(
	struct account *account,
	const char *key)
{
	unsigned state;
	char word[33];
	int64_t opened;

	CHECK(mb_body_state_read(account->db, key, &state, word, &opened) == 0);
	return state;
}

static void
test_c3(
	void)
{
	struct account account;
	char key[MB_KEY_ROOM];
	char moved[MB_KEY_ROOM];
	char path[PATH_ROOM];

	scenario(&account, &writable);
	put_mail(&account, INBOX, key);
	give_body(&account, key);
	add_move(&account, key, INBOX, ARCHIVE);
	drive(&account, &writable);
	CHECK(mb_key(streams[ARCHIVE], MAIL_ID, moved) == 0);
	CHECK(body_there(&account, moved));
	CHECK(body_state(&account, moved) == MB_BODY_THERE);
	CHECK(mb_body_path(account.directory, key, MB_BODY_WHOLE, path, sizeof(path)) == 0);
	CHECK(access(path, F_OK) != 0);
	CHECK(body_state(&account, key) == MB_BODY_NOT_ASKED);
	account_close(&account);
}

static void
test_c4(
	void)
{
	struct account account;
	struct server_mail mail;
	char key[MB_KEY_ROOM];
	char target[MB_KEY_ROOM];
	char now[MB_KEY_ROOM];
	int variant;

	/* 0: there, 1: still where it was, 2: in a third folder, 3: nowhere. */
	for (variant = 0; variant < 4; variant++) {
		scenario(&account, &writable);
		put_mail(&account, INBOX, key);
		give_body(&account, key);
		service.next_move = variant == 0 ? NEXT_CUT_DONE : NEXT_CUT_LOST;
		add_move(&account, key, INBOX, ARCHIVE);
		if (variant == 2 || variant == 3) {
			server_load(&mail);
			mail.folder = TRASH;
			mail.exists = variant == 2;
			server_save(&mail);
		}
		drive(&account, &writable);
		CHECK(left(&account, NULL) == 0);
		CHECK(count("move") == (variant == 1 ? 2 : 1));
		if (variant == 3) {
			CHECK(visible(&account, now) == 0);
		} else {
			CHECK(mb_key(streams[variant == 2 ? TRASH : ARCHIVE], MAIL_ID, target) == 0);
			CHECK(visible(&account, now) == 1 && strcmp(now, target) == 0);
			CHECK(body_there(&account, target));
		}
		account_close(&account);
	}
}

static void
test_c5(
	void)
{
	struct account account;
	char key[MB_KEY_ROOM];
	char now[MB_KEY_ROOM];
	int op;

	for (op = 0; op < 3; op++) {
		scenario(&account, &writable);
		put_mail(&account, op == 2 ? TRASH : INBOX, key);
		if (op == 0) {
			service.next_read = NEXT_MISSING;
			add_read(&account, key, 1);
		} else if (op == 1) {
			service.next_move = NEXT_MISSING;
			add_move(&account, key, INBOX, ARCHIVE);
		} else {
			service.next_where = NEXT_MISSING;
			add_remove(&account, key);
		}
		/* The service answers missing again when asked where it is. */
		if (op != 2)
			service.next_where = NEXT_MISSING;
		drive(&account, &writable);
		CHECK(left(&account, NULL) == 0);
		CHECK(visible(&account, now) == 0);
		CHECK(!item_there(&account, key, NULL));
		account_close(&account);
	}
}

static void
test_c6(
	void)
{
	struct account account;
	struct server_mail mail;
	char key[MB_KEY_ROOM];
	char inbox[MB_KEY_ROOM];
	char now[MB_KEY_ROOM];

	/* In the trash: removed. */
	scenario(&account, &writable);
	put_mail(&account, TRASH, key);
	add_remove(&account, key);
	drive(&account, &writable);
	CHECK(left(&account, NULL) == 0);
	CHECK(count("remove") == 1);
	CHECK(visible(&account, now) == 0);
	account_close(&account);

	/* Taken back into the inbox elsewhere: never removed, shown there. */
	scenario(&account, &writable);
	put_mail(&account, TRASH, key);
	give_body(&account, key);
	server_load(&mail);
	mail.folder = INBOX;
	server_save(&mail);
	add_remove(&account, key);
	drive(&account, &writable);
	CHECK(left(&account, NULL) == 0);
	CHECK(count("remove") == 0);
	server_load(&mail);
	CHECK(mail.exists == 1);
	CHECK(mb_key(streams[INBOX], MAIL_ID, inbox) == 0);
	CHECK(item_there(&account, inbox, NULL));
	CHECK(visible(&account, now) == 1 && strcmp(now, inbox) == 0);
	CHECK(body_there(&account, inbox));
	account_close(&account);

	/* Where cannot be asked: nothing is removed, and the change waits. */
	scenario(&account, &writable);
	put_mail(&account, TRASH, key);
	service.next_where = NEXT_OFFLINE;
	add_remove(&account, key);
	run(&account);
	CHECK(count("remove") == 0);
	CHECK(left(&account, NULL) == 1);
	CHECK(item_there(&account, key, NULL));
	drive(&account, &writable);
	CHECK(left(&account, NULL) == 0 && count("remove") == 1);
	account_close(&account);

	/* A cut removal is made again, and a missing one is done. */
	scenario(&account, &writable);
	put_mail(&account, TRASH, key);
	service.next_remove = NEXT_CUT_DONE;
	add_remove(&account, key);
	run(&account);
	CHECK(left(&account, NULL) == 1);
	sleep(6U);
	drive(&account, &writable);
	CHECK(left(&account, NULL) == 0);
	CHECK(count("remove") == 1);
	CHECK(visible(&account, now) == 0);
	account_close(&account);
}

static void
test_c7(
	void)
{
	struct account account;
	struct server_mail mail;
	char key[MB_KEY_ROOM];
	int op;

	/* A conflict once: made again. */
	scenario(&account, &writable);
	put_mail(&account, INBOX, key);
	service.next_read = NEXT_CONFLICT;
	add_read(&account, key, 1);
	drive(&account, &writable);
	CHECK(left(&account, NULL) == 0);
	CHECK(count("read") == 2);
	CHECK(item_read_flag(&account, key) == 1);
	account_close(&account);

	/* Refused: kept with the word, and the item as it was. */
	for (op = 0; op < 2; op++) {
		scenario(&account, &writable);
		put_mail(&account, INBOX, key);
		if (op == 0) {
			service.next_read = NEXT_REFUSED;
			add_read(&account, key, 1);
		} else {
			service.next_move = NEXT_REFUSED;
			add_move(&account, key, INBOX, ARCHIVE);
		}
		drive(&account, &writable);
		CHECK(left(&account, "read_only") == 1);
		CHECK(item_read_flag(&account, key) == 0);
		server_load(&mail);
		CHECK(mail.folder == INBOX && mail.read == 0);
		account_close(&account);
	}
}

static void
test_c8(
	void)
{
	static const struct mail_remote no_sender = {
		"fake", NULL, NULL, NULL, "s", NULL, NULL, NULL,
		fake_read, fake_move, fake_remove, fake_where, NULL
	};
	struct account account;

	scenario(&account, &writable);
	add_send(&account);
	drive(&account, &writable);
	CHECK(left(&account, NULL) == 0);
	CHECK(count("deliver") == 1 && count("copy") == 1);
	CHECK(was_touched(streams[SENT]));
	account_close(&account);

	scenario(&account, &no_sender);
	add_send(&account);
	drive(&account, &no_sender);
	CHECK(left(&account, "refused") == 1);
	CHECK(count("deliver") == 0);
	account_close(&account);
}

static void
test_c9(
	void)
{
	struct account account;
	char key[MB_KEY_ROOM];

	/* Held changes of messages go; a send not accepted waits for the user. */
	scenario(&account, &writable);
	put_mail(&account, INBOX, key);
	add_read(&account, key, 1);
	add_move(&account, key, INBOX, ARCHIVE);
	add_remove(&account, key);
	add_send(&account);
	CHECK(ol_queue_hold(account.queue, "returned") == 0);
	CHECK(mail_change_tidy(account.db, account.queue) == 0);
	CHECK(left(&account, NULL) == 1);
	CHECK(left(&account, "returned") == 1);
	CHECK(count("deliver") == 0);
	account_close(&account);

	/* One already accepted goes on to its copy, without being sent again. */
	scenario(&account, &writable);
	service.send_copy_offline = 1;
	add_send(&account);
	run(&account);
	CHECK(count("deliver") == 1 && left(&account, NULL) == 1);
	CHECK(ol_queue_hold(account.queue, "returned") == 0);
	CHECK(mail_change_tidy(account.db, account.queue) == 0);
	drive(&account, &writable);
	CHECK(left(&account, NULL) == 0);
	CHECK(count("deliver") == 1 && count("copy") == 2);
	account_close(&account);
}

static void
test_c10(
	void)
{
	struct account account;
	char key[MB_KEY_ROOM];

	scenario(&account, &unwritable);
	put_mail(&account, INBOX, key);
	add_read(&account, key, 1);
	add_move(&account, key, INBOX, ARCHIVE);
	add_send(&account);
	drive(&account, &unwritable);
	/* The move waits behind the read of the same message; all are kept. */
	CHECK(left(&account, NULL) == 3);
	CHECK(left(&account, "refused") == 2);
	CHECK(item_read_flag(&account, key) == 0);
	account_close(&account);
}

/* A move killed at every step leaves one message, with its body to be had. */
static void
test_k1(
	void)
{
	struct account account;
	struct server_mail mail;
	char key[MB_KEY_ROOM];
	char moved[MB_KEY_ROOM];
	char now[MB_KEY_ROOM];
	pid_t child;
	int cut;
	int n;
	int status;
	int completed;
	int steps;

	for (cut = 0; cut < 2; cut++) {
		completed = 0;
		steps = 0;
		for (n = 1; n < 100 && completed == 0; n++) {
			scenario(&account, &writable);
			service.later_move = cut != 0 ? NEXT_CUT_DONE : NEXT_OK;
			put_mail(&account, INBOX, key);
			give_body(&account, key);
			add_move(&account, key, INBOX, ARCHIVE);
			account_close(&account);
			fflush(NULL);
			child = fork();
			if (child == 0) {
				step_count = 0;
				crash_at = n;
				account_open(&account, &writable);
				drive(&account, &writable);
				_exit(0);
			}
			CHECK(child > 0 && waitpid(child, &status, 0) == child);
			CHECK(WIFEXITED(status) && (WEXITSTATUS(status) == 7 || WEXITSTATUS(status) == 0));
			if (WIFEXITED(status) && WEXITSTATUS(status) == 0)
				completed = 1;
			else
				steps = n;
			account_open(&account, &writable);
			drive(&account, &writable);
			CHECK(left(&account, NULL) == 0);
			CHECK(mb_key(streams[ARCHIVE], MAIL_ID, moved) == 0);
			CHECK(visible(&account, now) == 1 && strcmp(now, moved) == 0);
			CHECK(item_there(&account, moved, NULL));
			CHECK(body_state(&account, moved) == MB_BODY_NOT_ASKED || body_there(&account, moved));
			server_load(&mail);
			CHECK(mail.exists == 1 && mail.folder == ARCHIVE);
			account_close(&account);
		}
		CHECK(completed != 0);
		printf("K1 move reply=%s: killed at each of %d steps\n", cut != 0 ? "cut" : "comes", steps);
	}
}

int
main(
	int argc,
	char **argv)
{
	if (argc != 2) {
		fprintf(stderr, "usage: %s DIRECTORY\n", argv[0]);
		return 2;
	}
	test_root = argv[1];
	test_c1_c2();
	test_c3();
	test_c4();
	test_c5();
	test_c6();
	test_c7();
	test_c8();
	test_c9();
	test_c10();
	test_k1();
	if (failures != 0) {
		printf("mail-change: FAIL (%d)\n", failures);
		return 1;
	}
	printf("mail-change: PASS\n");
	return 0;
}
