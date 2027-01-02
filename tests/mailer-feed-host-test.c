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
 *
 * The whole window (main.c with the view, the store and libkeiland's widgets)
 * is also run, on a thread of its own with a fake application: the window
 * runs only while the test lets it, so that what it drew and holds is read
 * while it waits.  The words and icons it draws are noted, and clicked where
 * they were drawn.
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
#include <sys/wait.h>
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

	int status_dirty;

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

/* The words noted of the frames drawn since the last look. */
struct test_word {
	char text[160];
	int x;
	int baseline;
};

#define TEST_WORDS_MAX		2048U
#define TEST_EVENTS_MAX		128U

static struct test_word words[TEST_WORDS_MAX];
static size_t word_count;

/* The fonts of the window, and what the last launch asked for. */
static const char *test_font_path;
static const char *test_fallback_path;
static const char *test_picture_path;
static char launched[64];
static char launched_next[64];
static char launched_last[64];
static int launch_error;

/* The most answers of the online accounts queued at once. */
#define TEST_OFFERS_MAX		16U

/* One answer of the fake online accounts, with what its pointers point at. */
struct test_offer {
	struct kl_online_answer answer;
	struct kl_online_account account;
	const struct kl_online_account *pointers[1];
	char address[256];
};

/* The fake online accounts: how they were used, the answers queued and who to wake. */
struct kl_online_accounts {
	struct kl_online_accounts_options options;
};

static struct kl_online_accounts offers_handle;
static struct test_offer *offers_queue[TEST_OFFERS_MAX];
static size_t offers_queued;
static uint32_t offers_request;
static unsigned offers_opens;
static unsigned offers_lists;
static unsigned offers_closes;
static int offers_unsupported;

/* The window's last frame shown. */
static const uint32_t *shown_pixels;
static uint32_t shown_width = 1180U;	/* the size the window is given */
static uint32_t shown_height = 740U;

/*
 * The window's turn: it runs while the time is before turn_until, then waits
 * in kl_app_dispatch (turn_parked); the events given to it, and whether it
 * closed.
 */
static pthread_mutex_t turn_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t turn_changed = PTHREAD_COND_INITIALIZER;
static struct kl_app_event turn_events[TEST_EVENTS_MAX];
static size_t turn_event_count;
static long long turn_until;
static int turn_parked;
static int turn_done;
static pthread_t window_thread;

/* What the fake application and window are. */
static int fake_app;
static int fake_window;
static int fake_sync;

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
static void test_window(void (*scenario)(void));
static void window_online(void);
static void window_none(void);
static void window_written(void);
static void window_service(void);
static void window_second(void);
static void window_stays(void);
static void window_two_accounts(const char *name, struct test_account *first, char *mail, size_t room);
static void window_second_arrive(struct test_account *second);
static void window_offers(void);
static void window_offers_unsupported(void);
static void window_offers_mail_off(void);
static void offers_queue_answer(unsigned kind, unsigned services, const char *address, unsigned uses);
static void offers_say(unsigned services, const char *address, unsigned uses);
static void offers_changed(void);
static void window_open(void);
static void window_close(void);
static void *window_run(void *argument);
static void window_give(const struct kl_app_event *event);
static void window_for(long milliseconds);
static void window_input(const struct kl_window_event *input);
static void window_look(void);
static const struct test_word *window_word(const char *text);
static int window_has(const char *text);
static void window_click(const char *text, int dx);
static void window_status(const char *error, const char *phase, long long last, long long total, long long done);
static int window_body_there(const char *key);
static void note_word(const char *string, size_t length, int x, int baseline);
static void window_picture(const char *name);

int mailer_main(int argc, char **argv);
int __real_kl_text_draw(struct kl_text *text, struct kl_canvas *canvas, int x, int baseline, const char *string, size_t length, unsigned pixels, int bold, kl_color color);
int __real_kl_text_draw_fit(struct kl_text *text, struct kl_canvas *canvas, int x, int baseline, const char *string, unsigned pixels, int bold, int width, kl_color color);
int __real_kl_text_open(struct kl_text *text, const char *regular, const char *fallback);
int __wrap_kl_text_draw(struct kl_text *text, struct kl_canvas *canvas, int x, int baseline, const char *string, size_t length, unsigned pixels, int bold, kl_color color);
int __wrap_kl_text_draw_fit(struct kl_text *text, struct kl_canvas *canvas, int x, int baseline, const char *string, unsigned pixels, int bold, int width, kl_color color);
int __wrap_kl_text_open(struct kl_text *text, const char *regular, const char *fallback);
unsigned kl_appearance_get(const struct kl_appearance *appearance);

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
	if (argc != 4) {
		printf("mailer-feed: FAIL (usage)\n");
		return 2;
	}
	test_font_path = argv[1];
	test_fallback_path = argv[2];
	test_picture_path = argv[3];

	test_start();
	test_tables();
	test_accounts();
	test_front();
	test_body();
	test_queue();
	test_window(window_online);
	test_window(window_none);
	test_window(window_written);
	test_window(window_service);
	test_window(window_second);
	test_window(window_stays);
	test_window(window_offers);
	test_window(window_offers_unsupported);
	test_window(window_offers_mail_off);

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
		if (receiver.status_dirty)
			ol_control_server_notify_status(receiver.server);
		receiver.status_dirty = 0;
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
 * Two accounts on the disk.  The list comes first, then the first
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
 * A changed table that is told comes within a second, only that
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
 * An account added without a table shows its name, then its folders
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
 * A folder shown is read and, while the window is in front, named to the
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
 * A body that is there comes at once, one that is not is asked for once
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
 * While the window takes nothing, a table changing fifty times a second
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

/*
 * Runs one scenario of the whole window in a process of its own, since
 * the window keeps its state for the life of its process.
 */
static void
test_window(
	void (*scenario)(void))
{
	pid_t child;
	pid_t waited;
	int status;

	(void)fflush(stdout);
	child = fork();
	CHECK(child >= 0);
	if (child == 0) {
		failures = 0;
		scenario();
		exit(failures != 0);
	}

	status = 0;
	waited = waitpid(child, &status, 0);
	CHECK(waited == child);
	CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0);
}

/*
 * No account by hand and one of the resident's: no form; a message chosen
 * stays chosen with its body over an update; and the status line says each
 * state of the resident.
 */
static void
window_online(
	void)
{
	struct test_account a;
	struct kl_window_event input;
	const struct test_word *word;
	struct ol_change change;
	char mail[PATH_MAX];
	char key[MB_KEY_ROOM];
	char second[MB_KEY_ROOM];
	char part[80];
	char uuid[37];
	char updated[64];
	struct tm parts;
	time_t last;
	int asked;
	unsigned taken;
	int error;

	test_home("w1", mail, sizeof(mail));
	test_account_make(&a, mail, "acct-a", 1);
	test_put(&a, a.inbox, "First", 1000);
	test_put(&a, a.inbox, "Second", 2000);
	test_key(a.inbox, "First", key);
	test_key(a.inbox, "Second", second);
	receiver_start(mail);
	receiver_status_account("acct-a");
	last = 1700000000;
	(void)localtime_r(&last, &parts);
	(void)snprintf(updated, sizeof(updated), "Updated %02d:%02d", parts.tm_hour, parts.tm_min);
	window_status("", "idle", last, -1, 0);
	window_open();

	/* The resident's inbox, with no form, and when it was brought up to date. */
	window_for(1500);
	window_look();
	CHECK(!window_has("Add an Account"));
	CHECK(window_has("Second"));
	CHECK(window_has("First"));
	CHECK(window_has("Entra ID"));
	CHECK(window_has(updated));

	/* In front: the folder named to the resident.  Get Mail asks for every account. */
	memset(&input, 0, sizeof(input));
	input.kind = KL_WINDOW_FOCUS;
	input.pressed = 1;
	window_input(&input);
	window_for(300);
	(void)snprintf(part, sizeof(part), "{\"stream\":\"%s\"}", a.inbox);
	asked = wait_asked(OL_OP_FRONT, part, 1U, 500);
	CHECK(asked);
	window_look();
	window_click("Get Mail", 5);
	window_for(300);
	asked = wait_asked(OL_OP_SYNC, "{}", 1U, 500);
	CHECK(asked);

	/* A message chosen: its body asked for, and shown when it comes. */
	window_look();
	window_click("First", 5);
	window_for(500);
	(void)snprintf(part, sizeof(part), "\"key\":\"%s\"", key);
	asked = wait_asked(MB_ASK_BODY, part, 1U, 500);
	CHECK(asked);
	window_look();
	CHECK(window_has("Getting the message..."));
	test_body_put(&a, key, MB_BODY_THERE, "", "Hello First");
	receiver_notify("acct-a");
	window_for(800);
	window_look();
	CHECK(window_has("Hello First"));
	CHECK(window_body_there(key));

	/* New mail: it appears, and the chosen message stays chosen with its body. */
	test_put(&a, a.inbox, "Third", 3000);
	receiver_notify("acct-a");
	window_for(1000);
	window_look();
	CHECK(window_has("Third"));
	CHECK(window_has("Hello First"));
	CHECK(window_body_there(key));
	CHECK(!window_has("No message selected"));

	/* Each word of the status line. */
	window_status("offline", "offline", last, -1, 0);
	window_for(600);
	window_look();
	CHECK(window_has("Offline"));
	window_status("sign_in", "sign_in", last, -1, 0);
	window_for(600);
	window_look();
	CHECK(window_has("You need to sign in again."));
	window_click("You need to sign in again.", 5);
	window_for(300);
	CHECK(strcmp(launched, "cloud") == 0);
	window_status("denied", "denied", last, -1, 0);
	window_for(600);
	window_look();
	CHECK(window_has("This cannot be used with this account."));
	window_picture("denied");
	window_status("service", "waiting", last, -1, 0);
	window_for(600);
	window_look();
	CHECK(window_has("The service is having trouble."));
	window_status("", "syncing", 0, 5000, 1204);
	window_for(600);
	window_look();
	CHECK(window_has("Getting mail: 1,204 of 5,000"));
	window_picture("progress");
	window_status("", "syncing", 0, -1, 0);
	window_for(600);
	window_look();
	CHECK(window_has("Getting mail..."));

	/* A change the service refused. */
	error = mb_change_move(second, a.inbox, a.sent, &change);
	CHECK(error == 0);
	uuid[0] = '\0';
	change.added = 1000;
	error = ol_incoming_put(a.path, &change, -1, uuid);
	CHECK(error == 0);
	ol_change_clear(&change);
	taken = 0U;
	error = ol_queue_take(a.queue, &taken);
	CHECK(error == 0);
	error = ol_queue_hold(a.queue, "account");
	CHECK(error == 0);
	window_status("", "idle", last, -1, 0);
	receiver_notify("acct-a");
	window_for(800);
	window_look();
	/* The read of the message opened above was kept too: two changes are held. */
	CHECK(window_has("2 changes could not be made"));

	/* The resident gone for a while. */
	receiver_stop();
	window_for(1800);
	window_look();
	CHECK(window_has("Mail is not being updated right now."));
	CHECK(window_has("Hello First"));
	word = window_word("Hello First");
	CHECK(word != NULL);
	window_picture("away");

	window_close();
	test_account_close(&a);
}

/*
 * No account at all: the form once the resident's list says none, and it
 * goes when an account of the resident comes.
 */
static void
window_none(
	void)
{
	struct test_account a;
	char mail[PATH_MAX];

	test_home("w2", mail, sizeof(mail));
	receiver_start(mail);
	window_open();
	window_for(600);
	window_look();
	CHECK(window_has("Add an Account"));

	test_account_make(&a, mail, "acct-b", 1);
	test_put(&a, a.inbox, "Later", 1000);
	receiver_status_account("acct-b");
	window_status("", "idle", 1700000000, -1, 0);
	window_for(2000);
	window_look();
	CHECK(!window_has("Add an Account"));
	CHECK(window_has("Later"));

	window_close();
	receiver_stop();
	test_account_close(&a);
}

/*
 * A form something was written in stays when an account of the resident
 * comes.
 */
static void
window_written(
	void)
{
	struct test_account a;
	struct kl_window_event input;
	char mail[PATH_MAX];

	test_home("w3", mail, sizeof(mail));
	receiver_start(mail);
	window_open();
	window_for(600);
	window_look();
	CHECK(window_has("Add an Account"));
	window_click("Other (IMAP)", 5);
	window_for(300);
	window_look();
	window_click("Your name", 150);
	window_for(200);
	memset(&input, 0, sizeof(input));
	input.kind = KL_WINDOW_TEXT_COMMIT;
	(void)snprintf(input.text, sizeof(input.text), "%s", "Alex");
	window_input(&input);
	window_for(300);
	window_look();
	CHECK(window_has("Alex"));

	test_account_make(&a, mail, "acct-c", 1);
	receiver_status_account("acct-c");
	window_status("", "idle", 1700000000, -1, 0);
	window_for(2000);
	window_look();
	CHECK(window_has("Add an Account"));
	CHECK(window_has("Alex"));
	CHECK(window_has("Entra ID"));

	window_close();
	receiver_stop();
	test_account_close(&a);
}

/*
 * No account at all: a service's row starts Settings on that service, and
 * the account that comes then takes the page's place with its inbox.
 */
static void
window_service(
	void)
{
	struct test_account a;
	char mail[PATH_MAX];

	test_home("w5", mail, sizeof(mail));
	receiver_start(mail);
	window_open();
	window_for(600);
	window_look();
	CHECK(window_has("Choose the mail you use."));
	CHECK(!window_has("Cancel"));
	CHECK(window_has("The others sign in under Online Accounts in Settings. The account then appears here."));

	window_click("Microsoft Account", 5);
	window_for(300);
	CHECK(strcmp(launched, "cloud") == 0);
	CHECK(strcmp(launched_next, "add") == 0);
	CHECK(strcmp(launched_last, "microsoft-personal") == 0);
	window_look();
	CHECK(window_has("Finish signing in in Settings. The account appears here by itself."));
	window_picture("add-asked");

	test_account_make(&a, mail, "acct-e", 1);
	test_put(&a, a.inbox, "Later", 1000);
	receiver_status_account("acct-e");
	window_status("", "idle", 1700000000, -1, 0);
	window_for(2000);
	window_look();
	CHECK(!window_has("Choose the mail you use."));
	CHECK(window_has("Later"));

	window_close();
	receiver_stop();
	test_account_close(&a);
}

/* Starts the window on one account of the resident with one message. */
static void
window_two_accounts(
	const char *name,
	struct test_account *first,
	char *mail,
	size_t room)
{
	test_home(name, mail, room);
	test_account_make(first, mail, "acct-f", 1);
	test_put(first, first->inbox, "Alpha", 1000);
	receiver_start(mail);
	receiver_status_account("acct-f");
	window_status("", "idle", 1700000000, -1, 0);
	window_open();
	window_for(1500);
	window_look();
	CHECK(window_has("Alpha"));
}

/* The second account comes, with a message of its own. */
static void
window_second_arrive(
	struct test_account *second)
{
	test_put(second, second->inbox, "Beta", 2000);
	receiver_status_account("acct-g");
	window_status("", "idle", 1700000000, -1, 0);
	window_for(2000);
	window_look();
}

/*
 * With an account there: new mail of it leaves the page of a new account as
 * it is, and the second account that comes takes the page's place.
 */
static void
window_second(
	void)
{
	struct test_account first;
	struct test_account second;
	char mail[PATH_MAX];

	window_two_accounts("w6", &first, mail, sizeof(mail));
	window_click("Add Account", 5);
	window_for(300);
	window_look();
	CHECK(window_has("Choose the mail you use."));
	CHECK(window_has("Cancel"));

	test_put(&first, first.inbox, "Newer", 1500);
	receiver_notify("acct-f");
	window_for(800);
	window_look();
	CHECK(window_has("Choose the mail you use."));

	test_account_make(&second, mail, "acct-g", 1);
	window_second_arrive(&second);
	CHECK(!window_has("Choose the mail you use."));
	CHECK(window_has("Beta"));
	CHECK(!window_has("Newer"));

	window_close();
	receiver_stop();
	test_account_close(&first);
	test_account_close(&second);
}

/*
 * A second account that comes while a form is written or a message is read
 * moves nothing; Edit Account of an account of the resident starts Settings;
 * Settings that does not start is said, and the page's last line stays.
 */
static void
window_stays(
	void)
{
	struct test_account first;
	struct test_account second;
	struct kl_window_event input;
	char mail[PATH_MAX];

	window_two_accounts("w7", &first, mail, sizeof(mail));
	window_click("Add Account", 5);
	window_for(300);
	window_look();
	window_click("Other (IMAP)", 5);
	window_for(300);
	window_look();
	window_click("Your name", 150);
	window_for(200);
	memset(&input, 0, sizeof(input));
	input.kind = KL_WINDOW_TEXT_COMMIT;
	(void)snprintf(input.text, sizeof(input.text), "%s", "Alex");
	window_input(&input);
	window_for(300);
	test_account_make(&second, mail, "acct-g", 1);
	window_second_arrive(&second);
	CHECK(window_has("Add an Account"));
	CHECK(window_has("IMAP server"));
	CHECK(window_has("Alex"));

	/* A message read: the form closed with Cancel's Back to the list, then Cancel. */
	window_click("Back", 5);
	window_for(300);
	window_look();
	window_click("Cancel", 5);
	window_for(300);
	window_look();
	window_click("Alpha", 5);
	window_for(300);
	window_look();
	CHECK(!window_has("Choose the mail you use."));

	/* Edit Account of an account of the resident is Settings' page. */
	launched[0] = '\0';
	memset(&input, 0, sizeof(input));
	input.kind = KL_WINDOW_ACTION;
	input.code = ML_ACTION_EDIT_ACCOUNT;
	window_input(&input);
	window_for(300);
	CHECK(strcmp(launched, "cloud") == 0);
	CHECK(launched_next[0] == '\0');

	/* Settings that does not start. */
	window_click("Add Account", 5);
	window_for(300);
	window_look();
	launch_error = 5;
	window_click("Microsoft Account", 5);
	window_for(300);
	window_look();
	CHECK(window_has("Settings could not be opened."));
	CHECK(window_has("The others sign in under Online Accounts in Settings. The account then appears here."));
	CHECK(!window_has("Finish signing in in Settings. The account appears here by itself."));
	launch_error = 0;

	window_close();
	receiver_stop();
	test_account_close(&first);
	test_account_close(&second);
}

/*
 * The online accounts are asked only once the page of a new account shows:
 * the rows follow their answers, and a change lists them again.
 */
static void
window_offers(
	void)
{
	struct test_account first;
	char mail[PATH_MAX];

	window_two_accounts("w8", &first, mail, sizeof(mail));
	CHECK(offers_opens == 0U);
	window_click("Add Account", 5);
	window_for(300);
	window_look();
	CHECK(offers_opens == 1U && offers_lists == 1U);
	CHECK(window_has("Microsoft Account"));
	CHECK(window_has("Google Account"));
	CHECK(window_has("Entra ID (Azure AD)"));

	/* The answer leaves only the service the system can add. */
	offers_say(1U << KL_ONLINE_SERVICE_MICROSOFT_PERSONAL, "", 0U);
	window_for(300);
	window_look();
	CHECK(window_has("Microsoft Account"));
	CHECK(!window_has("Google Account"));
	CHECK(!window_has("Entra ID (Azure AD)"));

	/* A change lists again, and its answer is taken. */
	offers_changed();
	window_for(300);
	CHECK(offers_lists == 2U);
	offers_say(0U, "", 0U);
	window_for(300);
	window_look();
	CHECK(window_has("Other (IMAP)"));
	CHECK(!window_has("Microsoft Account"));

	window_close();
	CHECK(offers_opens == 1U);
	CHECK(offers_closes == 1U);
	receiver_stop();
	test_account_close(&first);
}

/* A system without online accounts offers Other alone. */
static void
window_offers_unsupported(
	void)
{
	struct test_account first;
	char mail[PATH_MAX];

	offers_unsupported = 1;
	window_two_accounts("w8u", &first, mail, sizeof(mail));
	window_click("Add Account", 5);
	window_for(300);
	window_look();
	CHECK(offers_opens == 1U);
	CHECK(window_has("Other (IMAP)"));
	CHECK(!window_has("Microsoft Account"));
	CHECK(!window_has("Google Account"));

	window_close();
	receiver_stop();
	test_account_close(&first);
}

/*
 * An account signed in with its mail off: its row says so and opens Settings
 * on the accounts' page; once the account is one of the resident's, it takes
 * the page's place.
 */
static void
window_offers_mail_off(
	void)
{
	struct test_account first;
	struct test_account second;
	char mail[PATH_MAX];

	window_two_accounts("w9", &first, mail, sizeof(mail));
	window_click("Add Account", 5);
	window_for(300);
	offers_say(1U << KL_ONLINE_SERVICE_MICROSOFT_PERSONAL, "taro@example.com", KL_ONLINE_USE_STORAGE);
	window_for(300);
	window_look();
	CHECK(window_has("taro@example.com is signed in. Turn on Mail in Settings."));
	window_picture("add-mail-off");
	window_click("Microsoft Account", 5);
	window_for(300);
	window_look();
	CHECK(strcmp(launched, "cloud") == 0);
	CHECK(launched_next[0] == '\0');
	CHECK(!window_has("Finish signing in in Settings. The account appears here by itself."));

	test_account_make(&second, mail, "acct-g", 1);
	window_second_arrive(&second);
	CHECK(!window_has("Choose the mail you use."));
	CHECK(window_has("Beta"));

	window_close();
	receiver_stop();
	test_account_close(&first);
	test_account_close(&second);
}

/* Queues an answer of the fake online accounts and wakes the program, as the library's thread does. */
static void
offers_queue_answer(
	unsigned kind,
	unsigned services,
	const char *address,
	unsigned uses)
{
	struct test_offer *offer;

	CHECK(offers_queued < TEST_OFFERS_MAX && offers_handle.options.notify != NULL);
	if (offers_queued >= TEST_OFFERS_MAX || offers_handle.options.notify == NULL)
		return;
	offer = calloc(1U, sizeof(*offer));
	CHECK(offer != NULL);
	if (offer == NULL)
		return;
	offer->answer.kind = kind;
	offer->answer.result = KL_ONLINE_OK;
	if (kind == KL_ONLINE_ANSWER_ACCOUNTS) {
		offer->answer.request = offers_request;
		offer->answer.services = services;
		if (address[0] != '\0') {
			(void)snprintf(offer->address, sizeof(offer->address), "%s", address);
			offer->account.id = "0123456789abcdef0123456789abcdef";
			offer->account.service = KL_ONLINE_SERVICE_MICROSOFT_PERSONAL;
			offer->account.uses = uses;
			offer->account.address = offer->address;
			offer->account.name = offer->address;
			offer->pointers[0] = &offer->account;
			offer->answer.accounts = offer->pointers;
			offer->answer.account_count = 1U;
		}
	}
	offers_queue[offers_queued++] = offer;
	offers_handle.options.notify(offers_handle.options.context);
}

/* The answer to the latest list: the services, and one account of Outlook.com when address is one. */
static void
offers_say(
	unsigned services,
	const char *address,
	unsigned uses)
{
	offers_queue_answer(KL_ONLINE_ANSWER_ACCOUNTS, services, address, uses);
}

/* The notice that the accounts changed. */
static void
offers_changed(
	void)
{
	offers_queue_answer(KL_ONLINE_ANSWER_CHANGED, 0U, "", 0U);
}

int
kl_online_accounts_open(
	const struct kl_online_accounts_options *options,
	struct kl_online_accounts **accounts)
{
	offers_opens++;
	if (offers_unsupported)
		return ENOTSUP;
	offers_handle.options = *options;
	*accounts = &offers_handle;
	return 0;
}

void
kl_online_accounts_close(
	struct kl_online_accounts *accounts)
{
	(void)accounts;
	offers_closes++;
	offers_handle.options.notify = NULL;
}

int
kl_online_accounts_list(
	struct kl_online_accounts *accounts,
	unsigned uses,
	uint32_t *request)
{
	(void)accounts;
	CHECK(uses == 0U);
	offers_lists++;
	*request = ++offers_request;
	return 0;
}

int
kl_online_accounts_take(
	struct kl_online_accounts *accounts,
	struct kl_online_answer **answer)
{
	(void)accounts;
	if (offers_queued == 0U)
		return 0;
	*answer = &offers_queue[0]->answer;
	offers_queued--;
	memmove(offers_queue, offers_queue + 1, offers_queued * sizeof(offers_queue[0]));
	return 1;
}

void
kl_online_answer_free(
	struct kl_online_answer *answer)
{
	free(answer);
}

/* Starts the window and waits until it first waits. */
static void
window_open(
	void)
{
	int error;

	turn_until = 0;
	turn_parked = 0;
	turn_done = 0;
	error = pthread_create(&window_thread, NULL, window_run, NULL);
	CHECK(error == 0);
	window_for(100);
}

/* Closes the window and waits for it. */
static void
window_close(
	void)
{
	struct kl_window_event input;

	memset(&input, 0, sizeof(input));
	input.kind = KL_WINDOW_CLOSE;
	window_input(&input);
	window_for(1000);
	CHECK(turn_done);
	if (turn_done)
		(void)pthread_join(window_thread, NULL);
}

/* The window's thread: the whole program. */
static void *
window_run(
	void *argument)
{
	static char name[] = "mailer";
	char *arguments[2];
	int status;

	(void)argument;
	arguments[0] = name;
	arguments[1] = NULL;
	status = mailer_main(1, arguments);
	CHECK(status == 0);

	(void)pthread_mutex_lock(&turn_lock);
	turn_done = 1;
	(void)pthread_cond_broadcast(&turn_changed);
	(void)pthread_mutex_unlock(&turn_lock);
	return NULL;
}

/* Queues an event for the window. */
static void
window_give(
	const struct kl_app_event *event)
{
	(void)pthread_mutex_lock(&turn_lock);
	if (turn_event_count < TEST_EVENTS_MAX)
		turn_events[turn_event_count++] = *event;
	(void)pthread_mutex_unlock(&turn_lock);
}

/* Lets the window run for a while and waits until it waits again. */
static void
window_for(
	long milliseconds)
{
	(void)pthread_mutex_lock(&turn_lock);
	turn_until = test_now() + milliseconds;
	turn_parked = 0;
	(void)pthread_cond_broadcast(&turn_changed);
	while (!turn_parked && !turn_done)
		(void)pthread_cond_wait(&turn_changed, &turn_lock);
	(void)pthread_mutex_unlock(&turn_lock);
}

/* Gives the window an input. */
static void
window_input(
	const struct kl_window_event *input)
{
	struct kl_app_event event;

	memset(&event, 0, sizeof(event));
	event.kind = KL_APP_WINDOW;
	event.window = (struct kl_window *)(void *)&fake_window;
	event.input = *input;
	window_give(&event);
}

/* Draws the window whole and notes what it drew. */
static void
window_look(
	void)
{
	struct kl_app_event event;

	word_count = 0;
	memset(&event, 0, sizeof(event));
	event.kind = KL_APP_THEME;
	window_give(&event);
	window_for(100);
}

/* The first word drawn that is text, or NULL. */
static const struct test_word *
window_word(
	const char *text)
{
	size_t index;

	for (index = 0; index < word_count; index++) {
		if (strcmp(words[index].text, text) == 0)
			return &words[index];
	}
	return NULL;
}

/* Whether a text was drawn, at once or as two lines one after the other. */
static int
window_has(
	const char *text)
{
	const struct test_word *word;
	size_t index;
	size_t length;

	word = window_word(text);
	if (word != NULL)
		return 1;

	/* A long status is wrapped: its first line, then the rest. */
	for (index = 0; index + 1U < word_count; index++) {
		length = strlen(words[index].text);
		if (length != 0U &&
		    strncmp(words[index].text, text, length) == 0 &&
		    strcmp(words[index + 1U].text, text + length) == 0)
			return 1;
	}
	return 0;
}

/* Clicks where a word was drawn, dx to the right of its start. */
static void
window_click(
	const char *text,
	int dx)
{
	const struct test_word *word;
	struct kl_window_event input;

	word = window_word(text);
	CHECK(word != NULL);
	if (word == NULL)
		return;

	memset(&input, 0, sizeof(input));
	input.kind = KL_WINDOW_MOTION;
	input.x = word->x + dx;
	input.y = word->baseline - 5;
	window_input(&input);
	input.kind = KL_WINDOW_BUTTON;
	input.code = KL_BUTTON_LEFT;
	input.pressed = 1;
	input.arrival_us = (uint64_t)test_now() * 1000U;
	window_input(&input);
	input.pressed = 0;
	input.arrival_us += 1000U;
	window_input(&input);
}

/* Has the receiver say the first account is so. */
static void
window_status(
	const char *error,
	const char *phase,
	long long last,
	long long total,
	long long done)
{
	struct ol_status_account *account;

	(void)pthread_mutex_lock(&receiver.lock);
	account = &receiver.accounts[0];
	if (receiver.account_count != 0U) {
		(void)snprintf(account->error, sizeof(account->error), "%s", error);
		(void)snprintf(account->phase, sizeof(account->phase), "%s", phase);
		account->last = last;
		account->total = total;
		account->done = done;
		receiver.status_dirty = 1;
	}
	(void)pthread_mutex_unlock(&receiver.lock);
}

/* Whether the message of a key in the window's list has its body. */
static int
window_body_there(
	const char *key)
{
	const struct ml_message *messages;
	size_t count;
	size_t index;

	messages = ml_messages(&count);
	for (index = 0; index < count; index++) {
		if (messages[index].key != NULL && strcmp(messages[index].key, key) == 0)
			return messages[index].body_state == MB_BODY_THERE;
	}
	return 0;
}

/* Writes the last frame shown as a picture, for the eye. */
static void
window_picture(
	const char *name)
{
	char path[PATH_MAX];
	unsigned char rgb[3];
	uint32_t pixel;
	FILE *file;
	size_t index;
	int closed;

	if (shown_pixels == NULL)
		return;
	(void)snprintf(path, sizeof(path), "%s/%s.ppm", test_picture_path, name);
	file = fopen(path, "wb");
	CHECK(file != NULL);
	if (file == NULL)
		return;
	fprintf(file, "P6\n%u %u\n255\n", shown_width, shown_height);
	for (index = 0; index < (size_t)shown_width * shown_height; index++) {
		pixel = shown_pixels[index];
		rgb[0] = (unsigned char)(pixel >> 16);
		rgb[1] = (unsigned char)(pixel >> 8);
		rgb[2] = (unsigned char)pixel;
		(void)fwrite(rgb, 1U, 3U, file);
	}
	closed = fclose(file);
	CHECK(closed == 0);
}

/* Notes one word drawn. */
static void
note_word(
	const char *string,
	size_t length,
	int x,
	int baseline)
{
	struct test_word *word;

	if (word_count >= TEST_WORDS_MAX)
		return;
	word = &words[word_count++];
	(void)snprintf(word->text, sizeof(word->text), "%.*s", (int)length, string);
	word->x = x;
	word->baseline = baseline;
}

/* The words drawn are noted, then drawn. */
int
__wrap_kl_text_draw(
	struct kl_text *text,
	struct kl_canvas *canvas,
	int x,
	int baseline,
	const char *string,
	size_t length,
	unsigned pixels,
	int bold,
	kl_color color)
{
	note_word(string, length, x, baseline);
	return __real_kl_text_draw(text, canvas, x, baseline, string, length, pixels, bold, color);
}

int
__wrap_kl_text_draw_fit(
	struct kl_text *text,
	struct kl_canvas *canvas,
	int x,
	int baseline,
	const char *string,
	unsigned pixels,
	int bold,
	int width,
	kl_color color)
{
	note_word(string, strlen(string), x, baseline);
	return __real_kl_text_draw_fit(text, canvas, x, baseline, string, pixels, bold, width, color);
}

/* The window opens the test's fonts. */
int
__wrap_kl_text_open(
	struct kl_text *text,
	const char *regular,
	const char *fallback)
{
	(void)regular;
	(void)fallback;
	return __real_kl_text_open(text, test_font_path, test_fallback_path);
}

/* The fake application and window. */
struct kl_app *
kl_app_open(
	const struct kl_app_options *options)
{
	(void)options;
	return (struct kl_app *)(void *)&fake_app;
}

void
kl_app_close(
	struct kl_app *app)
{
	(void)app;
}

struct wl_display *
kl_app_display(
	const struct kl_app *app)
{
	(void)app;
	return NULL;
}

struct kl_window *
kl_app_window_create(
	struct kl_app *app,
	const struct kl_window_options *options)
{
	(void)app;
	(void)options;
	return (struct kl_window *)(void *)&fake_window;
}

struct kl_system *
kl_app_system(
	struct kl_app *app)
{
	(void)app;
	return NULL;
}

int
kl_app_notify(
	struct kl_app *app,
	const char *title,
	const char *body)
{
	(void)app;
	(void)title;
	(void)body;
	return 0;
}

int
kl_app_dispatch(
	struct kl_app *app,
	int timeout_ms)
{
	int empty;

	(void)app;
	(void)pthread_mutex_lock(&turn_lock);
	while (test_now() >= turn_until) {
		turn_parked = 1;
		(void)pthread_cond_broadcast(&turn_changed);
		(void)pthread_cond_wait(&turn_changed, &turn_lock);
	}
	empty = turn_event_count == 0U;
	(void)pthread_mutex_unlock(&turn_lock);

	if (empty) {
		if (timeout_ms < 0 || timeout_ms > 10)
			timeout_ms = 10;
		test_sleep(timeout_ms);
	}
	return 0;
}

int
kl_app_take(
	struct kl_app *app,
	struct kl_app_event *event)
{
	int taken;

	(void)app;
	(void)pthread_mutex_lock(&turn_lock);
	taken = turn_event_count != 0U;
	if (taken) {
		*event = turn_events[0];
		turn_event_count--;
		memmove(turn_events, turn_events + 1, turn_event_count * sizeof(turn_events[0]));
	}
	(void)pthread_mutex_unlock(&turn_lock);
	return taken;
}

int
kl_app_post(
	struct kl_app *app,
	uint32_t code,
	void *data)
{
	struct kl_app_event event;

	(void)app;
	memset(&event, 0, sizeof(event));
	event.kind = KL_APP_POST;
	event.code = code;
	event.data = data;
	window_give(&event);
	return 0;
}

int
kl_launch(
	struct kl_app *app,
	const struct kl_launch_options *options)
{
	(void)app;
	(void)snprintf(launched, sizeof(launched), "%s", options->argv[1]);
	launched_next[0] = '\0';
	launched_last[0] = '\0';
	if (options->argv[2] != NULL) {
		(void)snprintf(launched_next, sizeof(launched_next), "%s", options->argv[2]);
		if (options->argv[3] != NULL)
			(void)snprintf(launched_last, sizeof(launched_last), "%s", options->argv[3]);
	}
	return launch_error;
}

uint64_t
kl_clock_us(
	void)
{
	struct timespec now;

	(void)clock_gettime(CLOCK_MONOTONIC, &now);
	return (uint64_t)now.tv_sec * 1000000U + (uint64_t)now.tv_nsec / 1000U;
}

int
kl_window_follow_scale(
	struct kl_window *window)
{
	(void)window;
	return 0;
}

/*
 * Stub window title: the test shows none.
 */
void
kl_window_set_title(
	struct kl_window *window,
	const char *title)
{
	UNUSED_PARAMETER(window);
	UNUSED_PARAMETER(title);
}

/*
 * Stub language: no desktop tells one, so Mail is in English.
 */
const char *
kl_app_language(
	const struct kl_app *app)
{
	UNUSED_PARAMETER(app);

	return "en";
}

/* What was last put on the clipboard, for the tests that look at it. */
static char window_copied[2048];

void
kl_window_copy(
	struct kl_window *window,
	const char *text,
	size_t length)
{
	(void)window;
	(void)snprintf(window_copied, sizeof(window_copied), "%.*s", (int)length, text);
}

unsigned
kl_window_scale(
	const struct kl_window *window)
{
	(void)window;
	return KL_SCALE_BASE;
}

int
kl_window_set_pacing(
	struct kl_window *window,
	unsigned flags,
	unsigned max_fps)
{
	(void)window;
	(void)flags;
	(void)max_fps;
	return 0;
}

int
kl_window_accept_drops(
	struct kl_window *window,
	unsigned types)
{
	(void)window;
	(void)types;
	return 0;
}

int
kl_window_set_menu(
	struct kl_window *window,
	const struct kl_menu_entry *entries,
	size_t count)
{
	(void)window;
	(void)entries;
	(void)count;
	return 0;
}

int
kl_window_frame_wait(
	const struct kl_window *window,
	uint64_t now_us)
{
	(void)window;
	(void)now_us;
	return 0;
}

int
kl_window_present_parts(
	struct kl_window *window,
	const uint32_t *pixels,
	size_t stride,
	const struct kl_rect *parts,
	unsigned count)
{
	(void)window;
	shown_pixels = pixels;
	(void)stride;
	(void)parts;
	(void)count;
	return 0;
}

int
kl_window_set_cursor(
	struct kl_window *window,
	unsigned cursor)
{
	(void)window;
	(void)cursor;
	return 0;
}

int
kl_window_present_resize(
	struct kl_window *window,
	uint32_t *width,
	uint32_t *height)
{
	(void)window;
	*width = shown_width;
	*height = shown_height;
	return 0;
}

int
kl_window_see_through(
	const struct kl_window *window)
{
	(void)window;
	return 0;
}

int
kl_window_set_glass(
	struct kl_window *window,
	const struct kl_glass_panel *panels,
	size_t count)
{
	(void)window;
	(void)panels;
	(void)count;
	return 0;
}

struct xdg_toplevel *
kl_window_toplevel(
	const struct kl_window *window)
{
	(void)window;
	return NULL;
}

void
kl_window_answer_drop(
	struct kl_window *window,
	unsigned actions,
	unsigned preferred)
{
	(void)window;
	(void)actions;
	(void)preferred;
}

void
kl_window_finish_drop(
	struct kl_window *window,
	unsigned action)
{
	(void)window;
	(void)action;
}

int
kl_window_receive_drop(
	struct kl_window *window,
	char **data,
	size_t *length,
	unsigned *type)
{
	(void)window;
	(void)data;
	(void)length;
	(void)type;
	return ENOENT;
}

/* The theme follows the desktop's appearance: light here. */
unsigned
kl_appearance_get(
	const struct kl_appearance *appearance)
{
	(void)appearance;
	return KL_APPEARANCE_LIGHT;
}

void
kl_ui_window_text(
	struct kl_ui *ui,
	struct kl_window *window)
{
	(void)ui;
	(void)window;
}

struct kl_settings *
kl_settings_open(
	struct wl_display *display,
	const char *app)
{
	(void)display;
	(void)app;
	return NULL;
}

void
kl_settings_close(
	struct kl_settings *settings)
{
	(void)settings;
}

int
kl_settings_dispatch(
	struct kl_settings *settings)
{
	(void)settings;
	return 0;
}

int
kl_settings_get_int(
	const struct kl_settings *settings,
	const char *key,
	int fallback)
{
	(void)settings;
	(void)key;
	return fallback;
}

int
kl_settings_set_int(
	struct kl_settings *settings,
	const char *key,
	int value,
	uint32_t *request)
{
	(void)settings;
	(void)key;
	(void)value;
	(void)request;
	return 0;
}

int
kl_settings_reset(
	struct kl_settings *settings,
	const char *key,
	uint32_t *request)
{
	(void)settings;
	(void)key;
	(void)request;
	return 0;
}

int
kl_settings_watch(
	struct kl_settings *settings,
	const char *prefix,
	kl_settings_watch_fn fn,
	void *data,
	unsigned *watch)
{
	(void)settings;
	(void)prefix;
	(void)fn;
	(void)data;
	(void)watch;
	return 0;
}

struct kl_file_chooser *
kl_file_chooser_open(
	struct wl_display *display,
	struct xdg_toplevel *parent,
	const struct kl_file_chooser_options *options,
	const struct kl_file_chooser_listener *listener,
	void *data)
{
	(void)display;
	(void)parent;
	(void)options;
	(void)listener;
	(void)data;
	return NULL;
}

void
kl_file_chooser_destroy(
	struct kl_file_chooser *chooser)
{
	(void)chooser;
}

size_t
kl_file_chooser_count(
	const struct kl_file_chooser *chooser)
{
	(void)chooser;
	return 0;
}

const char *
kl_file_chooser_path(
	const struct kl_file_chooser *chooser,
	size_t index)
{
	(void)chooser;
	(void)index;
	return "";
}

int
kl_system_dispatch(
	struct kl_system *system,
	unsigned *changed)
{
	(void)system;
	(void)changed;
	return 0;
}

int
kl_system_mail_arrived(
	struct kl_system *system,
	const struct kl_mail_arrival *arrival,
	uint32_t *request)
{
	(void)system;
	(void)arrival;
	(void)request;
	return 0;
}

/* The thread of the accounts by hand, of which the window has none here. */
int
ml_sync_start(
	const struct ml_account_config *accounts,
	size_t count,
	int (*ready)(void *context),
	void *context,
	struct ml_sync **made)
{
	(void)accounts;
	(void)count;
	(void)ready;
	(void)context;
	*made = (struct ml_sync *)(void *)&fake_sync;
	return 0;
}

void
ml_sync_stop(
	struct ml_sync *sync)
{
	(void)sync;
}

int
ml_sync_queue(
	struct ml_sync *sync,
	const struct ml_job *job)
{
	(void)sync;
	(void)job;
	return 0;
}

int
ml_sync_take(
	struct ml_sync *sync,
	struct ml_result *result)
{
	(void)sync;
	(void)result;
	return 0;
}

void
ml_sync_release(
	struct ml_result *result)
{
	(void)result;
}

/* The accounts by hand on the disk: none. */
int
ml_config_folder(
	char *folder,
	size_t size)
{
	(void)snprintf(folder, size, "%s", "none");
	return 0;
}

int
ml_accounts_load(
	const char *folder,
	struct ml_account_config *accounts,
	size_t capacity,
	size_t *count)
{
	(void)folder;
	(void)accounts;
	(void)capacity;
	*count = 0;
	return 0;
}

int
ml_accounts_passwords(
	const char *folder,
	struct ml_account_config *accounts,
	size_t count)
{
	(void)folder;
	(void)accounts;
	(void)count;
	return 0;
}

int
ml_accounts_save_settings(
	const char *folder,
	const struct ml_account_config *accounts,
	size_t count)
{
	(void)folder;
	(void)accounts;
	(void)count;
	return 0;
}

int
ml_accounts_save_passwords(
	const char *folder,
	const struct ml_account_config *accounts,
	size_t count)
{
	(void)folder;
	(void)accounts;
	(void)count;
	return 0;
}

int
ml_secret_save(
	const char *folder,
	const char *address,
	const char *password)
{
	(void)folder;
	(void)address;
	(void)password;
	return 0;
}

int
ml_server_parse(
	const char *text,
	unsigned fallback_port,
	struct ml_server *server)
{
	(void)text;
	(void)fallback_port;
	(void)server;
	return EINVAL;
}

/* A message is not written here. */
int
ml_compose_with(
	const struct ml_account_config *account,
	const char *to,
	const char *cc,
	const char *subject,
	const char *body,
	const char *reply_to_id,
	const struct ml_attachment *attachments,
	size_t count,
	time_t now,
	char **raw,
	size_t *length)
{
	(void)account;
	(void)to;
	(void)cc;
	(void)subject;
	(void)body;
	(void)reply_to_id;
	(void)attachments;
	(void)count;
	(void)now;
	(void)raw;
	(void)length;
	return EINVAL;
}
