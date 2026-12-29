/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the records of Mail's account table (mailsync/mailbox.c).
 *
 * Texts are cleaned and cut, keys and body paths are made and read back,
 * messages are written and read and compared field by field, records of wrong
 * shapes are refused, and folders and what the service can do are kept in a
 * table of a new directory.
 */

#include "userland/desktop/mailsync/mailbox.h"
#include "userland/desktop/libonline/json.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The example message of the record. */
static const char test_example_record[] =
	"{\"v\":1,\"from\":[\"Aiko\",\"aiko@example.com\"],\"to\":[[\"\",\"ben@example.com\"]],\"subject\":\"Plan\","
	"\"date\":1798506000,\"mid\":\"<a@example.com>\",\"preview\":\"Hello\",\"read\":0,\"draft\":0,\"file\":0,\"size\":-1}";

/* A message with every field, in the order the record is written. */
static const char test_full_record[] =
	"{\"v\":1,\"from\":[\"Aiko\",\"aiko@example.com\"],\"to\":[[\"\",\"ben@example.com\"]],"
	"\"cc\":[[\"\",\"cc@example.com\"],[\"Carol \\\"C\\\" \\\\ one\",\"cc@example.com\"]],\"more\":3,\"subject\":\"Plan\","
	"\"date\":1798506000,\"mid\":\"<a@example.com>\",\"preview\":\"Hello\",\"read\":1,\"draft\":1,\"file\":1,\"size\":12345,"
	"\"labels\":[\"inbox\",\"work  label\"],\"thread\":\"t1\"}";

/* How many checks failed so far. */
static int failures;

/* The directory the tables of the test are made in. */
static const char *test_directory;

#define CHECK(condition) test_check((condition) != 0, __LINE__, #condition)

static void test_check(int ok, int line, const char *text);
static int test_text_same(const char *one, const char *other);
static char *test_copy(const char *text);
static char *test_fill(size_t count, const char *unit);
static void test_record_same(const void *value, size_t length, const char *expected, int line);
static void test_clean_one(const char *bytes, size_t length, size_t most, const char *expected, int line);
static void test_clean(void);
static void test_keys(void);
static void test_body_path(void);
static void test_person_set(struct mb_person *person, const char *name, const char *address);
static struct mb_person *test_people_new(size_t count, const char *address);
static void test_example_set(struct mb_item *item);
static int test_again(const struct mb_item *item, struct mb_item *read);
static void test_written(const struct mb_item *item, const char *expected, int line);
static void test_person_same(const struct mb_person *one, const struct mb_person *other);
static void test_item_same(const struct mb_item *one, const struct mb_item *other);
static void test_round(void);
static void test_people_limits(void);
static void test_text_limits(void);
static void test_name_limits(void);
static void test_item_empty(const struct mb_item *item);
static void test_read_refused(const char *text, int expected, int line);
static void test_refused(void);
static void test_defaults(void);
static struct ol_db *test_table(const char *name);
static void test_folder_set(struct mb_folder *folder, const char *id, const char *name, enum mb_role role, int64_t unread);
static int test_folders_commit(struct ol_db *db, const struct mb_folder *folders, size_t count);
static void test_value_copy(struct ol_db *db, const char *id, void **value, size_t *length);
static void test_put_raw(struct ol_db *db, const char *key, const char *text);
static void test_folders(void);
static void test_folders_limits(void);
static void test_service(void);

/* Runs every part and tells how many checks failed. */
int
main(
	int argc,
	char **argv)
{
	/* The directory to work in comes from the script. */
	if (argc != 2) {
		printf("mail-mailbox: FAIL (usage)\n");
		return 2;
	}
	test_directory = argv[1];

	/* Runs the parts one after another. */
	test_clean();
	test_keys();
	test_body_path();
	test_round();
	test_people_limits();
	test_text_limits();
	test_name_limits();
	test_refused();
	test_defaults();
	test_folders();
	test_folders_limits();
	test_service();

	/* Reports the failures. */
	if (failures != 0) {
		printf("mail-mailbox: FAIL (%d)\n", failures);
		return 1;
	}

	/* Succeeded: every check held. */
	printf("mail-mailbox: PASS\n");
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

/* Tells whether two texts, either of which may be absent, are the same. */
static int
test_text_same(
	const char *one,
	const char *other)
{
	int order;

	/* Two absent texts are the same, one is not. */
	if (one == NULL && other == NULL)
		return 1;
	if (one == NULL || other == NULL)
		return 0;

	/* Compares the bytes. */
	order = strcmp(one, other);
	if (order != 0)
		return 0;

	/* Succeeded: the same text. */
	return 1;
}

/* Copies a text for an item to own. */
static char *
test_copy(
	const char *text)
{
	char *copy;

	/* The test ends when there is no memory. */
	copy = strdup(text);
	if (copy == NULL)
		exit(2);

	/* Succeeded: the caller's copy. */
	return copy;
}

/* Repeats a unit a number of times into a new text. */
static char *
test_fill(
	size_t count,
	const char *unit)
{
	char *text;
	size_t length;
	size_t at;

	/* Makes room for all the repetitions. */
	length = strlen(unit);
	text = malloc(count * length + 1U);
	if (text == NULL)
		exit(2);

	/* Copies the unit again and again. */
	for (at = 0U; at < count; at++)
		memcpy(text + at * length, unit, length);
	text[count * length] = '\0';

	/* Succeeded: the caller's text. */
	return text;
}

/* Compares a written record with an expected text put through the same writer. */
static void
test_record_same(
	const void *value,
	size_t length,
	const char *expected,
	int line)
{
	struct mj_value *root;
	char *text;
	size_t text_length;
	size_t expected_length;
	int compare;
	int same;
	int error;

	/* Writes the expected text the way records are written. */
	root = NULL;
	expected_length = strlen(expected);
	error = ol_json_parse(expected, expected_length, &root);
	test_check(error == 0, line, "expected text parses");
	if (error != 0)
		return;
	text = NULL;
	text_length = 0U;
	error = ol_json_write(root, &text, &text_length);
	mj_free(root);
	test_check(error == 0, line, "expected text writes");
	if (error != 0)
		return;

	/* The record is the same byte for byte. */
	same = 0;
	if (value != NULL && length == text_length) {
		compare = memcmp(value, text, length);
		if (compare == 0)
			same = 1;
	}
	test_check(same, line, expected);
	free(text);
}

/* Cleans bytes and compares what comes out. */
static void
test_clean_one(
	const char *bytes,
	size_t length,
	size_t most,
	const char *expected,
	int line)
{
	char *text;
	int error;
	int same;

	/* Cleans the bytes. */
	text = NULL;
	error = mb_text_clean(bytes, length, most, &text);
	test_check(error == 0, line, "mb_text_clean");
	if (error != 0)
		return;

	/* The text is what the rules give. */
	same = test_text_same(text, expected);
	test_check(same, line, expected);
	free(text);
}

/* Texts of a service are made valid UTF-8 without controls and cut. */
static void
test_clean(void)
{
	test_clean_one("a\tb", 3U, 100U, "a b", __LINE__);
	test_clean_one("\xff\xe3\x81\x82", 4U, 100U, "\xef\xbf\xbd\xe3\x81\x82", __LINE__);
	test_clean_one("\xc0\x80", 2U, 100U, "\xef\xbf\xbd\xef\xbf\xbd", __LINE__);
	test_clean_one("\xed\xa0\x80", 3U, 100U, "\xef\xbf\xbd\xef\xbf\xbd\xef\xbf\xbd", __LINE__);
	test_clean_one("\xe3\x81\x82\xe3\x81\x82\xe3\x81\x82\xe3\x81\x82", 12U, 10U, "\xe3\x81\x82\xe3\x81\x82\xe3\x81\x82", __LINE__);
	test_clean_one("\xff\xff", 2U, 5U, "\xef\xbf\xbd", __LINE__);
	test_clean_one("\xc2\x85", 2U, 100U, " ", __LINE__);
	test_clean_one("a\r\nb\x7f", 5U, 100U, "a  b ", __LINE__);
	test_clean_one("a\0b", 3U, 100U, "a b", __LINE__);
	test_clean_one("\xe3\x81", 2U, 100U, "\xef\xbf\xbd\xef\xbf\xbd", __LINE__);
	test_clean_one("\xf4\x90\x80\x80", 4U, 100U, "\xef\xbf\xbd\xef\xbf\xbd\xef\xbf\xbd\xef\xbf\xbd", __LINE__);
	test_clean_one("\xf0\x9f\x98\x80", 4U, 100U, "\xf0\x9f\x98\x80", __LINE__);
	test_clean_one("abc", 3U, 0U, "", __LINE__);
	test_clean_one(NULL, 0U, 100U, "", __LINE__);
}

/* Stream names and item keys are made and split. */
static void
test_keys(void)
{
	static const char *const refused[] = {
		"i/0123456789abcdef/a%2",
		"i/0123456789abcdef/a%zz",
		"i/0123456789abcdef/a%00",
		"x/0123456789abcdef/a",
		"i/0123456789abcdef0/a",
		"i/0123456789abcdef/",
		"i/0123456789abcdef"
	};
	char stream[MB_STREAM_ROOM];
	char key[MB_KEY_ROOM];
	char id[600];
	char *longest;
	size_t at;
	int error;
	int same;

	/* The stream of a folder comes from its id. */
	error = mb_stream("inbox", stream);
	CHECK(error == 0);
	same = test_text_same(stream, "caadbcffec903811");
	CHECK(same);
	error = mb_stream("", stream);
	CHECK(error == EINVAL);

	/* A key is made and split back into what it was made of. */
	error = mb_key("0123456789abcdef", "AAMk/=%x", key);
	CHECK(error == 0);
	same = test_text_same(key, "i/0123456789abcdef/AAMk%2F=%25x");
	CHECK(same);
	error = mb_key_split(key, stream, id, sizeof(id));
	CHECK(error == 0);
	same = test_text_same(stream, "0123456789abcdef");
	CHECK(same);
	same = test_text_same(id, "AAMk/=%x");
	CHECK(same);

	/* Room that is too small for the id is told. */
	error = mb_key_split(key, stream, id, 4U);
	CHECK(error == EMSGSIZE);
	CHECK(stream[0] == '\0');
	CHECK(id[0] == '\0');

	/* Keys of other shapes are refused and leave both texts empty. */
	for (at = 0U; at < sizeof(refused) / sizeof(refused[0]); at++) {
		strcpy(stream, "s");
		strcpy(id, "i");
		error = mb_key_split(refused[at], stream, id, sizeof(id));
		CHECK(error == EINVAL);
		CHECK(stream[0] == '\0');
		CHECK(id[0] == '\0');
	}

	/* An id too long for a key is told. */
	longest = test_fill(500U, "a");
	error = mb_key("0123456789abcdef", longest, key);
	CHECK(error == EMSGSIZE);
	free(longest);
}

/* The path of a body comes from the whole key. */
static void
test_body_path(void)
{
	char path[256];
	int error;
	int same;

	/* The message as it came. */
	error = mb_body_path("/d", "i/0123456789abcdef/AAMk1", MB_BODY_WHOLE, path, sizeof(path));
	CHECK(error == 0);
	same = test_text_same(path, "/d/body/72/72f82663d9f719b5c31700cb5d3851ae73b6d76d11679c6a7c292d124e0785ed.eml");
	CHECK(same);

	/* Its words alone. */
	error = mb_body_path("/d", "i/0123456789abcdef/AAMk1", MB_BODY_WORDS, path, sizeof(path));
	CHECK(error == 0);
	same = test_text_same(path, "/d/body/72/72f82663d9f719b5c31700cb5d3851ae73b6d76d11679c6a7c292d124e0785ed.txt");
	CHECK(same);

	/* What is not a file of a body, and a path that does not fit. */
	error = mb_body_path("/d", "i/0123456789abcdef/AAMk1", 2U, path, sizeof(path));
	CHECK(error == EINVAL);
	error = mb_body_path("/d", "i/0123456789abcdef/AAMk1", MB_BODY_WHOLE, path, 20U);
	CHECK(error == ENAMETOOLONG);
}

/* Sets one person of an item. */
static void
test_person_set(
	struct mb_person *person,
	const char *name,
	const char *address)
{
	/* An absent text stays absent. */
	if (name != NULL)
		person->name = test_copy(name);
	if (address != NULL)
		person->address = test_copy(address);
}

/* Makes a list of people with the same address. */
static struct mb_person *
test_people_new(
	size_t count,
	const char *address)
{
	struct mb_person *people;
	size_t at;

	/* The test ends when there is no memory. */
	people = calloc(count, sizeof(*people));
	if (people == NULL)
		exit(2);

	/* Gives every person the address. */
	for (at = 0U; at < count; at++)
		people[at].address = test_copy(address);

	/* Succeeded: the caller's list. */
	return people;
}

/* Fills the message of the example record. */
static void
test_example_set(
	struct mb_item *item)
{
	mb_item_init(item);
	test_person_set(&item->from, "Aiko", "aiko@example.com");
	item->to = test_people_new(1U, "ben@example.com");
	item->to_count = 1U;
	item->subject = test_copy("Plan");
	item->date = 1798506000;
	item->message_id = test_copy("<a@example.com>");
	item->preview = test_copy("Hello");
}

/* Writes an item and reads what was written into another. */
static int
test_again(
	const struct mb_item *item,
	struct mb_item *read)
{
	char *value;
	size_t length;
	int error;

	/* Writes the record. */
	mb_item_init(read);
	value = NULL;
	length = 0U;
	error = mb_item_write(item, &value, &length);
	CHECK(error == 0);
	if (error != 0)
		return error;

	/* Reads it back. */
	error = mb_item_read(value, length, read);
	CHECK(error == 0);
	free(value);
	if (error != 0)
		return error;

	/* Succeeded: the caller owns what was read. */
	return 0;
}

/* Writes an item and compares the record with the expected one. */
static void
test_written(
	const struct mb_item *item,
	const char *expected,
	int line)
{
	char *value;
	size_t length;
	int error;

	/* Writes the record. */
	value = NULL;
	length = 0U;
	error = mb_item_write(item, &value, &length);
	test_check(error == 0, line, "mb_item_write");
	if (error != 0)
		return;

	test_record_same(value, length, expected, line);
	free(value);
}

/* Compares two people. */
static void
test_person_same(
	const struct mb_person *one,
	const struct mb_person *other)
{
	int same;

	same = test_text_same(one->name, other->name);
	CHECK(same);
	same = test_text_same(one->address, other->address);
	CHECK(same);
}

/* Compares every field of two items. */
static void
test_item_same(
	const struct mb_item *one,
	const struct mb_item *other)
{
	size_t at;
	int same;

	/* The sender and the receivers. */
	test_person_same(&one->from, &other->from);
	CHECK(one->to_count == other->to_count);
	CHECK(one->cc_count == other->cc_count);
	for (at = 0U; at < one->to_count && at < other->to_count; at++)
		test_person_same(&one->to[at], &other->to[at]);
	for (at = 0U; at < one->cc_count && at < other->cc_count; at++)
		test_person_same(&one->cc[at], &other->cc[at]);

	/* The texts. */
	same = test_text_same(one->subject, other->subject);
	CHECK(same);
	same = test_text_same(one->message_id, other->message_id);
	CHECK(same);
	same = test_text_same(one->preview, other->preview);
	CHECK(same);
	same = test_text_same(one->thread, other->thread);
	CHECK(same);

	/* The labels. */
	CHECK(one->label_count == other->label_count);
	for (at = 0U; at < one->label_count && at < other->label_count; at++) {
		same = test_text_same(one->labels[at], other->labels[at]);
		CHECK(same);
	}

	/* The numbers. */
	CHECK(one->more == other->more);
	CHECK(one->date == other->date);
	CHECK(one->size == other->size);
	CHECK(one->read == other->read);
	CHECK(one->draft == other->draft);
	CHECK(one->file == other->file);
}

/* The example is written as given, and a full message comes back whole. */
static void
test_round(void)
{
	struct mb_item item;
	struct mb_item read;
	int error;

	/* The example record, and the message it reads back into. */
	test_example_set(&item);
	test_written(&item, test_example_record, __LINE__);
	error = test_again(&item, &read);
	if (error == 0)
		test_item_same(&item, &read);
	mb_item_clear(&read);
	mb_item_clear(&item);

	/* A message with every field. */
	test_example_set(&item);
	item.cc = test_people_new(2U, "cc@example.com");
	item.cc_count = 2U;
	item.cc[1].name = test_copy("Carol \"C\" \\ one");
	item.labels = calloc(2U, sizeof(*item.labels));
	if (item.labels == NULL)
		exit(2);
	item.labels[0] = test_copy("inbox");
	item.labels[1] = test_copy("work  label");
	item.label_count = 2U;
	item.thread = test_copy("t1");
	item.more = 3;
	item.size = 12345;
	item.read = 1;
	item.draft = 1;
	item.file = 1;
	test_written(&item, test_full_record, __LINE__);
	error = test_again(&item, &read);
	if (error == 0)
		test_item_same(&item, &read);
	mb_item_clear(&read);
	mb_item_clear(&item);
}

/* People over the limits are left out and counted. */
static void
test_people_limits(void)
{
	struct mb_item item;
	struct mb_item read;
	char *long_address;
	char *kept_address;
	int error;
	int same;

	/* An address of 321 bytes and an empty one are left out, one of 320 is kept. */
	mb_item_init(&item);
	long_address = test_fill(321U, "a");
	kept_address = test_fill(320U, "b");
	item.to = calloc(3U, sizeof(*item.to));
	if (item.to == NULL)
		exit(2);
	item.to_count = 3U;
	item.to[0].address = long_address;
	item.to[1].address = kept_address;
	item.to[2].name = test_copy("No address");
	error = test_again(&item, &read);
	if (error == 0) {
		CHECK(read.to_count == 1U);
		if (read.to_count == 1U) {
			same = test_text_same(read.to[0].address, kept_address);
			CHECK(same);
		}
		CHECK(read.more == 2);
	}
	mb_item_clear(&read);
	mb_item_clear(&item);

	/* 49 to and 5 cc make 50 people, and 4 more. */
	mb_item_init(&item);
	item.to = test_people_new(49U, "to@example.com");
	item.to_count = 49U;
	item.cc = test_people_new(5U, "cc@example.com");
	item.cc_count = 5U;
	error = test_again(&item, &read);
	if (error == 0) {
		CHECK(read.to_count == 49U);
		CHECK(read.cc_count == 1U);
		CHECK(read.more == 4);
	}
	mb_item_clear(&read);
	mb_item_clear(&item);

	/* A sender with a name alone is written with an empty address. */
	mb_item_init(&item);
	test_person_set(&item.from, "Aiko", NULL);
	test_written(&item, "{\"v\":1,\"from\":[\"Aiko\",\"\"],\"date\":0,\"read\":0,\"draft\":0,\"file\":0,\"size\":-1}", __LINE__);
	mb_item_clear(&item);

	/* A sender whose address is too long is not written, nor counted. */
	mb_item_init(&item);
	long_address = test_fill(321U, "a");
	test_person_set(&item.from, "Aiko", long_address);
	free(long_address);
	test_written(&item, "{\"v\":1,\"date\":0,\"read\":0,\"draft\":0,\"file\":0,\"size\":-1}", __LINE__);
	mb_item_clear(&item);
}

/* Texts that are shown are cut, and broken ones are made good. */
static void
test_text_limits(void)
{
	struct mb_item item;
	struct mb_item read;
	int error;
	int same;

	/* Long name, subject and preview are cut at a character. */
	mb_item_init(&item);
	item.from.name = test_fill(300U, "n");
	item.from.address = test_copy("a@example.com");
	item.subject = test_fill(400U, "\xe3\x81\x82");
	item.preview = test_fill(1100U, "p");
	error = test_again(&item, &read);
	if (error == 0) {
		CHECK(read.from.name != NULL && strlen(read.from.name) == 255U);
		CHECK(read.subject != NULL && strlen(read.subject) == 999U);
		CHECK(read.preview != NULL && strlen(read.preview) == 1020U);
	}
	mb_item_clear(&read);
	mb_item_clear(&item);

	/* A broken subject does not stop the record. */
	mb_item_init(&item);
	item.subject = test_copy("a\xff\nb");
	error = test_again(&item, &read);
	if (error == 0) {
		same = test_text_same(read.subject, "a\xef\xbf\xbd b");
		CHECK(same);
	}
	mb_item_clear(&read);
	mb_item_clear(&item);
}

/* Texts that name something are kept whole or left out. */
static void
test_name_limits(void)
{
	struct mb_item item;
	struct mb_item read;
	char name[32];
	size_t at;
	int error;
	int same;

	/* Too long: left out. */
	mb_item_init(&item);
	item.message_id = test_fill(999U, "m");
	item.thread = test_fill(129U, "t");
	item.labels = calloc(1U, sizeof(*item.labels));
	if (item.labels == NULL)
		exit(2);
	item.labels[0] = test_fill(256U, "l");
	item.label_count = 1U;
	error = test_again(&item, &read);
	if (error == 0) {
		CHECK(read.message_id == NULL);
		CHECK(read.thread == NULL);
		CHECK(read.label_count == 0U);
	}
	mb_item_clear(&read);
	mb_item_clear(&item);

	/* At the limit: kept. */
	mb_item_init(&item);
	item.message_id = test_fill(998U, "m");
	item.thread = test_fill(128U, "t");
	item.labels = calloc(1U, sizeof(*item.labels));
	if (item.labels == NULL)
		exit(2);
	item.labels[0] = test_fill(255U, "l");
	item.label_count = 1U;
	error = test_again(&item, &read);
	if (error == 0)
		test_item_same(&item, &read);
	mb_item_clear(&read);
	mb_item_clear(&item);

	/* 101 labels make the first 100. */
	mb_item_init(&item);
	item.labels = calloc(101U, sizeof(*item.labels));
	if (item.labels == NULL)
		exit(2);
	for (at = 0U; at < 101U; at++) {
		snprintf(name, sizeof(name), "label%u", (unsigned)at);
		item.labels[at] = test_copy(name);
	}
	item.label_count = 101U;
	error = test_again(&item, &read);
	if (error == 0) {
		CHECK(read.label_count == 100U);
		if (read.label_count == 100U) {
			same = test_text_same(read.labels[99], "label99");
			CHECK(same);
		}
	}
	mb_item_clear(&read);
	mb_item_clear(&item);
}

/* Checks that an item is as mb_item_init leaves one. */
static void
test_item_empty(
	const struct mb_item *item)
{
	CHECK(item->from.name == NULL);
	CHECK(item->from.address == NULL);
	CHECK(item->to == NULL && item->to_count == 0U);
	CHECK(item->cc == NULL && item->cc_count == 0U);
	CHECK(item->more == 0);
	CHECK(item->subject == NULL);
	CHECK(item->message_id == NULL);
	CHECK(item->preview == NULL);
	CHECK(item->thread == NULL);
	CHECK(item->labels == NULL && item->label_count == 0U);
	CHECK(item->date == 0);
	CHECK(item->size == -1);
	CHECK(item->read == 0 && item->draft == 0 && item->file == 0);
}

/* A record is refused with an error, and nothing of it is kept. */
static void
test_read_refused(
	const char *text,
	int expected,
	int line)
{
	struct mb_item item;
	size_t length;
	int error;

	/* Reads the record. */
	length = strlen(text);
	error = mb_item_read(text, length, &item);
	test_check(error == expected, line, text);
	test_item_empty(&item);
	mb_item_clear(&item);
}

/* Records of a newer version or of wrong shapes are refused. */
static void
test_refused(void)
{
	char *subject;
	char *record;
	size_t room;

	test_read_refused("{\"v\":2,\"subject\":\"x\"}", ENOTSUP, __LINE__);
	test_read_refused("{\"subject\":\"x\"}", EINVAL, __LINE__);
	test_read_refused("{\"v\":\"1\"}", EINVAL, __LINE__);
	test_read_refused("{\"v\":1,\"from\":[\"a\"]}", EINVAL, __LINE__);
	test_read_refused("{\"v\":1,\"to\":[\"a\",\"b\"]}", EINVAL, __LINE__);
	test_read_refused("{\"v\":1,\"to\":[[\"a\",5]]}", EINVAL, __LINE__);
	test_read_refused("{\"v\":1,\"subject\":\"x\",\"cc\":[[\"a\",\"b\",\"c\"]]}", EINVAL, __LINE__);
	test_read_refused("{\"v\":1,\"subject\":5}", EINVAL, __LINE__);
	test_read_refused("{\"v\":1,\"subject\":\"x\",\"read\":2}", EINVAL, __LINE__);
	test_read_refused("{\"v\":1,\"subject\":\"x\",\"size\":-2}", EINVAL, __LINE__);
	test_read_refused("{\"v\":1,\"subject\":\"x\",\"more\":-1}", EINVAL, __LINE__);
	test_read_refused("{\"v\":1,\"subject\":\"x\",\"labels\":[5]}", EINVAL, __LINE__);
	test_read_refused("[1]", EINVAL, __LINE__);

	/* A subject of 1,001 bytes. */
	subject = test_fill(1001U, "s");
	room = strlen(subject) + 64U;
	record = malloc(room);
	if (record == NULL)
		exit(2);
	snprintf(record, room, "{\"v\":1,\"subject\":\"%s\"}", subject);
	test_read_refused(record, EINVAL, __LINE__);
	free(record);
	free(subject);
}

/* A record with the version alone, and one with a field nobody knows. */
static void
test_defaults(void)
{
	static const char alone[] = "{\"v\":1}";
	static const char unknown[] = "{\"v\":1,\"x\":{\"y\":1},\"subject\":\"Plan\"}";
	struct mb_item item;
	int error;
	int same;

	/* Everything that is not there reads as none. */
	error = mb_item_read(alone, sizeof(alone) - 1U, &item);
	CHECK(error == 0);
	test_item_empty(&item);
	mb_item_clear(&item);

	/* A field nobody knows is passed over. */
	error = mb_item_read(unknown, sizeof(unknown) - 1U, &item);
	CHECK(error == 0);
	same = test_text_same(item.subject, "Plan");
	CHECK(same);
	mb_item_clear(&item);
}

/* Opens a table in a new directory under the test's directory. */
static struct ol_db *
test_table(
	const char *name)
{
	char directory[1024];
	char path[1100];
	struct ol_db *db;
	unsigned damaged;
	char *made;
	int error;

	/* A directory of its own for every run. */
	snprintf(directory, sizeof(directory), "%s/%s-XXXXXX", test_directory, name);
	made = mkdtemp(directory);
	if (made == NULL)
		exit(2);

	/* The table of the account. */
	snprintf(path, sizeof(path), "%s/table.db", directory);
	db = NULL;
	damaged = 0U;
	error = ol_db_open(path, OL_DB_WRITE, &db, &damaged);
	if (error != 0)
		exit(2);

	/* Succeeded: the caller closes it. */
	return db;
}

/* Fills a folder; its texts are the caller's constants. */
static void
test_folder_set(
	struct mb_folder *folder,
	const char *id,
	const char *name,
	enum mb_role role,
	int64_t unread)
{
	memset(folder, 0, sizeof(*folder));
	folder->id = (char *)id;
	folder->name = (char *)name;
	folder->role = role;
	folder->unread = unread;
}

/* Puts the folders and commits the batch, also when the put fails. */
static int
test_folders_commit(
	struct ol_db *db,
	const struct mb_folder *folders,
	size_t count)
{
	struct ol_batch *batch;
	int error;
	int committed;

	/* Starts an empty batch. */
	batch = NULL;
	error = ol_batch_new(&batch);
	CHECK(error == 0);
	if (error != 0)
		return error;

	/* Puts and commits. */
	error = mb_folders_put(db, batch, folders, count);
	committed = ol_db_commit(db, batch);
	CHECK(committed == 0);
	ol_batch_free(batch);

	/* Reports what the put said. */
	if (error != 0)
		return error;

	/* Succeeded: the folders are in the table. */
	return 0;
}

/* Reads the record of a folder as it is in the table. */
static void
test_value_copy(
	struct ol_db *db,
	const char *id,
	void **value,
	size_t *length)
{
	char stream[MB_STREAM_ROOM];
	char key[64];
	int error;

	/* Finds the record by the folder's stream. */
	*value = NULL;
	*length = 0U;
	error = mb_stream(id, stream);
	CHECK(error == 0);
	snprintf(key, sizeof(key), "k/folder/%s", stream);
	error = ol_db_get(db, key, value, length);
	CHECK(error == 0);
}

/* Puts one record into the table as it is. */
static void
test_put_raw(
	struct ol_db *db,
	const char *key,
	const char *text)
{
	struct ol_batch *batch;
	size_t length;
	int error;

	/* Commits a batch of the one record. */
	batch = NULL;
	error = ol_batch_new(&batch);
	CHECK(error == 0);
	if (error != 0)
		return;
	length = strlen(text);
	error = ol_batch_put(batch, key, text, length);
	CHECK(error == 0);
	error = ol_db_commit(db, batch);
	CHECK(error == 0);
	ol_batch_free(batch);
}

/* Folders are put, read in order, kept and removed. */
static void
test_folders(void)
{
	struct ol_db *db;
	struct mb_folder given[4];
	struct mb_folder *folders;
	char inbox_stream[MB_STREAM_ROOM];
	char b_stream[MB_STREAM_ROOM];
	char expected[256];
	char key[64];
	void *before;
	void *after;
	size_t before_length;
	size_t after_length;
	size_t count;
	uint64_t serial;
	int error;
	int same;

	/* An empty table has no folders. */
	db = test_table("folders");
	folders = given;
	count = 9U;
	error = mb_folders_read(db, &folders, &count);
	CHECK(error == 0);
	CHECK(folders == NULL);
	CHECK(count == 0U);

	/* Four folders, one inside the inbox. */
	test_folder_set(&given[0], "id-b", "b", MB_ROLE_NONE, -1);
	test_folder_set(&given[1], "id-trash", "Trash", MB_ROLE_TRASH, 0);
	test_folder_set(&given[2], "id-a", "a", MB_ROLE_NONE, 5);
	test_folder_set(&given[3], "id-inbox", "Inbox", MB_ROLE_INBOX, 2);
	error = mb_stream("id-inbox", inbox_stream);
	CHECK(error == 0);
	strcpy(given[2].parent, inbox_stream);
	error = test_folders_commit(db, given, 4U);
	CHECK(error == 0);

	/* They are read with those of a role first, then by name. */
	folders = NULL;
	count = 0U;
	error = mb_folders_read(db, &folders, &count);
	CHECK(error == 0);
	CHECK(count == 4U);
	if (count == 4U) {
		same = test_text_same(folders[0].id, "id-inbox");
		CHECK(same);
		same = test_text_same(folders[1].id, "id-trash");
		CHECK(same);
		same = test_text_same(folders[2].id, "id-a");
		CHECK(same);
		same = test_text_same(folders[3].id, "id-b");
		CHECK(same);
		CHECK(folders[0].role == MB_ROLE_INBOX);
		CHECK(folders[1].role == MB_ROLE_TRASH);
		CHECK(folders[2].role == MB_ROLE_NONE);
		CHECK(folders[0].unread == 2);
		CHECK(folders[1].unread == 0);
		CHECK(folders[2].unread == 5);
		CHECK(folders[3].unread == -1);
		same = test_text_same(folders[2].parent, inbox_stream);
		CHECK(same);
		CHECK(folders[0].parent[0] == '\0');
		same = test_text_same(folders[2].name, "a");
		CHECK(same);
		same = test_text_same(folders[0].stream, inbox_stream);
		CHECK(same);
	}
	mb_folders_free(folders, count);

	/* The records are written in their order, NONE without a role. */
	test_value_copy(db, "id-a", &before, &before_length);
	snprintf(expected, sizeof(expected), "{\"v\":1,\"id\":\"id-a\",\"name\":\"a\",\"parent\":\"%s\",\"unread\":5}", inbox_stream);
	test_record_same(before, before_length, expected, __LINE__);
	test_value_copy(db, "id-inbox", &after, &after_length);
	test_record_same(after, after_length, "{\"v\":1,\"id\":\"id-inbox\",\"name\":\"Inbox\",\"role\":\"inbox\",\"unread\":2}", __LINE__);
	free(after);

	/* The same folders again write nothing. */
	serial = ol_db_serial(db);
	error = test_folders_commit(db, given, 4U);
	CHECK(error == 0);
	CHECK(ol_db_serial(db) == serial);
	test_value_copy(db, "id-a", &after, &after_length);
	CHECK(before_length == after_length);
	if (before != NULL && after != NULL && before_length == after_length)
		CHECK(memcmp(before, after, before_length) == 0);
	free(before);
	free(after);

	/* A folder that is no longer told is removed. */
	given[2] = given[3];
	error = test_folders_commit(db, given, 3U);
	CHECK(error == 0);
	error = mb_folders_read(db, &folders, &count);
	CHECK(error == 0);
	CHECK(count == 3U);
	mb_folders_free(folders, count);

	/* A broken record alone is not seen. */
	error = mb_stream("id-b", b_stream);
	CHECK(error == 0);
	snprintf(key, sizeof(key), "k/folder/%s", b_stream);
	test_put_raw(db, key, "{\"v\":1}");
	error = mb_folders_read(db, &folders, &count);
	CHECK(error == 0);
	CHECK(count == 2U);
	mb_folders_free(folders, count);

	/* A role nobody knows reads as none; a newer record stops the read. */
	test_put_raw(db, key, "{\"v\":1,\"id\":\"id-b\",\"role\":\"spam-box\"}");
	error = mb_folders_read(db, &folders, &count);
	CHECK(error == 0);
	CHECK(count == 3U);
	if (count == 3U) {
		CHECK(folders[2].role == MB_ROLE_NONE);
		CHECK(folders[2].name == NULL);
	}
	mb_folders_free(folders, count);
	test_put_raw(db, key, "{\"v\":2,\"id\":\"id-b\"}");
	folders = NULL;
	count = 9U;
	error = mb_folders_read(db, &folders, &count);
	CHECK(error == ENOTSUP);
	CHECK(folders == NULL);
	CHECK(count == 0U);

	ol_db_close(db);
}

/* Too many folders, or one wrong folder, change nothing. */
static void
test_folders_limits(void)
{
	struct ol_db *db;
	struct mb_folder given[2];
	struct mb_folder *many;
	struct mb_folder *folders;
	size_t count;
	size_t at;
	uint64_t serial;
	int error;

	/* One folder to begin with. */
	db = test_table("limits");
	test_folder_set(&given[0], "id-kept", "kept", MB_ROLE_NONE, 0);
	error = test_folders_commit(db, given, 1U);
	CHECK(error == 0);
	serial = ol_db_serial(db);

	/* 2,001 folders are too many. */
	many = calloc(2001U, sizeof(*many));
	if (many == NULL)
		exit(2);
	for (at = 0U; at < 2001U; at++) {
		many[at].id = malloc(32U);
		if (many[at].id == NULL)
			exit(2);
		snprintf(many[at].id, 32U, "many-%u", (unsigned)at);
	}
	error = test_folders_commit(db, many, 2001U);
	CHECK(error == EMSGSIZE);
	CHECK(ol_db_serial(db) == serial);
	for (at = 0U; at < 2001U; at++)
		free(many[at].id);
	free(many);

	/* One wrong folder leaves the batch untouched. */
	test_folder_set(&given[0], "id-new", "new", MB_ROLE_NONE, 0);
	test_folder_set(&given[1], "", "empty", MB_ROLE_NONE, 0);
	error = test_folders_commit(db, given, 2U);
	CHECK(error == EINVAL);
	CHECK(ol_db_serial(db) == serial);

	/* The folder of before is still there. */
	error = mb_folders_read(db, &folders, &count);
	CHECK(error == 0);
	CHECK(count == 1U);
	mb_folders_free(folders, count);

	ol_db_close(db);
}

/* What the service can do is kept and read. */
static void
test_service(void)
{
	struct ol_db *db;
	struct ol_batch *batch;
	void *value;
	size_t length;
	unsigned can;
	int error;

	/* Nothing told yet. */
	db = test_table("service");
	can = 99U;
	error = mb_can_read(db, &can);
	CHECK(error == 0);
	CHECK(can == 0U);

	/* Put, committed and read again. */
	batch = NULL;
	error = ol_batch_new(&batch);
	CHECK(error == 0);
	error = mb_can_put(batch, MB_CAN_REMOVE | MB_CAN_SEARCH);
	CHECK(error == 0);
	error = ol_db_commit(db, batch);
	CHECK(error == 0);
	ol_batch_free(batch);
	error = mb_can_read(db, &can);
	CHECK(error == 0);
	CHECK(can == (MB_CAN_REMOVE | MB_CAN_SEARCH));
	value = NULL;
	length = 0U;
	error = ol_db_get(db, "k/service", &value, &length);
	CHECK(error == 0);
	test_record_same(value, length, "{\"v\":1,\"remove\":1,\"move\":0,\"search\":1}", __LINE__);
	free(value);

	/* A record of a newer version is told as one. */
	test_put_raw(db, "k/service", "{\"v\":2,\"remove\":1}");
	error = mb_can_read(db, &can);
	CHECK(error == ENOTSUP);
	CHECK(can == 0U);

	ol_db_close(db);
}
