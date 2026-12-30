/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the rules of sending a message (mailsync/send.c), with the
 * real table and the real queue and a service made of C functions.
 *
 * The service counts in files of its directory what it has taken: drafts, the
 * last requests it accepted, copies into Sent and drafts removed.  A child
 * process may die at any step, so the counts must survive it.  The last
 * requests accepted are what reaches a receiver: they must never be two
 * unless the user chose to send again.
 *
 * S1 to S10 are the cases of the rules; K1 kills the sender at every step.
 * No name of a real account or server is used.
 */

#include "userland/desktop/libonline/db.h"
#include "userland/desktop/libonline/queue.h"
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

/* The clock the sending sees starts here. */
#define TEST_EPOCH	1700000000LL

/* The uuid of the draft the letter was written in. */
#define LETTER_DRAFT	"11111111-2222-4333-8444-555555555555"

/* What the service answers a last request with. */
#define ANSWER_OK		0	/* taken, and the answer says so */
#define ANSWER_CUT_TAKEN	1	/* taken, and the answer is cut */
#define ANSWER_CUT_LOST		2	/* cut, and never taken */
#define ANSWER_429		3
#define ANSWER_401		4
#define ANSWER_404		5
#define ANSWER_UNLISTED		6	/* 400 with a code not in the table */
#define ANSWER_500		7
#define ANSWER_503		8
#define ANSWER_LISTED		9	/* 400 with a code of the table */
#define ANSWER_OFFLINE		10	/* nothing left this computer */

/* The service of one scenario. */
struct fake {
	char directory[PATH_ROOM];	/* the service's counts */
	int smtp;			/* no draft; a copy into Sent */
	int answer_first;		/* the answer to the first last request */
	int answer_later;		/* and to every later one */
	int proof;			/* arrived() finds what was accepted */
	int copy_first;			/* kind of the first copy's outcome, OL_DONE: it works */
	int copy_later;
	int prepare_first;		/* kind of the first prepare's outcome */
	int prepare_later;
	int arrived_kind;		/* kind of arrived's outcome */
	int commit_fails;		/* the table fails at the commit before the request */
};

/* One account being tested. */
struct account {
	char directory[PATH_ROOM];
	struct ol_db *db;
	struct ol_queue *queue;
	struct mail_sending sending;
	struct mail_sender sender;
	int now_answer;
};

static int failures;
static struct fake service;
static int64_t test_time = TEST_EPOCH;
static const char *test_root;
static int scenario_number;

/* The fault injection of the table. */
static int pwrite_fail_once;

/* The step counter of the kill test. */
static int step_count;
static int crash_at;
static const char *crash_tag;

#define CHECK(condition) do { \
	if (!(condition)) { \
		failures++; \
		fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition); \
	} \
} while (0)

/* ----- fault and stop hooks ----- */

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
	if (crash_tag != NULL && strcmp(crash_tag, tag) == 0)
		_exit(7);
	step();
}

void
ol_test_stop_hook(
	const char *tag)
{
	(void)tag;
	step();
}

ssize_t
ol_db_test_pwrite(
	int fd,
	const void *buf,
	size_t count,
	off_t offset)
{
	if (pwrite_fail_once != 0) {
		pwrite_fail_once = 0;
		errno = ENOSPC;
		return -1;
	}
	return pwrite(fd, buf, count, offset);
}

int
ol_db_test_fsync(
	int fd)
{
	return fsync(fd);
}

int
ol_db_test_ftruncate(
	int fd,
	off_t length)
{
	return ftruncate(fd, length);
}

int
ol_db_test_rename(
	const char *old_path,
	const char *new_path)
{
	return rename(old_path, new_path);
}

void
ol_db_test_compact_stage(
	int stage)
{
	(void)stage;
}

/* ----- the service ----- */

static void
note(
	const char *name)
{
	char path[PATH_ROOM + 64];
	int fd;

	snprintf(path, sizeof(path), "%s/%s", service.directory, name);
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

	snprintf(path, sizeof(path), "%s/%s", service.directory, name);
	if (stat(path, &st) != 0)
		return 0;
	return (int)(st.st_size / 2);
}

static int
fake_prepare(
	void *context,
	struct mail_sending *sending,
	const struct ol_change *change,
	const char *payload,
	struct mail_stage *stage,
	struct ol_outcome *outcome)
{
	int kind;

	(void)context;
	(void)payload;
	step();
	note("prepares");
	kind = count("prepares") == 1 ? service.prepare_first : service.prepare_later;

	/* The answer may be cut before anything is kept. */
	if (kind != OL_DONE) {
		outcome->kind = (unsigned)kind;
		return 0;
	}

	/* Makes the draft once, then adds the file to it. */
	if (stage->draft == NULL) {
		note("drafts");
		stage->draft = strdup("draft-1");
		if (stage->draft == NULL)
			exit(2);
		stage->stage = MAIL_STAGE_DRAFT;
		if (mail_stage_store(sending, change, stage) != 0) {
			outcome->kind = OL_FAILED;
			return 0;
		}
		step();
	}
	stage->attached = 1U;
	if (stage->stage == MAIL_STAGE_NONE)
		stage->stage = MAIL_STAGE_DRAFT;
	if (mail_stage_store(sending, change, stage) != 0) {
		outcome->kind = OL_FAILED;
		return 0;
	}
	step();
	outcome->kind = OL_DONE;
	return 0;
}

static unsigned
fake_deliver(
	void *context,
	struct mail_sending *sending,
	const struct ol_change *change,
	const char *payload,
	const struct mail_stage *stage,
	struct ol_outcome *outcome)
{
	static const char *const refused[] = { "BadReceiver", "address", NULL };
	int answer;

	(void)context;
	(void)change;
	(void)payload;
	(void)stage;
	step();

	/* The last request is made only once SEND is on disk. */
	if (service.commit_fails != 0) {
		service.commit_fails = 0;
		pwrite_fail_once = 1;
	}
	if (mail_send_commit(sending) != 0) {
		outcome->kind = OL_FAILED;
		return MAIL_DELIVER_NOT_ASKED;
	}
	step();
	note("calls");
	answer = count("calls") == 1 ? service.answer_first : service.answer_later;

	/* What the service does with it, and what it says. */
	outcome->reply.sent = 1;
	switch (answer) {
	case ANSWER_OK:
		note("requests");
		outcome->status = 202;
		outcome->kind = OL_DONE;
		break;
	case ANSWER_CUT_TAKEN:
		note("requests");
		outcome->status = 0;
		outcome->kind = OL_UNKNOWN;
		break;
	case ANSWER_CUT_LOST:
		outcome->status = 0;
		outcome->kind = OL_UNKNOWN;
		break;
	case ANSWER_429:
		outcome->status = 429;
		outcome->kind = OL_WAIT;
		break;
	case ANSWER_401:
		outcome->status = 401;
		outcome->kind = OL_SIGN_IN;
		break;
	case ANSWER_404:
		outcome->status = 404;
		outcome->kind = OL_MISSING;
		break;
	case ANSWER_UNLISTED:
		outcome->status = 400;
		outcome->kind = OL_REFUSED;
		snprintf(outcome->word, sizeof(outcome->word), "Surprise");
		break;
	case ANSWER_500:
		outcome->status = 500;
		outcome->kind = OL_SERVER;
		break;
	case ANSWER_503:
		outcome->status = 503;
		outcome->kind = OL_SERVER;
		break;
	case ANSWER_LISTED:
		outcome->status = 400;
		outcome->kind = OL_REFUSED;
		snprintf(outcome->word, sizeof(outcome->word), "BadReceiver");
		break;
	default:
		outcome->status = 0;
		outcome->reply.sent = 0;
		outcome->kind = OL_OFFLINE;
		break;
	}
	step();
	return mail_deliver_of(outcome, refused);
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
	step();
	outcome->kind = (unsigned)service.arrived_kind;
	if (service.proof != 0 && count("requests") > 0)
		return MAIL_ARRIVED;
	return MAIL_NO_PROOF;
}

static void
fake_copy(
	void *context,
	const struct ol_change *change,
	const char *payload,
	struct ol_outcome *outcome)
{
	int kind;

	(void)context;
	(void)change;
	step();
	note("copy_calls");
	kind = count("copy_calls") == 1 ? service.copy_first : service.copy_later;
	outcome->kind = (unsigned)kind;
	if (kind == OL_DONE) {
		if (access(payload, R_OK) != 0)
			exit(2);
		note("copies");
	}
	step();
}

static void
fake_drop(
	void *context,
	const struct mail_stage *stage)
{
	(void)context;
	step();
	if (stage->draft != NULL)
		note("drops");
	step();
}

/* ----- the queue's table of a send ----- */

static unsigned
queue_how(
	void *context,
	const struct ol_change *change)
{
	(void)context;
	(void)change;
	return OL_HOW_PROBE;
}

static void
queue_send(
	void *context,
	struct ol_change *change,
	const void *item,
	size_t length,
	struct ol_settle *settle,
	struct ol_outcome *outcome)
{
	struct account *account = context;

	(void)item;
	(void)length;
	(void)settle;
	mail_send(&account->sending, change, outcome);
}

static unsigned
queue_probe(
	void *context,
	struct ol_change *change,
	struct ol_settle *settle,
	struct ol_outcome *outcome)
{
	struct account *account = context;

	(void)settle;
	return mail_send_probe(&account->sending, change, outcome);
}

static void
queue_now(
	void *context,
	const struct ol_change *change,
	struct ol_settle *settle,
	struct ol_outcome *outcome)
{
	struct account *account = context;

	(void)settle;
	account->now_answer = (int)mail_send_now(&account->sending, change, outcome);
}

static int
queue_same(
	void *context,
	const struct ol_change *change,
	const struct ol_settle *settle)
{
	struct account *account = context;

	(void)change;
	(void)settle;
	return account->now_answer == (int)MAIL_ARRIVED;
}

static unsigned
queue_conflict(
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

static const struct ol_queue_ops queue_ops = {
	queue_how, queue_send, queue_probe, queue_now, queue_same, queue_conflict, NULL, NULL
};

static int64_t
test_clock(
	void)
{
	return test_time;
}

/* ----- the account ----- */

static void
account_open(
	struct account *account)
{
	char path[PATH_ROOM + 64];
	unsigned damaged;

	snprintf(path, sizeof(path), "%s/data.db", account->directory);
	if (ol_db_open(path, OL_DB_WRITE, &account->db, &damaged) != 0)
		exit(2);
	if (ol_queue_open(account->db, account->directory, 0U, &queue_ops, account, &account->queue) != 0)
		exit(2);
	account->sender.prepare = service.smtp != 0 ? NULL : fake_prepare;
	account->sender.deliver = fake_deliver;
	account->sender.arrived = fake_arrived;
	account->sender.copy = service.smtp != 0 ? fake_copy : NULL;
	account->sender.drop = service.smtp != 0 ? NULL : fake_drop;
	account->sender.own_outbox = service.smtp;
	account->sending.db = account->db;
	account->sending.directory = account->directory;
	account->sending.sender = &account->sender;
	account->sending.context = account;
	account->sending.now = test_clock;
}

static void
account_close(
	struct account *account)
{
	ol_queue_close(account->queue);
	ol_db_close(account->db);
	account->queue = NULL;
	account->db = NULL;
}

/* A new scenario: a new account and a new service. */
static void
scenario(
	struct account *account,
	int smtp)
{
	char path[PATH_ROOM + 64];

	scenario_number++;
	memset(&service, 0, sizeof(service));
	memset(account, 0, sizeof(*account));
	service.smtp = smtp;
	test_time = TEST_EPOCH;
	step_count = 0;
	crash_at = 0;
	crash_tag = NULL;
	pwrite_fail_once = 0;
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
	account_open(account);
}

/* The change of one letter, with its file in the account's directory. */
static void
letter_change(
	struct account *account,
	struct ol_change *change,
	int *file)
{
	static const char *const receivers[] = { "someone@example.invalid" };
	static const char text[] = "Subject: test\r\n\r\nbody\r\n";
	struct mb_letter letter;
	char path[PATH_ROOM + 64];
	int fd;

	memset(&letter, 0, sizeof(letter));
	letter.message_id = "<one@example.invalid>";
	letter.from = "me@example.invalid";
	letter.to = receivers;
	letter.to_count = 1U;
	letter.subject = "test";
	letter.draft = LETTER_DRAFT;
	if (mb_change_send(&letter, change) != 0)
		exit(2);
	snprintf(path, sizeof(path), "%s/letter", account->directory);
	fd = open(path, O_RDWR | O_CREAT | O_TRUNC, 0600);
	if (fd < 0 || write(fd, text, sizeof(text) - 1U) != (ssize_t)(sizeof(text) - 1U))
		exit(2);
	if (lseek(fd, 0, SEEK_SET) != 0)
		exit(2);
	change->payload_size = sizeof(text) - 1U;
	*file = fd;
}

/* Queues one letter and gives its uuid. */
static void
queue_letter(
	struct account *account,
	char uuid[37])
{
	struct ol_change change;
	unsigned taken;
	int file;

	letter_change(account, &change, &file);
	uuid[0] = '\0';
	CHECK(ol_incoming_put(account->directory, &change, file, uuid) == 0);
	close(file);
	ol_change_clear(&change);
	taken = 0U;
	CHECK(ol_queue_take(account->queue, &taken) == 0);
	CHECK(taken == 1U);
}

static void
run(
	struct account *account)
{
	int64_t next;
	int again;

	CHECK(ol_queue_run(account->queue, NULL, &next, &again) == 0);
}

/* The one change of the queue: 0 when it is done. */
static int
waiting_change(
	struct account *account,
	struct ol_change *change)
{
	memset(change, 0, sizeof(*change));
	return ol_queue_next(account->queue, NULL, 0U, change) == 0;
}

static int
is_done(
	struct account *account)
{
	struct ol_change change;
	int there;

	there = waiting_change(account, &change);
	ol_change_clear(&change);
	return there == 0;
}

static int
is_blocked(
	struct account *account,
	const char *word)
{
	struct ol_change change;
	int there;
	int matches;

	there = waiting_change(account, &change);
	matches = there != 0 && change.state == OL_CHANGE_BLOCKED && strcmp(change.error, word) == 0;
	ol_change_clear(&change);
	return matches;
}

/*
 * Runs until the change is done or waits for the user, as a resident that is
 * started again every eleven minutes would.
 */
static void
drive(
	struct account *account)
{
	struct ol_change change;
	int there;
	int blocked;
	int turn;

	for (turn = 0; turn < 12; turn++) {
		run(account);
		there = waiting_change(account, &change);
		blocked = there != 0 && change.state == OL_CHANGE_BLOCKED;
		ol_change_clear(&change);
		if (there == 0 || blocked != 0)
			return;
		account_close(account);
		account_open(account);
		test_time += 660;
	}
}

static void
retry(
	struct account *account,
	int twice)
{
	struct ol_change change;

	if (waiting_change(account, &change) != 0)
		CHECK(ol_queue_retry(account->queue, change.seq, twice) == 0);
	ol_change_clear(&change);
}

static size_t
send_records(
	struct account *account)
{
	return ol_db_count(account->db, "k/send/");
}

/* ----- the cases ----- */

static void
test_s1(
	void)
{
	struct account account;
	char uuid[37];
	char found[37];
	int64_t at;
	int smtp;

	for (smtp = 0; smtp < 2; smtp++) {
		scenario(&account, smtp);
		queue_letter(&account, uuid);
		run(&account);
		CHECK(is_done(&account));
		CHECK(count("requests") == 1);
		CHECK(count("copies") == (smtp != 0 ? 1 : 0));
		CHECK(count("drafts") == (smtp != 0 ? 0 : 1));
		CHECK(send_records(&account) == 0U);
		CHECK(mb_sent_draft_read(account.db, LETTER_DRAFT, found, &at) == 0);
		CHECK(strcmp(found, uuid) == 0);
		CHECK(at == TEST_EPOCH);
		CHECK(mb_sent_draft_read(account.db, "99999999-2222-4333-8444-555555555555", found, &at) == ENOENT);
		account_close(&account);
	}
}

/* Puts bytes where a send's record is. */
static void
put_record(
	struct account *account,
	const char *uuid,
	const char *bytes)
{
	struct ol_batch *batch;
	char key[64];

	snprintf(key, sizeof(key), "k/send/%s", uuid);
	CHECK(ol_batch_new(&batch) == 0);
	CHECK(ol_batch_put(batch, key, bytes, strlen(bytes)) == 0);
	CHECK(ol_db_commit(account->db, batch) == 0);
	ol_batch_free(batch);
}

static void
test_s2(
	void)
{
	static const char *const damaged[] = { "not a record", "{\"v\":2,\"stage\":\"draft\"}", "{\"v\":1,\"stage\":\"other\"}" };
	struct account account;
	struct mail_stage stage;
	struct mail_stage back;
	struct ol_change change;
	struct ol_outcome outcome;
	char uuid[37];
	size_t at;
	int file;

	/* Every field comes back as it was written. */
	scenario(&account, 0);
	letter_change(&account, &change, &file);
	close(file);
	snprintf(change.uuid, sizeof(change.uuid), "%s", "22222222-2222-4333-8444-555555555555");
	memset(&stage, 0, sizeof(stage));
	stage.stage = MAIL_STAGE_SEND;
	stage.draft = strdup("abc==");
	stage.attached = 3U;
	stage.since = TEST_EPOCH - 5;
	stage.maybe = 1;
	stage.told = 1;
	stage.copies = 2U;
	CHECK(mail_stage_store(&account.sending, &change, &stage) == 0);
	CHECK(mail_stage_read(account.db, change.uuid, &back) == 0);
	CHECK(back.stage == MAIL_STAGE_SEND && strcmp(back.draft, "abc==") == 0 && back.attached == 3U);
	CHECK(back.since == TEST_EPOCH - 5 && back.maybe == 1 && back.told == 1 && back.copies == 2U);
	mail_stage_clear(&back);

	/* maybe stays. */
	stage.maybe = 0;
	stage.stage = MAIL_STAGE_DRAFT;
	CHECK(mail_stage_store(&account.sending, &change, &stage) == 0);
	CHECK(mail_stage_read(account.db, change.uuid, &back) == 0);
	CHECK(back.maybe == 1 && back.stage == MAIL_STAGE_DRAFT);
	mail_stage_clear(&back);
	mail_stage_clear(&stage);
	CHECK(mail_stage_read(account.db, "33333333-2222-4333-8444-555555555555", &back) == ENOENT);
	ol_change_clear(&change);
	account_close(&account);

	/* A damaged or newer record sends nothing. */
	for (at = 0U; at < sizeof(damaged) / sizeof(damaged[0]); at++) {
		scenario(&account, 0);
		queue_letter(&account, uuid);
		put_record(&account, uuid, damaged[at]);
		CHECK(mail_stage_read(account.db, uuid, &back) != 0);
		drive(&account);
		CHECK(is_blocked(&account, "unknown"));
		CHECK(count("requests") == 0);
		CHECK(count("calls") == 0);

		memset(&outcome, 0, sizeof(outcome));
		letter_change(&account, &change, &file);
		close(file);
		snprintf(change.uuid, sizeof(change.uuid), "%s", uuid);
		change.payload = strdup(uuid);
		put_record(&account, uuid, damaged[at]);
		mail_send(&account.sending, &change, &outcome);
		CHECK(outcome.kind == OL_UNKNOWN);
		CHECK(count("calls") == 0);
		ol_change_clear(&change);
		account_close(&account);
	}
}

/* The first request is taken and its answer cut; the send waits for the user. */
static void
cut_and_wait(
	struct account *account,
	int smtp)
{
	char uuid[37];

	scenario(account, smtp);
	service.answer_first = ANSWER_CUT_TAKEN;
	queue_letter(account, uuid);
	drive(account);
	CHECK(is_blocked(account, "unknown"));
	CHECK(count("requests") == 1);
}

static void
test_s3(
	void)
{
	struct account account;
	int smtp;
	int turn;

	for (smtp = 0; smtp < 2; smtp++) {
		cut_and_wait(&account, smtp);
		for (turn = 0; turn < 10; turn++) {
			retry(&account, 0);
			drive(&account);
			CHECK(is_blocked(&account, "unknown"));
		}
		CHECK(count("requests") == 1);
		CHECK(count("drops") == 0);
		service.proof = 1;
		retry(&account, 0);
		drive(&account);
		CHECK(is_done(&account));
		CHECK(count("requests") == 1);
		account_close(&account);
	}
}

static void
test_s4(
	void)
{
	static const int second[] = { ANSWER_429, ANSWER_401 };
	struct account account;
	pid_t child;
	size_t at;
	int status;
	int smtp;

	/* Knowing it may arrive twice sends it once more. */
	for (smtp = 0; smtp < 2; smtp++) {
		cut_and_wait(&account, smtp);
		retry(&account, 1);
		drive(&account);
		CHECK(is_done(&account));
		CHECK(count("requests") == 2);
		CHECK(count("copies") == (smtp != 0 ? 1 : 0));
		account_close(&account);
	}

	/* The second try ends early: it does not try a third by itself. */
	for (at = 0U; at < sizeof(second) / sizeof(second[0]); at++) {
		cut_and_wait(&account, 0);
		service.answer_later = second[at];
		retry(&account, 1);
		drive(&account);
		CHECK(is_blocked(&account, "unknown"));
		CHECK(count("requests") == 1);
		CHECK(count("calls") == 2);
		account_close(&account);
	}

	/* Cut at the preparing. */
	cut_and_wait(&account, 0);
	service.prepare_later = OL_UNKNOWN;
	retry(&account, 1);
	drive(&account);
	CHECK(is_blocked(&account, "unknown"));
	CHECK(count("requests") == 1);
	account_close(&account);

	/* Killed once the second try has kept the draft: no third try by itself. */
	cut_and_wait(&account, 0);
	service.answer_later = ANSWER_OK;
	retry(&account, 1);
	account_close(&account);
	fflush(NULL);
	child = fork();
	if (child == 0) {
		crash_tag = "send_after_commit";
		account_open(&account);
		drive(&account);
		_exit(0);
	}
	CHECK(child > 0 && waitpid(child, &status, 0) == child);
	CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 7);
	account_open(&account);
	drive(&account);
	CHECK(is_blocked(&account, "unknown"));
	CHECK(count("requests") == 1);
	CHECK(count("calls") == 1);
	account_close(&account);
}

static void
test_s5(
	void)
{
	static const int unsure[] = { ANSWER_404, ANSWER_UNLISTED, ANSWER_500, ANSWER_503, ANSWER_CUT_LOST };
	static const int early[] = { ANSWER_429, ANSWER_401, ANSWER_OFFLINE };
	struct account account;
	char uuid[37];
	size_t at;
	int smtp;

	/* What is not known is never sent again. */
	for (smtp = 0; smtp < 2; smtp++) {
		for (at = 0U; at < sizeof(unsure) / sizeof(unsure[0]); at++) {
			scenario(&account, smtp);
			service.answer_first = unsure[at];
			queue_letter(&account, uuid);
			drive(&account);
			CHECK(is_blocked(&account, "unknown"));
			retry(&account, 0);
			drive(&account);
			CHECK(is_blocked(&account, "unknown"));
			CHECK(count("calls") == 1);
			CHECK(count("requests") == 0);
			CHECK(count("drops") == 0);
			account_close(&account);
		}

		/* Turned away before it was looked at: it goes later. */
		for (at = 0U; at < sizeof(early) / sizeof(early[0]); at++) {
			scenario(&account, smtp);
			service.answer_first = early[at];
			queue_letter(&account, uuid);
			drive(&account);
			CHECK(is_done(&account));
			CHECK(count("requests") == 1);
			CHECK(count("calls") == 2);
			account_close(&account);
		}
	}

	/* A refusal of the table: the draft goes, and a new try sends once. */
	scenario(&account, 0);
	service.answer_first = ANSWER_LISTED;
	queue_letter(&account, uuid);
	drive(&account);
	CHECK(is_blocked(&account, "address"));
	CHECK(count("drops") == 1);
	CHECK(count("requests") == 0);
	retry(&account, 0);
	drive(&account);
	CHECK(is_done(&account));
	CHECK(count("requests") == 1);
	CHECK(count("drafts") == 2);
	account_close(&account);
}

static void
test_s6(
	void)
{
	struct account account;
	struct mail_stage stage;
	char uuid[37];
	int smtp;

	for (smtp = 0; smtp < 2; smtp++) {
		scenario(&account, smtp);
		service.commit_fails = 1;
		queue_letter(&account, uuid);
		run(&account);
		CHECK(count("calls") == 0);
		CHECK(count("requests") == 0);
		CHECK(!is_done(&account));
		if (mail_stage_read(account.db, uuid, &stage) == 0) {
			CHECK(stage.stage != MAIL_STAGE_SEND);
			mail_stage_clear(&stage);
		}
		retry(&account, 0);
		drive(&account);
		CHECK(is_done(&account));
		CHECK(count("requests") == 1);
		account_close(&account);
	}
}

static void
test_s7(
	void)
{
	struct account account;
	char uuid[37];
	int turn;

	/* Away for the copy: it follows, and the message is sent once. */
	scenario(&account, 1);
	service.copy_first = OL_OFFLINE;
	queue_letter(&account, uuid);
	drive(&account);
	CHECK(is_done(&account));
	CHECK(count("requests") == 1);
	CHECK(count("copies") == 1);
	account_close(&account);

	/* A copy that keeps failing is given up, without a word of failure. */
	scenario(&account, 1);
	service.copy_first = OL_FAILED;
	service.copy_later = OL_REFUSED;
	queue_letter(&account, uuid);
	for (turn = 0; turn < 4; turn++) {
		run(&account);
		retry(&account, 0);
	}
	drive(&account);
	CHECK(is_done(&account));
	CHECK(count("requests") == 1);
	CHECK(count("copy_calls") == 3);
	CHECK(count("copies") == 0);
	account_close(&account);

	/* While the copy waits, a new try does not send again. */
	scenario(&account, 1);
	service.copy_first = OL_OFFLINE;
	service.copy_later = OL_OFFLINE;
	queue_letter(&account, uuid);
	run(&account);
	for (turn = 0; turn < 3; turn++) {
		retry(&account, 0);
		run(&account);
		CHECK(!is_blocked(&account, "unknown"));
	}
	CHECK(count("requests") == 1);
	service.copy_later = OL_DONE;
	drive(&account);
	CHECK(is_done(&account));
	CHECK(count("requests") == 1);
	CHECK(count("copies") == 1);
	account_close(&account);
}

/* A change built by hand, with its file, outside the queue. */
static void
direct_change(
	struct account *account,
	struct ol_change *change)
{
	char path[PATH_ROOM + 128];
	int file;
	int fd;

	letter_change(account, change, &file);
	close(file);
	change->payload = strdup(change->uuid);
	snprintf(path, sizeof(path), "%s/payload/%s", account->directory, change->uuid);
	fd = open(path, O_WRONLY | O_CREAT, 0600);
	if (fd < 0)
		exit(2);
	close(fd);
}

static void
test_s8(
	void)
{
	struct account account;
	struct mail_stage stage;
	struct ol_change change;
	struct ol_outcome outcome;
	unsigned answer;

	scenario(&account, 0);
	direct_change(&account, &change);
	change.unsure = 1;
	change.first_sent = 0;
	memset(&outcome, 0, sizeof(outcome));
	answer = mail_send_probe(&account.sending, &change, &outcome);
	CHECK(outcome.kind == OL_DONE && answer == OL_PROBE_CANNOT_TELL);
	CHECK(mail_stage_read(account.db, change.uuid, &stage) == 0);
	CHECK(stage.maybe == 1);
	mail_stage_clear(&stage);
	mail_send(&account.sending, &change, &outcome);
	CHECK(outcome.kind == OL_UNKNOWN);
	CHECK(count("calls") == 0);

	/* The same, not damaged, with nothing kept: it can be sent. */
	ol_change_clear(&change);
	direct_change(&account, &change);
	change.unsure = 1;
	change.first_sent = TEST_EPOCH;
	answer = mail_send_probe(&account.sending, &change, &outcome);
	CHECK(outcome.kind == OL_DONE && answer == OL_PROBE_NOT_DONE);
	ol_change_clear(&change);
	account_close(&account);
}

static void
test_s9(
	void)
{
	static const int64_t ages[] = { 0, 540, 660, -60, TEST_EPOCH };
	static const unsigned expected[] = { OL_PROBE_LATER, OL_PROBE_LATER, OL_PROBE_CANNOT_TELL, OL_PROBE_CANNOT_TELL, OL_PROBE_CANNOT_TELL };
	struct account account;
	struct mail_stage stage;
	struct ol_change change;
	struct ol_outcome outcome;
	unsigned answer;
	size_t at;

	for (at = 0U; at < sizeof(ages) / sizeof(ages[0]); at++) {
		scenario(&account, 0);
		direct_change(&account, &change);
		memset(&stage, 0, sizeof(stage));
		stage.stage = MAIL_STAGE_SEND;
		stage.since = TEST_EPOCH - ages[at];
		CHECK(mail_stage_store(&account.sending, &change, &stage) == 0);
		memset(&outcome, 0, sizeof(outcome));
		answer = mail_send_probe(&account.sending, &change, &outcome);
		CHECK(outcome.kind == OL_DONE);
		CHECK(answer == expected[at]);
		change.restart = 1;
		answer = mail_send_probe(&account.sending, &change, &outcome);
		CHECK(answer == OL_PROBE_CANNOT_TELL);
		service.proof = 1;
		note("requests");
		answer = mail_send_probe(&account.sending, &change, &outcome);
		CHECK(answer == OL_PROBE_DONE);
		ol_change_clear(&change);
		account_close(&account);
	}
}

static void
test_s10(
	void)
{
	struct account account;
	struct mail_stage stage;
	struct ol_change change;
	struct ol_outcome outcome;

	/* A server of its own: its troubles hold back the sends only. */
	scenario(&account, 1);
	account.sender.prepare = fake_prepare;
	direct_change(&account, &change);
	memset(&outcome, 0, sizeof(outcome));
	service.prepare_first = OL_OFFLINE;
	mail_send(&account.sending, &change, &outcome);
	CHECK(outcome.kind == OL_OFFLINE && outcome.apart == 1);
	service.prepare_later = OL_DONE;
	service.answer_first = ANSWER_OFFLINE;
	mail_send(&account.sending, &change, &outcome);
	CHECK(outcome.kind == OL_OFFLINE && outcome.apart == 1);
	memset(&stage, 0, sizeof(stage));
	stage.stage = MAIL_STAGE_SEND;
	stage.since = TEST_EPOCH;
	CHECK(mail_stage_store(&account.sending, &change, &stage) == 0);
	service.arrived_kind = OL_OFFLINE;
	(void)mail_send_probe(&account.sending, &change, &outcome);
	CHECK(outcome.kind == OL_OFFLINE && outcome.apart == 0);
	ol_change_clear(&change);
	account_close(&account);

	scenario(&account, 1);
	direct_change(&account, &change);
	memset(&outcome, 0, sizeof(outcome));
	service.copy_first = OL_OFFLINE;
	mail_send(&account.sending, &change, &outcome);
	CHECK(outcome.kind == OL_OFFLINE && outcome.apart == 0);
	ol_change_clear(&change);
	account_close(&account);

	/* The account's service: only a wait at the request is apart. */
	scenario(&account, 0);
	direct_change(&account, &change);
	memset(&outcome, 0, sizeof(outcome));
	service.prepare_first = OL_OFFLINE;
	mail_send(&account.sending, &change, &outcome);
	CHECK(outcome.kind == OL_OFFLINE && outcome.apart == 0);
	service.answer_first = ANSWER_429;
	mail_send(&account.sending, &change, &outcome);
	CHECK(outcome.kind == OL_WAIT && outcome.apart == 1);
	ol_change_clear(&change);
	account_close(&account);
}

/* The sender is killed at every step: one arrives, or none and the user is asked. */
static void
test_k1(
	void)
{
	struct account account;
	char uuid[37];
	pid_t child;
	int smtp;
	int cut;
	int proof;
	int n;
	int status;
	int completed;
	int requests;
	int steps;

	for (smtp = 0; smtp < 2; smtp++) {
		for (cut = 0; cut < 2; cut++) {
			for (proof = 0; proof < 2; proof++) {
				completed = 0;
				steps = 0;
				for (n = 1; n < 200 && completed == 0; n++) {
					scenario(&account, smtp);
					service.answer_first = cut != 0 ? ANSWER_CUT_TAKEN : ANSWER_OK;
					service.answer_later = service.answer_first;
					service.proof = proof;
					queue_letter(&account, uuid);
					account_close(&account);
					fflush(NULL);
					child = fork();
					if (child == 0) {
						step_count = 0;
						crash_at = n;
						account_open(&account);
						drive(&account);
						_exit(0);
					}
					CHECK(child > 0 && waitpid(child, &status, 0) == child);
					CHECK(WIFEXITED(status) && (WEXITSTATUS(status) == 7 || WEXITSTATUS(status) == 0));
					if (WIFEXITED(status) && WEXITSTATUS(status) == 0)
						completed = 1;
					else
						steps = n;
					account_open(&account);
					drive(&account);
					requests = count("requests");
					CHECK(requests <= 1);
					CHECK(requests == 1 || is_blocked(&account, "unknown"));
					CHECK(is_done(&account) || is_blocked(&account, "unknown"));
					account_close(&account);
				}
				CHECK(completed != 0);
				printf("K1 %s reply=%s proof=%d: killed at each of %d steps\n",
				    smtp != 0 ? "smtp" : "draft", cut != 0 ? "cut" : "comes", proof, steps);
			}
		}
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
	test_s1();
	test_s2();
	test_s3();
	test_s4();
	test_s5();
	test_s6();
	test_s7();
	test_s8();
	test_s9();
	test_s10();
	test_k1();
	if (failures != 0) {
		printf("mail-send: FAIL (%d)\n", failures);
		return 1;
	}
	printf("mail-send: PASS\n");
	return 0;
}
