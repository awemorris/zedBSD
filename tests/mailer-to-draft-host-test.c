/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of moving a message of the Outbox back into Drafts in Mail: the
 * draft made of the message as it would be sent (mailer/restore.c).
 *
 * The harness is that of the Outbox's test (mailer-outbox-host-test.c), taken
 * in whole; its main is left uncalled (the linker is told to call this
 * test's instead).  Every expected value is worked out from what was written.
 */

#include "tests/mailer-outbox-host-test.c"

#include "userland/desktop/mailer/parts.h"

/* The bytes of the files attached to the messages of the round trip. */
#define TRIP_BINARY_BYTES	10000U

/* When the messages of the round trip are written. */
#define TRIP_WRITTEN		1700000000

/* The most bytes of a list of receivers or a text made up here. */
#define TRIP_TEXT_MAX		4096U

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
static void test_round_trips(void);
static void test_round_trip(const struct trip *trip);
static void test_round_trip_refused(void);
static void trip_fields(const struct trip *trip, const struct mb_draft *draft, const struct ml_kept_file *files);
static void trip_same_field(const char *name, const char *expected, const char *found);
static char *trip_normalized(const char *raw, size_t length);
static void trip_free(struct mb_draft *draft, struct ml_kept_file *files);
static void trip_cc(char *cc, size_t room);
static void trip_long(char *text, size_t room, const char *word, size_t times);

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
