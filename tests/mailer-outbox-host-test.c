/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the Outbox of Mail's window for an account the resident keeps
 * (mailer/account-read.c, shown.c, outbox.c, feed.c, view.c, main.c): what
 * the messages still to be sent are shown as, and what the user can do with
 * them, so that no message is lost and none is sent twice.
 *
 * The harness is that of the feed's test (mailer-feed-host-test.c), taken in
 * whole.  The resident's part is played with its queue and the rules of
 * sending (mailsync/send.c) over a service made up here, which counts every
 * message it takes.  Every expected value is worked out from what the user
 * did and what the service did.
 */

#define ml_compose_with feed_compose_unused
#define main feed_test_main
#include "tests/mailer-feed-host-test.c"
#undef main
#undef ml_compose_with

#include "userland/desktop/libonline/json.h"
#include "userland/desktop/libonline/words.h"
#include "userland/desktop/mailsync/send.h"
#include "userland/desktop/mailer/account-read.h"
#include "userland/desktop/mailer/mailer.h"

#include <fcntl.h>

/* The most requests the service remembers. */
#define RESIDENT_TAKEN_MAX	32U

/* One resident over one account of the test. */
struct resident {
	struct test_account *account;
	struct mail_sending sending;
	struct mail_sender sender;
	char taken[RESIDENT_TAKEN_MAX][37];	/* the messages the service took, once a request */
	size_t taken_count;
	int now_answer;
};

/* The words of one message to send and where it stands, as expected. */
struct expected {
	const char *subject;
	unsigned state;
	const char *preview;
};

static void resident_open(struct resident *resident, struct test_account *account);
static void resident_put(struct resident *resident, const char *subject, int64_t added, char uuid[37]);
static void resident_take(struct resident *resident);
static void resident_run(struct resident *resident);
static uint64_t resident_seq(const struct resident *resident, const char *uuid);
static size_t resident_taken(const struct resident *resident, const char *uuid);
static void resident_accept(struct resident *resident, const char *uuid);
static unsigned resident_how(void *context, const struct ol_change *change);
static void resident_send(void *context, struct ol_change *change, const void *item, size_t length, struct ol_settle *settle, struct ol_outcome *outcome);
static unsigned resident_probe(void *context, struct ol_change *change, struct ol_settle *settle, struct ol_outcome *outcome);
static void resident_now(void *context, const struct ol_change *change, struct ol_settle *settle, struct ol_outcome *outcome);
static int resident_same(void *context, const struct ol_change *change, const struct ol_settle *settle);
static unsigned resident_conflict(void *context, struct ol_change *change, struct ol_settle *settle, struct ol_outcome *outcome);
static const char *change_subject(const struct ol_change *change);
static int subject_starts(const struct ol_change *change, const char *start);
static unsigned service_deliver(void *context, struct mail_sending *sending, const struct ol_change *change, const char *payload, const struct mail_stage *stage, struct ol_outcome *outcome);
static unsigned service_arrived(void *context, const struct ol_change *change, const struct mail_stage *stage, struct ol_outcome *outcome);
static void service_copy(void *context, const struct ol_change *change, const char *payload, struct ol_outcome *outcome);
static void outbox_card(const struct test_account *account, struct ol_card *card);
static void test_words_said(void);
static void test_row_words(void);
static void test_outbox_read(void);
static void test_outbox_at_work(void);
static void window_outbox_goes(void);

/* The queue of the resident, as mailsync drives a send. */
static const struct ol_queue_ops resident_operations = {
	resident_how, resident_send, resident_probe, resident_now, resident_same, resident_conflict, NULL, NULL
};

/* Gives an account's queue the operations of a resident that sends. */
static void
resident_open(
	struct resident *resident,
	struct test_account *account)
{
	int error;

	memset(resident, 0, sizeof(*resident));
	resident->account = account;
	ol_queue_close(account->queue);
	account->queue = NULL;
	error = ol_queue_open(account->db, account->path, 0U, &resident_operations, resident, &account->queue);
	CHECK(error == 0);

	resident->sender.deliver = service_deliver;
	resident->sender.arrived = service_arrived;
	resident->sender.copy = service_copy;
	resident->sending.db = account->db;
	resident->sending.directory = account->path;
	resident->sending.sender = &resident->sender;
	resident->sending.context = resident;
}

/* Puts a message to send into incoming/, as Mail's window does. */
static void
resident_put(
	struct resident *resident,
	const char *subject,
	int64_t added,
	char uuid[37])
{
	static const char *const receivers[] = { "friend@example.com" };
	struct ml_account_config config;
	struct mb_letter letter;
	struct ol_change change;
	char path[PATH_MAX + 32];
	char text[96];
	char *raw;
	size_t length;
	ssize_t wrote;
	FILE *file;
	int descriptor;
	int error;

	/* The message itself. */
	memset(&config, 0, sizeof(config));
	(void)snprintf(config.name, sizeof(config.name), "Me");
	(void)snprintf(config.address, sizeof(config.address), "me@example.com");
	(void)snprintf(text, sizeof(text), "Text of %s", subject);
	raw = NULL;
	length = 0;
	error = ml_compose(&config, "friend@example.com", "", subject, text, NULL, 1700000000, &raw, &length);
	CHECK(error == 0);

	/* The change. */
	memset(&letter, 0, sizeof(letter));
	letter.message_id = "<m@example.com>";
	letter.from = "me@example.com";
	letter.to = receivers;
	letter.to_count = 1;
	letter.subject = subject;
	error = mb_change_send(&letter, &change);
	CHECK(error == 0);
	change.added = added;
	change.payload_size = length;

	/* The message's file, then both into incoming/. */
	(void)snprintf(path, sizeof(path), "%s/letter", resident->account->path);
	file = fopen(path, "w");
	CHECK(file != NULL);
	wrote = (ssize_t)fwrite(raw, 1, length, file);
	CHECK(wrote == (ssize_t)length);
	(void)fclose(file);
	free(raw);
	descriptor = open(path, O_RDONLY);
	CHECK(descriptor >= 0);
	uuid[0] = '\0';
	error = ol_incoming_put(resident->account->path, &change, descriptor, uuid);
	CHECK(error == 0);
	(void)close(descriptor);
	ol_change_clear(&change);
}

/* Takes what waits in incoming/. */
static void
resident_take(
	struct resident *resident)
{
	unsigned taken;
	int error;

	taken = 0U;
	error = ol_queue_take(resident->account->queue, &taken);
	CHECK(error == 0);
}

/* Runs the queue once, as a resident that can speak again. */
static void
resident_run(
	struct resident *resident)
{
	int64_t next;
	int again;
	int error;

	ol_queue_wake(resident->account->queue);
	next = 0;
	again = 0;
	error = ol_queue_run(resident->account->queue, NULL, &next, &again);
	CHECK(error == 0);
}

/* The queue's number of a message, or 0. */
static uint64_t
resident_seq(
	const struct resident *resident,
	const char *uuid)
{
	struct ol_pending pending;
	uint64_t seq;
	size_t at;
	int error;

	error = ol_pending_read(resident->account->db, resident->account->path, &pending);
	CHECK(error == 0);
	seq = 0;
	for (at = 0; at < pending.count; at++) {
		if (strcmp(pending.changes[at].uuid, uuid) == 0)
			seq = pending.changes[at].seq;
	}
	ol_pending_clear(&pending);
	return seq;
}

/* How often the service took a message. */
static size_t
resident_taken(
	const struct resident *resident,
	const char *uuid)
{
	size_t at;
	size_t times;

	times = 0;
	for (at = 0; at < resident->taken_count; at++) {
		if (strcmp(resident->taken[at], uuid) == 0)
			times++;
	}
	return times;
}

/* The service takes a message. */
static void
resident_accept(
	struct resident *resident,
	const char *uuid)
{
	CHECK(resident->taken_count < RESIDENT_TAKEN_MAX);
	if (resident->taken_count < RESIDENT_TAKEN_MAX) {
		(void)snprintf(resident->taken[resident->taken_count], 37U, "%s", uuid);
		resident->taken_count++;
	}
}

static unsigned
resident_how(
	void *context,
	const struct ol_change *change)
{
	(void)context;
	(void)change;
	return OL_HOW_PROBE;
}

static void
resident_send(
	void *context,
	struct ol_change *change,
	const void *item,
	size_t length,
	struct ol_settle *settle,
	struct ol_outcome *outcome)
{
	struct resident *resident = context;

	(void)item;
	(void)length;
	(void)settle;
	mail_send(&resident->sending, change, outcome);
}

static unsigned
resident_probe(
	void *context,
	struct ol_change *change,
	struct ol_settle *settle,
	struct ol_outcome *outcome)
{
	struct resident *resident = context;

	(void)settle;
	return mail_send_probe(&resident->sending, change, outcome);
}

static void
resident_now(
	void *context,
	const struct ol_change *change,
	struct ol_settle *settle,
	struct ol_outcome *outcome)
{
	struct resident *resident = context;

	(void)settle;
	resident->now_answer = (int)mail_send_now(&resident->sending, change, outcome);
}

static int
resident_same(
	void *context,
	const struct ol_change *change,
	const struct ol_settle *settle)
{
	struct resident *resident = context;

	(void)change;
	(void)settle;
	return resident->now_answer == (int)MAIL_ARRIVED;
}

static unsigned
resident_conflict(
	void *context,
	struct ol_change *change,
	struct ol_settle *settle,
	struct ol_outcome *outcome)
{
	(void)context;
	(void)change;
	(void)settle;
	(void)outcome;
	return OL_CONFLICT_BLOCK;
}

/* The subject of a message to send. */
static const char *
change_subject(
	const struct ol_change *change)
{
	struct mj_value *member;

	member = NULL;
	if (change->patch != NULL)
		member = mj_get(change->patch, "subject");
	if (member == NULL || member->text == NULL)
		return "";
	return member->text;
}

/* Whether a subject starts with words, which name what the service does with it. */
static int
subject_starts(
	const struct ol_change *change,
	const char *start)
{
	return strncmp(change_subject(change), start, strlen(start)) == 0;
}

/*
 * The service's last request: the subject's first word says what it does.
 * "address": refused with a code; "lost": cut and never taken; "found": taken,
 * and the answer cut; "offline": nothing left; "die": the resident stops in
 * the middle; others: taken.
 */
static unsigned
service_deliver(
	void *context,
	struct mail_sending *sending,
	const struct ol_change *change,
	const char *payload,
	const struct mail_stage *stage,
	struct ol_outcome *outcome)
{
	static const char *const refused[] = { "BadReceiver", "address", NULL };
	struct resident *resident = context;
	int starts;

	(void)payload;
	(void)stage;
	if (mail_send_commit(sending) != 0) {
		outcome->kind = OL_FAILED;
		return MAIL_DELIVER_NOT_ASKED;
	}
	starts = subject_starts(change, "die");
	if (starts)
		_exit(7);

	outcome->reply.sent = 1;
	starts = subject_starts(change, "offline");
	if (starts) {
		outcome->status = 0;
		outcome->reply.sent = 0;
		outcome->kind = OL_OFFLINE;
		return mail_deliver_of(outcome, refused);
	}
	starts = subject_starts(change, "address");
	if (starts) {
		outcome->status = 400;
		outcome->kind = OL_REFUSED;
		(void)snprintf(outcome->word, sizeof(outcome->word), "BadReceiver");
		return mail_deliver_of(outcome, refused);
	}
	starts = subject_starts(change, "lost");
	if (starts) {
		outcome->status = 0;
		outcome->kind = OL_UNKNOWN;
		return mail_deliver_of(outcome, refused);
	}
	resident_accept(resident, change->uuid);
	starts = subject_starts(change, "found");
	if (starts) {
		outcome->status = 0;
		outcome->kind = OL_UNKNOWN;
		return mail_deliver_of(outcome, refused);
	}
	outcome->status = 202;
	outcome->kind = OL_DONE;
	return mail_deliver_of(outcome, refused);
}

/* Whether the message is in the service's Sent. */
static unsigned
service_arrived(
	void *context,
	const struct ol_change *change,
	const struct mail_stage *stage,
	struct ol_outcome *outcome)
{
	struct resident *resident = context;
	size_t times;

	(void)stage;
	outcome->kind = OL_DONE;
	times = resident_taken(resident, change->uuid);
	if (times > 0)
		return MAIL_ARRIVED;
	return MAIL_NO_PROOF;
}

static void
service_copy(
	void *context,
	const struct ol_change *change,
	const char *payload,
	struct ol_outcome *outcome)
{
	(void)context;
	(void)change;
	(void)payload;
	outcome->kind = OL_DONE;
}

/* The card of a test account. */
static void
outbox_card(
	const struct test_account *account,
	struct ol_card *card)
{
	memset(card, 0, sizeof(*card));
	(void)snprintf(card->id, sizeof(card->id), "%s", account->id);
	card->service = 1;
	(void)snprintf(card->address, sizeof(card->address), "%s@example.com", account->id);
}

/* The words of the reasons: every word says something, and four are Mail's own. */
static void
test_words_said(
	void)
{
	static const char *const known[] = {
		"refused", "name", "long", "large", "read_only", "gone", "source", "conflict", "needs",
		"returned", "unknown", "unreadable", "damaged", "address", "crossing", "rule",
		"not_invited", "unsafe", "stalled", "failing", "busy", "locked", "disk", "full",
		"sign_in", "denied", "offline", "newer", "mount", "crowded", "service"
	};
	static const struct {
		const char *word;
		const char *reason;
		const char *next;
	} own[] = {
		{ "address", "The address was refused.", "Check it in Drafts." },
		{ "large", "The message is too large for this service.", "Take out attachments in Drafts." },
		{ "unknown", "It is not known whether this was sent.", "If it is sent again, it may arrive twice." },
		{ "returned", "The account came back.", "Send this message?" }
	};
	const struct ol_word *word;
	const struct ol_word *refused;
	struct mr_send send;
	const char *reason;
	const char *next;
	size_t at;

	/* Every word of the library says why and what next. */
	for (at = 0; at < sizeof(known) / sizeof(known[0]); at++) {
		word = ol_word_find(known[at]);
		CHECK(word != NULL && word->reason != NULL && word->reason[0] != '\0');
		CHECK(word != NULL && word->next != NULL);
	}

	/* The four Mail says itself. */
	for (at = 0; at < sizeof(own) / sizeof(own[0]); at++) {
		memset(&send, 0, sizeof(send));
		(void)snprintf(send.word, sizeof(send.word), "%s", own[at].word);
		ml_send_reason(&send, &reason, &next);
		CHECK(strcmp(reason, own[at].reason) == 0);
		CHECK(strcmp(next, own[at].next) == 0);
	}

	/* Another one is the library's, and one not known is "refused". */
	memset(&send, 0, sizeof(send));
	(void)snprintf(send.word, sizeof(send.word), "offline");
	ml_send_reason(&send, &reason, &next);
	CHECK(strcmp(reason, ol_word_find("offline")->reason) == 0);
	(void)snprintf(send.word, sizeof(send.word), "zzz");
	ml_send_reason(&send, &reason, &next);
	refused = ol_word_find("refused");
	CHECK(strcmp(reason, refused->reason) == 0);
}

/* The words of a row for each way a message to send can stand. */
static void
test_row_words(
	void)
{
	static const struct {
		unsigned state;
		const char *word;
		const char *preview;
	} rows[] = {
		{ MR_SEND_BLOCKED, "address", "The address was refused." },
		{ MR_SEND_CHECKS, "offline", "Checking whether it was sent..." },
		{ MR_SEND_WAITS, "offline", NULL },
		{ MR_SEND_AT_WORK, "", "Sending..." },
		{ MR_SEND_WAITS, "", "Waiting to be sent" }
	};
	static char to[] = "friend@example.com";
	static char subject[] = "Words";
	struct mr_send sends[sizeof(rows) / sizeof(rows[0])];
	struct mr_view view;
	struct ml_shown *shown;
	const char *preview;
	size_t at;
	int error;

	/* A view made by hand, of the Outbox alone. */
	memset(&view, 0, sizeof(view));
	(void)snprintf(view.card.id, sizeof(view.card.id), "acct-a");
	view.card.service = 1;
	(void)snprintf(view.stream, sizeof(view.stream), "%s", MR_OUTBOX);
	memset(sends, 0, sizeof(sends));
	for (at = 0; at < sizeof(rows) / sizeof(rows[0]); at++) {
		sends[at].state = rows[at].state;
		(void)snprintf(sends[at].word, sizeof(sends[at].word), "%s", rows[at].word);
		sends[at].to = to;
		sends[at].subject = subject;
	}
	view.sends = sends;
	view.send_count = sizeof(rows) / sizeof(rows[0]);
	shown = NULL;
	error = ml_shown_make(&view, time(NULL), &shown);
	CHECK(error == 0);
	CHECK(shown->message_count == view.send_count);
	for (at = 0; at < shown->message_count; at++) {
		preview = rows[at].preview;
		if (preview == NULL)
			preview = ol_word_find("offline")->reason;
		CHECK(strcmp(shown->messages[at].preview, preview) == 0);
	}
	ml_shown_free(shown);
}

/*
 * Every way a message can stand, read from the account and shown: those that
 * wait for the user first, the newest put first in each; one the service
 * accepted, only its copy left, is not there.
 */
static void
test_outbox_read(
	void)
{
	static const struct expected rows[] = {
		{ "lost later", MR_SEND_BLOCKED, "It is not known whether this was sent." },
		{ "address wrong", MR_SEND_BLOCKED, "The address was refused." },
		{ "ok waits", MR_SEND_WAITS, "Waiting to be sent" },
		{ "lost checks", MR_SEND_CHECKS, "Checking whether it was sent..." }
	};
	struct test_account account;
	struct resident resident;
	struct mail_stage stage;
	struct mr_reader *reader;
	struct mr_view *view;
	struct mr_view *again;
	struct mr_body body;
	struct ml_shown *shown;
	struct ol_card card;
	struct ol_change change;
	struct ol_pending pending;
	char mail[PATH_MAX];
	char address[37];
	char later[37];
	char checks[37];
	char sent[37];
	char waiting[37];
	uint64_t seq;
	size_t at;
	int error;

	test_home("o1", mail, sizeof(mail));
	test_account_make(&account, mail, "acct-a", 1);
	resident_open(&resident, &account);

	/* One refused for its address, one not known to be sent, one still looked for, one offline. */
	resident_put(&resident, "address wrong", 100, address);
	resident_take(&resident);
	resident_run(&resident);
	resident_put(&resident, "lost later", 300, later);
	resident_take(&resident);
	resident_run(&resident);
	seq = resident_seq(&resident, later);
	CHECK(seq != 0);
	error = ol_queue_retry(account.queue, seq, 0);
	CHECK(error == 0);
	resident_run(&resident);
	resident_put(&resident, "lost checks", 200, checks);
	resident_take(&resident);
	resident_run(&resident);
	/* One the service accepted and of which only the copy into Sent is left. */
	resident_put(&resident, "copy left", 600, sent);
	error = ol_pending_read(account.db, account.path, &pending);
	CHECK(error == 0);
	memset(&change, 0, sizeof(change));
	(void)snprintf(change.uuid, sizeof(change.uuid), "%s", sent);
	memset(&stage, 0, sizeof(stage));
	stage.stage = MAIL_STAGE_SENT;
	error = mail_stage_store(&resident.sending, &change, &stage);
	CHECK(error == 0);
	ol_pending_clear(&pending);

	/* And one not taken yet. */
	resident_put(&resident, "ok waits", 500, waiting);

	outbox_card(&account, &card);
	error = mr_reader_open(account.path, &card, &reader);
	CHECK(error == 0);
	view = NULL;
	error = mr_reader_read(reader, MR_OUTBOX, &view);
	CHECK(error == 0);
	CHECK(view != NULL);
	if (view == NULL)
		return;
	CHECK(view->send_count == 4);
	CHECK(view->unsent == 2);
	for (at = 0; at < view->send_count && at < 4; at++) {
		CHECK(view->sends[at].state == rows[at].state);
		CHECK(strcmp(view->sends[at].subject, rows[at].subject) == 0);
		CHECK(strcmp(view->sends[at].to, "friend@example.com") == 0);
	}

	/* Nothing changed: no other view. */
	again = NULL;
	error = mr_reader_read(reader, MR_OUTBOX, &again);
	CHECK(error == 0);
	CHECK(again == NULL);

	/* Their bodies: taken ones from payload/, another from incoming/. */
	error = mr_reader_send_body(reader, address, &body);
	CHECK(error == 0 && body.parsed.body != NULL && strstr(body.parsed.body, "Text of address wrong") != NULL);
	mr_body_clear(&body);
	error = mr_reader_send_body(reader, waiting, &body);
	CHECK(error == 0 && body.parsed.body != NULL && strstr(body.parsed.body, "Text of ok waits") != NULL);
	mr_body_clear(&body);
	error = mr_reader_send_body(reader, "00000000-0000-4000-8000-000000000000", &body);
	CHECK(error == ENOENT);

	/* The shown form: the Outbox first, with how many, and its rows. */
	shown = NULL;
	error = ml_shown_make(view, time(NULL), &shown);
	CHECK(error == 0);
	CHECK(shown->place_count >= 1 && strcmp(shown->places[0].name, "Outbox") == 0);
	CHECK(shown->places[0].role == ML_ROLE_OUTBOX);
	CHECK(shown->places[0].unread == 4);
	CHECK(shown->message_count == 4);
	for (at = 0; at < shown->message_count && at < 4; at++) {
		CHECK(strcmp(shown->messages[at].preview, rows[at].preview) == 0);
		CHECK(strcmp(shown->messages[at].from_name, "To: friend@example.com") == 0);
		CHECK(strcmp(shown->messages[at].subject, rows[at].subject) == 0);
		CHECK((shown->messages[at].marks & MR_SENDING) != 0U);
		CHECK(((shown->messages[at].marks & MR_REFUSED) != 0U) == (rows[at].state == MR_SEND_BLOCKED));
	}
	CHECK(shown->send_count == 4 && shown->unsent == 2);
	ml_shown_free(shown);
	mr_view_free(view);
	mr_reader_close(reader);
	test_account_close(&account);
}

/* A message the resident is sending: it stops in the middle, and the Outbox says it is being sent. */
static void
test_outbox_at_work(
	void)
{
	struct test_account account;
	struct resident resident;
	struct mr_reader *reader;
	struct mr_view *view;
	struct mr_body body;
	struct ml_shown *shown;
	struct ol_card card;
	char mail[PATH_MAX];
	char uuid[37];
	pid_t child;
	pid_t waited;
	int status;
	int error;

	test_home("o3", mail, sizeof(mail));
	test_account_make(&account, mail, "acct-a", 1);
	resident_open(&resident, &account);
	resident_put(&resident, "die sending", 50, uuid);
	resident_take(&resident);
	(void)fflush(stdout);
	child = fork();
	CHECK(child >= 0);
	if (child == 0) {
		resident_run(&resident);
		_exit(3);
	}
	status = 0;
	waited = waitpid(child, &status, 0);
	CHECK(waited == child);
	CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 7);

	outbox_card(&account, &card);
	error = mr_reader_open(account.path, &card, &reader);
	CHECK(error == 0);
	view = NULL;
	error = mr_reader_read(reader, MR_OUTBOX, &view);
	CHECK(error == 0 && view != NULL);
	if (view == NULL)
		return;
	CHECK(view->send_count == 1 && view->sends[0].state == MR_SEND_AT_WORK);
	error = mr_reader_send_body(reader, uuid, &body);
	CHECK(error == 0 && body.parsed.body != NULL && strstr(body.parsed.body, "Text of die sending") != NULL);
	mr_body_clear(&body);
	shown = NULL;
	error = ml_shown_make(view, time(NULL), &shown);
	CHECK(error == 0 && shown->message_count == 1);
	CHECK(strcmp(shown->messages[0].preview, "Sending...") == 0);
	ml_shown_free(shown);
	mr_view_free(view);
	mr_reader_close(reader);
	test_account_close(&account);
}

/* The Outbox leaves the folders when nothing is to be sent, and the window goes back to the inbox. */
static void
window_outbox_goes(
	void)
{
	struct test_account account;
	struct resident resident;
	char mail[PATH_MAX];
	char uuid[37];
	uint64_t seq;
	int error;

	test_home("o2", mail, sizeof(mail));
	test_account_make(&account, mail, "acct-a", 1);
	test_put(&account, account.inbox, "Arrived", 1000);
	resident_open(&resident, &account);
	resident_put(&resident, "ok waits", 500, uuid);
	receiver_start(mail);
	receiver_status_account("acct-a");
	window_status("", "idle", 1700000000, -1, 0);
	window_open();
	window_for(1500);
	window_look();
	CHECK(window_has("Outbox"));
	CHECK(window_has("Arrived"));
	window_click("Outbox", 5);
	window_for(800);
	window_look();
	CHECK(window_has("To: friend@example.com"));
	CHECK(window_has("Waiting to be sent"));

	/* Discarded by the resident: the row goes, and the inbox shows. */
	resident_take(&resident);
	seq = resident_seq(&resident, uuid);
	CHECK(seq != 0);
	error = ol_queue_discard(account.queue, seq);
	CHECK(error == 0);
	receiver_notify("acct-a");
	window_for(1500);
	window_look();
	CHECK(!window_has("Outbox"));
	CHECK(window_has("Arrived"));
	window_close();
	receiver_stop();
	test_account_close(&account);
}

int
main(
	int argc,
	char **argv)
{
	if (argc != 4) {
		printf("mailer-outbox: FAIL (usage)\n");
		return 2;
	}
	test_font_path = argv[1];
	test_fallback_path = argv[2];
	test_picture_path = argv[3];
	(void)setvbuf(stdout, NULL, _IONBF, 0);

	test_words_said();
	printf("O2 done\n");
	test_row_words();
	test_outbox_read();
	test_outbox_at_work();
	test_window(window_outbox_goes);
	printf("O1 done\n");

	/* Reports the failures. */
	if (failures != 0) {
		printf("mailer-outbox: FAIL (%d)\n", failures);
		return 1;
	}

	printf("mailer-outbox: PASS\n");
	return 0;
}
