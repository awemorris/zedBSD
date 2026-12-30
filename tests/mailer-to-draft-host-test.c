/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of moving a message of the Outbox back into Drafts in Mail: the
 * draft made of the message as it would be sent (mailer/restore.c), and the
 * move (mailer/feed.c, view.c, main.c) so that the message or its draft is
 * there at every point, and never both to be sent.
 *
 * The harness is that of the Outbox's test (mailer-outbox-host-test.c), taken
 * in whole; its main is left uncalled (the linker is told to call this
 * test's instead).  Every expected value is worked out from what was written.
 */

#include "tests/mailer-outbox-host-test.c"

#include "userland/desktop/mailer/parts.h"
#include "userland/desktop/mailsync/keep.h"

#include <dirent.h>

/* The bytes of the files attached to the messages of the round trip. */
#define TRIP_BINARY_BYTES	10000U

/* When the messages of the round trip are written. */
#define TRIP_WRITTEN		1700000000

/* The most bytes of a list of receivers or a text made up here. */
#define TRIP_TEXT_MAX		4096U

/* Where a run of the move is stopped, as if it were killed. */
#define KILL_NOWHERE		0
#define KILL_BEFORE_SAVE	1	/* before the draft is stored */
#define KILL_AFTER_SAVE		2
#define KILL_BEFORE_DISCARD	3	/* before the discard is asked */
#define KILL_DAEMON_BEFORE	4	/* the resident, before it discards */
#define KILL_DAEMON_COMMITTED	5	/* the resident, after it discarded and before it answers */
#define KILL_BEFORE_CLEAR	6	/* before the draft stops naming its message */
#define KILL_AFTER_CLEAR	7

/* The exit of a run stopped on purpose. */
#define KILLED_STATUS		7

/* What a startup continuation finds of the message a draft names. */
#define ROW_QUEUED		0
#define ROW_UNKNOWN		1
#define ROW_INCOMING		2
#define ROW_DISCARDED		3
#define ROW_DONE		4
#define ROW_NONE		5
#define ROW_STAGE_SENT		6
#define ROW_UNREADABLE		7

/* One message of the round trip. */
struct trip {
	const char *name;
	const char *to;
	const char *cc;
	const char *subject;
	const char *body;
	const char *reply_id;
	const struct ml_attachment *files;
	size_t file_count;
};

/* The declaration the feed's harness renames away. */
int ml_compose_with(const struct ml_account_config *account, const char *to, const char *cc, const char *subject, const char *body, const char *reply_to_id,
    const struct ml_attachment *attachments, size_t count, time_t now, char **raw, size_t *length);

int __wrap_main(int argc, char **argv);
int __real_mb_draft_store(const char *directory, struct mb_draft *draft);
int __wrap_mb_draft_store(const char *directory, struct mb_draft *draft);
int __real_ol_watch_send(struct ol_watch *watch, size_t kind, unsigned op, const char *json, uint32_t *request);
int __wrap_ol_watch_send(struct ol_watch *watch, size_t kind, unsigned op, const char *json, uint32_t *request);
int __real_ol_watch_answer(struct ol_watch *watch, size_t *kind, uint32_t *request, char **json);
int __wrap_ol_watch_answer(struct ol_watch *watch, size_t *kind, uint32_t *request, char **json);
int __real_ol_queue_discard(struct ol_queue *queue, uint64_t seq);
int __wrap_ol_queue_discard(struct ol_queue *queue, uint64_t seq);

static int kill_point;			/* KILL_* */
static int lose_requests;		/* how many asked discards are lost on the way; -1: every one */
static int lose_replies;		/* how many answers to discards are lost */
static unsigned discards_sent;		/* asked discards that went to the resident */
static uint32_t discard_request;	/* the number of the last one */

static int row_kind;			/* ROW_*, of the run of a continuation */
static struct resident *row_resident;
static struct test_account *row_account;
static const char *row_mail;
static char row_from[37];
static void test_round_trips(void);
static void test_round_trip(const struct trip *trip);
static void test_round_trip_refused(void);
static void trip_fields(const struct trip *trip, const struct mb_draft *draft, const struct ml_kept_file *files);
static void trip_same_field(const char *name, const char *expected, const char *found);
static char *trip_normalized(const char *raw, size_t length);
static void trip_free(struct mb_draft *draft, struct ml_kept_file *files);
static void trip_cc(char *cc, size_t room);
static void trip_long(char *text, size_t room, const char *word, size_t times);
static void test_continuations(void);
static void continuation_row(void);
static void row_settled(const char *from);
static void copy_offline(void *context, const struct ol_change *change, const char *payload, struct ol_outcome *outcome);
static void test_kills(void);
static void test_kill(const char *home, int point, size_t drafts, int waiting);
static void killed_press(void);
static void killed_settle(void);
static void run_child(void (*scenario)(void), int status);
static void moved_session(const char *mail);
static void moved_press(const char *mail, struct resident *resident, const char *subject);
static void moved_end(void);
static size_t moved_drafts(const struct test_account *account, int *unsure, size_t *naming);
static void moved_draft_write(const struct test_account *account, const char *from, const char *subject);
static unsigned moved_deliver(void *context, struct mail_sending *sending, const struct ol_change *change, const char *payload, const struct mail_stage *stage, struct ol_outcome *outcome);
static void window_fixed_and_sent(void);
static void window_unsure(void);
static void window_busy(void);
static void window_sent_meanwhile(void);
static void window_moving_row(void);
static void window_twice(void);
static void window_account_leaving(void);
static void removal_counts(const struct resident *resident, uint32_t sends, uint32_t drafts);
static void removal_keeps(const struct resident *resident);

int
__wrap_main(
	int argc,
	char **argv)
{
	if (argc != 4) {
		printf("mailer-to-draft: FAIL (usage)\n");
		return 2;
	}
	test_font_path = argv[1];
	test_fallback_path = argv[2];
	test_picture_path = argv[3];
	(void)setvbuf(stdout, NULL, _IONBF, 0);

	test_round_trips();
	printf("round trips done\n");
	test_continuations();
	printf("continuations done\n");
	test_kills();
	printf("kills done\n");
	test_window(window_fixed_and_sent);
	printf("moved, fixed and sent\n");
	test_window(window_unsure);
	printf("unsure done\n");
	test_window(window_busy);
	printf("being sent done\n");
	test_window(window_sent_meanwhile);
	printf("sent meanwhile done\n");
	test_window(window_moving_row);
	printf("moving row done\n");
	test_window(window_twice);
	printf("asked twice done\n");
	test_window(window_account_leaving);
	printf("account leaving done\n");

	/* Reports the failures. */
	if (failures != 0) {
		printf("mailer-to-draft: FAIL (%d)\n", failures);
		return 1;
	}

	printf("mailer-to-draft: PASS\n");
	return 0;
}

/*
 * Every kind of message this Mail writes: made into a draft, the draft says
 * what was written, and writing it again gives the same message.
 */
static void
test_round_trips(void)
{
	static unsigned char binary[TRIP_BINARY_BYTES];
	static struct ml_attachment files[3];
	static char cc[TRIP_TEXT_MAX];
	static char long_subject[TRIP_TEXT_MAX];
	static char japanese_subject[TRIP_TEXT_MAX];
	static char long_line[TRIP_TEXT_MAX];
	static char mail[PATH_MAX];
	struct trip trip;
	size_t index;

	test_home("r1", mail, sizeof(mail));

	/* The files: every byte in a named binary, an empty one, a text with its line ends. */
	for (index = 0; index < TRIP_BINARY_BYTES; index++)
		binary[index] = (unsigned char)(index * 7U);
	(void)snprintf(files[0].name, sizeof(files[0].name), "%s", "報告書 最終版.pdf");
	(void)snprintf(files[0].type, sizeof(files[0].type), "%s", "application/pdf");
	files[0].data = binary;
	files[0].length = TRIP_BINARY_BYTES;
	(void)snprintf(files[1].name, sizeof(files[1].name), "%s", "empty.txt");
	(void)snprintf(files[1].type, sizeof(files[1].type), "%s", "text/plain");
	files[1].data = binary;
	files[1].length = 0;
	(void)snprintf(files[2].name, sizeof(files[2].name), "%s", "notes.txt");
	(void)snprintf(files[2].type, sizeof(files[2].type), "%s", "text/plain");
	files[2].data = (unsigned char *)"line1\r\nline2\n";
	files[2].length = 13;

	/* One plain message. */
	trip.name = "plain";
	trip.to = "friend@example.com";
	trip.cc = "";
	trip.subject = "Hello";
	trip.body = "Hi\nthere";
	trip.reply_id = NULL;
	trip.files = NULL;
	trip.file_count = 0;
	test_round_trip(&trip);

	/* Japanese in the names, the subject and the words. */
	trip.name = "japanese";
	trip.to = "山田 太郎 <taro@example.com>, friend@example.com";
	trip.subject = "会議の件";
	trip.body = "こんにちは。\n明日の予定です。";
	test_round_trip(&trip);

	/* Twenty receivers in Cc, names quoted or not, with commas. */
	trip_cc(cc, sizeof(cc));
	trip.name = "cc";
	trip.to = "friend@example.com";
	trip.cc = cc;
	trip.subject = "To many";
	trip.body = "All.";
	test_round_trip(&trip);

	/* Three files. */
	trip.name = "files";
	trip.cc = "";
	trip.subject = "Files";
	trip.body = "See attached.\n";
	trip.files = files;
	trip.file_count = 3;
	test_round_trip(&trip);

	/* Nothing written but a subject. */
	trip.name = "empty";
	trip.subject = "Empty";
	trip.body = "";
	trip.files = NULL;
	trip.file_count = 0;
	test_round_trip(&trip);

	/* A file and no words. */
	trip.name = "empty with a file";
	trip.files = files + 2;
	trip.file_count = 1;
	test_round_trip(&trip);

	/* A reply. */
	trip.name = "reply";
	trip.subject = "Re: Hello";
	trip.body = "> quoted\nyes";
	trip.reply_id = "<abc.123@example.com>";
	trip.files = NULL;
	trip.file_count = 0;
	test_round_trip(&trip);

	/* Long subjects, in words folded at their spaces and in encoded words. */
	trip_long(long_subject, sizeof(long_subject), "several words ", 14U);
	(void)strcat(long_subject, "end");
	trip.name = "long subject";
	trip.subject = long_subject;
	trip.body = "x\n\n";
	trip.reply_id = NULL;
	test_round_trip(&trip);
	trip_long(japanese_subject, sizeof(japanese_subject), "長い件名です。", 12U);
	trip.name = "long japanese subject";
	trip.subject = japanese_subject;
	trip.body = "a=b \n\n\ttab \n";
	test_round_trip(&trip);

	/* A long line, and lines that end in spaces. */
	trip_long(long_line, sizeof(long_line), "0123456789", 40U);
	trip.name = "long line";
	trip.subject = "Long line";
	trip.body = long_line;
	test_round_trip(&trip);

	/* A message this Mail does not write is not taken. */
	test_round_trip_refused();
}

/* One message: written, made into a draft, and written again from it. */
static void
test_round_trip(
	const struct trip *trip)
{
	struct ml_account_config config;
	struct ml_attachment again[ML_ATTACH_MAX];
	struct ml_kept_file *files;
	struct mb_draft draft;
	const char *texts[5];
	char *first;
	char *second;
	char *first_normal;
	char *second_normal;
	size_t first_length;
	size_t second_length;
	size_t index;
	int differs;
	int error;

	printf("  %s\n", trip->name);
	memset(&config, 0, sizeof(config));
	(void)snprintf(config.name, sizeof(config.name), "%s", "私");
	(void)snprintf(config.address, sizeof(config.address), "%s", "me@example.com");

	/* The message as it would be sent. */
	first = NULL;
	first_length = 0;
	error = ml_compose_with(&config, trip->to, trip->cc, trip->subject, trip->body, trip->reply_id,
	    trip->files, trip->file_count, TRIP_WRITTEN, &first, &first_length);
	CHECK(error == 0);

	/* Made into a draft, which says what was written. */
	files = NULL;
	error = ml_draft_from_raw(first, first_length, &draft, &files);
	CHECK(error == 0);
	if (error != 0) {
		free(first);
		return;
	}
	trip_fields(trip, &draft, files);

	/* Written again from the draft. */
	memset(again, 0, sizeof(again));
	for (index = 0; index < draft.file_count; index++) {
		(void)snprintf(again[index].name, sizeof(again[index].name), "%s", draft.files[index].name);
		(void)snprintf(again[index].type, sizeof(again[index].type), "%s", draft.files[index].type);
		again[index].data = files[index].bytes;
		again[index].length = files[index].length;
	}
	texts[0] = draft.to != NULL ? draft.to : "";
	texts[1] = draft.cc != NULL ? draft.cc : "";
	texts[2] = draft.subject != NULL ? draft.subject : "";
	texts[3] = draft.body != NULL ? draft.body : "";
	texts[4] = draft.reply_id;
	second = NULL;
	second_length = 0;
	error = ml_compose_with(&config, texts[0], texts[1], texts[2], texts[3], texts[4],
	    again, draft.file_count, TRIP_WRITTEN, &second, &second_length);
	CHECK(error == 0);

	/* The same message but for its date, its ID and its boundaries. */
	first_normal = trip_normalized(first, first_length);
	second_normal = trip_normalized(second, second_length);
	differs = strcmp(first_normal, second_normal);
	CHECK(differs == 0);
	if (differs != 0)
		printf("--- first\n%.600s\n--- second\n%.600s\n", first_normal, second_normal);

	free(first_normal);
	free(second_normal);
	free(first);
	free(second);
	trip_free(&draft, files);
}

/* What this Mail does not write (words in HTML, a picture among the words) is refused. */
static void
test_round_trip_refused(void)
{
	static const char *const html =
	    "To: friend@example.com\r\n"
	    "Subject: x\r\n"
	    "Content-Type: text/html; charset=utf-8\r\n"
	    "\r\n"
	    "<p>x</p>\r\n";
	static const char *const headless = "To: friend@example.com\r\n";
	struct ml_kept_file *files;
	struct mb_draft draft;
	int error;

	files = NULL;
	error = ml_draft_from_raw(html, strlen(html), &draft, &files);
	CHECK(error == EINVAL);
	CHECK(files == NULL);
	error = ml_draft_from_raw(headless, strlen(headless), &draft, &files);
	CHECK(error == EINVAL);
	CHECK(files == NULL);
}

/* The draft made of a message says what was written in it. */
static void
trip_fields(
	const struct trip *trip,
	const struct mb_draft *draft,
	const struct ml_kept_file *files)
{
	size_t index;
	int differs;

	trip_same_field("to", trip->to, draft->to);
	trip_same_field("cc", trip->cc, draft->cc);
	trip_same_field("subject", trip->subject, draft->subject);
	trip_same_field("body", trip->body, draft->body);
	trip_same_field("reply_id", trip->reply_id, draft->reply_id);
	CHECK(draft->file_count == trip->file_count);
	if (draft->file_count != trip->file_count)
		return;

	/* Each file in order, with its bytes. */
	for (index = 0; index < draft->file_count; index++) {
		differs = strcmp(draft->files[index].name, trip->files[index].name);
		CHECK(differs == 0);
		differs = strcmp(draft->files[index].type, trip->files[index].type);
		CHECK(differs == 0);
		CHECK(files[index].number == draft->files[index].number);
		CHECK(files[index].bytes != NULL);
		CHECK(files[index].length == trip->files[index].length);
		if (files[index].bytes == NULL || files[index].length != trip->files[index].length)
			continue;
		differs = memcmp(files[index].bytes, trip->files[index].data, trip->files[index].length);
		CHECK(differs == 0);
	}
}

/* One text of a draft: absent when nothing was written. */
static void
trip_same_field(
	const char *name,
	const char *expected,
	const char *found)
{
	int differs;

	if (expected == NULL || expected[0] == '\0') {
		CHECK(found == NULL);
		if (found != NULL)
			printf("  %s: expected none, found \"%s\"\n", name, found);
		return;
	}
	CHECK(found != NULL);
	if (found == NULL) {
		printf("  %s: expected \"%s\", found none\n", name, expected);
		return;
	}
	differs = strcmp(expected, found);
	CHECK(differs == 0);
	if (differs != 0)
		printf("  %s: expected \"%s\", found \"%s\"\n", name, expected, found);
}

/*
 * A message without the lines that differ each time it is written: its date,
 * its ID, and its boundaries (put as "B").  The caller frees it.
 */
static char *
trip_normalized(
	const char *raw,
	size_t length)
{
	const char *end;
	const char *mark;
	char *made;
	char line[TRIP_TEXT_MAX];
	size_t at;
	size_t next;
	size_t used;
	size_t taken;
	int same_date;
	int same_id;

	made = malloc(length + 1U);
	CHECK(made != NULL);
	if (made == NULL)
		exit(2);
	used = 0;
	for (at = 0; at < length; at = next) {
		end = memchr(raw + at, '\n', length - at);
		next = length;
		if (end != NULL)
			next = (size_t)(end - raw) + 1U;
		taken = next - at;
		if (taken >= sizeof(line))
			taken = sizeof(line) - 1U;
		memcpy(line, raw + at, taken);
		line[taken] = '\0';
		same_date = strncmp(line, "Date: ", 6U);
		same_id = strncmp(line, "Message-ID: ", 12U);
		if (same_date == 0 || same_id == 0)
			continue;
		mark = strstr(line, "=_keiland_");
		if (mark != NULL) {
			used += (size_t)sprintf(made + used, "%.*sB\n", (int)(mark - line), line);
			continue;
		}
		memcpy(made + used, raw + at, next - at);
		used += next - at;
	}
	made[used] = '\0';
	return made;
}

/* Frees a draft made of a message, with its files' bytes. */
static void
trip_free(
	struct mb_draft *draft,
	struct ml_kept_file *files)
{
	size_t index;

	if (files != NULL) {
		for (index = 0; index < draft->file_count; index++)
			free(files[index].bytes);
	}
	free(files);
	mb_draft_clear(draft);
}

/* Twenty receivers: plain, quoted with a comma, and Japanese with and without a comma. */
static void
trip_cc(
	char *cc,
	size_t room)
{
	size_t used;
	unsigned index;

	used = 0;
	for (index = 0; index < 20U; index++) {
		if (index != 0U)
			used += (size_t)snprintf(cc + used, room - used, ", ");
		switch (index % 4U) {
		case 0:
			used += (size_t)snprintf(cc + used, room - used, "佐藤 花子%u <h%u@example.com>", index, index);
			break;
		case 1:
			used += (size_t)snprintf(cc + used, room - used, "\"Sato, Hanako\" <s%u@example.com>", index);
			break;
		case 2:
			used += (size_t)snprintf(cc + used, room - used, "\"佐藤, 花子\" <c%u@example.com>", index);
			break;
		default:
			used += (size_t)snprintf(cc + used, room - used, "u%u@example.com", index);
			break;
		}
	}
}

/* A word written over and over. */
static void
trip_long(
	char *text,
	size_t room,
	const char *word,
	size_t times)
{
	size_t used;
	size_t index;

	used = 0;
	for (index = 0; index < times; index++)
		used += (size_t)snprintf(text + used, room - used, "%s", word);
}

/* A draft found naming its message when Mail starts, for each way the message stands. */
static void
test_continuations(void)
{
	static const char *const homes[] = { "m1", "m2", "m3", "m4", "m5", "m6", "m7", "m8" };
	struct test_account account;
	struct resident resident;
	char mail[PATH_MAX];
	int kind;

	for (kind = ROW_QUEUED; kind <= ROW_UNREADABLE; kind++) {
		printf("  continuation %d\n", kind);
		window_case(&account, &resident, homes[kind], mail, sizeof(mail));
		row_kind = kind;
		row_account = &account;
		row_resident = &resident;
		row_mail = mail;
		test_window(continuation_row);
		test_account_close(&account);
	}
}

/* One continuation: the message set as the row says, Mail started, and what is left looked at. */
static void
continuation_row(void)
{
	struct resident *resident;
	char from[37];
	uint64_t seq;
	int error;

	resident = row_resident;
	from[0] = '\0';
	switch (row_kind) {
	case ROW_QUEUED:
	case ROW_DISCARDED:
	case ROW_UNREADABLE:
		resident_refused(resident, "address q", from);
		break;
	case ROW_UNKNOWN:
		resident_unknown(resident, "lost u", from);
		break;
	case ROW_INCOMING:
		resident_put(resident, "ok i", 100, from);
		break;
	case ROW_DONE:
		resident_put(resident, "ok d", 100, from);
		resident_settle(resident);
		CHECK(resident_seq(resident, from) == 0);
		break;
	case ROW_NONE:
		error = mb_uuid_new(from);
		CHECK(error == 0);
		break;
	case ROW_STAGE_SENT:
		resident->sender.copy = copy_offline;
		resident_put(resident, "ok s", 100, from);
		resident_settle(resident);
		CHECK(resident_seq(resident, from) != 0);
		CHECK(resident->taken_count == 1U);
		break;
	default:
		break;
	}
	if (row_kind == ROW_DISCARDED) {
		seq = resident_seq(resident, from);
		error = ol_queue_discard(row_account->queue, seq);
		CHECK(error == 0);
	}
	moved_draft_write(row_account, from, "moving");

	if (row_kind == ROW_UNREADABLE)
		incoming_broken = 1;
	serving = resident;
	moved_session(row_mail);
	window_for(4000);
	moved_end();
	incoming_broken = 0;
	row_settled(from);
}

/* What a continuation is to leave. */
static void
row_settled(
	const char *from)
{
	struct resident *resident;
	char word[17];
	size_t count;
	size_t naming;
	uint64_t seq;
	unsigned state;
	int unsure;

	resident = row_resident;
	count = moved_drafts(row_account, &unsure, &naming);
	seq = resident_seq(resident, from);
	state = resident_state(resident, from, word, sizeof(word));
	switch (row_kind) {
	case ROW_QUEUED:
	case ROW_INCOMING:
	case ROW_DISCARDED:
		CHECK(count == 1U && naming == 0U && unsure == 0 && seq == 0U);
		CHECK(resident->taken_count == 0U);
		break;
	case ROW_UNKNOWN:
		CHECK(count == 1U && naming == 0U && unsure == 1 && seq == 0U);
		break;
	case ROW_DONE:
		CHECK(count == 0U && resident->taken_count == 1U);
		break;
	case ROW_NONE:
		CHECK(count == 1U && naming == 0U && unsure == 1);
		break;
	case ROW_STAGE_SENT:
		CHECK(count == 0U && seq != 0U && resident->taken_count == 1U);
		CHECK(discards_sent == 0U);
		break;
	case ROW_UNREADABLE:
		CHECK(count == 1U && naming == 1U && unsure == 0 && state == OL_CHANGE_BLOCKED);
		CHECK(discards_sent == 0U);
		break;
	default:
		break;
	}
	if (row_kind == ROW_INCOMING)
		CHECK(discards_sent >= 1U);
}

/* The service takes the message and then cannot be spoken to for its copy into Sent. */
static void
copy_offline(
	void *context,
	const struct ol_change *change,
	const char *payload,
	struct ol_outcome *outcome)
{
	(void)context;
	(void)change;
	(void)payload;
	outcome->kind = OL_OFFLINE;
}

/*
 * Mail or the resident killed at each point of a move, Mail started again: the
 * message or its draft is there, one of them, and nothing is sent.
 */
static void
test_kills(void)
{
	test_kill("k1", KILL_BEFORE_SAVE, 0U, 1);
	test_kill("k2", KILL_AFTER_SAVE, 1U, 0);
	test_kill("k3", KILL_BEFORE_DISCARD, 1U, 0);
	test_kill("k4", KILL_DAEMON_BEFORE, 1U, 0);
	test_kill("k5", KILL_DAEMON_COMMITTED, 1U, 0);
	test_kill("k6", KILL_BEFORE_CLEAR, 1U, 0);
	test_kill("k7", KILL_AFTER_CLEAR, 1U, 0);
}

/* One point: what is left after Mail runs again. */
static void
test_kill(
	const char *home,
	int point,
	size_t drafts,
	int waiting)
{
	struct test_account account;
	struct resident resident;
	char mail[PATH_MAX];
	size_t count;
	size_t naming;
	uint64_t seq;
	int unsure;

	printf("  killed at %d\n", point);
	window_case(&account, &resident, home, mail, sizeof(mail));
	resident_refused(&resident, "address k", row_from);
	row_account = &account;
	row_resident = &resident;
	row_mail = mail;

	kill_point = point;
	run_child(killed_press, KILLED_STATUS);
	kill_point = KILL_NOWHERE;
	run_child(killed_settle, 0);

	resident_reopen(&resident);
	count = moved_drafts(&account, &unsure, &naming);
	seq = resident_seq(&resident, row_from);
	CHECK(count == drafts && naming == 0U);
	CHECK((seq != 0U) == waiting);
	CHECK(count + (seq != 0U) == 1U);
	CHECK(resident.taken_count == 0U);
	test_account_close(&account);
}

/* Mail asked to move the message, until it is stopped. */
static void
killed_press(void)
{
	moved_press(row_mail, row_resident, "address k");
	window_for(3000);
}

/* Mail started again, with the resident started again. */
static void
killed_settle(void)
{
	resident_reopen(row_resident);
	serving = row_resident;
	moved_session(row_mail);
	window_for(5000);
	moved_end();
}

/* Runs a scenario in a process of its own, which is to end with status. */
static void
run_child(
	void (*scenario)(void),
	int status)
{
	pid_t child;
	pid_t waited;
	int ended;

	(void)fflush(stdout);
	child = fork();
	CHECK(child >= 0);
	if (child == 0) {
		failures = 0;
		scenario();
		exit(failures != 0);
	}
	ended = 0;
	waited = waitpid(child, &ended, 0);
	CHECK(waited == child);
	CHECK(WIFEXITED(ended) && WEXITSTATUS(ended) == status);
}

/* Mail opened on the account, the resident answering. */
static void
moved_session(
	const char *mail)
{
	receiver_start(mail);
	receiver_status_account("acct-a");
	window_status("", "idle", 1700000000, -1, 0);
	window_open();
	window_for(1500);
}

/* Move to Drafts pressed on a message of the Outbox. */
static void
moved_press(
	const char *mail,
	struct resident *resident,
	const char *subject)
{
	serving = resident;
	window_outbox(mail, subject);
	CHECK(window_has("Move to Drafts"));
	window_press("Move to Drafts");
}

/* Closes what moved_session opened. */
static void
moved_end(void)
{
	window_close();
	serving = NULL;
	receiver_stop();
}

/* The drafts of an account: how many, how many name a message, and whether every one is unsure. */
static size_t
moved_drafts(
	const struct test_account *account,
	int *unsure,
	size_t *naming)
{
	struct mb_draft *drafts;
	size_t count;
	size_t damaged;
	size_t at;
	int error;

	*unsure = 0;
	*naming = 0;
	drafts = NULL;
	count = 0;
	damaged = 0;
	error = mb_drafts_read(account->path, &drafts, &count, &damaged);
	CHECK(error == 0 && damaged == 0U);
	if (count != 0U)
		*unsure = 1;
	for (at = 0; at < count; at++) {
		if (!drafts[at].unsure)
			*unsure = 0;
		if (drafts[at].from_change[0] != '\0')
			(*naming)++;
	}
	mb_drafts_free(drafts, count);
	return count;
}

/* A draft naming a message, as a move leaves it. */
static void
moved_draft_write(
	const struct test_account *account,
	const char *from,
	const char *subject)
{
	struct mb_draft draft;
	int error;

	mb_draft_init(&draft);
	error = mb_uuid_new(draft.uuid);
	CHECK(error == 0);
	draft.to = strdup("friend@example.com");
	draft.subject = strdup(subject);
	(void)snprintf(draft.from_change, sizeof(draft.from_change), "%s", from);
	error = mb_draft_store(account->path, &draft);
	CHECK(error == 0);
	mb_draft_clear(&draft);
}

/* A service that refuses a receiver named bad. */
static unsigned
moved_deliver(
	void *context,
	struct mail_sending *sending,
	const struct ol_change *change,
	const char *payload,
	const struct mail_stage *stage,
	struct ol_outcome *outcome)
{
	static const char *const refused[] = { "BadReceiver", "address", NULL };
	struct mj_value *receivers;
	struct mj_value *first;
	int commit;
	int bad;

	receivers = NULL;
	if (change->patch != NULL)
		receivers = mj_get(change->patch, "to");
	first = NULL;
	if (receivers != NULL)
		first = receivers->child;
	bad = first != NULL && first->text != NULL && strncmp(first->text, "bad@", 4U) == 0;
	if (!bad)
		return service_deliver(context, sending, change, payload, stage, outcome);
	commit = mail_send_commit(sending);
	CHECK(commit == 0);
	outcome->status = 400;
	outcome->reply.sent = 1;
	outcome->kind = OL_REFUSED;
	(void)snprintf(outcome->word, sizeof(outcome->word), "BadReceiver");
	return mail_deliver_of(outcome, refused);
}

/* The receiver refused: moved, the address put right, sent once; nothing is left. */
static void
window_fixed_and_sent(void)
{
	struct test_account account;
	struct resident resident;
	char mail[PATH_MAX];
	char uuid[37];
	char word[17];
	size_t count;
	size_t naming;
	size_t at;
	unsigned state;
	int unsure;

	window_case(&account, &resident, "f1", mail, sizeof(mail));
	resident.sender.deliver = moved_deliver;
	put_receiver = "bad@example.com";
	resident_put(&resident, "fix a", 100, uuid);
	resident_take(&resident);
	resident_run(&resident);
	state = resident_state(&resident, uuid, word, sizeof(word));
	CHECK(state == OL_CHANGE_BLOCKED && strcmp(word, "address") == 0);
	moved_press(mail, &resident, "fix a");
	window_for(2000);
	window_look();
	CHECK(window_has("Attach..."));
	CHECK(window_has("bad@example.com"));
	CHECK(!window_has("Outbox"));
	CHECK(resident_seq(&resident, uuid) == 0U);

	/* The address put right, and sent. */
	window_field("To", "");
	for (at = 0; at < strlen("bad@example.com"); at++)
		window_key(KL_KEY_BACKSPACE);
	window_type("friend@example.com");
	window_action(ML_ACTION_SEND);
	CHECK(!window_has("Attach..."));
	resident_settle(&resident);
	CHECK(resident.taken_count == 1U && strcmp(resident.subjects[0], "fix a") == 0);
	receiver_notify("acct-a");
	window_for(2600);
	window_look();
	CHECK(!window_has("Outbox"));
	CHECK(!window_has("Drafts"));
	count = moved_drafts(&account, &unsure, &naming);
	CHECK(count == 0U);
	CHECK(incoming_count(&account) == 0U);
	window_case_end(&account);
}

/* One not known to be sent: the writing says so, and still does after it is changed. */
static void
window_unsure(void)
{
	struct test_account account;
	struct resident resident;
	char mail[PATH_MAX];
	char uuid[37];
	size_t count;
	size_t naming;
	int unsure;

	window_case(&account, &resident, "f2", mail, sizeof(mail));
	resident_unknown(&resident, "lost m", uuid);
	moved_press(mail, &resident, "lost m");
	window_for(2000);
	window_look();
	CHECK(window_has("Attach..."));
	CHECK(words_hold("It is not known whether this was sent."));
	count = moved_drafts(&account, &unsure, &naming);
	CHECK(count == 1U && unsure == 1 && naming == 0U);
	window_field("Subject", " changed");
	window_for(2600);
	window_look();
	CHECK(words_hold("It is not known whether this was sent."));
	count = moved_drafts(&account, &unsure, &naming);
	CHECK(count == 1U && unsure == 1 && naming == 0U);
	removal_keeps(&resident);
	window_case_end(&account);
}

/* The message is being sent when asked: no draft, and it goes once. */
static void
window_busy(void)
{
	struct test_account account;
	struct resident resident;
	char mail[PATH_MAX];
	char uuid[37];
	uint64_t seq;
	size_t count;
	size_t naming;
	int unsure;
	int error;

	window_case(&account, &resident, "f3", mail, sizeof(mail));
	resident_unknown(&resident, "lost e", uuid);
	serving_busy = 1;
	moved_press(mail, &resident, "lost e");
	CHECK(window_has("The message is being sent now."));
	count = moved_drafts(&account, &unsure, &naming);
	CHECK(count == 0U);
	CHECK(resident_seq(&resident, uuid) != 0U);
	serving_busy = 0;
	resident.sound = 1;
	seq = resident_seq(&resident, uuid);
	error = ol_queue_retry(account.queue, seq, 1);
	CHECK(error == 0);
	resident_run(&resident);
	CHECK(resident.taken_count == 1U);
	window_case_end(&account);
}

/* The message is sent before the resident hears of the discard: its draft goes, and the user is told. */
static void
window_sent_meanwhile(void)
{
	struct test_account account;
	struct resident resident;
	char mail[PATH_MAX];
	char uuid[37];
	uint64_t seq;
	size_t count;
	size_t naming;
	int unsure;
	int error;

	window_case(&account, &resident, "f4", mail, sizeof(mail));
	resident_unknown(&resident, "lost s", uuid);
	lose_requests = -1;
	moved_press(mail, &resident, "lost s");
	resident.sound = 1;
	seq = resident_seq(&resident, uuid);
	error = ol_queue_retry(account.queue, seq, 1);
	CHECK(error == 0);
	resident_run(&resident);
	CHECK(resident.taken_count == 1U);
	receiver_notify("acct-a");
	window_for(1500);
	window_look();
	CHECK(window_has("The message had been sent."));
	count = moved_drafts(&account, &unsure, &naming);
	CHECK(count == 0U);
	lose_requests = 0;
	window_case_end(&account);
}

/*
 * While the resident has not discarded it, the draft says it is moving and is
 * neither opened nor deleted; the answer lost, it is settled at the next look.
 */
static void
window_moving_row(void)
{
	struct test_account account;
	struct resident resident;
	char mail[PATH_MAX];
	char uuid[37];
	char word[17];
	size_t count;
	size_t naming;
	int unsure;

	window_case(&account, &resident, "f5", mail, sizeof(mail));
	resident_refused(&resident, "address w", uuid);
	lose_requests = -1;
	moved_press(mail, &resident, "address w");
	window_for(500);
	window_look();
	CHECK(window_has("Moving to Drafts..."));
	window_press("Moving to Drafts...");
	CHECK(!window_has("Attach..."));
	window_action(ML_ACTION_DELETE);
	count = moved_drafts(&account, &unsure, &naming);
	CHECK(count == 1U && naming == 1U);
	CHECK(resident_state(&resident, uuid, word, sizeof(word)) == OL_CHANGE_BLOCKED);
	CHECK(discards_sent == 0U);

	/* The discard goes, its answer does not come back. */
	lose_requests = 0;
	lose_replies = 1;
	window_for(5000);
	window_look();
	CHECK(!window_has("Moving to Drafts..."));
	count = moved_drafts(&account, &unsure, &naming);
	CHECK(count == 1U && naming == 0U && unsure == 0);
	CHECK(resident_seq(&resident, uuid) == 0U);
	CHECK(lose_replies == 0);
	window_case_end(&account);
}

/* Pressed twice at once: one draft and one discard. */
static void
window_twice(void)
{
	struct test_account account;
	struct resident resident;
	char mail[PATH_MAX];
	char uuid[37];
	size_t count;
	size_t naming;
	int unsure;

	window_case(&account, &resident, "f6", mail, sizeof(mail));
	resident_refused(&resident, "address t", uuid);
	serving = &resident;
	window_outbox(mail, "address t");
	window_look();
	window_click("Move to Drafts", 5);
	window_click("Move to Drafts", 5);
	window_for(3000);
	window_look();
	count = moved_drafts(&account, &unsure, &naming);
	CHECK(count == 1U && naming == 0U);
	CHECK(discards_sent == 1U);
	window_case_end(&account);
}

/* What the removal of an account counts while a move is on its way and after it: one of the two. */
static void
window_account_leaving(void)
{
	struct test_account account;
	struct resident resident;
	char mail[PATH_MAX];
	char uuid[37];

	window_case(&account, &resident, "f7", mail, sizeof(mail));
	resident_unknown(&resident, "lost l", uuid);
	lose_requests = -1;
	moved_press(mail, &resident, "lost l");
	removal_counts(&resident, 1U, 0U);
	removal_keeps(&resident);
	lose_requests = 0;
	window_for(5000);
	removal_counts(&resident, 0U, 1U);
	removal_keeps(&resident);
	window_case_end(&account);
}

/* The messages to send and the drafts the removal of the account would keep. */
static void
removal_counts(
	const struct resident *resident,
	uint32_t sends,
	uint32_t drafts)
{
	struct ol_unsent unsent;
	uint32_t found_sends;
	uint32_t found_drafts;
	size_t at;
	int differs;
	int error;

	error = mail_unsent((struct ol_worker *)(void *)resident->account, &unsent);
	CHECK(error == 0);
	found_sends = 0;
	found_drafts = 0;
	for (at = 0; at < unsent.count; at++) {
		differs = strcmp(unsent.items[at].word, "sending");
		if (differs == 0)
			found_sends = unsent.items[at].count;
		differs = strcmp(unsent.items[at].word, "draft");
		if (differs == 0)
			found_drafts = unsent.items[at].count;
	}
	CHECK(found_sends == sends && found_drafts == drafts);
}

/* The removal of the account keeping what is not sent: one file, saying it may have been sent. */
static void
removal_keeps(
	const struct resident *resident)
{
	char parent[PATH_MAX];
	char name[256];
	char path[PATH_MAX + 512];
	static char text[65536];
	struct ol_unsent unsent;
	const char *mark;
	struct dirent *entry;
	DIR *folder;
	FILE *file;
	size_t length;
	unsigned files;
	unsigned marked;
	int error;

	/* Counted first, as the removal does; the counted drafts are those kept. */
	error = mail_unsent((struct ol_worker *)(void *)resident->account, &unsent);
	CHECK(error == 0);
	error = mail_keep((struct ol_worker *)(void *)resident->account, parent, sizeof(parent), name, sizeof(name));
	CHECK(error == 0 && name[0] != '\0');
	if (error != 0 || name[0] == '\0')
		return;
	(void)snprintf(path, sizeof(path), "%s/%s", parent, name);
	folder = opendir(path);
	CHECK(folder != NULL);
	if (folder == NULL)
		return;
	files = 0U;
	marked = 0U;
	for (entry = readdir(folder); entry != NULL; entry = readdir(folder)) {
		if (entry->d_name[0] == '.')
			continue;
		(void)snprintf(path, sizeof(path), "%s/%s/%s", parent, name, entry->d_name);
		file = fopen(path, "rb");
		CHECK(file != NULL);
		if (file == NULL)
			continue;
		length = fread(text, 1U, sizeof(text) - 1U, file);
		(void)fclose(file);
		text[length] = '\0';
		files++;
		mark = strstr(text, "X-Keiland-Unsure: 1");
		if (mark != NULL)
			marked++;
	}
	(void)closedir(folder);
	CHECK(files == 1U && marked == 1U);
}

/* The account's table, queue and directory, as a worker of the resident gives them. */
struct ol_db *
ol_worker_db(
	struct ol_worker *worker)
{
	return ((struct test_account *)(void *)worker)->db;
}

struct ol_queue *
ol_worker_queue(
	struct ol_worker *worker)
{
	return ((struct test_account *)(void *)worker)->queue;
}

const char *
ol_worker_directory(
	const struct ol_worker *worker)
{
	return ((const struct test_account *)(const void *)worker)->path;
}

const struct ol_account *
ol_worker_account(
	const struct ol_worker *worker)
{
	static const struct ol_account account = { "acct-a", 1U, 0U, 0U, "me@example.com" };

	(void)worker;
	return &account;
}

struct ol_cancel *
ol_worker_cancel(
	struct ol_worker *worker)
{
	(void)worker;
	return NULL;
}

void
ol_worker_progress(
	struct ol_worker *worker,
	int64_t done,
	int64_t total)
{
	(void)worker;
	(void)done;
	(void)total;
}

/* A draft stored, stopped before or after as the run says. */
int
__wrap_mb_draft_store(
	const char *directory,
	struct mb_draft *draft)
{
	int naming;
	int error;

	naming = draft->from_change[0] != '\0';
	if ((kill_point == KILL_BEFORE_SAVE && naming) || (kill_point == KILL_BEFORE_CLEAR && !naming))
		_exit(KILLED_STATUS);
	error = __real_mb_draft_store(directory, draft);
	if ((kill_point == KILL_AFTER_SAVE && naming) || (kill_point == KILL_AFTER_CLEAR && !naming))
		_exit(KILLED_STATUS);
	return error;
}

/* A request to the resident; a discard may be lost on the way, or Mail stopped before it. */
int
__wrap_ol_watch_send(
	struct ol_watch *watch,
	size_t kind,
	unsigned op,
	const char *json,
	uint32_t *request)
{
	int error;

	if (op != OL_OP_DISCARD)
		return __real_ol_watch_send(watch, kind, op, json, request);
	if (kill_point == KILL_BEFORE_DISCARD)
		_exit(KILLED_STATUS);
	if (lose_requests != 0) {
		if (lose_requests > 0)
			lose_requests--;
		if (request != NULL)
			*request = 1000000U;
		return 0;
	}
	error = __real_ol_watch_send(watch, kind, op, json, request);
	if (error == 0 && request != NULL) {
		discard_request = *request;
		discards_sent++;
	}
	return error;
}

/* An answer of the resident; that of a discard may be lost on the way. */
int
__wrap_ol_watch_answer(
	struct ol_watch *watch,
	size_t *kind,
	uint32_t *request,
	char **json)
{
	int taken;

	taken = __real_ol_watch_answer(watch, kind, request, json);
	if (taken && lose_replies > 0 && *request == discard_request) {
		free(*json);
		*json = NULL;
		lose_replies--;
	}
	return taken;
}

/* The resident discarding, stopped before or after. */
int
__wrap_ol_queue_discard(
	struct ol_queue *queue,
	uint64_t seq)
{
	int error;

	if (kill_point == KILL_DAEMON_BEFORE)
		_exit(KILLED_STATUS);
	error = __real_ol_queue_discard(queue, seq);
	if (kill_point == KILL_DAEMON_COMMITTED)
		_exit(KILLED_STATUS);
	return error;
}
