/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the feed Mail's window takes the accounts of the resident
 * from (mailer/feed.c).
 *
 * The test plays the resident itself: it writes the accounts' directories,
 * tables and body files, and a thread of it serves the control socket with
 * libonline's server, records what the window asks and tells which table
 * changed.  Every expected value is worked out from what the window is to
 * get, not from what the feed gives.  The times of the feed are made short
 * by the script.
 *
 * The test works in the current directory; HOME is a directory under it,
 * named through /proc/self/cwd so that the socket's path stays short.
 */

#include "userland/desktop/mailer/feed.h"
#include "userland/desktop/mailer/mailer.h"
#include "userland/desktop/libonline/sync.h"

#include <errno.h>
#include <limits.h>
#include <poll.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

/* The ids of the folders of the test. */
#define TEST_INBOX_ID	"id-inbox"
#define TEST_SENT_ID	"id-sent"
#define TEST_OTHER_ID	"id-projects"

/* The most news and requests the test records. */
#define TEST_GOT_MAX	512U
#define TEST_ASKED_MAX	512U

#define CHECK(condition) test_check((condition) != 0, __LINE__, #condition)

/* One account the test keeps as the resident does. */
struct test_account {
	char id[33];
	char path[PATH_MAX];
	struct ol_db *db;
	struct ol_queue *queue;
	char inbox[MB_STREAM_ROOM];
	char sent[MB_STREAM_ROOM];
	char other[MB_STREAM_ROOM];
};

/* One message the sync writes. */
struct test_feed_page {
	struct ol_item item;
};

/* One request the receiver took. */
struct test_request {
	unsigned op;
	char json[700];
};

/* The receiver: the resident's control socket, served on a thread. */
struct test_receiver {
	pthread_t thread;
	pthread_mutex_t lock;
	struct ol_control_server *server;
	int stop;
	int running;

	/* Tables to be told as changed, and the accounts the status names. */
	char notify[64][33];
	size_t notify_count;
	struct ol_status_account accounts[4];
	size_t account_count;

	/* What was asked, and a key whose first request is answered EAGAIN. */
	struct test_request asked[TEST_ASKED_MAX];
	size_t asked_count;
	char refuse[64];
};

/* One piece of news as the test remembers it. */
struct test_got {
	unsigned kind;
	char id[33];
	char stream[MB_STREAM_ROOM];
	size_t messages;
	size_t places;
	size_t count;
	char ids[4][33];
	char key[MB_KEY_ROOM];
	unsigned state;
	char word[33];
	char words[64];
	int running;
};

/* How many checks failed so far. */
static int failures;

/* What the feed's news said, and how often the window was woken. */
static struct test_got got[TEST_GOT_MAX];
static size_t got_count;
static pthread_mutex_t ready_lock = PTHREAD_MUTEX_INITIALIZER;
static unsigned ready_calls;

static struct test_receiver receiver;

static void test_check(int ok, int line, const char *text);
static int test_ready(void *context);
static unsigned test_readies(void);
static long long test_now(void);
static void test_sleep(long milliseconds);
static void test_home(const char *name, char *mail, size_t room);
static void test_account_make(struct test_account *account, const char *mail, const char *id, int table);
static void test_account_table(struct test_account *account);
static void test_folder_fill(struct mb_folder *folder, const char *id, const char *name, enum mb_role role, char *stream);
static void test_account_close(struct test_account *account);
static void test_fetch(void *context, const char *mark, int whole, struct ol_page *page, struct ol_outcome *outcome);
static void test_put(struct test_account *account, const char *stream, const char *id, int64_t date);
static void test_key(const char *stream, const char *id, char key[MB_KEY_ROOM]);
static void test_body_put(struct test_account *account, const char *key, unsigned state, const char *word, const char *text);
static void receiver_start(const char *mail);
static void receiver_stop(void);
static void *receiver_thread(void *argument);
static void test_compact(char *to, size_t room, const char *from, size_t length);
static void receiver_notify(const char *id);
static void receiver_status_account(const char *id);
static size_t receiver_count(unsigned op, const char *part);
static void take_all(struct ml_feed *feed);
static void take_for(struct ml_feed *feed, long milliseconds);
static const struct test_got *wait_shown(struct ml_feed *feed, const char *id, size_t messages, size_t places, long milliseconds);
static const struct test_got *wait_kind(struct ml_feed *feed, unsigned kind, size_t from, long milliseconds);
static size_t count_shown(size_t from, const char *id);
static size_t count_body(size_t from, const char *key);
static const struct test_got *wait_body(struct ml_feed *feed, const char *key, size_t from, long milliseconds);
static int wait_asked(unsigned op, const char *part, size_t count, long milliseconds);
static struct ml_feed *open_feed(const char *mail);
static void test_start(void);
static void test_tables(void);
static void test_accounts(void);
static void test_front(void);
static void test_body(void);
static void test_queue(void);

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

/* The window's log, which main.c has and this test does not link. */
void
ml_log(
	const char *format,
	...)
{
	(void)format;
}

/* Runs every part and tells how many checks failed. */
int
main(
	void)
{
	test_start();
	test_tables();
	test_accounts();
	test_front();
	test_body();
	test_queue();

	/* Reports the failures. */
	if (failures != 0) {
		printf("mailer-feed: FAIL (%d)\n", failures);
		return 1;
	}

	/* Succeeded: every check held. */
	printf("mailer-feed: PASS\n");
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

/* The feed's wake-up of the window. */
static int
test_ready(
	void *context)
{
	(void)context;
	(void)pthread_mutex_lock(&ready_lock);
	ready_calls++;
	(void)pthread_mutex_unlock(&ready_lock);
	return 0;
}

/* How often the window was woken. */
static unsigned
test_readies(
	void)
{
	unsigned calls;

	(void)pthread_mutex_lock(&ready_lock);
	calls = ready_calls;
	(void)pthread_mutex_unlock(&ready_lock);
	return calls;
}

/* The monotonic time in milliseconds. */
static long long
test_now(
	void)
{
	struct timespec now;

	(void)clock_gettime(CLOCK_MONOTONIC, &now);
	return (long long)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

/* Waits. */
static void
test_sleep(
	long milliseconds)
{
	(void)poll(NULL, 0, (int)milliseconds);
}

/* Makes a new HOME and gives its directory of the kind mail. */
static void
test_home(
	const char *name,
	char *mail,
	size_t room)
{
	char home[PATH_MAX];
	int made;
	int error;

	(void)snprintf(home, sizeof(home), "/proc/self/cwd/%s", name);
	made = mkdir(home, 0700);
	CHECK(made == 0);
	(void)setenv("HOME", home, 1);
	error = ol_kind_directory("mail", mail, room);
	CHECK(error == 0);
}

/* Makes an account's directory with its card, and its table when asked. */
static void
test_account_make(
	struct test_account *account,
	const char *mail,
	const char *id,
	int table)
{
	char path[PATH_MAX + 32];
	FILE *file;
	int made;
	int closed;

	memset(account, 0, sizeof(*account));
	(void)snprintf(account->id, sizeof(account->id), "%s", id);
	(void)snprintf(account->path, sizeof(account->path), "%s/%s", mail, id);
	made = mkdir(account->path, 0700);
	CHECK(made == 0);

	/* The card. */
	(void)snprintf(path, sizeof(path), "%s/account.json", account->path);
	file = fopen(path, "w");
	CHECK(file != NULL);
	fprintf(file, "{\"id\":\"%s\",\"service\":1,\"address\":\"%s@example.com\"}", id, id);
	closed = fclose(file);
	CHECK(closed == 0);

	if (table)
		test_account_table(account);
}

/* Makes the account's table with an inbox, a sent folder and one other. */
static void
test_account_table(
	struct test_account *account)
{
	struct ol_queue_ops operations;
	struct mb_folder folders[3];
	struct ol_batch *batch;
	char table[PATH_MAX + 16];
	int error;

	(void)snprintf(table, sizeof(table), "%s/data.db", account->path);
	error = ol_db_open(table, OL_DB_WRITE, &account->db, NULL);
	CHECK(error == 0);
	memset(&operations, 0, sizeof(operations));
	error = ol_queue_open(account->db, account->path, 0U, &operations, NULL, &account->queue);
	CHECK(error == 0);

	/* The folders and what the service can do. */
	test_folder_fill(&folders[0], TEST_INBOX_ID, "Inbox", MB_ROLE_INBOX, account->inbox);
	test_folder_fill(&folders[1], TEST_SENT_ID, "Sent", MB_ROLE_SENT, account->sent);
	test_folder_fill(&folders[2], TEST_OTHER_ID, "Projects", MB_ROLE_NONE, account->other);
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
	folder->unread = 0;
}

/* Closes an account. */
static void
test_account_close(
	struct test_account *account)
{
	ol_queue_close(account->queue);
	ol_db_close(account->db);
}

/* Gives the sync one page holding the one message. */
static void
test_fetch(
	void *context,
	const char *mark,
	int whole,
	struct ol_page *page,
	struct ol_outcome *outcome)
{
	struct test_feed_page *feed;

	(void)mark;
	(void)whole;
	feed = context;
	page->items = &feed->item;
	page->count = 1U;
	page->done = "done";
	outcome->kind = OL_DONE;
}

/* Writes one message into a folder as the resident's sync does. */
static void
test_put(
	struct test_account *account,
	const char *stream,
	const char *id,
	int64_t date)
{
	struct test_feed_page feed;
	struct ol_outcome outcome;
	struct mb_item item;
	int again;
	int error;

	mb_item_init(&item);
	item.from.name = "Sender";
	item.from.address = "sender@example.com";
	item.subject = (char *)id;
	item.preview = "first words";
	item.date = date;
	memset(&feed, 0, sizeof(feed));
	feed.item.id = (char *)id;
	error = mb_item_write(&item, (char **)&feed.item.value, &feed.item.length);
	CHECK(error == 0);

	memset(&outcome, 0, sizeof(outcome));
	again = 0;
	error = ol_sync_run(account->db, NULL, stream, "all", test_fetch, &feed, NULL, &again, &outcome);
	CHECK(error == 0);
	free(feed.item.value);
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

/* Writes the file of a body, when text is given, and then its state. */
static void
test_body_put(
	struct test_account *account,
	const char *key,
	unsigned state,
	const char *word,
	const char *text)
{
	struct ol_batch *batch;
	char path[PATH_MAX];
	char folder[PATH_MAX + 16];
	char *slash;
	FILE *file;
	int error;
	int made;
	int closed;

	if (text != NULL) {
		error = mb_body_path(account->path, key, MB_BODY_WHOLE, path, sizeof(path));
		CHECK(error == 0);
		(void)snprintf(folder, sizeof(folder), "%s/body", account->path);
		made = mkdir(folder, 0700);
		CHECK(made == 0 || errno == EEXIST);
		(void)snprintf(folder, sizeof(folder), "%s", path);
		slash = strrchr(folder, '/');
		*slash = '\0';
		made = mkdir(folder, 0700);
		CHECK(made == 0 || errno == EEXIST);
		file = fopen(path, "wb");
		CHECK(file != NULL);
		fprintf(file, "From: Sender <sender@example.com>\r\nSubject: body\r\n\r\n%s\r\n", text);
		closed = fclose(file);
		CHECK(closed == 0);
	}

	error = ol_batch_new(&batch);
	CHECK(error == 0);
	error = mb_body_state_put(batch, key, state, word, 0);
	CHECK(error == 0);
	error = ol_db_commit(account->db, batch);
	CHECK(error == 0);
	ol_batch_free(batch);
}

/* Starts the receiver on the mail directory's control socket. */
static void
receiver_start(
	const char *mail)
{
	char path[PATH_MAX];
	int error;

	memset(&receiver, 0, sizeof(receiver));
	(void)pthread_mutex_init(&receiver.lock, NULL);
	(void)snprintf(path, sizeof(path), "%s/control.sock", mail);
	error = ol_control_server_open(path, "mail", &receiver.server);
	CHECK(error == 0);
	error = pthread_create(&receiver.thread, NULL, receiver_thread, NULL);
	CHECK(error == 0);
	receiver.running = 1;
}

/* Stops the receiver. */
static void
receiver_stop(
	void)
{
	if (!receiver.running)
		return;

	(void)pthread_mutex_lock(&receiver.lock);
	receiver.stop = 1;
	(void)pthread_mutex_unlock(&receiver.lock);
	(void)pthread_join(receiver.thread, NULL);
	ol_control_server_close(receiver.server);
	(void)pthread_mutex_destroy(&receiver.lock);
	receiver.running = 0;
}

/* Serves the socket until it is stopped. */
static void *
receiver_thread(
	void *argument)
{
	struct ol_control_request request;
	struct pollfd watched[32];
	struct test_request *asked;
	const char *answer;
	uint64_t serial;
	char *status;
	size_t status_length;
	size_t count;
	size_t index;
	char *found;
	int stop;
	int taken;
	int error;

	(void)argument;
	serial = 0;
	for (;;) {
		/* What the test asked of the receiver. */
		(void)pthread_mutex_lock(&receiver.lock);
		stop = receiver.stop;
		for (index = 0; index < receiver.notify_count; index++) {
			serial++;
			ol_control_server_notify_store(receiver.server, receiver.notify[index], serial);
		}
		receiver.notify_count = 0;
		status = NULL;
		error = ol_status_to_json("mail", receiver.accounts, receiver.account_count, &status, &status_length);
		CHECK(error == 0);
		(void)pthread_mutex_unlock(&receiver.lock);
		if (stop) {
			free(status);
			break;
		}

		/* The socket. */
		count = ol_control_server_fill_poll(receiver.server, watched, 32U);
		(void)poll(watched, (nfds_t)count, 20);
		(void)ol_control_server_step(receiver.server, watched, count, (int64_t)test_now(), status, status_length);
		free(status);

		/* The requests, recorded and answered. */
		for (;;) {
			taken = ol_control_server_take(receiver.server, &request);
			if (taken != 1)
				break;
			answer = "{\"error\":0}";
			(void)pthread_mutex_lock(&receiver.lock);
			if (receiver.asked_count < TEST_ASKED_MAX) {
				asked = &receiver.asked[receiver.asked_count++];
				asked->op = request.op;
				test_compact(asked->json, sizeof(asked->json), request.json, request.length);
				found = NULL;
				if (receiver.refuse[0] != '\0')
					found = strstr(asked->json, receiver.refuse);
				if (found != NULL) {
					answer = "{\"error\":11}";
					receiver.refuse[0] = '\0';
				}
			}
			(void)pthread_mutex_unlock(&receiver.lock);
			(void)ol_control_server_reply(receiver.server, request.client_id, OL_OP_RESULT, request.request, answer, strlen(answer));
			free(request.json);
		}
	}

	return NULL;
}

/* Copies JSON without the spacing between its parts (its strings here hold none). */
static void
test_compact(
	char *to,
	size_t room,
	const char *from,
	size_t length)
{
	size_t at;
	size_t used;

	used = 0;
	for (at = 0; at < length && used + 1U < room; at++) {
		if (from[at] == ' ' || from[at] == '\n' || from[at] == '\t')
			continue;
		to[used++] = from[at];
	}
	to[used] = '\0';
}

/* Has the receiver tell that an account's table changed. */
static void
receiver_notify(
	const char *id)
{
	(void)pthread_mutex_lock(&receiver.lock);
	if (receiver.notify_count < 64U) {
		(void)snprintf(receiver.notify[receiver.notify_count], 33U, "%s", id);
		receiver.notify_count++;
	}
	(void)pthread_mutex_unlock(&receiver.lock);
}

/* Adds an account to the status the receiver tells. */
static void
receiver_status_account(
	const char *id)
{
	struct ol_status_account *account;

	(void)pthread_mutex_lock(&receiver.lock);
	account = &receiver.accounts[receiver.account_count++];
	memset(account, 0, sizeof(*account));
	(void)snprintf(account->id, sizeof(account->id), "%s", id);
	(void)snprintf(account->phase, sizeof(account->phase), "idle");
	account->total = -1;
	(void)pthread_mutex_unlock(&receiver.lock);
}

/* How many requests of an op holding part were taken. */
static size_t
receiver_count(
	unsigned op,
	const char *part)
{
	const char *found;
	size_t count;
	size_t index;

	count = 0;
	(void)pthread_mutex_lock(&receiver.lock);
	for (index = 0; index < receiver.asked_count; index++) {
		if (receiver.asked[index].op != op)
			continue;
		found = strstr(receiver.asked[index].json, part);
		if (found != NULL)
			count++;
	}
	(void)pthread_mutex_unlock(&receiver.lock);
	return count;
}

/* Takes all the news waiting and remembers it. */
static void
take_all(
	struct ml_feed *feed)
{
	struct ml_feed_news news;
	struct test_got *one;
	size_t index;
	int taken;

	for (;;) {
		taken = ml_feed_take(feed, &news);
		if (!taken)
			break;
		CHECK(got_count < TEST_GOT_MAX);
		if (got_count >= TEST_GOT_MAX)
			got_count = 0;
		one = &got[got_count++];
		memset(one, 0, sizeof(*one));
		one->kind = news.kind;
		if (news.kind == ML_FEED_SHOWN) {
			(void)snprintf(one->id, sizeof(one->id), "%s", news.shown->id);
			(void)snprintf(one->stream, sizeof(one->stream), "%s", news.shown->stream);
			one->messages = news.shown->message_count;
			one->places = news.shown->place_count;
			ml_shown_free(news.shown);
		} else if (news.kind == ML_FEED_LIST) {
			one->count = news.count;
			for (index = 0; index < news.count && index < 4U; index++)
				memcpy(one->ids[index], news.ids[index], 33U);
			free(news.ids);
		} else if (news.kind == ML_FEED_BODY) {
			(void)snprintf(one->key, sizeof(one->key), "%s", news.key);
			one->state = news.body.state;
			memcpy(one->word, news.body.word, sizeof(one->word));
			if (news.body.parsed.body != NULL)
				(void)snprintf(one->words, sizeof(one->words), "%s", news.body.parsed.body);
			mr_body_clear(&news.body);
		} else {
			one->running = news.status.running;
		}
	}
}

/* Takes the news of a while. */
static void
take_for(
	struct ml_feed *feed,
	long milliseconds)
{
	long long end;

	end = test_now() + milliseconds;
	for (;;) {
		take_all(feed);
		if (test_now() >= end)
			break;
		test_sleep(10);
	}
}

/* Waits for the form of an account with so many messages and places. */
static const struct test_got *
wait_shown(
	struct ml_feed *feed,
	const char *id,
	size_t messages,
	size_t places,
	long milliseconds)
{
	long long end;
	size_t index;

	end = test_now() + milliseconds;
	index = 0;
	for (;;) {
		take_all(feed);
		for (; index < got_count; index++) {
			if (got[index].kind == ML_FEED_SHOWN &&
			    strcmp(got[index].id, id) == 0 &&
			    got[index].messages == messages &&
			    got[index].places == places)
				return &got[index];
		}
		if (test_now() >= end)
			return NULL;
		test_sleep(10);
	}
}

/* Waits for news of a kind at or after from. */
static const struct test_got *
wait_kind(
	struct ml_feed *feed,
	unsigned kind,
	size_t from,
	long milliseconds)
{
	long long end;

	end = test_now() + milliseconds;
	for (;;) {
		take_all(feed);
		for (; from < got_count; from++) {
			if (got[from].kind == kind)
				return &got[from];
		}
		if (test_now() >= end)
			return NULL;
		test_sleep(10);
	}
}

/* How many forms of an account came since from. */
static size_t
count_shown(
	size_t from,
	const char *id)
{
	size_t count;

	count = 0;
	for (; from < got_count; from++) {
		if (got[from].kind == ML_FEED_SHOWN && strcmp(got[from].id, id) == 0)
			count++;
	}
	return count;
}

/* How many bodies of a key came since from. */
static size_t
count_body(
	size_t from,
	const char *key)
{
	size_t count;

	count = 0;
	for (; from < got_count; from++) {
		if (got[from].kind == ML_FEED_BODY && strcmp(got[from].key, key) == 0)
			count++;
	}
	return count;
}

/* Waits for the body of a key at or after from. */
static const struct test_got *
wait_body(
	struct ml_feed *feed,
	const char *key,
	size_t from,
	long milliseconds)
{
	long long end;

	end = test_now() + milliseconds;
	for (;;) {
		take_all(feed);
		for (; from < got_count; from++) {
			if (got[from].kind == ML_FEED_BODY && strcmp(got[from].key, key) == 0)
				return &got[from];
		}
		if (test_now() >= end)
			return NULL;
		test_sleep(10);
	}
}

/* Waits until so many requests of an op holding part were taken. */
static int
wait_asked(
	unsigned op,
	const char *part,
	size_t count,
	long milliseconds)
{
	long long end;
	size_t now;

	end = test_now() + milliseconds;
	for (;;) {
		now = receiver_count(op, part);
		if (now >= count)
			return 1;
		if (test_now() >= end)
			return 0;
		test_sleep(10);
	}
}

/* Opens a feed, forgetting the news remembered. */
static struct ml_feed *
open_feed(
	const char *mail)
{
	struct ml_feed *feed;
	int error;

	got_count = 0;
	feed = NULL;
	error = ml_feed_open(mail, test_ready, NULL, &feed);
	CHECK(error == 0);
	return feed;
}

/*
 * E1: two accounts on the disk.  The list comes first, then the first
 * account's inbox, then the other's folders alone; the same without a
 * resident, after which its absence is told once.
 */
static void
test_start(
	void)
{
	struct test_account a;
	struct test_account b;
	struct ml_feed *feed;
	const struct test_got *one;
	const struct test_got *first[3];
	char mail[PATH_MAX];
	size_t index;
	size_t found;
	int served;

	for (served = 0; served < 2; served++) {
		test_home(served == 0 ? "e1" : "e1s", mail, sizeof(mail));
		test_account_make(&a, mail, "acct-a", 1);
		test_account_make(&b, mail, "acct-b", 1);
		test_put(&a, a.inbox, "M1", 1000);
		test_put(&a, a.inbox, "M2", 2000);
		test_put(&b, b.inbox, "B1", 1000);
		if (served)
			receiver_start(mail);
		feed = open_feed(mail);

		one = wait_shown(feed, "acct-b", 0, 3, 2000);
		CHECK(one != NULL);

		/* The first three pieces of news beside the resident's status. */
		found = 0;
		for (index = 0; index < got_count && found < 3U; index++) {
			if (got[index].kind != ML_FEED_STATUS)
				first[found++] = &got[index];
		}
		CHECK(found == 3U);
		CHECK(found == 3U && first[0]->kind == ML_FEED_LIST && first[0]->count == 2U);
		CHECK(found == 3U && strcmp(first[0]->ids[0], "acct-a") == 0 && strcmp(first[0]->ids[1], "acct-b") == 0);
		CHECK(found == 3U && first[1]->kind == ML_FEED_SHOWN && strcmp(first[1]->id, "acct-a") == 0);
		CHECK(found == 3U && first[1]->messages == 2U && first[1]->places == 3U);
		CHECK(found == 3U && strcmp(first[1]->stream, a.inbox) == 0);
		CHECK(one != NULL && one->stream[0] == '\0');

		/* The resident's absence is told after a while; a running one at once. */
		one = wait_kind(feed, ML_FEED_STATUS, 0, 2000);
		CHECK(one != NULL && one->running == served);
		CHECK(test_readies() >= 1U);

		ml_feed_close(feed);
		receiver_stop();
		test_account_close(&a);
		test_account_close(&b);
	}
}

/*
 * E2: a changed table that is told comes within a second, only that
 * account's; one that is not told comes at the recheck.
 */
static void
test_tables(
	void)
{
	struct test_account a;
	struct test_account b;
	struct ml_feed *feed;
	const struct test_got *one;
	char mail[PATH_MAX];
	size_t from;

	test_home("e2", mail, sizeof(mail));
	test_account_make(&a, mail, "acct-a", 1);
	test_account_make(&b, mail, "acct-b", 1);
	test_put(&a, a.inbox, "M1", 1000);
	receiver_start(mail);
	receiver_status_account("acct-a");
	receiver_status_account("acct-b");
	feed = open_feed(mail);
	one = wait_shown(feed, "acct-b", 0, 3, 2000);
	CHECK(one != NULL);
	one = wait_kind(feed, ML_FEED_STATUS, 0, 2000);
	CHECK(one != NULL && one->running == 1);
	take_for(feed, 300);

	/* Told. */
	from = got_count;
	test_put(&a, a.inbox, "M2", 2000);
	receiver_notify("acct-a");
	one = wait_shown(feed, "acct-a", 2, 3, 1000);
	CHECK(one != NULL);
	take_for(feed, 700);
	CHECK(count_shown(from, "acct-b") == 0U);

	/* Not told: the recheck finds it. */
	test_put(&a, a.inbox, "M3", 3000);
	one = wait_shown(feed, "acct-a", 3, 3, 1500);
	CHECK(one != NULL);

	ml_feed_close(feed);
	receiver_stop();
	test_account_close(&a);
	test_account_close(&b);
}

/*
 * E3: an account added without a table shows its name, then its folders
 * once the table is made; an account removed leaves the list.
 */
static void
test_accounts(
	void)
{
	struct test_account a;
	struct test_account c;
	struct ml_feed *feed;
	const struct test_got *one;
	char mail[PATH_MAX];
	char gone[PATH_MAX + 16];
	size_t from;
	int renamed;

	test_home("e3", mail, sizeof(mail));
	test_account_make(&a, mail, "acct-a", 1);
	feed = open_feed(mail);
	one = wait_shown(feed, "acct-a", 0, 3, 2000);
	CHECK(one != NULL);

	/* Added, with no table. */
	from = got_count;
	test_account_make(&c, mail, "acct-c", 0);
	one = wait_shown(feed, "acct-c", 0, 0, 2000);
	CHECK(one != NULL);
	one = wait_kind(feed, ML_FEED_LIST, from, 0);
	CHECK(one != NULL && one->count == 2U);

	/* The name is given once, not every round. */
	take_for(feed, 1500);
	CHECK(count_shown(from, "acct-c") == 1U);

	/* The table is made. */
	test_account_table(&c);
	one = wait_shown(feed, "acct-c", 0, 3, 2000);
	CHECK(one != NULL);

	/* Removed (moved out of the directory). */
	from = got_count;
	(void)snprintf(gone, sizeof(gone), "%s.gone", mail);
	renamed = rename(c.path, gone);
	CHECK(renamed == 0);
	one = wait_kind(feed, ML_FEED_LIST, from, 2000);
	CHECK(one != NULL && one->count == 1U);
	CHECK(one != NULL && strcmp(one->ids[0], "acct-a") == 0);

	ml_feed_close(feed);
	test_account_close(&a);
	test_account_close(&c);
}

/*
 * E4: a folder shown is read and, while the window is in front, named to the
 * resident every so often; not after it leaves the front.  Get Mail asks for
 * every account.
 */
static void
test_front(
	void)
{
	struct test_account a;
	struct ml_feed *feed;
	const struct test_got *one;
	char mail[PATH_MAX];
	char part[64];
	size_t before;
	int asked;

	test_home("e4", mail, sizeof(mail));
	test_account_make(&a, mail, "acct-a", 1);
	test_put(&a, a.sent, "S1", 1000);
	receiver_start(mail);
	receiver_status_account("acct-a");
	feed = open_feed(mail);
	one = wait_kind(feed, ML_FEED_STATUS, 0, 2000);
	CHECK(one != NULL && one->running == 1);

	ml_feed_show(feed, "acct-a", a.sent);
	one = wait_shown(feed, "acct-a", 1, 3, 1000);
	CHECK(one != NULL && strcmp(one->stream, a.sent) == 0);

	/* In front: named at once and again. */
	(void)snprintf(part, sizeof(part), "{\"stream\":\"%s\"}", a.sent);
	ml_feed_front(feed, 1);
	asked = wait_asked(OL_OP_FRONT, part, 1U, 1000);
	CHECK(asked);
	asked = wait_asked(OL_OP_FRONT, part, 3U, 3000);
	CHECK(asked);

	/* Behind: no more. */
	ml_feed_front(feed, 0);
	test_sleep(200);
	before = receiver_count(OL_OP_FRONT, "");
	test_sleep(1600);
	CHECK(receiver_count(OL_OP_FRONT, "") == before);

	/* In front again: at once. */
	ml_feed_front(feed, 1);
	asked = wait_asked(OL_OP_FRONT, part, before + 1U, 500);
	CHECK(asked);

	ml_feed_sync(feed);
	asked = wait_asked(OL_OP_SYNC, "{}", 1U, 1000);
	CHECK(asked);

	ml_feed_close(feed);
	receiver_stop();
	test_account_close(&a);
}

/*
 * E5: a body that is there comes at once, one that is not is asked for once
 * and comes when written; a failed one says why and is asked again when the
 * window asks again; an abandoned one never comes.
 */
static void
test_body(
	void)
{
	struct test_account a;
	struct ml_feed *feed;
	const struct test_got *one;
	char mail[PATH_MAX];
	char k[7][MB_KEY_ROOM];
	char part[7][80];
	char name[8];
	size_t from;
	int asked;
	int i;

	test_home("e5", mail, sizeof(mail));
	test_account_make(&a, mail, "acct-a", 1);
	for (i = 0; i < 7; i++) {
		(void)snprintf(name, sizeof(name), "K%d", i);
		test_put(&a, a.inbox, name, 1000 + i);
		test_key(a.inbox, name, k[i]);
		(void)snprintf(part[i], sizeof(part[i]), "\"key\":\"%s\"", k[i]);
	}
	test_body_put(&a, k[1], MB_BODY_THERE, "", "Hello K1");
	test_body_put(&a, k[3], MB_BODY_FAILED, "gone", NULL);

	receiver_start(mail);
	receiver_status_account("acct-a");
	feed = open_feed(mail);
	one = wait_kind(feed, ML_FEED_STATUS, 0, 2000);
	CHECK(one != NULL && one->running == 1);
	ml_feed_show(feed, "acct-a", a.inbox);

	/* There: given, and asked once (which tells it was opened). */
	from = got_count;
	ml_feed_body(feed, "acct-a", k[1]);
	one = wait_body(feed, k[1], from, 1000);
	CHECK(one != NULL && one->state == MB_BODY_THERE);
	CHECK(one != NULL && strncmp(one->words, "Hello K1", 8) == 0);
	asked = wait_asked(MB_ASK_BODY, part[1], 1U, 1000);
	CHECK(asked);
	CHECK(receiver_count(MB_ASK_BODY, "\"account\":\"acct-a\"") == 1U);

	/* Asked again: given again, not asked again. */
	from = got_count;
	ml_feed_body(feed, "acct-a", k[1]);
	one = wait_body(feed, k[1], from, 1000);
	CHECK(one != NULL);
	take_for(feed, 1500);
	CHECK(count_body(from, k[1]) == 1U);
	CHECK(receiver_count(MB_ASK_BODY, part[1]) == 1U);

	/* Not there: asked once; given when written and told. */
	from = got_count;
	ml_feed_body(feed, "acct-a", k[2]);
	asked = wait_asked(MB_ASK_BODY, part[2], 1U, 1000);
	CHECK(asked);
	take_for(feed, 800);
	CHECK(count_body(from, k[2]) == 0U);
	test_body_put(&a, k[2], MB_BODY_THERE, "", "Hello K2");
	receiver_notify("acct-a");
	one = wait_body(feed, k[2], from, 1000);
	CHECK(one != NULL && one->state == MB_BODY_THERE);
	CHECK(receiver_count(MB_ASK_BODY, part[2]) == 1U);

	/* Failed: the word; asked again when the window asks again. */
	from = got_count;
	ml_feed_body(feed, "acct-a", k[3]);
	one = wait_body(feed, k[3], from, 1000);
	CHECK(one != NULL && one->state == MB_BODY_FAILED && strcmp(one->word, "gone") == 0);
	asked = wait_asked(MB_ASK_BODY, part[3], 1U, 1000);
	CHECK(asked);
	ml_feed_body(feed, "acct-a", k[3]);
	asked = wait_asked(MB_ASK_BODY, part[3], 2U, 1000);
	CHECK(asked);

	/* Abandoned while waited for: never given. */
	ml_feed_body(feed, "acct-a", k[4]);
	asked = wait_asked(MB_ASK_BODY, part[4], 1U, 1000);
	CHECK(asked);
	from = got_count;
	ml_feed_body(feed, "acct-a", k[5]);
	asked = wait_asked(MB_ASK_BODY, part[5], 1U, 1000);
	CHECK(asked);
	test_body_put(&a, k[4], MB_BODY_THERE, "", "Hello K4");
	receiver_notify("acct-a");
	take_for(feed, 1200);
	CHECK(count_body(from, k[4]) == 0U);

	/* The resident not ready for the account: asked again later. */
	(void)pthread_mutex_lock(&receiver.lock);
	(void)snprintf(receiver.refuse, sizeof(receiver.refuse), "%s", part[6]);
	(void)pthread_mutex_unlock(&receiver.lock);
	ml_feed_body(feed, "acct-a", k[6]);
	asked = wait_asked(MB_ASK_BODY, part[6], 2U, 3000);
	CHECK(asked);

	/* None wanted: nothing more. */
	ml_feed_body(feed, "", "");
	take_for(feed, 200);

	ml_feed_close(feed);
	receiver_stop();
	test_account_close(&a);
}

/*
 * E6: while the window takes nothing, a table changing fifty times a second
 * leaves one form of the account in the queue; closing is quick.
 */
static void
test_queue(
	void)
{
	struct test_account a;
	struct ml_feed *feed;
	const struct test_got *one;
	char mail[PATH_MAX];
	char name[8];
	long long started;
	long long took;
	unsigned readies;
	size_t from;
	int i;

	test_home("e6", mail, sizeof(mail));
	test_account_make(&a, mail, "acct-a", 1);
	receiver_start(mail);
	receiver_status_account("acct-a");
	feed = open_feed(mail);
	one = wait_kind(feed, ML_FEED_STATUS, 0, 2000);
	CHECK(one != NULL && one->running == 1);
	ml_feed_show(feed, "acct-a", a.inbox);
	take_for(feed, 500);

	/* Fifty changes, nothing taken. */
	from = got_count;
	readies = test_readies();
	for (i = 0; i < 50; i++) {
		(void)snprintf(name, sizeof(name), "M%d", i);
		test_put(&a, a.inbox, name, 1000 + i);
		receiver_notify("acct-a");
		test_sleep(20);
	}
	test_sleep(700);
	CHECK(test_readies() == readies + 1U);
	take_all(feed);
	CHECK(count_shown(from, "acct-a") == 1U);
	one = wait_shown(feed, "acct-a", 50, 3, 0);
	CHECK(one != NULL);

	/* Closing with news waiting is quick. */
	test_put(&a, a.inbox, "M50", 2000);
	receiver_notify("acct-a");
	test_sleep(500);
	started = test_now();
	ml_feed_close(feed);
	took = test_now() - started;
	CHECK(took < 1000);
	ml_feed_close(NULL);

	receiver_stop();
	test_account_close(&a);
}
