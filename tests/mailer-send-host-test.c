/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of sending from Mail's window for an account the resident keeps
 * (mailer/writing.c, feed.c, main.c): the change put into incoming/ is the
 * message the window made, wrong receivers are told, a stop or a failure at
 * any step leaves the message in Drafts or on its way and never both sent
 * twice, and an account that goes keeps what was not sent on this computer.
 *
 * The harness is that of the feed's test (mailer-feed-host-test.c), taken in
 * whole.  The resident's part is played with its queue (ol_queue_take).
 * Every expected value is worked out from what the user did.
 */

#define ml_compose_with feed_compose_unused
#define main feed_test_main
#include "tests/mailer-feed-host-test.c"
#undef main
#undef ml_compose_with

#include "userland/desktop/libonline/json.h"
#include "userland/desktop/mailsync/draft.h"
#include "userland/desktop/mailer/mailer.h"

#include <dirent.h>

/* The changes read back at most. */
#define SEND_SEEN_MAX		8U

/* Where a step of sending stops, or fails; 0: nowhere. */
#define STOP_BEFORE_STORE	1
#define STOP_AFTER_STORE	2
#define STOP_BEFORE_PUT		3
#define STOP_AFTER_PUT		4
#define STOP_AFTER_REMOVE	5
#define FAIL_PUT		6	/* ENOSPC, nothing put */
#define FAIL_SYNC		7	/* put, and told as not put */

/* One change of incoming/, as a reader takes it. */
struct send_seen {
	unsigned op;
	char uuid[37];
	char mid[256];
	char subject[256];
	char draft[64];
	char reply[MB_KEY_ROOM];
	char receivers[1024];
	uint64_t size;
};

struct send_list {
	struct send_seen changes[SEND_SEEN_MAX];
	size_t count;
};

static int step_at;		/* the step to stop or fail at, armed */
static int step_fired;
static char forget_at_store[PATH_MAX + 32];	/* forget.json made after the next store */
static char forget_at_put[PATH_MAX + 32];	/* forget.json made after the next put */

int __real_mb_draft_store(const char *directory, struct mb_draft *draft);
int __wrap_mb_draft_store(const char *directory, struct mb_draft *draft);
int __real_mb_draft_remove(const char *directory, const char *uuid);
int __wrap_mb_draft_remove(const char *directory, const char *uuid);
int __real_ol_incoming_put(const char *directory, const struct ol_change *change, int payload, char uuid[37]);
int __wrap_ol_incoming_put(const char *directory, const struct ol_change *change, int payload, char uuid[37]);

static void send_account(struct test_account *account, const char *mail, const char *id);
static size_t drafts_in(const struct test_account *account);
static int incoming_each(void *context, const struct ol_change *change);
static void incoming_list(const struct test_account *account, struct send_list *list);
static void queue_take(struct test_account *account, size_t *sends);
static size_t local_drafts(const char *part);
static void touch_file(const char *path);
static struct ml_letter *view_letter(struct ml_view *view, const char *id);
static void view_start(struct ml_view *view, const char *id, const char *subject);
static int wait_sent(struct ml_feed *feed, struct ml_feed_news *news, long milliseconds);
static void news_drop(struct ml_feed_news *news);
static void window_type(const char *text);
static void window_field(const char *label, const char *text);
static void window_action(unsigned action);
static void window_new(void);
static void window_ready_account(struct test_account *account, const char *home);
static void test_message(void);
static void test_stops(void);
static void test_gone(void);
static void window_receivers(void);
static void window_failing(int step, const char *home);
static void window_disk_full(void);
static void window_sync_failed(void);
static void window_twice(void);

/* Runs every part and tells how many checks failed. */
int
main(
	int argc,
	char **argv)
{
	if (argc != 4) {
		printf("mailer-send: FAIL (usage)\n");
		return 2;
	}
	test_font_path = argv[1];
	test_fallback_path = argv[2];
	test_picture_path = argv[3];
	(void)setvbuf(stdout, NULL, _IONBF, 0);

	test_message();
	printf("S1 done\n");
	test_window(window_receivers);
	printf("S2 done\n");
	test_stops();
	printf("S3 done\n");
	test_window(window_disk_full);
	test_window(window_sync_failed);
	printf("S4 done\n");
	test_window(window_twice);
	printf("S5 done\n");
	test_gone();
	printf("S6 done\n");

	/* Reports the failures. */
	if (failures != 0) {
		printf("mailer-send: FAIL (%d)\n", failures);
		return 1;
	}

	printf("mailer-send: PASS\n");
	return 0;
}

/* The drafts' store, with the stops and the account's removal of a round. */
int
__wrap_mb_draft_store(
	const char *directory,
	struct mb_draft *draft)
{
	int error;

	if (step_at == STOP_BEFORE_STORE)
		_exit(0);
	error = __real_mb_draft_store(directory, draft);
	if (step_at == STOP_AFTER_STORE)
		_exit(0);
	if (forget_at_store[0] != '\0') {
		touch_file(forget_at_store);
		forget_at_store[0] = '\0';
	}
	return error;
}

/* The draft taken away after the put. */
int
__wrap_mb_draft_remove(
	const char *directory,
	const char *uuid)
{
	int error;

	error = __real_mb_draft_remove(directory, uuid);
	if (step_at == STOP_AFTER_REMOVE)
		_exit(0);
	return error;
}

/* The put into incoming/, with the stops and the failures of a round. */
int
__wrap_ol_incoming_put(
	const char *directory,
	const struct ol_change *change,
	int payload,
	char uuid[37])
{
	int error;

	if (step_at == STOP_BEFORE_PUT)
		_exit(0);
	if (step_at == FAIL_PUT && !step_fired) {
		step_fired = 1;
		return ENOSPC;
	}
	error = __real_ol_incoming_put(directory, change, payload, uuid);
	if (step_at == STOP_AFTER_PUT)
		_exit(0);
	if (step_at == FAIL_SYNC && !step_fired) {
		step_fired = 1;
		return EIO;
	}
	if (forget_at_put[0] != '\0') {
		touch_file(forget_at_put);
		forget_at_put[0] = '\0';
	}
	return error;
}

/*
 * A new message, a reply and a forward: the change holds the Message-ID of
 * the message, its receivers and the draft it was written in, and the draft
 * goes.
 */
static void
test_message(
	void)
{
	static const char *const kinds[] = { "new", "reply", "forward" };
	struct test_account a;
	struct ml_view *view;
	struct ml_feed *feed;
	struct ml_feed_news news;
	struct ml_letter *letter;
	struct send_list list;
	char mail[PATH_MAX];
	char home[16];
	char uuid[37];
	char mid[256];
	char head[64];
	size_t length;
	int round;
	int error;
	int got;

	view = calloc(1U, sizeof(*view));
	CHECK(view != NULL);
	for (round = 0; view != NULL && round < 3; round++) {
		(void)snprintf(home, sizeof(home), "s1%s", kinds[round]);
		test_home(home, mail, sizeof(mail));
		send_account(&a, mail, "acct-a");
		receiver_start(mail);
		receiver_status_account("acct-a");
		feed = open_feed(mail);

		/* A message with a Japanese subject, a copy and two files. */
		view_start(view, "acct-a", "\xe4\xbb\xb6\xe5\x90\x8d");
		kl_field_set(&view->cc, "Carol <carol@example.net>");
		if (round == 0) {
			error = ml_view_attach(view, "one.txt", "text/plain", (const unsigned char *)"one", 3U);
			CHECK(error == 0);
			error = ml_view_attach(view, "two.bin", "application/octet-stream", (const unsigned char *)"two2", 4U);
			CHECK(error == 0);
		}
		if (round != 0)
			(void)snprintf(view->reply_id, sizeof(view->reply_id), "<answered@example.net>");
		if (round == 1)
			{
			char key[MB_KEY_ROOM];

			error = mb_key(a.inbox, "answered-1", key);
			CHECK(error == 0);
			view->writing.draft.reply_key = strdup(key);
		}
		if (round == 2)
			view->reply_id[0] = '\0';
		(void)snprintf(uuid, sizeof(uuid), "%s", view->writing.draft.uuid);
		letter = view_letter(view, "acct-a");
		if (letter == NULL)
			break;
		(void)snprintf(mid, sizeof(mid), "%s", letter->message_id);
		length = letter->length;
		(void)snprintf(head, sizeof(head), "Message-ID: %.40s", mid);
		CHECK(strstr(letter->raw, head) != NULL);
		CHECK(strstr(letter->raw, "Cc: ") != NULL);
		if (round == 0)
			CHECK(strstr(letter->raw, "one.txt") != NULL && strstr(letter->raw, "two.bin") != NULL);
		CHECK((strstr(letter->raw, "In-Reply-To: <answered@example.net>") != NULL) == (round == 1));

		error = ml_feed_send(feed, letter);
		CHECK(error == 0);
		got = wait_sent(feed, &news, 5000);
		CHECK(got && news.error == 0 && news.kept == NULL);
		if (got)
			news_drop(&news);

		/* One change in incoming/, no draft. */
		incoming_list(&a, &list);
		CHECK(list.count == 1U);
		CHECK(list.count == 1U && list.changes[0].op == MB_OP_SEND);
		CHECK(list.count == 1U && strcmp(list.changes[0].mid, mid) == 0);
		CHECK(list.count == 1U && strcmp(list.changes[0].draft, uuid) == 0);
		CHECK(list.count == 1U && strcmp(list.changes[0].subject, "\xe4\xbb\xb6\xe5\x90\x8d") == 0);
		CHECK(list.count == 1U && strcmp(list.changes[0].receivers, "bob@example.net,carol@example.net,") == 0);
		CHECK(list.count == 1U && list.changes[0].size == length);
		CHECK(list.count == 1U && (list.changes[0].reply[0] != '\0') == (round == 1));
		CHECK(drafts_in(&a) == 0U);

		ml_view_release(view);
		ml_feed_close(feed);
		receiver_stop();
		test_account_close(&a);
	}
	free(view);
}

/*
 * A stop at each step: afterwards the message is in Drafts or on its way,
 * one of the two, once the window runs again and the resident takes it.
 */
static void
test_stops(
	void)
{
	static const int steps[] = { STOP_BEFORE_STORE, STOP_AFTER_STORE, STOP_BEFORE_PUT, STOP_AFTER_PUT, STOP_AFTER_REMOVE };
	struct test_account a;
	struct ml_view *view;
	struct ml_feed *feed;
	struct ml_letter *letter;
	char mail[PATH_MAX];
	char home[16];
	size_t sends;
	size_t drafts;
	size_t round;
	pid_t child;
	int status;
	int waited;

	for (round = 0U; round < sizeof(steps) / sizeof(steps[0]); round++) {
		(void)snprintf(home, sizeof(home), "s3-%zu", round);
		test_home(home, mail, sizeof(mail));
		send_account(&a, mail, "acct-a");
		receiver_start(mail);
		receiver_status_account("acct-a");

		child = fork();
		CHECK(child >= 0);
		if (child == 0) {
			view = calloc(1U, sizeof(*view));
			feed = open_feed(mail);
			view_start(view, "acct-a", "stop");
			/* What the window had kept by itself before Send was pressed. */
			status = __real_mb_draft_store(a.path, &view->writing.draft);
			if (status != 0)
				_exit(2);
			letter = view_letter(view, "acct-a");
			step_at = steps[round];
			(void)ml_feed_send(feed, letter);
			test_sleep(5000);
			_exit(1);
		}
		status = 1;
		waited = (int)waitpid(child, &status, 0);
		CHECK(waited == (int)child && WIFEXITED(status) && WEXITSTATUS(status) == 0);

		/* The window runs again and reads the account; then the resident takes what waits. */
		feed = open_feed(mail);
		ml_feed_show(feed, "acct-a", a.inbox);
		take_for(feed, 1500);
		ml_feed_close(feed);
		queue_take(&a, &sends);
		drafts = drafts_in(&a);
		if (sends + drafts != 1U)
			printf("step %d: sends=%zu drafts=%zu\n", steps[round], sends, drafts);
		CHECK(sends + drafts == 1U);
		CHECK((sends == 1U) == (steps[round] == STOP_AFTER_PUT || steps[round] == STOP_AFTER_REMOVE));

		receiver_stop();
		test_account_close(&a);
	}
}

/*
 * An account that goes: before the draft is stored or between it and the put
 * the message is kept on this computer and not sent; after the put it is on
 * its way; with its directory gone it is kept on this computer.
 */
static void
test_gone(
	void)
{
	static const char *const names[] = { "before", "between", "after", "removed" };
	struct test_account a;
	struct ml_view *view;
	struct ml_feed *feed;
	struct ml_feed_news news;
	struct ml_letter *letter;
	struct send_list list;
	char mail[PATH_MAX];
	char forget[PATH_MAX + 32];
	char moved[PATH_MAX + 32];
	char home[24];
	char subject[32];
	size_t local;
	int round;
	int error;
	int got;

	view = calloc(1U, sizeof(*view));
	CHECK(view != NULL);
	for (round = 0; view != NULL && round < 4; round++) {
		(void)snprintf(home, sizeof(home), "s6%s", names[round]);
		(void)snprintf(subject, sizeof(subject), "gone-%s", names[round]);
		test_home(home, mail, sizeof(mail));
		send_account(&a, mail, "acct-a");
		receiver_start(mail);
		receiver_status_account("acct-a");
		feed = open_feed(mail);
		view_start(view, "acct-a", subject);
		letter = view_letter(view, "acct-a");
		if (letter == NULL)
			break;

		(void)snprintf(forget, sizeof(forget), "%s/forget.json", a.path);
		if (round == 0)
			touch_file(forget);
		if (round == 1)
			(void)snprintf(forget_at_store, sizeof(forget_at_store), "%s", forget);
		if (round == 2)
			(void)snprintf(forget_at_put, sizeof(forget_at_put), "%s", forget);
		if (round == 3) {
			(void)snprintf(moved, sizeof(moved), "%s.moved", a.path);
			error = rename(a.path, moved);
			CHECK(error == 0);
		}

		error = ml_feed_send(feed, letter);
		CHECK(error == 0);
		got = wait_sent(feed, &news, 5000);
		CHECK(got);
		if (got) {
			CHECK(news.local == (round != 2));
			CHECK(news.error == (round == 2 ? 0 : ENOENT));
			news_drop(&news);
		}
		local = local_drafts(subject);
		CHECK(local == (size_t)(round != 2));

		/* Only the one put before the removal is in incoming/. */
		if (round == 3) {
			error = rename(moved, a.path);
			CHECK(error == 0);
		}
		incoming_list(&a, &list);
		CHECK(list.count == (size_t)(round == 2));

		ml_view_release(view);
		ml_feed_close(feed);
		receiver_stop();
		test_account_close(&a);
	}
	free(view);
}

/* Wrong receivers are told and nothing is sent; one written twice is one. */
static void
window_receivers(
	void)
{
	struct test_account a;
	struct send_list list;
	char many[512];
	char one[32];
	int index;

	window_ready_account(&a, "s2");

	/* None, then only commas. */
	window_new();
	window_field("Subject", "who");
	window_action(ML_ACTION_SEND);
	CHECK(window_has("Write whom the message is to."));
	window_field("To", ",,");
	window_action(ML_ACTION_SEND);
	CHECK(window_has("Write whom the message is to."));

	/* Not an address. */
	window_action(ML_ACTION_CANCEL);
	window_new();
	window_field("To", "nobody");
	window_action(ML_ACTION_SEND);
	CHECK(window_has("\"nobody\" is not an address."));

	/* 51 people, 26 in To and 25 in Cc. */
	window_action(ML_ACTION_CANCEL);
	window_new();
	many[0] = '\0';
	for (index = 0; index < 26; index++) {
		(void)snprintf(one, sizeof(one), "p%d@x.io,", index);
		(void)strcat(many, one);
	}
	window_field("To", many);
	many[0] = '\0';
	for (index = 26; index < 51; index++) {
		(void)snprintf(one, sizeof(one), "p%d@x.io,", index);
		(void)strcat(many, one);
	}
	window_field("Cc", many);
	window_action(ML_ACTION_SEND);
	CHECK(window_has("A message can go to at most 50 people."));
	incoming_list(&a, &list);
	CHECK(list.count == 0U);

	/* The same one twice. */
	window_action(ML_ACTION_CANCEL);
	window_new();
	window_field("To", "bob@example.net, BOB@EXAMPLE.NET");
	window_action(ML_ACTION_SEND);
	window_for(800);
	incoming_list(&a, &list);
	CHECK(list.count == 1U);
	CHECK(list.count == 1U && strcmp(list.changes[0].receivers, "bob@example.net,") == 0);
	CHECK(window_has("The message is being sent."));
	window_picture("sent");

	window_close();
	receiver_stop();
	test_account_close(&a);
}

/*
 * A disk full at the put: the writing stays with the reason, and Send again
 * sends it once.  A put that stood but was told as failed: the message is
 * found to be there, so it is on its way, once.
 */
static void
window_failing(
	int step,
	const char *home)
{
	struct test_account a;
	size_t sends;

	window_ready_account(&a, home);
	window_new();
	window_field("To", "bob@example.net");
	window_field("Subject", "again");
	step_at = step;
	step_fired = 0;
	window_action(ML_ACTION_SEND);
	window_for(600);
	window_look();
	if (step == FAIL_PUT) {
		CHECK(window_has("The message could not be sent: the disk is full."));
		CHECK(window_has("Attach..."));
	} else {
		CHECK(window_has("The message is being sent."));
		CHECK(!window_has("Attach..."));
	}
	window_picture(home);

	step_at = 0;
	window_action(ML_ACTION_SEND);
	window_for(800);
	window_look();
	CHECK(!window_has("Attach..."));
	window_close();
	queue_take(&a, &sends);
	CHECK(sends == 1U);
	CHECK(drafts_in(&a) == 0U);
	receiver_stop();
	test_account_close(&a);
}

/* The disk full at the put. */
static void
window_disk_full(
	void)
{
	window_failing(FAIL_PUT, "s4-full");
}

/* The put stood, and only its end failed. */
static void
window_sync_failed(
	void)
{
	window_failing(FAIL_SYNC, "s4-sync");
}

/* Send pressed twice before a frame, and the window closed right after: sent once, no draft. */
static void
window_twice(
	void)
{
	struct test_account a;
	struct kl_window_event input;
	size_t sends;

	window_ready_account(&a, "s5");
	window_new();
	window_field("To", "bob@example.net");
	window_field("Subject", "twice");

	memset(&input, 0, sizeof(input));
	input.kind = KL_WINDOW_ACTION;
	input.code = ML_ACTION_SEND;
	window_input(&input);
	window_input(&input);
	window_close();

	queue_take(&a, &sends);
	CHECK(sends == 1U);
	CHECK(drafts_in(&a) == 0U);
	receiver_stop();
	test_account_close(&a);
}

/* An account of the resident that moves mail, with an inbox and a trash. */
static void
send_account(
	struct test_account *account,
	const char *mail,
	const char *id)
{
	struct ol_queue_ops operations;
	struct mb_folder folders[2];
	struct ol_batch *batch;
	char table[PATH_MAX + 16];
	int error;

	test_account_make(account, mail, id, 0);
	(void)snprintf(table, sizeof(table), "%s/data.db", account->path);
	error = ol_db_open(table, OL_DB_WRITE, &account->db, NULL);
	CHECK(error == 0);
	memset(&operations, 0, sizeof(operations));
	error = ol_queue_open(account->db, account->path, 0U, &operations, NULL, &account->queue);
	CHECK(error == 0);

	test_folder_fill(&folders[0], TEST_INBOX_ID, "Inbox", MB_ROLE_INBOX, account->inbox);
	test_folder_fill(&folders[1], "id-trash", "Trash", MB_ROLE_TRASH, account->other);
	error = ol_batch_new(&batch);
	CHECK(error == 0);
	error = mb_folders_put(account->db, batch, folders, 2U);
	CHECK(error == 0);
	error = mb_can_put(batch, MB_CAN_MOVE);
	CHECK(error == 0);
	error = ol_db_commit(account->db, batch);
	CHECK(error == 0);
	ol_batch_free(batch);
}

/* The drafts of an account. */
static size_t
drafts_in(
	const struct test_account *account)
{
	struct mb_draft *list;
	size_t count;
	size_t damaged;
	int error;

	list = NULL;
	count = 0U;
	damaged = 0U;
	error = mb_drafts_read(account->path, &list, &count, &damaged);
	CHECK(error == 0 && damaged == 0U);
	mb_drafts_free(list, count);
	return count;
}

/* Keeps what a change of incoming/ says. */
static int
incoming_each(
	void *context,
	const struct ol_change *change)
{
	struct send_list *list;
	struct send_seen *seen;
	const struct mj_value *entry;
	struct mj_value *to;
	const char *text;

	list = context;
	if (list->count >= SEND_SEEN_MAX)
		return 0;
	seen = &list->changes[list->count];
	list->count++;
	seen->op = change->op;
	seen->size = change->payload_size;
	(void)snprintf(seen->uuid, sizeof(seen->uuid), "%s", change->uuid);
	if (change->patch == NULL)
		return 0;
	text = ol_json_text(change->patch, "mid");
	(void)snprintf(seen->mid, sizeof(seen->mid), "%s", text != NULL ? text : "");
	text = ol_json_text(change->patch, "subject");
	(void)snprintf(seen->subject, sizeof(seen->subject), "%s", text != NULL ? text : "");
	text = ol_json_text(change->patch, "draft");
	(void)snprintf(seen->draft, sizeof(seen->draft), "%s", text != NULL ? text : "");
	text = ol_json_text(change->patch, "reply");
	(void)snprintf(seen->reply, sizeof(seen->reply), "%s", text != NULL ? text : "");
	to = mj_get(change->patch, "to");
	for (entry = to != NULL ? to->child : NULL; entry != NULL; entry = entry->next) {
		(void)strncat(seen->receivers, entry->text != NULL ? entry->text : "?", sizeof(seen->receivers) - strlen(seen->receivers) - 2U);
		(void)strcat(seen->receivers, ",");
	}
	return 0;
}

/* The changes waiting in incoming/. */
static void
incoming_list(
	const struct test_account *account,
	struct send_list *list)
{
	int error;

	memset(list, 0, sizeof(*list));
	error = ol_incoming_each(account->path, incoming_each, list);
	CHECK(error == 0);
}

/* The resident takes what waits; counts the messages to send it holds. */
static void
queue_take(
	struct test_account *account,
	size_t *sends)
{
	struct ol_pending pending;
	unsigned taken;
	size_t index;
	int error;

	taken = 0U;
	error = ol_queue_take(account->queue, &taken);
	CHECK(error == 0);
	*sends = 0U;
	error = ol_pending_read(account->db, account->path, &pending);
	CHECK(error == 0);
	if (error != 0)
		return;
	for (index = 0U; index < pending.count; index++) {
		if (pending.changes[index].op == MB_OP_SEND)
			(*sends)++;
	}
	ol_pending_clear(&pending);
}

/* Counts the messages of the local folder Drafts that hold a text. */
static size_t
local_drafts(
	const char *part)
{
	char path[PATH_MAX];
	char file[PATH_MAX + 512];
	char bytes[16384];
	const struct dirent *entry;
	DIR *folder;
	FILE *stream;
	size_t got;
	size_t count;

	(void)snprintf(path, sizeof(path), "%s/Documents/Mail/Drafts", getenv("HOME"));
	folder = opendir(path);
	if (folder == NULL)
		return 0U;

	count = 0U;
	for (;;) {
		entry = readdir(folder);
		if (entry == NULL)
			break;
		if (entry->d_name[0] == '.')
			continue;
		(void)snprintf(file, sizeof(file), "%s/%s", path, entry->d_name);
		stream = fopen(file, "r");
		if (stream == NULL)
			continue;
		got = fread(bytes, 1U, sizeof(bytes) - 1U, stream);
		bytes[got] = '\0';
		(void)fclose(stream);
		if (strstr(bytes, part) != NULL)
			count++;
	}
	(void)closedir(folder);
	return count;
}

/* Makes an empty file. */
static void
touch_file(
	const char *path)
{
	FILE *stream;

	stream = fopen(path, "w");
	CHECK(stream != NULL);
	if (stream != NULL)
		(void)fclose(stream);
}

/* A writing of an account to bob, without a window. */
static void
view_start(
	struct ml_view *view,
	const char *id,
	const char *subject)
{
	int error;

	error = ml_view_init(view);
	CHECK(error == 0);
	(void)snprintf(view->online, sizeof(view->online), "%s", id);
	view->composing = 1;
	ml_view_writing_start(view, NULL);
	kl_field_set(&view->to, "bob@example.net");
	kl_field_set(&view->subject, subject);
	kl_text_area_set(&view->body, "words\n");
}

/* The message the window makes of the writing. */
static struct ml_letter *
view_letter(
	struct ml_view *view,
	const char *id)
{
	struct ml_letter *letter;
	char notice[256];
	int error;

	(void)id;
	letter = NULL;
	error = ml_view_letter(view, "me@example.com", 1700000000, &letter, notice, sizeof(notice));
	CHECK(error == 0);
	return letter;
}

/* Takes news until that of a send comes. */
static int
wait_sent(
	struct ml_feed *feed,
	struct ml_feed_news *news,
	long milliseconds)
{
	long long deadline;
	int taken;

	deadline = test_now() + milliseconds;
	for (;;) {
		taken = ml_feed_take(feed, news);
		if (taken && news->kind == ML_FEED_SENT)
			return 1;
		if (taken) {
			news_drop(news);
			continue;
		}
		if (test_now() >= deadline)
			return 0;
		test_sleep(10);
	}
}

/* Frees what a piece of news carries. */
static void
news_drop(
	struct ml_feed_news *news)
{
	ml_shown_free(news->shown);
	free(news->ids);
	mr_body_clear(&news->body);
	ml_kept_free(news->kept);
}

/* Types text into the field with the keyboard, as an input method commits it. */
static void
window_type(
	const char *text)
{
	struct kl_window_event input;
	size_t at;
	size_t length;
	size_t piece;

	/* In pieces an input method commits. */
	length = strlen(text);
	for (at = 0U; at < length; at += piece) {
		memset(&input, 0, sizeof(input));
		input.kind = KL_WINDOW_TEXT_COMMIT;
		(void)snprintf(input.text, sizeof(input.text), "%s", text + at);
		piece = strlen(input.text);
		window_input(&input);
		window_for(50);
	}
	window_for(100);
}

/* Clicks into the field after a label of the writing, and types. */
static void
window_field(
	const char *label,
	const char *text)
{
	window_look();
	window_click(label, 150);
	window_for(100);
	window_type(text);
}

/* Carries out an action of the menu. */
static void
window_action(
	unsigned action)
{
	struct kl_window_event input;

	memset(&input, 0, sizeof(input));
	input.kind = KL_WINDOW_ACTION;
	input.code = action;
	window_input(&input);
	window_for(400);
	window_look();
}

/* Opens a new message. */
static void
window_new(
	void)
{
	window_action(ML_ACTION_NEW);
	CHECK(window_has("Attach..."));
}

/* A window showing one account of the resident, which the resident says is idle. */
static void
window_ready_account(
	struct test_account *account,
	const char *home)
{
	static char mail[PATH_MAX];

	test_home(home, mail, sizeof(mail));
	send_account(account, mail, "acct-a");
	test_put(account, account->inbox, "Hello", 1000);
	receiver_start(mail);
	receiver_status_account("acct-a");
	window_status("", "idle", 1700000000, -1, 0);
	window_open();
	window_for(1500);
}
