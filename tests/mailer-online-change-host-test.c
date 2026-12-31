/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of what Mail's window does with a message of an account the
 * resident keeps (mailer/feed.c, main.c, view.c): marked read when opened,
 * archived, deleted, deleted for good from the trash, and the changes the
 * service refused.
 *
 * The harness is that of the feed's test (mailer-feed-host-test.c), taken in
 * whole: the test plays the resident, and the whole window is run with a fake
 * application.  What the window saves is read back from the account's
 * incoming/, and every expected value is worked out from what the user did.
 */

#define main feed_test_main
#include "tests/mailer-feed-host-test.c"
#undef main

#include "userland/desktop/libonline/json.h"

/* The most waiting changes read back from incoming/. */
#define CHANGE_SEEN_MAX		256U

/* One waiting change read back. */
struct change_saw {
	unsigned op;
	char object[MB_KEY_ROOM];
	char patch[128];
};

/* What incoming/ holds, in the order the changes were put. */
static struct change_saw saw[CHANGE_SEEN_MAX];
static size_t saw_count;

static void change_account(struct test_account *account, const char *mail, const char *id, unsigned can, int archive, long unread);
static size_t change_incoming(const struct test_account *account);
static int change_each(void *context, const struct ol_change *change);
static int change_is(size_t index, unsigned op, const char *key, const char *patch);
static struct ml_shown *change_shown(struct ml_feed *feed, const char *id, long milliseconds);
static const struct ml_message *change_listed(const struct ml_shown *shown, const char *key);
static int change_failed(struct ml_feed *feed, int *error, long milliseconds);
static void change_move_patch(char *patch, size_t room, const char *from, const char *to);
static void change_action(unsigned action);
static void change_open(const char *subject);
static void test_saved(void);
static void test_many(void);
static void test_closed(void);
static void test_unsaved(void);
static void window_change(void);
static void window_trash(void);
static void window_refused(void);

/* Runs every part and tells how many checks failed. */
int
main(
	int argc,
	char **argv)
{
	if (argc != 4) {
		printf("mailer-online-change: FAIL (usage)\n");
		return 2;
	}
	test_font_path = argv[1];
	test_fallback_path = argv[2];
	test_picture_path = argv[3];

	test_saved();
	test_many();
	test_closed();
	test_unsaved();
	test_window(window_change);
	test_window(window_trash);
	test_window(window_refused);

	/* Reports the failures. */
	if (failures != 0) {
		printf("mailer-online-change: FAIL (%d)\n", failures);
		return 1;
	}

	/* Succeeded: every check held. */
	printf("mailer-online-change: PASS\n");
	return 0;
}

/*
 * Makes an account with an inbox the service says has unread messages, a
 * trash and, when asked, an archive (the fields sent and other of
 * test_account hold the archive and the trash).
 */
static void
change_account(
	struct test_account *account,
	const char *mail,
	const char *id,
	unsigned can,
	int archive,
	long unread)
{
	struct ol_queue_ops operations;
	struct mb_folder folders[3];
	struct ol_batch *batch;
	char table[PATH_MAX + 16];
	size_t count;
	int error;

	test_account_make(account, mail, id, 0);
	(void)snprintf(table, sizeof(table), "%s/data.db", account->path);
	error = ol_db_open(table, OL_DB_WRITE, &account->db, NULL);
	CHECK(error == 0);
	memset(&operations, 0, sizeof(operations));
	error = ol_queue_open(account->db, account->path, 0U, &operations, NULL, &account->queue);
	CHECK(error == 0);

	test_folder_fill(&folders[0], TEST_INBOX_ID, "Inbox", MB_ROLE_INBOX, account->inbox);
	folders[0].unread = unread;
	test_folder_fill(&folders[1], "id-trash", "Trash", MB_ROLE_TRASH, account->other);
	count = 2U;
	if (archive) {
		test_folder_fill(&folders[2], "id-archive", "Archive", MB_ROLE_ARCHIVE, account->sent);
		count = 3U;
	}
	error = ol_batch_new(&batch);
	CHECK(error == 0);
	error = mb_folders_put(account->db, batch, folders, count);
	CHECK(error == 0);
	error = mb_can_put(batch, can);
	CHECK(error == 0);
	error = ol_db_commit(account->db, batch);
	CHECK(error == 0);
	ol_batch_free(batch);
}

/* Reads what incoming/ of an account holds; gives how many. */
static size_t
change_incoming(
	const struct test_account *account)
{
	int error;

	saw_count = 0U;
	error = ol_incoming_each(account->path, change_each, NULL);
	CHECK(error == 0);
	return saw_count;
}

/* Keeps one change of incoming/. */
static int
change_each(
	void *context,
	const struct ol_change *change)
{
	struct change_saw *one;
	char *text;
	size_t length;
	int error;

	(void)context;
	if (saw_count == CHANGE_SEEN_MAX)
		return 0;
	one = &saw[saw_count++];
	memset(one, 0, sizeof(*one));
	one->op = change->op;
	(void)snprintf(one->object, sizeof(one->object), "%s", change->object);
	text = NULL;
	error = ol_json_write(change->patch, &text, &length);
	CHECK(error == 0);
	if (error == 0)
		test_compact(one->patch, sizeof(one->patch), text, length);
	free(text);
	return 0;
}

/* Whether the change at index is that of the message with that patch. */
static int
change_is(
	size_t index,
	unsigned op,
	const char *key,
	const char *patch)
{
	if (index >= saw_count)
		return 0;
	if (saw[index].op != op || strcmp(saw[index].object, key) != 0)
		return 0;
	return strcmp(saw[index].patch, patch) == 0;
}

/* Waits for the next form of an account; the caller frees it. */
static struct ml_shown *
change_shown(
	struct ml_feed *feed,
	const char *id,
	long milliseconds)
{
	struct ml_feed_news news;
	long long end;
	int taken;

	end = test_now() + milliseconds;
	for (;;) {
		taken = ml_feed_take(feed, &news);
		if (taken && news.kind == ML_FEED_SHOWN && strcmp(news.shown->id, id) == 0)
			return news.shown;
		if (taken) {
			ml_shown_free(news.shown);
			free(news.ids);
			mr_body_clear(&news.body);
			continue;
		}
		if (test_now() >= end)
			return NULL;
		test_sleep(5);
	}
}

/* The message of a key in a form, or NULL. */
static const struct ml_message *
change_listed(
	const struct ml_shown *shown,
	const char *key)
{
	size_t index;

	for (index = 0; index < shown->message_count; index++) {
		if (strcmp(shown->messages[index].key, key) == 0)
			return &shown->messages[index];
	}
	return NULL;
}

/* Waits for news that a change could not be saved. */
static int
change_failed(
	struct ml_feed *feed,
	int *error,
	long milliseconds)
{
	struct ml_feed_news news;
	long long end;
	int taken;

	end = test_now() + milliseconds;
	for (;;) {
		taken = ml_feed_take(feed, &news);
		if (taken && news.kind == ML_FEED_FAILED) {
			*error = news.error;
			return 1;
		}
		if (taken) {
			ml_shown_free(news.shown);
			free(news.ids);
			mr_body_clear(&news.body);
			continue;
		}
		if (test_now() >= end)
			return 0;
		test_sleep(5);
	}
}

/* The patch of a move as the window writes it. */
static void
change_move_patch(
	char *patch,
	size_t room,
	const char *from,
	const char *to)
{
	(void)snprintf(patch, room, "{\"v\":1,\"from\":\"%s\",\"to\":\"%s\"}", from, to);
}

/* Gives the window an action of its menu, and lets it run. */
static void
change_action(
	unsigned action)
{
	struct kl_window_event input;

	memset(&input, 0, sizeof(input));
	input.kind = KL_WINDOW_ACTION;
	input.code = action;
	window_input(&input);
	window_for(500);
	window_look();
}

/* Opens the message whose row shows the subject. */
static void
change_open(
	const char *subject)
{
	window_look();
	window_click(subject, 5);
	window_for(400);
	window_look();
}

/*
 * Each kind of change becomes one file of incoming/ with its patch, the
 * resident is told once, and the next form shows it done.
 */
static void
test_saved(
	void)
{
	struct test_account a;
	struct ml_feed *feed;
	struct ml_shown *shown;
	const struct ml_message *listed;
	char mail[PATH_MAX];
	char k1[MB_KEY_ROOM];
	char k2[MB_KEY_ROOM];
	char k3[MB_KEY_ROOM];
	char patch[128];
	size_t count;
	int asked;
	int error;

	test_home("c1", mail, sizeof(mail));
	change_account(&a, mail, "acct-a", MB_CAN_MOVE | MB_CAN_REMOVE, 1, 3);
	test_put(&a, a.inbox, "M1", 1000);
	test_put(&a, a.inbox, "M2", 2000);
	test_put(&a, a.inbox, "M3", 3000);
	test_key(a.inbox, "M1", k1);
	test_key(a.inbox, "M2", k2);
	test_key(a.inbox, "M3", k3);
	receiver_start(mail);
	receiver_status_account("acct-a");
	got_count = 0;
	feed = open_feed(mail);
	ml_feed_show(feed, "acct-a", a.inbox);
	shown = change_shown(feed, "acct-a", 2000);
	CHECK(shown != NULL && shown->message_count == 3U);
	CHECK(shown != NULL && shown->allowed == (ML_ALLOW_CHANGE | ML_ALLOW_SEND));
	ml_shown_free(shown);
	take_for(feed, 300);

	error = ml_feed_change(feed, ML_CHANGE_SEEN, "acct-a", k1, NULL, NULL);
	CHECK(error == 0);
	error = ml_feed_change(feed, ML_CHANGE_MOVE, "acct-a", k2, a.inbox, a.sent);
	CHECK(error == 0);
	error = ml_feed_change(feed, ML_CHANGE_REMOVE, "acct-a", k3, NULL, NULL);
	CHECK(error == 0);
	shown = change_shown(feed, "acct-a", 2000);
	CHECK(shown != NULL);

	/* Read, moved and gone: only the first is left, with no unread mark. */
	CHECK(shown != NULL && shown->message_count == 1U);
	if (shown != NULL) {
		listed = change_listed(shown, k1);
		CHECK(listed != NULL && (listed->flags & ML_UNREAD) == 0U);
	}
	ml_shown_free(shown);

	/* The files, in the order asked. */
	count = change_incoming(&a);
	CHECK(count == 3U);
	CHECK(change_is(0U, MB_OP_READ, k1, "{\"v\":1,\"read\":1}"));
	change_move_patch(patch, sizeof(patch), a.inbox, a.sent);
	CHECK(change_is(1U, MB_OP_MOVE, k2, patch));
	CHECK(change_is(2U, MB_OP_REMOVE, k3, "{\"v\":1}"));
	asked = wait_asked(OL_OP_TAKE, "\"account\":\"acct-a\"", 1U, 1000);
	CHECK(asked);

	/* The archive shows the one moved there. */
	ml_feed_show(feed, "acct-a", a.sent);
	shown = change_shown(feed, "acct-a", 2000);
	CHECK(shown != NULL && shown->message_count == 1U && change_listed(shown, k2) != NULL);
	ml_shown_free(shown);

	ml_feed_close(feed);
	receiver_stop();
	test_account_close(&a);
}

/*
 * A hundred moves asked one after another, with forms taken in between: none
 * taken after a move was asked lists that message, and all hundred files are
 * in their order.
 */
static void
test_many(
	void)
{
	struct test_account a;
	struct ml_feed *feed;
	struct ml_shown *shown;
	struct ml_feed_news news;
	char mail[PATH_MAX];
	static char keys[100][MB_KEY_ROOM];
	char name[16];
	long long end;
	size_t count;
	size_t index;
	size_t asked;
	unsigned returned;
	int taken;
	int error;
	int all;

	test_home("c2", mail, sizeof(mail));
	change_account(&a, mail, "acct-a", MB_CAN_MOVE, 1, 100);
	for (index = 0; index < 100U; index++) {
		(void)snprintf(name, sizeof(name), "N%zu", index);
		test_put(&a, a.inbox, name, (int64_t)(1000 + index));
		test_key(a.inbox, name, keys[index]);
	}
	receiver_start(mail);
	receiver_status_account("acct-a");
	feed = open_feed(mail);
	ml_feed_show(feed, "acct-a", a.inbox);
	shown = change_shown(feed, "acct-a", 3000);
	CHECK(shown != NULL && shown->message_count == 100U);
	ml_shown_free(shown);
	take_for(feed, 300);

	/* Each move, then whatever came; a form naming one asked before it is wrong. */
	returned = 0U;
	for (asked = 0U; asked < 100U; asked++) {
		error = ml_feed_change(feed, ML_CHANGE_MOVE, "acct-a", keys[asked], a.inbox, a.sent);
		CHECK(error == 0);
		if (asked % 3U == 0U)
			test_sleep(2);
		for (;;) {
			taken = ml_feed_take(feed, &news);
			if (!taken)
				break;
			if (news.kind == ML_FEED_SHOWN) {
				for (index = 0; index <= asked; index++) {
					if (change_listed(news.shown, keys[index]) != NULL)
						returned++;
				}
				ml_shown_free(news.shown);
			}
			free(news.ids);
			mr_body_clear(&news.body);
		}
	}

	/* The last form has none left. */
	all = 0;
	end = test_now() + 5000;
	while (!all && test_now() < end) {
		shown = change_shown(feed, "acct-a", 100);
		if (shown == NULL)
			continue;
		for (index = 0; index < 100U; index++) {
			if (change_listed(shown, keys[index]) != NULL)
				returned++;
		}
		all = shown->message_count == 0U;
		ml_shown_free(shown);
	}
	CHECK(all);
	CHECK(returned == 0U);

	count = change_incoming(&a);
	CHECK(count == 100U);
	for (index = 0; index < count && index < 100U; index++)
		CHECK(strcmp(saw[index].object, keys[index]) == 0);

	ml_feed_close(feed);
	receiver_stop();
	test_account_close(&a);
}

/*
 * The changes still queued when the feed closes are saved before it ends; a
 * process killed at any point leaves each change either saved or not, and the
 * message always shows somewhere.
 */
static void
test_closed(
	void)
{
	struct test_account a;
	struct ml_feed *feed;
	struct mr_reader *reader;
	struct mr_view *view;
	struct ol_card card;
	char mail[PATH_MAX];
	static char keys[20][MB_KEY_ROOM];
	char name[16];
	char key[MB_KEY_ROOM];
	size_t count;
	size_t index;
	size_t inbox;
	size_t archive;
	pid_t child;
	pid_t waited;
	long wait;
	int status;
	int error;

	test_home("c3", mail, sizeof(mail));
	change_account(&a, mail, "acct-a", MB_CAN_MOVE, 1, 20);
	for (index = 0; index < 20U; index++) {
		(void)snprintf(name, sizeof(name), "C%zu", index);
		test_put(&a, a.inbox, name, (int64_t)(1000 + index));
		test_key(a.inbox, name, keys[index]);
	}
	feed = open_feed(mail);
	for (index = 0; index < 20U; index++) {
		error = ml_feed_change(feed, ML_CHANGE_SEEN, "acct-a", keys[index], NULL, NULL);
		CHECK(error == 0);
	}
	ml_feed_close(feed);
	count = change_incoming(&a);
	CHECK(count == 20U);
	test_account_close(&a);

	/* Killed a little after asking, at several points. */
	for (wait = 0; wait < 4; wait++) {
		(void)snprintf(name, sizeof(name), "c3k%ld", wait);
		test_home(name, mail, sizeof(mail));
		change_account(&a, mail, "acct-a", MB_CAN_MOVE, 1, 1);
		test_put(&a, a.inbox, "K", 1000);
		test_key(a.inbox, "K", key);
		(void)fflush(stdout);
		child = fork();
		CHECK(child >= 0);
		if (child == 0) {
			feed = open_feed(mail);
			(void)ml_feed_change(feed, ML_CHANGE_MOVE, "acct-a", key, a.inbox, a.sent);
			test_sleep(wait);
			(void)kill(getpid(), SIGKILL);
			_exit(1);
		}
		status = 0;
		waited = waitpid(child, &status, 0);
		CHECK(waited == child);
		count = change_incoming(&a);
		CHECK(count <= 1U);

		/* In the inbox or the archive, never nowhere. */
		memset(&card, 0, sizeof(card));
		(void)snprintf(card.id, sizeof(card.id), "%s", "acct-a");
		reader = NULL;
		error = mr_reader_open(a.path, &card, &reader);
		CHECK(error == 0);
		view = NULL;
		error = mr_reader_read(reader, a.inbox, &view);
		CHECK(error == 0 && view != NULL);
		inbox = view != NULL ? view->count : 0U;
		mr_view_free(view);
		view = NULL;
		error = mr_reader_read(reader, a.sent, &view);
		CHECK(error == 0 && view != NULL);
		archive = view != NULL ? view->count : 0U;
		mr_view_free(view);
		mr_reader_close(reader);
		CHECK(inbox + archive == 1U);
		CHECK(archive == count);
		test_account_close(&a);
	}
}

/*
 * A change that cannot be saved comes back as news, and the account is given
 * again as it is.
 */
static void
test_unsaved(
	void)
{
	struct test_account a;
	struct ml_feed *feed;
	struct ml_shown *shown;
	char mail[PATH_MAX];
	char incoming[PATH_MAX + 16];
	char k1[MB_KEY_ROOM];
	size_t count;
	int failed;
	int error;
	int changed;
	int why;

	test_home("c4", mail, sizeof(mail));
	change_account(&a, mail, "acct-a", MB_CAN_MOVE, 1, 1);
	test_put(&a, a.inbox, "M1", 1000);
	test_key(a.inbox, "M1", k1);
	(void)snprintf(incoming, sizeof(incoming), "%s/incoming", a.path);
	changed = mkdir(incoming, 0700);
	CHECK(changed == 0 || errno == EEXIST);
	feed = open_feed(mail);
	ml_feed_show(feed, "acct-a", a.inbox);
	shown = change_shown(feed, "acct-a", 2000);
	CHECK(shown != NULL && shown->message_count == 1U);
	ml_shown_free(shown);
	take_for(feed, 300);

	/* incoming/ cannot be written. */
	changed = chmod(incoming, 0500);
	CHECK(changed == 0);
	error = ml_feed_change(feed, ML_CHANGE_MOVE, "acct-a", k1, a.inbox, a.sent);
	CHECK(error == 0);
	why = 0;
	failed = change_failed(feed, &why, 2000);
	CHECK(failed && why == EACCES);
	shown = change_shown(feed, "acct-a", 2000);
	CHECK(shown != NULL && shown->message_count == 1U);
	ml_shown_free(shown);
	changed = chmod(incoming, 0700);
	CHECK(changed == 0);
	count = change_incoming(&a);
	CHECK(count == 0U);

	/* The account's directory is not there. */
	error = ml_feed_change(feed, ML_CHANGE_SEEN, "acct-gone", k1, NULL, NULL);
	CHECK(error == 0);
	why = 0;
	failed = change_failed(feed, &why, 2000);
	CHECK(failed && why == ENOENT);

	ml_feed_close(feed);
	test_account_close(&a);
}

/*
 * In the window: opening marks read, Archive and Delete take the message away
 * at once, each leaving its change.
 */
static void
window_change(
	void)
{
	struct test_account a;
	char mail[PATH_MAX];
	char k1[MB_KEY_ROOM];
	char k2[MB_KEY_ROOM];
	char patch[128];
	size_t count;
	char incoming[PATH_MAX + 16];
	int changed;

	test_home("c5", mail, sizeof(mail));
	change_account(&a, mail, "acct-a", MB_CAN_MOVE | MB_CAN_REMOVE, 1, 3);
	test_put(&a, a.inbox, "Alpha", 1000);
	test_put(&a, a.inbox, "Bravo", 2000);
	test_put(&a, a.inbox, "Charlie", 3000);
	test_key(a.inbox, "Alpha", k1);
	test_key(a.inbox, "Bravo", k2);
	receiver_start(mail);
	receiver_status_account("acct-a");
	window_status("", "idle", 1700000000, -1, 0);
	window_open();
	window_for(1500);
	window_look();
	CHECK(window_has("Microsoft 365 \xc2\xb7 3 messages, 3 unread"));

	change_open("Bravo");
	CHECK(window_has("Microsoft 365 \xc2\xb7 3 messages, 2 unread"));
	count = change_incoming(&a);
	CHECK(count == 1U && change_is(0U, MB_OP_READ, k2, "{\"v\":1,\"read\":1}"));
	window_picture("read");

	change_action(ML_ACTION_ARCHIVE);
	CHECK(window_has("Microsoft 365 \xc2\xb7 2 messages, 2 unread"));
	CHECK(!window_has("Bravo"));
	CHECK(window_has("No message selected"));
	count = change_incoming(&a);
	change_move_patch(patch, sizeof(patch), a.inbox, a.sent);
	CHECK(count == 2U && change_is(1U, MB_OP_MOVE, k2, patch));
	window_picture("archived");

	change_open("Alpha");
	change_action(ML_ACTION_DELETE);
	CHECK(window_has("Microsoft 365 \xc2\xb7 1 messages, 1 unread"));
	CHECK(!window_has("Alpha"));
	count = change_incoming(&a);
	change_move_patch(patch, sizeof(patch), a.inbox, a.other);
	CHECK(count == 4U && change_is(3U, MB_OP_MOVE, k1, patch));

	/* A change that cannot be saved: told, and the message is back as it was. */
	(void)snprintf(incoming, sizeof(incoming), "%s/incoming", a.path);
	changed = chmod(incoming, 0500);
	CHECK(changed == 0);
	change_open("Charlie");
	CHECK(window_has("The change could not be saved."));
	CHECK(window_has("Microsoft 365 \xc2\xb7 1 messages, 1 unread"));
	window_picture("unsaved");
	changed = chmod(incoming, 0700);
	CHECK(changed == 0);

	window_close();
	receiver_stop();
	test_account_close(&a);
}

/*
 * In the trash, Delete asks; the message asked about goes even when new mail
 * arrived meanwhile, and Cancel changes nothing.
 */
static void
window_trash(
	void)
{
	struct test_account a;
	char mail[PATH_MAX];
	char k1[MB_KEY_ROOM];
	size_t count;

	test_home("c6", mail, sizeof(mail));
	change_account(&a, mail, "acct-a", MB_CAN_MOVE | MB_CAN_REMOVE, 1, 0);
	test_put(&a, a.other, "Older", 1000);
	test_put(&a, a.other, "Newer", 2000);
	test_key(a.other, "Older", k1);
	receiver_start(mail);
	receiver_status_account("acct-a");
	window_status("", "idle", 1700000000, -1, 0);
	window_open();
	window_for(1500);
	change_open("Trash");
	window_for(800);
	change_open("Older");
	count = change_incoming(&a);
	CHECK(count == 1U);

	change_action(ML_ACTION_DELETE);
	CHECK(window_has("Delete this message for good?"));
	CHECK(window_has("It cannot be brought back."));
	test_put(&a, a.other, "Newest", 3000);
	receiver_notify("acct-a");
	window_for(800);
	window_look();
	CHECK(window_has("Newest"));
	window_picture("ask-delete");
	window_click("Delete", 5);
	window_for(800);
	window_look();
	CHECK(!window_has("Older"));
	CHECK(window_has("Newer"));
	CHECK(window_has("Newest"));
	count = change_incoming(&a);
	CHECK(count == 2U && change_is(1U, MB_OP_REMOVE, k1, "{\"v\":1}"));

	/* Cancel: nothing. */
	change_open("Newer");
	change_action(ML_ACTION_DELETE);
	window_click("Cancel", 5);
	window_for(500);
	window_look();
	CHECK(window_has("Newer"));
	count = change_incoming(&a);
	CHECK(count == 3U);
	CHECK(count == 3U && saw[2].op == MB_OP_READ);

	window_close();
	receiver_stop();
	test_account_close(&a);
}

/*
 * Without an Archive folder and without removal for good, a notice says so.
 * Refused changes are told on the status line; OK discards them and leaves a
 * refused send.  The reads of the two messages opened are changes too.
 */
static void
window_refused(
	void)
{
	struct test_account a;
	struct mb_letter letter;
	struct ol_change change;
	struct ol_pending pending;
	static const char *const receivers[] = { "friend@example.com" };
	char mail[PATH_MAX];
	char k1[MB_KEY_ROOM];
	char k2[MB_KEY_ROOM];
	char uuid[37];
	char part[32];
	unsigned taken;
	size_t index;
	size_t discards;
	int asked;
	int error;

	test_home("c7", mail, sizeof(mail));
	change_account(&a, mail, "acct-a", MB_CAN_MOVE, 0, 2);
	test_put(&a, a.inbox, "One", 1000);
	test_put(&a, a.inbox, "Two", 2000);
	test_put(&a, a.other, "Binned", 1000);
	test_key(a.inbox, "One", k1);
	test_key(a.inbox, "Two", k2);
	receiver_start(mail);
	receiver_status_account("acct-a");
	window_status("", "idle", 1700000000, -1, 0);
	window_open();
	window_for(1500);

	change_open("One");
	change_action(ML_ACTION_ARCHIVE);
	CHECK(window_has("This account has no Archive folder."));
	CHECK(window_has("One"));
	change_open("Trash");
	window_for(800);
	change_open("Binned");
	change_action(ML_ACTION_DELETE);
	CHECK(window_has("This account cannot delete messages for good."));
	CHECK(!window_has("Delete this message for good?"));
	change_open("Inbox");
	window_for(800);

	/* Two moves and a send more, and the service refuses all five. */
	for (index = 0; index < 2U; index++) {
		error = mb_change_move(index == 0U ? k1 : k2, a.inbox, a.other, &change);
		CHECK(error == 0);
		uuid[0] = '\0';
		error = ol_incoming_put(a.path, &change, -1, uuid);
		CHECK(error == 0);
		ol_change_clear(&change);
	}
	memset(&letter, 0, sizeof(letter));
	letter.message_id = "<m@example.com>";
	letter.from = "me@example.com";
	letter.to = receivers;
	letter.to_count = 1U;
	letter.subject = "Hello";
	error = mb_change_send(&letter, &change);
	CHECK(error == 0);
	uuid[0] = '\0';
	error = ol_incoming_put(a.path, &change, -1, uuid);
	CHECK(error == 0);
	ol_change_clear(&change);
	taken = 0U;
	error = ol_queue_take(a.queue, &taken);
	CHECK(error == 0);
	error = ol_queue_hold(a.queue, "account");
	CHECK(error == 0);
	receiver_notify("acct-a");
	window_for(1200);
	window_look();
	CHECK(window_has("1 message could not be sent"));
	window_picture("refused-line");

	/* The line of the messages not sent comes first; pressed, it asks about the changes. */
	window_click("1 message could not be sent", 5);
	window_for(400);
	window_look();
	CHECK(window_has("4 changes could not be made"));
	CHECK(window_has("The mail is shown as the server has it."));
	window_picture("refused-ask");
	window_click("OK", 5);
	window_for(800);

	/* Each change but the send is discarded by its number; the send is not. */
	error = ol_pending_read(a.db, a.path, &pending);
	CHECK(error == 0);
	CHECK(pending.count == 5U);
	discards = 0U;
	for (index = 0; index < pending.count; index++) {
		(void)snprintf(part, sizeof(part), "\"seq\":%llu}", (unsigned long long)pending.changes[index].seq);
		if (pending.changes[index].op == MB_OP_SEND) {
			CHECK(receiver_count(OL_OP_DISCARD, part) == 0U);
			continue;
		}
		asked = wait_asked(OL_OP_DISCARD, part, 1U, 2000);
		CHECK(asked);
		discards++;
	}
	ol_pending_clear(&pending);
	CHECK(discards == 4U);
	CHECK(receiver_count(OL_OP_DISCARD, "\"account\":\"acct-a\"") == 4U);

	window_close();
	receiver_stop();
	test_account_close(&a);
}
