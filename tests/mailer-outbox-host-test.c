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
#include "userland/desktop/mailsync/draft.h"
#include "userland/desktop/mailsync/send.h"
#include "userland/desktop/mailer/account-read.h"
#include "userland/desktop/mailer/mailer.h"

#include <fcntl.h>

/* The most requests the service remembers. */
#define RESIDENT_TAKEN_MAX	32U

/* How the next put of a message fails; SOUND: it does not. */
#define PUT_SOUND		0
#define PUT_PLACED		1	/* the change is there, and told as not put */
#define PUT_NOT_PLACED		2	/* no room: nothing is put */

/* One resident over one account of the test. */
struct resident {
	struct test_account *account;
	struct mail_sending sending;
	struct mail_sender sender;
	char taken[RESIDENT_TAKEN_MAX][37];	/* the messages the service took, once a request */
	size_t taken_count;
	char subjects[RESIDENT_TAKEN_MAX][96];	/* what each of them was about */
	int now_answer;
	unsigned delivers;	/* last requests asked of the service */
	int blind;		/* the service does not yet show what it took */
	int offline;		/* looking into Sent cannot be done */
	int sound;		/* a "lost" message is delivered now */
	int die;		/* the resident stops at the next last request */
};

/* The words of one message to send and where it stands, as expected. */
struct expected {
	const char *subject;
	unsigned state;
	const char *preview;
};

static int put_fault;		/* PUT_*, for the next put */
static int put_hides;		/* after that put, what waits cannot be read */
static int incoming_broken;	/* incoming/ cannot be read */
static const char *put_receiver = "friend@example.com";	/* whom a message put is to */

static struct resident *serving;	/* the resident that answers the window's requests, or NULL */
static int serving_busy;		/* a DISCARD is answered EBUSY */
static int serving_hold;		/* a RETRY is not run after its answer */
static int serving_answer;		/* the error of the answer being made */
static int serving_run;			/* the resident runs after that answer */

/* What a window of one case is run over: a window keeps its state for its process's life, so each is a child. */
static struct test_account *session_account;
static struct resident *session_resident;
static const char *session_mail;

int __real_ol_incoming_put(const char *directory, const struct ol_change *change, int payload, char uuid[37]);
int __wrap_ol_incoming_put(const char *directory, const struct ol_change *change, int payload, char uuid[37]);
int __real_ol_incoming_each(const char *directory, int (*each)(void *context, const struct ol_change *change), void *context);
int __wrap_ol_incoming_each(const char *directory, int (*each)(void *context, const struct ol_change *change), void *context);
int __real_ol_control_server_take(struct ol_control_server *server, struct ol_control_request *request);
int __wrap_ol_control_server_take(struct ol_control_server *server, struct ol_control_request *request);
int __real_ol_control_server_reply(struct ol_control_server *server, uint64_t client_id, unsigned op, uint32_t request, const char *json, size_t length);
int __wrap_ol_control_server_reply(struct ol_control_server *server, uint64_t client_id, unsigned op, uint32_t request, const char *json, size_t length);

static void window_type(const char *text);
static void window_field(const char *label, const char *text);
static void window_action(unsigned action);
static void window_writing(struct test_account *account, struct resident *resident, const char *home);
static void writing_end(struct test_account *account);
static void resident_settle(struct resident *resident);
static void resident_drop(struct resident *resident);
static size_t incoming_count(const struct test_account *account);
static int incoming_count_each(void *context, const struct ol_change *change);
static size_t drafts_about(const struct test_account *account, const char *subject, size_t *all);
static void window_put_placed(void);
static void window_put_not_placed(void);
static void window_put_unknown_changed(void);
static void window_put_unknown_kept(void);
static void window_put_unknown_same(void);
static void window_put_unknown_sent(void);
static void window_put_unknown_sent_changed(void);
static void window_put_unknown_discarded(void);
static void window_reopen_unknown_changed(void);
static void window_reopen_unknown_same(void);
static void window_reopen_unnoted(void);
static void window_reopen(const char *home, void (*first)(void), void (*again)(void), size_t settled);
static void window_compose(void);
static void window_compose_end(void);
static void window_draft_open(void);
static void session_unknown_edited(void);
static void session_reopened_changed(void);
static void session_unknown_not_placed(void);
static void session_reopened_same(void);
static void session_unnoted(void);
static void session_reopened_unnoted(void);
static size_t drafts_noted(const struct test_account *account);
static void serving_take(const struct ol_control_request *request);
static int words_hold(const char *part);
static void window_press(const char *text);
static void window_key(unsigned code);
static void window_outbox(const char *mail, const char *subject);
static void window_case(struct test_account *account, struct resident *resident, const char *home, char *mail, size_t room);
static void window_case_end(struct test_account *account);
static void resident_unknown(struct resident *resident, const char *subject, char uuid[37]);
static void resident_refused(struct resident *resident, const char *subject, char uuid[37]);
static unsigned resident_state(const struct resident *resident, const char *uuid, char *word, size_t room);
static void resident_reopen(struct resident *resident);
static void resident_die(struct resident *resident);
static void window_check_found(void);
static void window_check_missing(void);
static void window_check_offline(void);
static void window_again_found(void);
static void window_again_missing(void);
static void window_again_killed(void);
static void session_closed_asking(void);
static void session_closed_saying_yes(void);
static void session_opened_again(void);
static void session_start_first(void);
static void session_start_again(void);
static void session_start_broken(void);
static void session_start_after(void);
static void window_again_refused(void);
static void window_discard_unknown(void);
static void window_discard_gone(void);
static void window_details(void);
static void window_start(void);
static void window_start_absent(void);
static void window_narrow(void);
static int service_prepare(void *context, struct mail_sending *sending, const struct ol_change *change, const char *payload, struct mail_stage *stage, struct ol_outcome *outcome);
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

	resident->sender.prepare = service_prepare;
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
	const char *receivers[1];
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
	error = ml_compose(&config, put_receiver, "", subject, text, NULL, 1700000000, &raw, &length);
	CHECK(error == 0);

	/* The change. */
	memset(&letter, 0, sizeof(letter));
	letter.message_id = "<m@example.com>";
	letter.from = "me@example.com";
	receivers[0] = put_receiver;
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

/* A message of an earlier try that the service took is told as sent already, as a service that keeps the draft does. */
static int
service_prepare(
	void *context,
	struct mail_sending *sending,
	const struct ol_change *change,
	const char *payload,
	struct mail_stage *stage,
	struct ol_outcome *outcome)
{
	struct resident *resident = context;
	size_t times;
	int starts;

	(void)sending;
	(void)payload;
	(void)stage;
	outcome->kind = OL_DONE;
	starts = subject_starts(change, "found");
	times = resident_taken(resident, change->uuid);
	if (starts && times > 0U)
		return 1;
	return 0;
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
	resident->delivers++;
	starts = subject_starts(change, "die");
	if (starts || resident->die)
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
		(void)snprintf(outcome->text, sizeof(outcome->text), "see https://a.example/x?access_token=SECRETQ");
		(void)snprintf(outcome->request, sizeof(outcome->request), "req-1");
		return mail_deliver_of(outcome, refused);
	}
	starts = subject_starts(change, "lost");
	if (starts && !resident->sound) {
		outcome->status = 0;
		outcome->kind = OL_UNKNOWN;
		return mail_deliver_of(outcome, refused);
	}
	resident_accept(resident, change->uuid);
	if (resident->taken_count != 0U)
		(void)snprintf(resident->subjects[resident->taken_count - 1U], sizeof(resident->subjects[0]), "%s", change_subject(change));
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
	if (resident->offline) {
		outcome->kind = OL_OFFLINE;
		return MAIL_NO_PROOF;
	}
	outcome->kind = OL_DONE;
	if (resident->blind)
		return MAIL_NO_PROOF;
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

/* A put that fails as it is told to. */
int
__wrap_ol_incoming_put(
	const char *directory,
	const struct ol_change *change,
	int payload,
	char uuid[37])
{
	int fault;
	int error;

	fault = put_fault;
	put_fault = PUT_SOUND;
	if (fault == PUT_SOUND)
		return __real_ol_incoming_put(directory, change, payload, uuid);

	/* The change is made first when the fault is after it. */
	if (fault == PUT_PLACED) {
		error = __real_ol_incoming_put(directory, change, payload, uuid);
		CHECK(error == 0);
	}
	incoming_broken = put_hides;
	if (fault == PUT_PLACED)
		return EIO;
	return ENOSPC;
}

/* incoming/ that cannot be read while it is told so. */
int
__wrap_ol_incoming_each(
	const char *directory,
	int (*each)(void *context, const struct ol_change *change),
	void *context)
{
	if (incoming_broken)
		return EIO;
	return __real_ol_incoming_each(directory, each, context);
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

/* Carries out an action of the menu and draws the window anew. */
static void
window_action(
	unsigned action)
{
	struct kl_window_event input;

	memset(&input, 0, sizeof(input));
	input.kind = KL_WINDOW_ACTION;
	input.code = action;
	window_input(&input);
	window_for(600);
	window_look();
}

/* A window with a message about "ok plan" being written for one account of the resident. */
static void
window_writing(
	struct test_account *account,
	struct resident *resident,
	const char *home)
{
	static char mail[PATH_MAX];

	test_home(home, mail, sizeof(mail));
	test_account_make(account, mail, "acct-a", 1);
	test_put(account, account->inbox, "Arrived", 1000);
	resident_open(resident, account);
	receiver_start(mail);
	receiver_status_account("acct-a");
	window_status("", "idle", 1700000000, -1, 0);
	window_open();
	window_for(1500);
	window_action(ML_ACTION_NEW);
	CHECK(window_has("Attach..."));
	window_field("To", "friend@example.com");
	window_field("Subject", "ok plan");
}

/* Closes what window_writing opened. */
static void
writing_end(
	struct test_account *account)
{
	window_close();
	receiver_stop();
	test_account_close(account);
}

/* The resident takes what waits and sends it. */
static void
resident_settle(
	struct resident *resident)
{
	resident_take(resident);
	resident_run(resident);
	resident_run(resident);
}

/* The resident takes what waits, and the user discards it in the Outbox. */
static void
resident_drop(
	struct resident *resident)
{
	struct ol_pending pending;
	int error;

	resident_take(resident);
	error = ol_pending_read(resident->account->db, resident->account->path, &pending);
	CHECK(error == 0 && pending.count == 1U);
	if (error == 0 && pending.count == 1U) {
		error = ol_queue_discard(resident->account->queue, pending.changes[0].seq);
		CHECK(error == 0);
	}
	ol_pending_clear(&pending);
}

/* How many changes wait in incoming/. */
static size_t
incoming_count(
	const struct test_account *account)
{
	size_t count;
	int error;

	count = 0U;
	error = __real_ol_incoming_each(account->path, incoming_count_each, &count);
	CHECK(error == 0);
	return count;
}

static int
incoming_count_each(
	void *context,
	const struct ol_change *change)
{
	size_t *count;

	(void)change;
	count = context;
	(*count)++;
	return 0;
}

/* How many drafts are about a subject; *all: how many there are. */
static size_t
drafts_about(
	const struct test_account *account,
	const char *subject,
	size_t *all)
{
	struct mb_draft *list;
	size_t count;
	size_t damaged;
	size_t at;
	size_t about;
	int error;

	list = NULL;
	count = 0U;
	damaged = 0U;
	error = mb_drafts_read(account->path, &list, &count, &damaged);
	CHECK(error == 0 && damaged == 0U);
	about = 0U;
	for (at = 0U; at < count; at++) {
		if (list[at].subject != NULL && strcmp(list[at].subject, subject) == 0)
			about++;
	}
	mb_drafts_free(list, count);
	*all = count;
	return about;
}

/* A put that failed after the change was there: the message is on its way, once. */
static void
window_put_placed(
	void)
{
	struct test_account account;
	struct resident resident;
	size_t all;

	window_writing(&account, &resident, "x1");
	put_fault = PUT_PLACED;
	window_action(ML_ACTION_SEND);
	CHECK(!window_has("Attach..."));
	CHECK(window_has("The message is being sent."));
	CHECK(incoming_count(&account) == 1U);
	window_for(1500);
	(void)drafts_about(&account, "ok plan", &all);
	CHECK(all == 0U);
	resident_settle(&resident);
	CHECK(resident.taken_count == 1U && strcmp(resident.subjects[0], "ok plan") == 0);
	writing_end(&account);
}

/* A put that did nothing: the edited writing is sent, once. */
static void
window_put_not_placed(
	void)
{
	struct test_account account;
	struct resident resident;

	window_writing(&account, &resident, "x2");
	put_fault = PUT_NOT_PLACED;
	window_action(ML_ACTION_SEND);
	CHECK(window_has("The message could not be sent: the disk is full."));
	CHECK(window_has("Attach..."));
	CHECK(incoming_count(&account) == 0U);
	window_field("Subject", " edited");
	window_action(ML_ACTION_SEND);
	CHECK(!window_has("Attach..."));
	CHECK(incoming_count(&account) == 1U);
	resident_settle(&resident);
	CHECK(resident.taken_count == 1U && strcmp(resident.subjects[0], "ok plan edited") == 0);
	writing_end(&account);
}

/*
 * A put that cannot be told: an edited writing is not put while the earlier
 * version waits; once that one is discarded, the edited one alone is sent.
 */
static void
window_put_unknown_changed(
	void)
{
	static const char *const earlier =
	    "An earlier version of this message is already waiting to be sent. Discard it in Outbox to send this one.";
	struct test_account account;
	struct resident resident;

	window_writing(&account, &resident, "x3");
	put_fault = PUT_PLACED;
	put_hides = 1;
	window_action(ML_ACTION_SEND);
	CHECK(window_has("The message could not be sent."));
	CHECK(window_has("Attach..."));
	CHECK(incoming_count(&account) == 1U);

	/* Still unreadable: nothing is put a second time. */
	window_action(ML_ACTION_SEND);
	CHECK(window_has("Attach..."));
	incoming_broken = 0;
	CHECK(incoming_count(&account) == 1U);

	/* Edited: the earlier version is found, in incoming/ and then in the table. */
	window_field("Subject", " edited");
	window_action(ML_ACTION_SEND);
	CHECK(window_has(earlier));
	CHECK(window_has("Attach..."));
	CHECK(incoming_count(&account) == 1U);
	resident_take(&resident);
	window_action(ML_ACTION_SEND);
	CHECK(window_has("Attach..."));
	CHECK(incoming_count(&account) == 0U);

	resident_drop(&resident);
	window_action(ML_ACTION_SEND);
	CHECK(!window_has("Attach..."));
	resident_settle(&resident);
	CHECK(resident.taken_count == 1U && strcmp(resident.subjects[0], "ok plan edited") == 0);
	writing_end(&account);
}

/* The writing edited after such a put stays in Drafts when the user looks elsewhere, though the earlier version takes its draft. */
static void
window_put_unknown_kept(
	void)
{
	struct test_account account;
	struct resident resident;
	size_t all;

	window_writing(&account, &resident, "x4");
	put_fault = PUT_PLACED;
	put_hides = 1;
	window_action(ML_ACTION_SEND);
	incoming_broken = 0;
	window_field("Subject", " edited");
	receiver_notify("acct-a");
	window_for(1500);
	window_look();
	CHECK(window_has("Outbox"));
	window_click("Outbox", 5);
	window_for(2000);
	window_look();
	CHECK(!window_has("Attach..."));
	CHECK(drafts_about(&account, "ok plan edited", &all) == 1U);
	CHECK(all == 1U);
	resident_settle(&resident);
	CHECK(resident.taken_count == 1U && strcmp(resident.subjects[0], "ok plan") == 0);
	receiver_notify("acct-a");
	window_for(1500);
	CHECK(drafts_about(&account, "ok plan edited", &all) == 1U);
	writing_end(&account);
}

/* The same writing sent again after such a put: once. */
static void
window_put_unknown_same(
	void)
{
	struct test_account account;
	struct resident resident;

	window_writing(&account, &resident, "x5");
	put_fault = PUT_PLACED;
	put_hides = 1;
	window_action(ML_ACTION_SEND);
	incoming_broken = 0;
	window_action(ML_ACTION_SEND);
	CHECK(!window_has("Attach..."));
	CHECK(incoming_count(&account) == 1U);
	resident_settle(&resident);
	CHECK(resident.taken_count == 1U && strcmp(resident.subjects[0], "ok plan") == 0);
	writing_end(&account);
}

/* The earlier version already sent: the same writing is not put again. */
static void
window_put_unknown_sent(
	void)
{
	struct test_account account;
	struct resident resident;

	window_writing(&account, &resident, "x6");
	put_fault = PUT_PLACED;
	put_hides = 1;
	window_action(ML_ACTION_SEND);
	incoming_broken = 0;
	resident_settle(&resident);
	CHECK(resident.taken_count == 1U);
	window_action(ML_ACTION_SEND);
	CHECK(!window_has("Attach..."));
	CHECK(incoming_count(&account) == 0U);
	resident_settle(&resident);
	CHECK(resident.taken_count == 1U);
	writing_end(&account);
}

/* The earlier version already sent: an edited writing is told so and kept, and sent once when Send is pressed again. */
static void
window_put_unknown_sent_changed(
	void)
{
	struct test_account account;
	struct resident resident;
	size_t all;

	window_writing(&account, &resident, "x7");
	put_fault = PUT_PLACED;
	put_hides = 1;
	window_action(ML_ACTION_SEND);
	incoming_broken = 0;
	resident_settle(&resident);
	window_field("Subject", " edited");
	window_action(ML_ACTION_SEND);
	CHECK(window_has("An earlier version of this message was already sent. Send again to send this one too."));
	CHECK(window_has("Attach..."));
	CHECK(incoming_count(&account) == 0U);
	resident_settle(&resident);
	CHECK(resident.taken_count == 1U && strcmp(resident.subjects[0], "ok plan") == 0);

	/* Told so, the user sends it too. */
	window_action(ML_ACTION_SEND);
	CHECK(!window_has("Attach..."));
	CHECK(window_has("The message is being sent."));
	CHECK(incoming_count(&account) == 1U);
	resident_settle(&resident);
	CHECK(resident.taken_count == 2U && strcmp(resident.subjects[1], "ok plan edited") == 0);
	window_for(1500);
	(void)drafts_about(&account, "ok plan edited", &all);
	CHECK(all == 0U);
	writing_end(&account);
}

/* The earlier version discarded: the same writing is sent under a new uuid, which the queue takes. */
static void
window_put_unknown_discarded(
	void)
{
	struct test_account account;
	struct resident resident;

	window_writing(&account, &resident, "x8");
	put_fault = PUT_PLACED;
	put_hides = 1;
	window_action(ML_ACTION_SEND);
	incoming_broken = 0;
	resident_drop(&resident);
	window_action(ML_ACTION_SEND);
	CHECK(!window_has("Attach..."));
	resident_settle(&resident);
	CHECK(resident.taken_count == 1U && strcmp(resident.subjects[0], "ok plan") == 0);
	writing_end(&account);
}

/* How many drafts note a send that may be there already. */
static size_t
drafts_noted(
	const struct test_account *account)
{
	struct mb_draft *list;
	size_t count;
	size_t damaged;
	size_t at;
	size_t noted;
	int error;

	list = NULL;
	count = 0U;
	damaged = 0U;
	error = mb_drafts_read(account->path, &list, &count, &damaged);
	CHECK(error == 0 && damaged == 0U);
	noted = 0U;
	for (at = 0U; at < count; at++) {
		if (list[at].send_uuid[0] != '\0')
			noted++;
	}
	mb_drafts_free(list, count);
	return noted;
}

/*
 * One account served by two windows, one after the other, each a process of
 * its own: what the second knows of the first is what is on the disk.  settled
 * is how many messages wait in incoming/ after the first.
 */
static void
window_reopen(
	const char *home,
	void (*first)(void),
	void (*again)(void),
	size_t settled)
{
	struct test_account account;
	struct resident resident;
	char mail[PATH_MAX];

	test_home(home, mail, sizeof(mail));
	test_account_make(&account, mail, "acct-a", 1);
	test_put(&account, account.inbox, "Arrived", 1000);
	resident_open(&resident, &account);
	session_account = &account;
	session_resident = &resident;
	session_mail = mail;
	test_window(first);
	CHECK(incoming_count(&account) == settled);
	test_window(again);
	test_account_close(&account);
}

/* A window of the two, with the message about "ok plan" being written in it. */
static void
window_compose(
	void)
{
	receiver_start(session_mail);
	receiver_status_account("acct-a");
	window_status("", "idle", 1700000000, -1, 0);
	window_open();
	window_for(1500);
	window_action(ML_ACTION_NEW);
	CHECK(window_has("Attach..."));
	window_field("To", "friend@example.com");
	window_field("Subject", "ok plan");
}

/* Closes a window of the two. */
static void
window_compose_end(
	void)
{
	window_close();
	receiver_stop();
}

/* A window of the two that opens the draft of the message there. */
static void
window_draft_open(
	void)
{
	receiver_start(session_mail);
	receiver_status_account("acct-a");
	window_status("", "idle", 1700000000, -1, 0);
	window_open();
	window_for(1500);
	window_press("Drafts");
	window_press("To: friend@example.com");
	CHECK(window_has("Attach..."));
}

/* The first window: a put that cannot be told, then the writing edited. */
static void
session_unknown_edited(
	void)
{
	window_compose();
	put_fault = PUT_PLACED;
	put_hides = 1;
	window_action(ML_ACTION_SEND);
	incoming_broken = 0;
	window_field("Subject", " edited");
	window_compose_end();
}

/*
 * The second window: the edited one is not put while the earlier version
 * waits, is told when that one was sent, and is then sent once.
 */
static void
session_reopened_changed(
	void)
{
	static const char *const earlier =
	    "An earlier version of this message is already waiting to be sent. Discard it in Outbox to send this one.";
	size_t noted;

	window_draft_open();
	CHECK(window_has("ok plan edited"));
	window_action(ML_ACTION_SEND);
	CHECK(window_has(earlier));
	CHECK(window_has("Attach..."));
	CHECK(incoming_count(session_account) == 1U);

	/* The earlier version is sent: told once, and the note leaves the draft. */
	resident_settle(session_resident);
	window_action(ML_ACTION_SEND);
	CHECK(window_has("An earlier version of this message was already sent. Send again to send this one too."));
	CHECK(window_has("Attach..."));
	CHECK(incoming_count(session_account) == 0U);
	window_for(2600);
	noted = drafts_noted(session_account);
	CHECK(noted == 0U);
	resident_settle(session_resident);
	CHECK(session_resident->taken_count == 1U && strcmp(session_resident->subjects[0], "ok plan") == 0);

	window_action(ML_ACTION_SEND);
	CHECK(window_has("The message is being sent."));
	CHECK(incoming_count(session_account) == 1U);
	resident_settle(session_resident);
	CHECK(session_resident->taken_count == 2U && strcmp(session_resident->subjects[1], "ok plan edited") == 0);
	window_compose_end();
}

/* A put that cannot be told, the window closed and opened again. */
static void
window_reopen_unknown_changed(
	void)
{
	window_reopen("y1", session_unknown_edited, session_reopened_changed, 1U);
}

/* The first window: a put that did nothing and cannot be told. */
static void
session_unknown_not_placed(
	void)
{
	size_t noted;

	window_compose();
	put_fault = PUT_NOT_PLACED;
	put_hides = 1;
	window_action(ML_ACTION_SEND);
	incoming_broken = 0;
	CHECK(window_has("Attach..."));
	noted = drafts_noted(session_account);
	CHECK(noted == 1U);
	window_compose_end();
}

/* The second window: the same writing is sent, once. */
static void
session_reopened_same(
	void)
{
	size_t all;

	window_draft_open();
	window_action(ML_ACTION_SEND);
	CHECK(!window_has("Attach..."));
	CHECK(incoming_count(session_account) == 1U);
	resident_settle(session_resident);
	CHECK(session_resident->taken_count == 1U && strcmp(session_resident->subjects[0], "ok plan") == 0);
	window_for(1500);
	(void)drafts_about(session_account, "ok plan", &all);
	CHECK(all == 0U);
	window_compose_end();
}

/* A put that did nothing and cannot be told, the window closed and opened again. */
static void
window_reopen_unknown_same(
	void)
{
	window_reopen("y2", session_unknown_not_placed, session_reopened_same, 0U);
}

/* The first window: a writing kept, with no send of it. */
static void
session_unnoted(
	void)
{
	size_t noted;

	window_compose();
	window_for(2600);
	noted = drafts_noted(session_account);
	CHECK(noted == 0U);
	window_compose_end();
}

/* The second window: it is sent as it is, once. */
static void
session_reopened_unnoted(
	void)
{
	window_draft_open();
	window_action(ML_ACTION_SEND);
	CHECK(!window_has("Attach..."));
	CHECK(incoming_count(session_account) == 1U);
	resident_settle(session_resident);
	CHECK(session_resident->taken_count == 1U && strcmp(session_resident->subjects[0], "ok plan") == 0);
	window_compose_end();
}

/* A draft that notes no send is sent as it is, once. */
static void
window_reopen_unnoted(
	void)
{
	window_reopen("y3", session_unnoted, session_reopened_unnoted, 0U);
}

/* The resident's side of a request of the window, when one serves it. */
int
__wrap_ol_control_server_take(
	struct ol_control_server *server,
	struct ol_control_request *request)
{
	int taken;

	taken = __real_ol_control_server_take(server, request);
	if (taken != 1 || serving == NULL)
		return taken;
	serving_take(request);
	return taken;
}

/* The answer of the resident, after which it works on what was asked. */
int
__wrap_ol_control_server_reply(
	struct ol_control_server *server,
	uint64_t client_id,
	unsigned op,
	uint32_t request,
	const char *json,
	size_t length)
{
	char words[32];
	int error;

	if (serving != NULL && serving_answer != 0) {
		(void)snprintf(words, sizeof(words), "{\"error\":%d}", serving_answer);
		serving_answer = 0;
		json = words;
		length = strlen(words);
	}
	error = __real_ol_control_server_reply(server, client_id, op, request, json, length);
	if (serving != NULL && serving_run) {
		serving_run = 0;
		resident_run(serving);
		resident_run(serving);
		receiver_notify("acct-a");
	}
	return error;
}

/* What the resident does with a TAKE, a RETRY or a DISCARD. */
static void
serving_take(
	const struct ol_control_request *request)
{
	char json[256];
	const char *found;
	uint64_t seq;
	int twice;
	int error;

	serving_answer = 0;
	if (request->op != OL_OP_TAKE && request->op != OL_OP_RETRY && request->op != OL_OP_DISCARD)
		return;
	test_compact(json, sizeof(json), request->json, request->length);
	if (request->op == OL_OP_TAKE) {
		resident_take(serving);
		return;
	}

	/* The change the request names. */
	found = strstr(json, "\"seq\":");
	CHECK(found != NULL);
	if (found == NULL)
		return;
	seq = strtoull(found + 6, NULL, 10);
	if (request->op == OL_OP_RETRY) {
		found = strstr(json, "\"twice\":1");
		twice = found != NULL;
		error = ol_queue_retry(serving->account->queue, seq, twice);
		serving_answer = error;
		serving_run = !serving_hold;
		return;
	}
	if (serving_busy) {
		serving_answer = EBUSY;
		return;
	}
	error = ol_queue_discard(serving->account->queue, seq);
	serving_answer = error;
	serving_run = 1;
}

/* Whether a part of a text was drawn, in one line or over two. */
static int
words_hold(
	const char *part)
{
	char joined[336];
	const char *found;
	size_t index;

	for (index = 0; index < word_count; index++) {
		found = strstr(words[index].text, part);
		if (found != NULL)
			return 1;
		if (index + 1U >= word_count)
			continue;
		(void)snprintf(joined, sizeof(joined), "%s%s", words[index].text, words[index + 1U].text);
		found = strstr(joined, part);
		if (found != NULL)
			return 1;
		(void)snprintf(joined, sizeof(joined), "%s %s", words[index].text, words[index + 1U].text);
		found = strstr(joined, part);
		if (found != NULL)
			return 1;
	}
	return 0;
}

/* Clicks a word drawn and draws the window anew. */
static void
window_press(
	const char *text)
{
	window_look();
	window_click(text, 5);
	window_for(800);
	window_look();
}

/* Presses a key of the window and draws the window anew. */
static void
window_key(
	unsigned code)
{
	struct kl_window_event input;

	memset(&input, 0, sizeof(input));
	input.kind = KL_WINDOW_KEY;
	input.code = code;
	input.pressed = 1;
	window_input(&input);
	window_for(100);
	input.pressed = 0;
	window_input(&input);
	window_for(600);
	window_look();
}

/* A window on a directory the resident serves, with the Outbox shown and one message of it read. */
static void
window_outbox(
	const char *mail,
	const char *subject)
{
	int there;

	receiver_start(mail);
	receiver_status_account("acct-a");
	window_status("", "idle", 1700000000, -1, 0);
	window_open();
	window_for(1500);
	window_look();
	there = window_has("To: friend@example.com");
	if (!there)
		window_press("Outbox");
	window_press(subject);
}

/* One account with a message in its inbox, and the resident of it. */
static void
window_case(
	struct test_account *account,
	struct resident *resident,
	const char *home,
	char *mail,
	size_t room)
{
	test_home(home, mail, room);
	test_account_make(account, mail, "acct-a", 1);
	test_put(account, account->inbox, "Arrived", 1000);
	resident_open(resident, account);
}

/* Closes what a case opened. */
static void
window_case_end(
	struct test_account *account)
{
	window_close();
	serving = NULL;
	receiver_stop();
	test_account_close(account);
}

/* A message the resident cannot tell of: asked, not shown in Sent, tried once more and held. */
static void
resident_unknown(
	struct resident *resident,
	const char *subject,
	char uuid[37])
{
	char word[17];
	uint64_t seq;
	unsigned state;
	int error;

	resident->blind = 1;
	resident_put(resident, subject, 100, uuid);
	resident_take(resident);
	resident_run(resident);
	seq = resident_seq(resident, uuid);
	CHECK(seq != 0);
	error = ol_queue_retry(resident->account->queue, seq, 0);
	CHECK(error == 0);
	resident_run(resident);
	resident->blind = 0;
	state = resident_state(resident, uuid, word, sizeof(word));
	CHECK(state == OL_CHANGE_BLOCKED && strcmp(word, "unknown") == 0);
}

/* A message the service refuses for its address. */
static void
resident_refused(
	struct resident *resident,
	const char *subject,
	char uuid[37])
{
	char word[17];
	unsigned state;

	resident_put(resident, subject, 100, uuid);
	resident_take(resident);
	resident_run(resident);
	state = resident_state(resident, uuid, word, sizeof(word));
	CHECK(state == OL_CHANGE_BLOCKED && strcmp(word, "address") == 0);
}

/* The queue's state of a message, and its word; 0 when it is not there. */
static unsigned
resident_state(
	const struct resident *resident,
	const char *uuid,
	char *word,
	size_t room)
{
	struct ol_pending pending;
	unsigned state;
	size_t at;
	int error;

	word[0] = '\0';
	error = ol_pending_read(resident->account->db, resident->account->path, &pending);
	CHECK(error == 0);
	state = 0;
	for (at = 0; at < pending.count; at++) {
		if (strcmp(pending.changes[at].uuid, uuid) != 0)
			continue;
		state = pending.changes[at].state;
		(void)snprintf(word, room, "%s", pending.changes[at].error);
	}
	ol_pending_clear(&pending);
	return state;
}

/* Opens the table and the queue anew, as a resident started again does. */
static void
resident_reopen(
	struct resident *resident)
{
	struct test_account *account;
	char table[PATH_MAX + 16];
	int error;

	account = resident->account;
	ol_queue_close(account->queue);
	ol_db_close(account->db);
	(void)snprintf(table, sizeof(table), "%s/data.db", account->path);
	error = ol_db_open(table, OL_DB_WRITE, &account->db, NULL);
	CHECK(error == 0);
	error = ol_queue_open(account->db, account->path, 0U, &resident_operations, resident, &account->queue);
	CHECK(error == 0);
	resident->sending.db = account->db;
}

/* A resident that stops at its last request, run in a child. */
static void
resident_die(
	struct resident *resident)
{
	pid_t child;
	pid_t waited;
	int status;

	resident->die = 1;
	(void)fflush(stdout);
	child = fork();
	CHECK(child >= 0);
	if (child == 0) {
		resident_run(resident);
		_exit(3);
	}
	status = 0;
	waited = waitpid(child, &status, 0);
	CHECK(waited == child);
	CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 7);
	resident->die = 0;
}

/* Check Sent Mail finds it: it is told as sent, and nothing more is sent. */
static void
window_check_found(
	void)
{
	struct test_account account;
	struct resident resident;
	char mail[PATH_MAX];
	char uuid[37];

	window_case(&account, &resident, "c1", mail, sizeof(mail));
	resident_unknown(&resident, "found a", uuid);
	CHECK(resident.taken_count == 1U);
	serving = &resident;
	window_outbox(mail, "found a");
	CHECK(window_has("It is not known whether this was sent."));
	CHECK(window_has("If it is sent again, it may arrive twice."));
	CHECK(window_has("Send Again..."));
	window_press("Check Sent Mail");
	window_for(1500);
	window_look();
	CHECK(window_has("It had been sent."));
	CHECK(!window_has("Outbox"));
	CHECK(resident.taken_count == 1U && resident.delivers == 1U);
	CHECK(receiver_count(OL_OP_RETRY, "") == 1U);
	CHECK(receiver_count(OL_OP_RETRY, "twice") == 0U);
	window_case_end(&account);
}

/* Check Sent Mail does not find it: it stays, with when it was looked for. */
static void
window_check_missing(
	void)
{
	struct test_account account;
	struct resident resident;
	char mail[PATH_MAX];
	char uuid[37];

	window_case(&account, &resident, "c2", mail, sizeof(mail));
	resident_unknown(&resident, "lost b", uuid);
	serving = &resident;
	window_outbox(mail, "lost b");
	window_press("Check Sent Mail");
	window_for(1500);
	window_look();
	CHECK(words_hold("Not found in Sent yet. Checked at "));
	CHECK(window_has("Check Sent Mail"));
	CHECK(resident.taken_count == 0U && resident.delivers == 1U);
	CHECK(receiver_count(OL_OP_RETRY, "") == 1U);
	CHECK(receiver_count(OL_OP_RETRY, "twice") == 0U);
	window_case_end(&account);
}

/* Check Sent Mail with the service away: it could not be checked, and nothing is sent. */
static void
window_check_offline(
	void)
{
	struct test_account account;
	struct resident resident;
	char mail[PATH_MAX];
	char uuid[37];

	window_case(&account, &resident, "c3", mail, sizeof(mail));
	resident_unknown(&resident, "lost c", uuid);
	resident.offline = 1;
	serving = &resident;
	window_outbox(mail, "lost c");
	window_press("Check Sent Mail");
	window_for(3000);
	window_look();
	CHECK(window_has("Could not check now."));
	CHECK(resident.taken_count == 0U && resident.delivers == 1U);
	CHECK(receiver_count(OL_OP_RETRY, "twice") == 0U);
	window_case_end(&account);
}

/* Send Again of an unknown one that did arrive: asked first, never by Enter; one copy. */
static void
window_again_found(
	void)
{
	struct test_account account;
	struct resident resident;
	char mail[PATH_MAX];
	char uuid[37];

	window_case(&account, &resident, "d1", mail, sizeof(mail));
	resident_unknown(&resident, "found d", uuid);
	serving = &resident;
	window_outbox(mail, "found d");

	/* Cancel, Enter and Esc send nothing. */
	window_press("Send Again...");
	CHECK(window_has("It may arrive twice."));
	CHECK(window_has("Send Again Although It May Arrive Twice"));
	window_press("Cancel");
	CHECK(!window_has("Send Again Although It May Arrive Twice"));
	window_press("Send Again...");
	window_key(KL_KEY_ENTER);
	CHECK(window_has("Send Again Although It May Arrive Twice"));
	window_key(KL_KEY_KPENTER);
	CHECK(window_has("Send Again Although It May Arrive Twice"));
	window_key(KL_KEY_ESC);
	CHECK(!window_has("Send Again Although It May Arrive Twice"));
	CHECK(receiver_count(OL_OP_RETRY, "") == 0U);

	/* Said yes: the one that was sent is not sent again. */
	window_press("Send Again...");
	window_press("Send Again Although It May Arrive Twice");
	window_for(1500);
	window_look();
	CHECK(receiver_count(OL_OP_RETRY, "\"twice\":1") == 1U);
	CHECK(receiver_count(OL_OP_RETRY, "") == 1U);
	CHECK(resident.taken_count == 1U && resident.delivers == 1U);
	CHECK(!window_has("Outbox"));
	window_case_end(&account);
}

/* Send Again of an unknown one that did not arrive: it is sent once. */
static void
window_again_missing(
	void)
{
	struct test_account account;
	struct resident resident;
	char mail[PATH_MAX];
	char uuid[37];

	window_case(&account, &resident, "d2", mail, sizeof(mail));
	resident_unknown(&resident, "lost e", uuid);
	resident.sound = 1;
	serving = &resident;
	window_outbox(mail, "lost e");
	window_press("Send Again...");
	window_press("Send Again Although It May Arrive Twice");
	window_for(1500);
	window_look();
	CHECK(receiver_count(OL_OP_RETRY, "\"twice\":1") == 1U);
	CHECK(resident.taken_count == 1U && resident.delivers == 2U);
	resident_run(&resident);
	CHECK(resident.taken_count == 1U && resident.delivers == 2U);
	CHECK(!window_has("Outbox"));
	window_case_end(&account);
}

/* The window or the resident stopped at any point: no second send comes by itself. */
static void
window_again_killed(
	void)
{
	struct test_account account;
	struct resident resident;
	char mail[PATH_MAX];
	char uuid[37];

	window_case(&account, &resident, "d3", mail, sizeof(mail));
	resident_unknown(&resident, "lost f", uuid);
	session_account = &account;
	session_resident = &resident;
	session_mail = mail;
	test_window(session_closed_asking);
	test_window(session_closed_saying_yes);
	test_window(session_opened_again);

	/* The resident stops in the middle of that send: started again, it does not send by itself. */
	resident_reopen(&resident);
	resident_die(&resident);
	resident_reopen(&resident);
	resident.sound = 1;
	resident_run(&resident);
	resident_run(&resident);
	CHECK(resident.delivers == 1U && resident.taken_count == 0U);
	CHECK(resident_seq(&resident, uuid) != 0U);
	test_account_close(&account);
}

/* Closed with the question open: nothing was asked. */
static void
session_closed_asking(
	void)
{
	serving = session_resident;
	window_outbox(session_mail, "lost f");
	window_press("Send Again...");
	window_close();
	resident_run(session_resident);
	CHECK(receiver_count(OL_OP_RETRY, "") == 0U);
	CHECK(session_resident->delivers == 1U);
	receiver_stop();
}

/* Closed right after saying yes: asked once. */
static void
session_closed_saying_yes(
	void)
{
	serving = session_resident;
	serving_hold = 1;
	window_outbox(session_mail, "lost f");
	window_press("Send Again...");
	window_click("Send Again Although It May Arrive Twice", 5);
	window_for(800);
	window_close();
	CHECK(receiver_count(OL_OP_RETRY, "") == 1U);
	CHECK(receiver_count(OL_OP_RETRY, "\"twice\":1") == 1U);
	receiver_stop();
}

/* The next window asks nothing by itself. */
static void
session_opened_again(
	void)
{
	serving = session_resident;
	serving_hold = 1;
	window_outbox(session_mail, "lost f");
	window_for(2000);
	CHECK(receiver_count(OL_OP_RETRY, "") == 0U);
	window_close();
	receiver_stop();
}

/* Send Again of a refused one: a RETRY without twice. */
static void
window_again_refused(
	void)
{
	struct test_account account;
	struct resident resident;
	char mail[PATH_MAX];
	char uuid[37];

	window_case(&account, &resident, "r1", mail, sizeof(mail));
	resident_refused(&resident, "address g", uuid);
	serving = &resident;
	window_outbox(mail, "address g");
	CHECK(window_has("The address was refused."));
	CHECK(window_has("Check it in Drafts."));
	CHECK(!window_has("Check Sent Mail"));
	window_press("Send Again");
	window_for(1500);
	window_look();
	CHECK(receiver_count(OL_OP_RETRY, "") == 1U);
	CHECK(receiver_count(OL_OP_RETRY, "twice") == 0U);
	CHECK(resident.taken_count == 0U);
	CHECK(window_has("The address was refused."));
	window_case_end(&account);
}

/* Discard: asked first, with what may have happened; EBUSY is told; a discarded one is never sent. */
static void
window_discard_unknown(
	void)
{
	struct test_account account;
	struct resident resident;
	char mail[PATH_MAX];
	char uuid[37];

	window_case(&account, &resident, "g1", mail, sizeof(mail));
	resident_unknown(&resident, "lost h", uuid);
	serving = &resident;
	window_outbox(mail, "lost h");
	window_press("Discard This Message...");
	CHECK(window_has("Discard this message?"));
	CHECK(words_hold("It may have arrived already."));
	CHECK(words_hold("not kept anywhere."));
	window_press("Cancel");
	CHECK(!window_has("Discard this message?"));
	CHECK(receiver_count(OL_OP_DISCARD, "") == 0U);

	serving_busy = 1;
	window_press("Discard This Message...");
	window_press("Discard");
	window_for(800);
	window_look();
	CHECK(window_has("The message is being sent now."));
	CHECK(window_has("Outbox"));
	serving_busy = 0;

	window_press("Discard This Message...");
	window_press("Discard");
	window_for(1500);
	window_look();
	CHECK(receiver_count(OL_OP_DISCARD, "") == 2U);
	CHECK(!window_has("Outbox"));
	resident.sound = 1;
	resident_run(&resident);
	CHECK(resident.taken_count == 0U && resident.delivers == 1U);
	window_case_end(&account);
}

/* A refused one has no doubt of arrival; one gone while asked about is not asked of the resident. */
static void
window_discard_gone(
	void)
{
	struct test_account account;
	struct resident resident;
	char mail[PATH_MAX];
	char uuid[37];
	uint64_t seq;
	int there;
	int error;

	window_case(&account, &resident, "g2", mail, sizeof(mail));
	resident_refused(&resident, "address j", uuid);
	serving = &resident;
	window_outbox(mail, "address j");
	window_press("Discard This Message...");
	CHECK(window_has("Discard this message?"));
	CHECK(!words_hold("It may have arrived"));
	seq = resident_seq(&resident, uuid);
	error = ol_queue_discard(account.queue, seq);
	CHECK(error == 0);
	receiver_notify("acct-a");
	window_for(1500);
	window_look();
	there = window_has("Discard");
	if (there)
		window_press("Discard");
	CHECK(receiver_count(OL_OP_DISCARD, "") == 0U);
	CHECK(!window_has("Discard this message?"));
	window_case_end(&account);
}

/* Details and Copy give the same words, without the service's secrets. */
static void
window_details(
	void)
{
	struct test_account account;
	struct resident resident;
	char mail[PATH_MAX];
	char copied[sizeof(window_copied)];
	char uuid[37];
	char *line;
	char *rest;
	const char *found;

	window_case(&account, &resident, "k1", mail, sizeof(mail));
	resident_refused(&resident, "address k", uuid);
	serving = &resident;
	window_outbox(mail, "address k");
	window_press("Details");
	CHECK(window_has("Close"));
	CHECK(window_has("Copy"));
	CHECK(!words_hold("SECRETQ"));
	window_copied[0] = '\0';
	window_press("Copy");
	(void)snprintf(copied, sizeof(copied), "%s", window_copied);
	CHECK(copied[0] != '\0');
	found = strstr(copied, "SECRETQ");
	CHECK(found == NULL);
	found = strstr(copied, "HTTP 400");
	CHECK(found != NULL);
	found = strstr(copied, "req-1");
	CHECK(found != NULL);
	found = strstr(copied, "https://a.example/x");
	CHECK(found != NULL);
	rest = copied;
	for (;;) {
		line = strsep(&rest, "\n");
		if (line == NULL)
			break;
		if (line[0] != '\0')
			CHECK(window_has(line));
	}
	window_press("Close");
	CHECK(!window_has("Copy"));
	window_press("Details");
	window_key(KL_KEY_ESC);
	CHECK(!window_has("Copy"));
	CHECK(receiver_count(OL_OP_RETRY, "") == 0U);
	window_case_end(&account);
}

/* The start opens the Outbox for a held one not yet seen, once; a broken record of what was seen is no harm. */
static void
window_start(
	void)
{
	struct test_account account;
	struct resident resident;
	char mail[PATH_MAX];
	char path[PATH_MAX + 64];
	char refused[37];
	char ok[37];
	const char *home;
	FILE *file;
	int closed;

	window_case(&account, &resident, "s1", mail, sizeof(mail));
	resident_refused(&resident, "address l", refused);
	resident_put(&resident, "ok m", 200, ok);
	resident_take(&resident);
	resident_run(&resident);
	resident_run(&resident);
	CHECK(resident.taken_count == 1U && strcmp(resident.taken[0], ok) == 0);
	session_account = &account;
	session_resident = &resident;
	session_mail = mail;
	test_window(session_start_first);
	test_window(session_start_again);

	/* A broken record: the Outbox again, then not again. */
	home = getenv("HOME");
	(void)snprintf(path, sizeof(path), "%s/.local/share/keiland/mail/seen.json", home);
	file = fopen(path, "w");
	CHECK(file != NULL);
	if (file != NULL) {
		(void)fputs("{{{", file);
		closed = fclose(file);
		CHECK(closed == 0);
	}
	test_window(session_start_broken);
	test_window(session_start_after);
	test_account_close(&account);
}

/* Opens a window on the case's directory. */
static void
session_start_first(
	void)
{
	receiver_start(session_mail);
	receiver_status_account("acct-a");
	window_status("", "idle", 1700000000, -1, 0);
	window_open();
	window_for(1500);
	window_look();
	CHECK(window_has("To: friend@example.com"));
	CHECK(window_has("address l"));
	window_close();
	receiver_stop();
}

/* Seen: the inbox this time, and new mail comes though one is held. */
static void
session_start_again(
	void)
{
	receiver_start(session_mail);
	receiver_status_account("acct-a");
	window_status("", "idle", 1700000000, -1, 0);
	window_open();
	window_for(1500);
	window_look();
	CHECK(window_has("Arrived"));
	CHECK(!window_has("To: friend@example.com"));
	test_put(session_account, session_account->inbox, "Later", 2000);
	receiver_notify("acct-a");
	window_for(1500);
	window_look();
	CHECK(window_has("Later"));

	/* The status line counts it, and a press there shows the Outbox. */
	window_press("1 message could not be sent");
	CHECK(window_has("To: friend@example.com"));
	window_close();
	receiver_stop();
}

/* The record broken: the Outbox once more. */
static void
session_start_broken(
	void)
{
	receiver_start(session_mail);
	receiver_status_account("acct-a");
	window_status("", "idle", 1700000000, -1, 0);
	window_open();
	window_for(1500);
	window_look();
	CHECK(window_has("To: friend@example.com"));
	window_close();
	receiver_stop();
}

/* And written anew: the inbox after it. */
static void
session_start_after(
	void)
{
	receiver_start(session_mail);
	receiver_status_account("acct-a");
	window_status("", "idle", 1700000000, -1, 0);
	window_open();
	window_for(1500);
	window_look();
	CHECK(!window_has("To: friend@example.com"));
	window_close();
	receiver_stop();
}

/* No resident: it is said, and only Details can be pressed. */
static void
window_start_absent(
	void)
{
	struct test_account account;
	struct resident resident;
	char mail[PATH_MAX];
	char word[17];
	char uuid[37];
	unsigned state;

	window_case(&account, &resident, "s2", mail, sizeof(mail));
	resident_unknown(&resident, "lost n", uuid);
	window_open();
	window_for(2500);
	window_look();
	CHECK(window_has("To: friend@example.com"));
	window_press("lost n");
	CHECK(words_hold("Mail is not being updated right now."));
	window_press("Check Sent Mail");
	CHECK(!window_has("Checking..."));
	window_press("Send Again...");
	CHECK(!window_has("Send Again Although It May Arrive Twice"));
	window_press("Discard This Message...");
	CHECK(!window_has("Discard this message?"));
	window_press("Details");
	CHECK(window_has("Close"));
	window_press("Close");
	window_close();
	state = resident_state(&resident, uuid, word, sizeof(word));
	CHECK(state == OL_CHANGE_BLOCKED && strcmp(word, "unknown") == 0);
	test_account_close(&account);
}

/* The narrowest window: the buttons wrap inside the reader, long words are cut. */
static void
window_narrow(
	void)
{
	static const char *const long_receiver = "a.very.long.receiver.name.that.goes.on.and.on@a-rather-long-domain.example.com";
	static const char *const buttons[] = { "Check Sent Mail", "Send Again...", "Discard This Message...", "Details" };
	struct test_account account;
	struct resident resident;
	const struct test_word *word;
	char mail[PATH_MAX];
	char uuid[37];
	size_t at;

	window_case(&account, &resident, "n1", mail, sizeof(mail));
	put_receiver = long_receiver;
	resident_unknown(&resident, "lost and a very long subject that does not fit in one narrow line of the reader at all", uuid);
	put_receiver = "friend@example.com";
	shown_width = 400U;
	shown_height = 740U;
	serving = &resident;
	receiver_start(mail);
	receiver_status_account("acct-a");
	window_status("", "idle", 1700000000, -1, 0);
	window_open();
	window_for(1500);
	window_look();
	window_picture("outbox-narrow-list");
	for (at = 0; at < word_count; at++) {
		if (strncmp(words[at].text, "To: a.very", 10) == 0)
			window_click(words[at].text, 5);
	}
	window_for(800);
	window_look();
	window_picture("outbox-narrow-reader");
	for (at = 0; at < sizeof(buttons) / sizeof(buttons[0]); at++) {
		word = window_word(buttons[at]);
		CHECK(word != NULL && word->x >= 0 && word->x < 400);
	}
	for (at = 0; at < word_count; at++)
		CHECK(words[at].x >= 0 && words[at].x < 400);
	window_press("Details");
	window_picture("outbox-narrow-details");
	CHECK(window_has("Close"));
	window_press("Close");
	window_case_end(&account);
	shown_width = 1180U;
	shown_height = 740U;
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
	printf("words done\n");
	test_row_words();
	test_outbox_read();
	test_outbox_at_work();
	test_window(window_outbox_goes);
	printf("outbox rows done\n");
	test_window(window_put_placed);
	printf("put placed\n");
	test_window(window_put_not_placed);
	printf("put not placed\n");
	test_window(window_put_unknown_changed);
	printf("put unknown, changed\n");
	test_window(window_put_unknown_kept);
	printf("put unknown, kept\n");
	test_window(window_put_unknown_same);
	printf("put unknown, same\n");
	test_window(window_put_unknown_sent);
	printf("put unknown, sent\n");
	test_window(window_put_unknown_sent_changed);
	printf("put unknown, sent, changed\n");
	test_window(window_put_unknown_discarded);
	printf("put unknown, discarded\n");
	window_reopen_unknown_changed();
	printf("opened again, changed\n");
	window_reopen_unknown_same();
	printf("opened again, same\n");
	window_reopen_unnoted();
	printf("opened again, unnoted\n");
	printf("put faults done\n");
	test_window(window_check_found);
	test_window(window_check_missing);
	test_window(window_check_offline);
	printf("check done\n");
	test_window(window_again_found);
	test_window(window_again_missing);
	test_window(window_again_killed);
	printf("send again unknown done\n");
	test_window(window_again_refused);
	printf("send again refused done\n");
	test_window(window_discard_unknown);
	test_window(window_discard_gone);
	printf("discard done\n");
	test_window(window_details);
	printf("details done\n");
	test_window(window_start);
	test_window(window_start_absent);
	printf("start done\n");
	test_window(window_narrow);
	printf("narrow done\n");

	/* Reports the failures. */
	if (failures != 0) {
		printf("mailer-outbox: FAIL (%d)\n", failures);
		return 1;
	}

	printf("mailer-outbox: PASS\n");
	return 0;
}
