/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the reading of Gmail's JSON of one message
 * (mailsync/gmail-json.c): the record's fields, the people of a header, the
 * entities of a snippet, and the folders a message is in.  Every expected
 * value is worked out from the service's form and the mail's standards.
 *
 * Run by tests/mail-gmail-json-host-test.sh.
 */

#include "userland/desktop/mailsync/gmail-json.h"
#include "userland/desktop/libonline/json.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The example message. */
static const char test_example[] =
	"{\"id\":\"18f0a1\",\"threadId\":\"18f0a0\",\"labelIds\":[\"UNREAD\",\"INBOX\",\"Label_7\"],"
	"\"snippet\":\"It&#39;s ready &amp; waiting\",\"historyId\":\"900123\",\"internalDate\":\"1798506000000\",\"sizeEstimate\":20480,"
	"\"payload\":{\"mimeType\":\"multipart/mixed\",\"headers\":["
	"{\"name\":\"From\",\"value\":\"\\\"Aiko, Mori\\\" <aiko@example.com>\"},"
	"{\"name\":\"To\",\"value\":\"Ben <ben@example.com>, chika@example.com\"},"
	"{\"name\":\"Subject\",\"value\":\"=?UTF-8?B?5LqI5a6a?=\"},"
	"{\"name\":\"Message-Id\",\"value\":\"<a@example.com>\"},"
	"{\"name\":\"Content-Type\",\"value\":\"multipart/mixed; boundary=\\\"x\\\"\"}]}}";

/* How many checks failed. */
static int failures;

#define CHECK(condition) check((condition), __LINE__)

static void check(int condition, int line);
static int text_is(const char *text, const char *expected);
static int message_from(const char *text, struct gm_message *message);
static void header_message(const char *headers, struct gm_message *message);
static void people_are(const char *text, size_t count, const char *const *names, const char *const *addresses, int line);
static void snippet_is(const char *snippet, const char *expected, int line);
static void folders_are(const char *labels, const char *const *in, const char *const *out, int line);
static void test_example_message(void);
static void test_missing_parts(void);
static void test_people(void);
static void test_snippet(void);
static void test_folders(void);
static void test_headers(void);

/*
 * Runs every group of checks and prints the verdict.
 */
int
main(void)
{
	/* Each group of checks. */
	test_example_message();
	test_missing_parts();
	test_people();
	test_snippet();
	test_folders();
	test_headers();

	/* The verdict. */
	if (failures != 0) {
		printf("mail-gmail-json: FAIL (%d)\n", failures);
		return 1;
	}

	/* Succeeded: every check held. */
	printf("mail-gmail-json: PASS\n");
	return 0;
}

/* Records a check that did not hold. */
static void
check(
	int condition,
	int line)
{
	/* A held check is silent. */
	if (condition != 0)
		return;

	failures++;
	printf("FAIL line %d\n", line);
}

/* Whether a text is the expected one; NULL is only NULL. */
static int
text_is(
	const char *text,
	const char *expected)
{
	int differs;

	if (text == NULL || expected == NULL)
		return text == expected;
	differs = strcmp(text, expected);
	return differs == 0;
}

/* Reads a message out of its JSON; what gm_message_read returns. */
static int
message_from(
	const char *text,
	struct gm_message *message)
{
	struct mj_value *root;
	size_t length;
	int error;

	length = strlen(text);
	root = NULL;
	error = ol_json_parse(text, length, &root);
	if (error != 0) {
		check(0, __LINE__);
		memset(message, 0, sizeof(*message));
		return error;
	}
	error = gm_message_read(root, message);
	mj_free(root);
	return error;
}

/* Reads a message that has these headers (the inside of the list). */
static void
header_message(
	const char *headers,
	struct gm_message *message)
{
	char text[2048];
	int error;

	(void)snprintf(text, sizeof(text), "{\"id\":\"m1\",\"payload\":{\"headers\":[%s]}}", headers);
	error = message_from(text, message);
	CHECK(error == 0);
}

/* Checks the people of a header's list. */
static void
people_are(
	const char *text,
	size_t count,
	const char *const *names,
	const char *const *addresses,
	int line)
{
	struct mb_person *people;
	size_t found;
	size_t index;
	int error;

	people = NULL;
	found = 0U;
	error = gm_people_read(text, &people, &found);
	check(error == 0, line);
	check(found == count, line);
	for (index = 0U; index < found && index < count; index++) {
		check(text_is(people[index].name, names[index]), line);
		check(text_is(people[index].address, addresses[index]), line);
	}
	for (index = 0U; index < found; index++) {
		free(people[index].name);
		free(people[index].address);
	}
	free(people);
}

/* Checks the preview a snippet of the service's form gives. */
static void
snippet_is(
	const char *snippet,
	const char *expected,
	int line)
{
	struct gm_message message;
	char text[512];
	int error;

	(void)snprintf(text, sizeof(text), "{\"id\":\"m1\",\"snippet\":\"%s\"}", snippet);
	error = message_from(text, &message);
	check(error == 0, line);
	if (error != 0)
		return;
	check(text_is(message.item.preview, expected), line);
	gm_message_clear(&message);
}

/* Checks the folders a message of these labels is in and not in (NULL ends each list). */
static void
folders_are(
	const char *labels,
	const char *const *in,
	const char *const *out,
	int line)
{
	struct gm_message message;
	char text[512];
	int error;

	(void)snprintf(text, sizeof(text), "{\"id\":\"m1\",\"labelIds\":[%s]}", labels);
	error = message_from(text, &message);
	check(error == 0, line);
	if (error != 0)
		return;
	for (; *in != NULL; in++)
		check(gm_message_in(&message, *in) == 1, line);
	for (; *out != NULL; out++)
		check(gm_message_in(&message, *out) == 0, line);
	gm_message_clear(&message);
}

/* Every field of the example. */
static void
test_example_message(void)
{
	struct gm_message message;
	char *value;
	size_t length;
	int error;

	error = message_from(test_example, &message);
	CHECK(error == 0);
	if (error != 0)
		return;
	CHECK(text_is(message.id, "18f0a1"));
	CHECK(message.label_count == 3U);
	CHECK(message.history == 900123);
	CHECK(text_is(message.item.from.name, "Aiko, Mori"));
	CHECK(text_is(message.item.from.address, "aiko@example.com"));
	CHECK(message.item.to_count == 2U);
	if (message.item.to_count == 2U) {
		CHECK(text_is(message.item.to[0].name, "Ben"));
		CHECK(text_is(message.item.to[0].address, "ben@example.com"));
		CHECK(text_is(message.item.to[1].name, NULL));
		CHECK(text_is(message.item.to[1].address, "chika@example.com"));
	}
	CHECK(message.item.cc_count == 0U);
	CHECK(text_is(message.item.subject, "\xe4\xba\x88\xe5\xae\x9a"));
	CHECK(text_is(message.item.message_id, "<a@example.com>"));
	CHECK(text_is(message.item.preview, "It's ready & waiting"));
	CHECK(text_is(message.item.thread, "18f0a0"));
	CHECK(message.item.date == 1798506000);
	CHECK(message.item.size == 20480);
	CHECK(message.item.read == 0);
	CHECK(message.item.draft == 0);
	CHECK(message.item.file == 1);
	CHECK(message.item.label_count == 0U);
	CHECK(gm_message_has(&message, "INBOX") == 1);
	CHECK(gm_message_has(&message, "SENT") == 0);
	CHECK(gm_message_in(&message, "INBOX") == 1);
	CHECK(gm_message_in(&message, "Label_7") == 1);
	CHECK(gm_message_in(&message, GM_ARCHIVE) == 0);
	CHECK(gm_message_in(&message, "SENT") == 0);
	CHECK(gm_message_in(&message, "UNREAD") == 0);

	/* The record can be written. */
	value = NULL;
	CHECK(mb_item_write(&message.item, &value, &length) == 0);
	free(value);
	gm_message_clear(&message);
	CHECK(message.id == NULL);
}

/* Ids that cannot be used and fields that are not there. */
static void
test_missing_parts(void)
{
	struct gm_message message;
	char text[600];
	char id[300];
	int error;

	CHECK(message_from("{\"threadId\":\"a\"}", &message) == EINVAL);
	CHECK(message_from("{\"id\":\"\"}", &message) == EINVAL);
	CHECK(message_from("{\"id\":\"a/b\"}", &message) == EINVAL);
	CHECK(message_from("{\"id\":7}", &message) == EINVAL);
	memset(id, 'a', sizeof(id));
	id[257] = '\0';
	(void)snprintf(text, sizeof(text), "{\"id\":\"%s\"}", id);
	CHECK(message_from(text, &message) == EINVAL);
	id[256] = '\0';
	(void)snprintf(text, sizeof(text), "{\"id\":\"%s\"}", id);
	error = message_from(text, &message);
	CHECK(error == 0);
	if (error == 0)
		gm_message_clear(&message);
	CHECK(gm_id_good("aZ09-_") == 1);
	CHECK(gm_id_good("a.b") == 0);
	CHECK(gm_id_good("") == 0);

	/* No date, a date that is no number, no history. */
	error = message_from("{\"id\":\"a\"}", &message);
	CHECK(error == 0);
	if (error != 0)
		return;
	CHECK(message.item.date == 0);
	CHECK(message.history == 0);
	CHECK(message.item.subject == NULL);
	CHECK(message.item.preview == NULL);
	CHECK(message.item.message_id == NULL);
	CHECK(message.item.thread == NULL);
	CHECK(message.item.from.name == NULL && message.item.from.address == NULL);
	CHECK(message.item.to_count == 0U && message.item.cc_count == 0U);
	CHECK(message.item.file == 0);
	CHECK(message.label_count == 0U);
	CHECK(message.item.read == 1);
	CHECK(gm_message_in(&message, GM_ARCHIVE) == 1);
	gm_message_clear(&message);

	error = message_from("{\"id\":\"a\",\"internalDate\":\"x\",\"historyId\":\"x\",\"payload\":{}}", &message);
	CHECK(error == 0);
	if (error != 0)
		return;
	CHECK(message.item.date == 0);
	CHECK(message.history == 0);
	gm_message_clear(&message);
}

/* Lists of people. */
static void
test_people(void)
{
	static const char *const quoted_names[] = { "A \"B\" C" };
	static const char *const quoted_addresses[] = { "a@x.test" };
	static const char *const none_names[] = { NULL, NULL };
	static const char *const two_addresses[] = { "a@x.test", "b@y.test" };
	static const char *const japanese_names[] = { "\xe8\xbb\xa2\xe4\xb8\xad" };
	static const char *const japanese_addresses[] = { "c@z.test" };
	struct gm_message message;
	struct mb_person *people;
	char *list;
	size_t count;
	size_t used;
	size_t index;

	people_are("\"A \\\"B\\\" C\" <a@x.test>", 1U, quoted_names, quoted_addresses, __LINE__);
	people_are("a@x.test (Ann, home), <b@y.test>", 2U, none_names, two_addresses, __LINE__);
	people_are("Team: a@x.test, b@y.test;", 2U, none_names, two_addresses, __LINE__);
	people_are("undisclosed-recipients:;", 0U, NULL, NULL, __LINE__);
	people_are("=?ISO-2022-JP?B?GyRCRT5DZhsoQg==?= <c@z.test>", 1U, japanese_names, japanese_addresses, __LINE__);
	people_are("", 0U, NULL, NULL, __LINE__);
	people_are("Aiko, <b@y.test>", 1U, none_names, two_addresses + 1, __LINE__);

	/* Three hundred are all read. */
	list = malloc(300U * 32U);
	if (list == NULL)
		abort();
	used = 0U;
	for (index = 0U; index < 300U; index++)
		used += (size_t)snprintf(list + used, 300U * 32U - used, "%sp%zu@x.test", index == 0U ? "" : ", ", index);
	people = NULL;
	count = 0U;
	CHECK(gm_people_read(list, &people, &count) == 0);
	CHECK(count == 300U);
	if (count == 300U)
		CHECK(text_is(people[299].address, "p299@x.test"));
	for (index = 0U; index < count; index++) {
		free(people[index].name);
		free(people[index].address);
	}
	free(people);
	free(list);

	/* A sender with no address keeps its name. */
	header_message("{\"name\":\"From\",\"value\":\"Aiko\"}", &message);
	CHECK(text_is(message.item.from.name, "Aiko"));
	CHECK(message.item.from.address == NULL);
	gm_message_clear(&message);

	/* A receiver with no address is passed over. */
	header_message("{\"name\":\"To\",\"value\":\"Aiko, b@y.test\"},{\"name\":\"Cc\",\"value\":\"\\\"C, D\\\" <c@z.test>\"}", &message);
	CHECK(message.item.to_count == 1U);
	if (message.item.to_count == 1U)
		CHECK(text_is(message.item.to[0].address, "b@y.test"));
	CHECK(message.item.cc_count == 1U);
	if (message.item.cc_count == 1U)
		CHECK(text_is(message.item.cc[0].name, "C, D"));
	gm_message_clear(&message);
}

/* The entities of a snippet. */
static void
test_snippet(void)
{
	snippet_is("&amp;lt;", "&lt;", __LINE__);
	snippet_is("&lt;a&gt; &quot;b&quot; &apos;c&apos;", "<a> \"b\" 'c'", __LINE__);
	snippet_is("a&nbsp;b", "a\xc2\xa0" "b", __LINE__);
	snippet_is("&#39;&#x27;", "''", __LINE__);
	snippet_is("&#x1F600;", "\xf0\x9f\x98\x80", __LINE__);
	snippet_is("&bogus;", "&bogus;", __LINE__);
	snippet_is("&amp", "&amp", __LINE__);
	snippet_is("&#0;", "&#0;", __LINE__);
	snippet_is("&#xD800;", "&#xD800;", __LINE__);
	snippet_is("&#1114112;", "&#1114112;", __LINE__);
	snippet_is("", NULL, __LINE__);
}

/* Which folders the labels put a message in. */
static void
test_folders(void)
{
	static const char *const custom_in[] = { "Label_7", "archive", NULL };
	static const char *const custom_out[] = { "INBOX", "SENT", "TRASH", "SPAM", NULL };
	static const char *const archive_in[] = { "archive", NULL };
	static const char *const archive_out[] = { "UNREAD", "INBOX", NULL };
	static const char *const both_in[] = { "SENT", "INBOX", NULL };
	static const char *const both_out[] = { "archive", NULL };
	static const char *const trash_in[] = { "TRASH", NULL };
	static const char *const trash_out[] = { "INBOX", "Label_7", "SPAM", "archive", NULL };
	static const char *const spam_in[] = { "SPAM", NULL };
	static const char *const spam_out[] = { "INBOX", "TRASH", "Label_7", "archive", NULL };
	static const char *const nowhere_in[] = { NULL };
	static const char *const chat_out[] = { "CHAT", "INBOX", "Label_7", "archive", "SENT", "TRASH", "SPAM", NULL };
	static const char *const draft_in[] = { "DRAFT", NULL };
	static const char *const draft_out[] = { "archive", "INBOX", NULL };
	static const char *const marks_in[] = { "archive", NULL };
	static const char *const marks_out[] = { "CATEGORY_SOCIAL", "IMPORTANT", "STARRED", "UNREAD", NULL };

	folders_are("\"Label_7\"", custom_in, custom_out, __LINE__);
	folders_are("\"UNREAD\"", archive_in, archive_out, __LINE__);
	folders_are("\"SENT\",\"INBOX\"", both_in, both_out, __LINE__);
	folders_are("\"TRASH\",\"INBOX\",\"Label_7\"", trash_in, trash_out, __LINE__);
	folders_are("\"SPAM\",\"INBOX\",\"Label_7\"", spam_in, spam_out, __LINE__);
	folders_are("\"SPAM\",\"TRASH\"", trash_in, trash_out, __LINE__);
	folders_are("\"CHAT\",\"INBOX\",\"Label_7\"", nowhere_in, chat_out, __LINE__);
	folders_are("\"DRAFT\"", draft_in, draft_out, __LINE__);
	folders_are("\"CATEGORY_SOCIAL\",\"IMPORTANT\",\"STARRED\",\"UNREAD\"", marks_in, marks_out, __LINE__);
}

/* The names of headers, a name twice, and the sign of a file. */
static void
test_headers(void)
{
	struct gm_message message;

	header_message("{\"name\":\"SUBJECT\",\"value\":\" first \"},{\"name\":\"subject\",\"value\":\"second\"},"
		"{\"name\":\"Message-ID\",\"value\":\"<b@example.com>\"},{\"name\":\"Content-Type\",\"value\":\"Multipart/Mixed; boundary=y\"}", &message);
	CHECK(text_is(message.item.subject, "first"));
	CHECK(text_is(message.item.message_id, "<b@example.com>"));
	CHECK(message.item.file == 1);
	gm_message_clear(&message);

	header_message("{\"name\":\"Content-Type\",\"value\":\"text/plain; name=\\\"multipart/mixed\\\"\"},{\"name\":\"Subject\",\"value\":\"\xc3\xa9t\xc3\xa9\"}", &message);
	CHECK(message.item.file == 0);
	CHECK(text_is(message.item.subject, "\xc3\xa9t\xc3\xa9"));
	gm_message_clear(&message);

	/* Flags. */
	CHECK(message_from("{\"id\":\"a\",\"labelIds\":[\"DRAFT\",5]}", &message) == 0);
	CHECK(message.item.draft == 1);
	CHECK(message.item.read == 1);
	CHECK(message.label_count == 1U);
	gm_message_clear(&message);
}
