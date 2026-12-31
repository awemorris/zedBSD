/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the waiting changes of Mail and of the marks of its account
 * table (mailsync/waiting.c).
 *
 * The changes are made and compared with their patches, joined and laid over a
 * message, and the marks of moves, bodies and searches are put into a table of
 * a new directory, read back, and read again after the table is opened anew.
 */

#include "userland/desktop/mailsync/waiting.h"
#include "userland/desktop/libonline/sync.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The inbox and the other folders of the test. */
#define TEST_INBOX	"caadbcffec903811"
#define TEST_ARCHIVE	"1111111111111111"
#define TEST_THIRD	"2222222222222222"
#define TEST_FOURTH	"3333333333333333"

/* The message of the example, and the places it goes. */
#define TEST_KEY	"i/" TEST_INBOX "/AAMk1"
#define TEST_MOVED	"i/" TEST_ARCHIVE "/AAMk1"
#define TEST_MOVED_AGAIN	"i/" TEST_THIRD "/AAMk1"
#define TEST_MOVED_LAST	"i/" TEST_FOURTH "/AAMk1"

/* How many checks failed so far. */
static int failures;

/* The directory the tables of the test are made in. */
static const char *test_directory;

#define CHECK(condition) test_check((condition) != 0, __LINE__, #condition)

static void test_check(int ok, int line, const char *text);
static int test_text_same(const char *one, const char *other);
static char *test_patch_text(const struct mj_value *patch);
static void test_patch_same(const struct mj_value *patch, const char *expected, int line);
static struct mj_value *test_json(const char *text);
static void test_change_empty(const struct ol_change *change, int line);
static void test_bad_keys(void);
static void test_changes(void);
static void test_letter_set(struct mb_letter *letter, const char *const *to, size_t count);
static void test_send_refused(const struct mb_letter *letter, int expected, int line);
static void test_send(void);
static void test_join_one(struct ol_change *earlier, struct ol_change *later, const char *expected, int line);
static void test_join_refused(struct ol_change *earlier, struct ol_change *later, int line);
static void test_join(void);
static void test_overlay_one(const struct ol_change *const *changes, size_t count, int read, const char *stream, int hidden, int line);
static void test_overlay(void);
static void test_path(const char *name, char *path, size_t room);
static struct ol_db *test_open(const char *path);
static void test_put_raw(struct ol_db *db, const char *key, const char *value, size_t length);
static void test_put_item(struct ol_db *db, const char *key, char tag);
static void test_moved_one(struct ol_db *db, const char *key, const char *now);
static void test_commit_move(struct ol_db *db, const char *key, const char *now);
static void test_moved(const char *path);
static void test_moved_chains(void);
static void test_moved_check(struct ol_db *db);
static void test_body_put(struct ol_db *db, const char *key, unsigned state, const char *word, int64_t opened);
static void test_body_one(struct ol_db *db, const char *key, unsigned state, const char *word, int64_t opened, int line);
static void test_body(const char *path);
static void test_body_check(struct ol_db *db);
static void test_found(const char *path);
static void test_found_check(struct ol_db *db);
static void test_marks(void);

/* Runs every part and tells how many checks failed. */
int
main(
	int argc,
	char **argv)
{
	/* The directory to work in comes from the script. */
	if (argc != 2) {
		printf("mail-waiting: FAIL (usage)\n");
		return 2;
	}
	test_directory = argv[1];

	/* Runs the parts one after another. */
	test_changes();
	test_bad_keys();
	test_send();
	test_join();
	test_overlay();
	test_marks();

	/* Reports the failures. */
	if (failures != 0) {
		printf("mail-waiting: FAIL (%d)\n", failures);
		return 1;
	}

	/* Succeeded: every check held. */
	printf("mail-waiting: PASS\n");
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

/* Writes a patch as records are written; NULL when it cannot. */
static char *
test_patch_text(
	const struct mj_value *patch)
{
	char *text;
	size_t length;
	int error;

	/* Writes the tree. */
	text = NULL;
	length = 0U;
	error = ol_json_write(patch, &text, &length);
	if (error != 0)
		return NULL;

	/* Succeeded: the caller owns the text. */
	return text;
}

/* Compares a patch with an expected one, both written the same way. */
static void
test_patch_same(
	const struct mj_value *patch,
	const char *expected,
	int line)
{
	struct mj_value *root;
	char *told;
	char *wanted;
	int same;

	/* Writes the expected text the way patches are written. */
	root = test_json(expected);
	wanted = test_patch_text(root);
	mj_free(root);
	told = test_patch_text(patch);

	/* The two texts are the same byte for byte. */
	same = 0;
	if (told != NULL && wanted != NULL)
		same = test_text_same(told, wanted);
	test_check(same, line, expected);
	free(told);
	free(wanted);
}

/* Parses a JSON text the test wrote itself. */
static struct mj_value *
test_json(
	const char *text)
{
	struct mj_value *root;
	size_t length;
	int error;

	/* The test ends when its own text does not parse. */
	root = NULL;
	length = strlen(text);
	error = ol_json_parse(text, length, &root);
	if (error != 0)
		exit(2);

	/* Succeeded: the caller owns the tree. */
	return root;
}

/* Checks that a change holds nothing. */
static void
test_change_empty(
	const struct ol_change *change,
	int line)
{
	test_check(change->object == NULL, line, "object");
	test_check(change->patch == NULL, line, "patch");
	test_check(change->op == 0U, line, "op");
	test_check(change->uuid[0] == '\0', line, "uuid");
}

/* The read, move and remove changes hold their patches. */
static void
test_changes(void)
{
	struct ol_change change;
	char to[MB_STREAM_ROOM];
	int error;
	int same;

	/* Read. */
	error = mb_change_read(TEST_KEY, 1, &change);
	CHECK(error == 0);
	CHECK(change.op == MB_OP_READ);
	CHECK(change.state == OL_CHANGE_WAITING);
	CHECK(change.uuid[0] == '\0');
	same = test_text_same(change.object, TEST_KEY);
	CHECK(same);
	test_patch_same(change.patch, "{\"v\":1,\"read\":1}", __LINE__);
	error = mb_change_move_to(&change, to);
	CHECK(error == EINVAL);
	CHECK(to[0] == '\0');
	ol_change_clear(&change);

	/* Move. */
	error = mb_change_move(TEST_KEY, TEST_INBOX, TEST_ARCHIVE, &change);
	CHECK(error == 0);
	CHECK(change.op == MB_OP_MOVE);
	same = test_text_same(change.object, TEST_KEY);
	CHECK(same);
	test_patch_same(change.patch, "{\"v\":1,\"from\":\"" TEST_INBOX "\",\"to\":\"" TEST_ARCHIVE "\"}", __LINE__);
	error = mb_change_move_to(&change, to);
	CHECK(error == 0);
	same = test_text_same(to, TEST_ARCHIVE);
	CHECK(same);
	ol_change_clear(&change);

	/* Remove. */
	error = mb_change_remove(TEST_KEY, &change);
	CHECK(error == 0);
	CHECK(change.op == MB_OP_REMOVE);
	same = test_text_same(change.object, TEST_KEY);
	CHECK(same);
	test_patch_same(change.patch, "{\"v\":1}", __LINE__);
	ol_change_clear(&change);
}

/* Keys and streams of other shapes make no change. */
static void
test_bad_keys(void)
{
	static const char *const bad[] = {
		"x/" TEST_INBOX "/AAMk1",
		"i/caadbcffec90381/AAMk1",
		"i/CAADBCFFEC903811/AAMk1",
		"i/" TEST_INBOX
	};
	struct ol_change change;
	size_t at;
	int error;

	/* Every change refuses the key. */
	for (at = 0U; at < sizeof(bad) / sizeof(bad[0]); at++) {
		error = mb_change_read(bad[at], 1, &change);
		CHECK(error == EINVAL);
		test_change_empty(&change, __LINE__);
		error = mb_change_move(bad[at], TEST_INBOX, TEST_ARCHIVE, &change);
		CHECK(error == EINVAL);
		test_change_empty(&change, __LINE__);
		error = mb_change_remove(bad[at], &change);
		CHECK(error == EINVAL);
		test_change_empty(&change, __LINE__);
	}

	/* A move also refuses a folder that is no stream name. */
	error = mb_change_move(TEST_KEY, "inbox", TEST_ARCHIVE, &change);
	CHECK(error == EINVAL);
	test_change_empty(&change, __LINE__);
	error = mb_change_move(TEST_KEY, TEST_INBOX, "111111111111111G", &change);
	CHECK(error == EINVAL);
	test_change_empty(&change, __LINE__);
}

/* Fills a letter with the given receivers. */
static void
test_letter_set(
	struct mb_letter *letter,
	const char *const *to,
	size_t count)
{
	memset(letter, 0, sizeof(*letter));
	letter->message_id = "<m1@example.com>";
	letter->from = "aiko@example.com";
	letter->to = to;
	letter->to_count = count;
	letter->subject = "Plan";
}

/* A letter is refused and no change is made. */
static void
test_send_refused(
	const struct mb_letter *letter,
	int expected,
	int line)
{
	struct ol_change change;
	int error;

	error = mb_change_send(letter, &change);
	test_check(error == expected, line, "mb_change_send");
	test_change_empty(&change, line);
}

/* A message to send has a new uuid and every receiver. */
static void
test_send(void)
{
	static const char *const one[] = { "ben@example.com" };
	static const char *const broken[] = { "ben@example.com", "a@x\nb" };
	static const char *const tabbed[] = { "ben\t@example.com" };
	static const char *const empty[] = { "" };
	const char *to[60];
	const char **many;
	char addresses[60][32];
	char *long_address;
	char *subject;
	char expected_object[64];
	char first_uuid[37];
	struct mb_letter letter;
	struct ol_change change;
	struct mj_value *array;
	struct mj_value *element;
	const char *text;
	size_t count;
	size_t at;
	int error;
	int same;

	/* A letter with one receiver, a reply and a draft. */
	test_letter_set(&letter, one, 1U);
	letter.reply_key = TEST_KEY;
	letter.draft = "0f0e0d0c-0b0a-4908-8706-050403020100";
	error = mb_change_send(&letter, &change);
	CHECK(error == 0);
	CHECK(change.op == MB_OP_SEND);
	test_patch_same(change.patch,
			"{\"v\":1,\"mid\":\"<m1@example.com>\",\"from\":\"aiko@example.com\",\"to\":[\"ben@example.com\"],"
			"\"subject\":\"Plan\",\"reply\":\"" TEST_KEY "\",\"draft\":\"0f0e0d0c-0b0a-4908-8706-050403020100\"}",
			__LINE__);
	CHECK(strlen(change.uuid) == 36U);
	CHECK(change.uuid[14] == '4');
	CHECK(change.uuid[19] == '8' || change.uuid[19] == '9' || change.uuid[19] == 'a' || change.uuid[19] == 'b');
	snprintf(expected_object, sizeof(expected_object), "new-%s", change.uuid);
	same = test_text_same(change.object, expected_object);
	CHECK(same);
	memcpy(first_uuid, change.uuid, sizeof(first_uuid));
	ol_change_clear(&change);

	/* Without them, and a second uuid differs. */
	test_letter_set(&letter, one, 1U);
	error = mb_change_send(&letter, &change);
	CHECK(error == 0);
	test_patch_same(change.patch,
			"{\"v\":1,\"mid\":\"<m1@example.com>\",\"from\":\"aiko@example.com\",\"to\":[\"ben@example.com\"],\"subject\":\"Plan\"}",
			__LINE__);
	same = test_text_same(change.uuid, first_uuid);
	CHECK(same == 0);
	ol_change_clear(&change);

	/* Sixty receivers are all there, and a long subject is cut. */
	for (at = 0U; at < 60U; at++) {
		snprintf(addresses[at], sizeof(addresses[at]), "u%02u@example.com", (unsigned)at);
		to[at] = addresses[at];
	}
	test_letter_set(&letter, to, 60U);
	subject = malloc(400U * 3U + 1U);
	if (subject == NULL)
		exit(2);
	for (at = 0U; at < 400U; at++)
		memcpy(subject + at * 3U, "\xe3\x81\x82", 3U);
	subject[400U * 3U] = '\0';
	letter.subject = subject;
	error = mb_change_send(&letter, &change);
	CHECK(error == 0);
	array = mj_get(change.patch, "to");
	CHECK(array != NULL);
	count = 0U;
	if (array != NULL) {
		for (element = array->child; element != NULL; element = element->next) {
			same = test_text_same(element->text, addresses[count]);
			CHECK(same);
			count++;
		}
	}
	CHECK(count == 60U);
	text = ol_json_text(change.patch, "subject");
	CHECK(text != NULL);
	if (text != NULL)
		CHECK(strlen(text) == 999U);
	ol_change_clear(&change);
	free(subject);

	/* Letters that cannot be sent. */
	test_letter_set(&letter, one, 0U);
	test_send_refused(&letter, EINVAL, __LINE__);
	test_letter_set(&letter, broken, 2U);
	test_send_refused(&letter, EINVAL, __LINE__);
	test_letter_set(&letter, empty, 1U);
	test_send_refused(&letter, EINVAL, __LINE__);
	test_letter_set(&letter, tabbed, 1U);
	test_send_refused(&letter, EINVAL, __LINE__);
	test_letter_set(&letter, one, 1U);
	letter.from = "aiko\r@example.com";
	test_send_refused(&letter, EINVAL, __LINE__);
	test_letter_set(&letter, one, 1U);
	letter.message_id = "";
	test_send_refused(&letter, EINVAL, __LINE__);
	test_letter_set(&letter, one, 1U);
	letter.message_id = NULL;
	test_send_refused(&letter, EINVAL, __LINE__);
	test_letter_set(&letter, one, 1U);
	letter.reply_key = "i/other";
	test_send_refused(&letter, EINVAL, __LINE__);

	/* Three hundred addresses of 300 bytes do not fit a patch. */
	long_address = malloc(301U);
	if (long_address == NULL)
		exit(2);
	memset(long_address, 'a', 300U);
	long_address[300U] = '\0';
	many = calloc(300U, sizeof(*many));
	if (many == NULL)
		exit(2);
	for (at = 0U; at < 300U; at++)
		many[at] = long_address;
	test_letter_set(&letter, many, 300U);
	test_send_refused(&letter, EMSGSIZE, __LINE__);
	free(many);
	free(long_address);
}

/* Joins two changes and compares the patch of the earlier. */
static void
test_join_one(
	struct ol_change *earlier,
	struct ol_change *later,
	const char *expected,
	int line)
{
	int joined;

	joined = mb_change_join(earlier, later);
	test_check(joined == 1, line, "joined");
	test_patch_same(earlier->patch, expected, line);
}

/* Two changes that cannot be joined leave the earlier as it was. */
static void
test_join_refused(
	struct ol_change *earlier,
	struct ol_change *later,
	int line)
{
	char *before;
	char *after;
	const char *object;
	int joined;
	int same;

	before = test_patch_text(earlier->patch);
	object = earlier->object;
	joined = mb_change_join(earlier, later);
	test_check(joined == 0, line, "not joined");
	after = test_patch_text(earlier->patch);
	same = test_text_same(before, after);
	test_check(same, line, "patch unchanged");
	test_check(earlier->object == object, line, "object unchanged");
	free(before);
	free(after);
}

/* Changes that wait for the same message are joined by the table. */
static void
test_join(void)
{
	static const char *const one[] = { "ben@example.com" };
	struct mb_letter letter;
	struct ol_change earlier;
	struct ol_change later;
	int error;

	/* Read, then read again: the later value. */
	error = mb_change_read(TEST_KEY, 1, &earlier);
	CHECK(error == 0);
	error = mb_change_read(TEST_KEY, 0, &later);
	CHECK(error == 0);
	test_join_one(&earlier, &later, "{\"v\":1,\"read\":0}", __LINE__);

	/* A change that was maybe sent is not joined. */
	earlier.unsure = 1;
	test_join_refused(&earlier, &later, __LINE__);
	ol_change_clear(&earlier);
	ol_change_clear(&later);

	/* A to B, then B to C: from A to C. */
	error = mb_change_move(TEST_KEY, TEST_INBOX, TEST_ARCHIVE, &earlier);
	CHECK(error == 0);
	error = mb_change_move(TEST_KEY, TEST_ARCHIVE, TEST_THIRD, &later);
	CHECK(error == 0);
	test_join_one(&earlier, &later, "{\"v\":1,\"from\":\"" TEST_INBOX "\",\"to\":\"" TEST_THIRD "\"}", __LINE__);
	ol_change_clear(&earlier);
	ol_change_clear(&later);

	/* A to B, then back to A: kept as from A to A. */
	error = mb_change_move(TEST_KEY, TEST_INBOX, TEST_ARCHIVE, &earlier);
	CHECK(error == 0);
	error = mb_change_move(TEST_KEY, TEST_ARCHIVE, TEST_INBOX, &later);
	CHECK(error == 0);
	test_join_one(&earlier, &later, "{\"v\":1,\"from\":\"" TEST_INBOX "\",\"to\":\"" TEST_INBOX "\"}", __LINE__);
	ol_change_clear(&earlier);
	ol_change_clear(&later);

	/* A move that does not start where the earlier ended is not joined. */
	error = mb_change_move(TEST_KEY, TEST_INBOX, TEST_ARCHIVE, &earlier);
	CHECK(error == 0);
	error = mb_change_move(TEST_KEY, TEST_INBOX, TEST_THIRD, &later);
	CHECK(error == 0);
	test_join_refused(&earlier, &later, __LINE__);
	ol_change_clear(&later);

	/* A read after a move, and a move of another message. */
	error = mb_change_read(TEST_KEY, 1, &later);
	CHECK(error == 0);
	test_join_refused(&earlier, &later, __LINE__);
	ol_change_clear(&later);
	error = mb_change_move(TEST_MOVED, TEST_ARCHIVE, TEST_THIRD, &later);
	CHECK(error == 0);
	test_join_refused(&earlier, &later, __LINE__);
	ol_change_clear(&later);

	/* A patch that cannot be read. */
	error = mb_change_move(TEST_KEY, TEST_ARCHIVE, TEST_THIRD, &later);
	CHECK(error == 0);
	mj_free(later.patch);
	later.patch = test_json("{\"v\":1,\"from\":\"" TEST_ARCHIVE "\"}");
	test_join_refused(&earlier, &later, __LINE__);
	ol_change_clear(&earlier);
	ol_change_clear(&later);

	/* Removes and sends are not joined. */
	error = mb_change_remove(TEST_KEY, &earlier);
	CHECK(error == 0);
	error = mb_change_remove(TEST_KEY, &later);
	CHECK(error == 0);
	test_join_refused(&earlier, &later, __LINE__);
	ol_change_clear(&earlier);
	ol_change_clear(&later);
	test_letter_set(&letter, one, 1U);
	error = mb_change_send(&letter, &earlier);
	CHECK(error == 0);
	error = mb_change_send(&letter, &later);
	CHECK(error == 0);
	test_join_refused(&earlier, &later, __LINE__);
	ol_change_clear(&earlier);
	ol_change_clear(&later);
}

/* Lays changes over an unread message of the inbox and compares what comes out. */
static void
test_overlay_one(
	const struct ol_change *const *changes,
	size_t count,
	int read,
	const char *stream,
	int hidden,
	int line)
{
	struct mb_item item;
	char folder[MB_STREAM_ROOM];
	int removing;
	int error;
	int same;

	mb_item_init(&item);
	memcpy(folder, TEST_INBOX, sizeof(folder));
	removing = 7;
	error = mb_overlay(&item, folder, &removing, changes, count);
	test_check(error == 0, line, "mb_overlay");
	test_check(item.read == read, line, "read");
	same = test_text_same(folder, stream);
	test_check(same, line, "stream");
	test_check(removing == hidden, line, "hidden");
	mb_item_clear(&item);
}

/* Waiting changes are laid over a message in their order. */
static void
test_overlay(void)
{
	static const char *const one[] = { "ben@example.com" };
	struct mb_letter letter;
	struct ol_change seen;
	struct ol_change unseen;
	struct ol_change move;
	struct ol_change remove_change;
	struct ol_change send;
	struct ol_change broken_move;
	struct ol_change broken_read;
	struct ol_change unknown;
	const struct ol_change *changes[4];
	int error;

	/* Makes the changes of the parts below. */
	error = mb_change_read(TEST_KEY, 1, &seen);
	CHECK(error == 0);
	error = mb_change_read(TEST_KEY, 0, &unseen);
	CHECK(error == 0);
	error = mb_change_move(TEST_KEY, TEST_INBOX, TEST_ARCHIVE, &move);
	CHECK(error == 0);
	error = mb_change_remove(TEST_KEY, &remove_change);
	CHECK(error == 0);

	/* The example: read, then moved. */
	changes[0] = &seen;
	changes[1] = &move;
	test_overlay_one(changes, 2U, 1, TEST_ARCHIVE, 0, __LINE__);

	/* Read, moved, unread again. */
	changes[2] = &unseen;
	test_overlay_one(changes, 3U, 0, TEST_ARCHIVE, 0, __LINE__);

	/* Removed, and still hidden with a read after it. */
	changes[0] = &remove_change;
	test_overlay_one(changes, 1U, 0, TEST_INBOX, 1, __LINE__);
	changes[1] = &seen;
	test_overlay_one(changes, 2U, 1, TEST_INBOX, 1, __LINE__);

	/* A change being sent counts as waiting. */
	move.state = OL_CHANGE_SENDING;
	changes[0] = &move;
	test_overlay_one(changes, 1U, 0, TEST_ARCHIVE, 0, __LINE__);

	/* Blocked changes are not laid over. */
	seen.state = OL_CHANGE_BLOCKED;
	move.state = OL_CHANGE_BLOCKED;
	remove_change.state = OL_CHANGE_BLOCKED;
	changes[0] = &seen;
	changes[1] = &move;
	changes[2] = &remove_change;
	test_overlay_one(changes, 3U, 0, TEST_INBOX, 0, __LINE__);

	/* A blocked move, then a waiting read: read, where it was. */
	seen.state = OL_CHANGE_WAITING;
	changes[0] = &move;
	changes[1] = &seen;
	test_overlay_one(changes, 2U, 1, TEST_INBOX, 0, __LINE__);

	/* Patches that cannot be read, a send and an unknown operation. */
	error = mb_change_move(TEST_KEY, TEST_INBOX, TEST_ARCHIVE, &broken_move);
	CHECK(error == 0);
	mj_free(broken_move.patch);
	broken_move.patch = test_json("{\"v\":1,\"from\":\"" TEST_INBOX "\"}");
	error = mb_change_read(TEST_KEY, 1, &broken_read);
	CHECK(error == 0);
	mj_free(broken_read.patch);
	broken_read.patch = test_json("{\"v\":1,\"read\":\"1\"}");
	test_letter_set(&letter, one, 1U);
	error = mb_change_send(&letter, &send);
	CHECK(error == 0);
	error = mb_change_read(TEST_KEY, 1, &unknown);
	CHECK(error == 0);
	unknown.op = 9U;
	changes[0] = &broken_move;
	changes[1] = &broken_read;
	changes[2] = &send;
	changes[3] = &unknown;
	test_overlay_one(changes, 4U, 0, TEST_INBOX, 0, __LINE__);
	test_overlay_one(NULL, 0U, 0, TEST_INBOX, 0, __LINE__);

	ol_change_clear(&seen);
	ol_change_clear(&unseen);
	ol_change_clear(&move);
	ol_change_clear(&remove_change);
	ol_change_clear(&send);
	ol_change_clear(&broken_move);
	ol_change_clear(&broken_read);
	ol_change_clear(&unknown);
}

/* Gives the path of a table in a new directory under the test's. */
static void
test_path(
	const char *name,
	char *path,
	size_t room)
{
	char directory[1024];
	char *made;

	/* A directory of its own for every run. */
	snprintf(directory, sizeof(directory), "%s/%s-XXXXXX", test_directory, name);
	made = mkdtemp(directory);
	if (made == NULL)
		exit(2);
	snprintf(path, room, "%s/table.db", directory);
}

/* Opens a table for writing. */
static struct ol_db *
test_open(
	const char *path)
{
	struct ol_db *db;
	unsigned damaged;
	int error;

	/* The test ends when the table cannot be opened. */
	db = NULL;
	damaged = 0U;
	error = ol_db_open(path, OL_DB_WRITE, &db, &damaged);
	if (error != 0)
		exit(2);

	/* Succeeded: the caller closes it. */
	return db;
}

/* Puts one value into the table as it is. */
static void
test_put_raw(
	struct ol_db *db,
	const char *key,
	const char *value,
	size_t length)
{
	struct ol_batch *batch;
	int error;

	/* Commits a batch of the one value. */
	batch = NULL;
	error = ol_batch_new(&batch);
	CHECK(error == 0);
	if (error != 0)
		return;
	error = ol_batch_put(batch, key, value, length);
	CHECK(error == 0);
	error = ol_db_commit(db, batch);
	CHECK(error == 0);
	ol_batch_free(batch);
}

/* Puts an item as the sync writes one: its 12-byte head ('L' or 'X') and a record. */
static void
test_put_item(
	struct ol_db *db,
	const char *key,
	char tag)
{
	static const char record[] = "{\"v\":1}";
	char value[64];
	int length;

	length = snprintf(value, sizeof(value), "%c0000000001\n%s", tag, record);
	CHECK(length > 0);
	test_put_raw(db, key, value, (size_t)length);
}

/* Follows a key and compares where it leads. */
static void
test_moved_one(
	struct ol_db *db,
	const char *key,
	const char *now)
{
	char told[MB_KEY_ROOM];
	int error;
	int same;

	error = mb_moved_follow(db, key, told);
	CHECK(error == 0);
	same = test_text_same(told, now);
	CHECK(same);
}

/* Commits the mark of one move. */
static void
test_commit_move(
	struct ol_db *db,
	const char *key,
	const char *now)
{
	struct ol_batch *batch;
	int error;

	batch = NULL;
	error = ol_batch_new(&batch);
	CHECK(error == 0);
	if (error != 0)
		return;
	error = mb_moved_put(batch, key, now);
	CHECK(error == 0);
	error = ol_db_commit(db, batch);
	CHECK(error == 0);
	ol_batch_free(batch);
}

/* Marks of moves are followed only to items that are there, and never in a ring. */
static void
test_moved(
	const char *path)
{
	struct ol_db *db;
	void *value;
	size_t length;
	char told[MB_KEY_ROOM];
	int error;

	db = test_open(path);
	test_put_item(db, TEST_KEY, 'L');

	/* The mark comes before the new item: the old key still. */
	test_commit_move(db, TEST_KEY, TEST_MOVED);
	test_moved_one(db, TEST_KEY, TEST_KEY);

	/* With the item there, the new key; with it gone, the old one. */
	test_put_item(db, TEST_MOVED, 'L');
	test_moved_one(db, TEST_KEY, TEST_MOVED);
	test_put_item(db, TEST_MOVED, 'X');
	test_moved_one(db, TEST_KEY, TEST_KEY);
	test_put_item(db, TEST_MOVED, 'L');

	/* Moved back: the first mark is gone and nothing goes round. */
	test_commit_move(db, TEST_MOVED, TEST_KEY);
	value = NULL;
	length = 0U;
	error = ol_db_get(db, "k/moved/" TEST_KEY, &value, &length);
	CHECK(error == ENOENT);
	free(value);
	test_moved_one(db, TEST_MOVED, TEST_KEY);
	test_moved_one(db, TEST_KEY, TEST_KEY);

	/* Wrong keys are refused and give nothing. */
	error = mb_moved_follow(db, "x/y", told);
	CHECK(error == EINVAL);
	CHECK(told[0] == '\0');

	ol_db_close(db);
}

/* Long chains stop after eight steps, hand-made rings come to an end. */
static void
test_moved_chains(void)
{
	char path[1100];
	char key[11][MB_KEY_ROOM];
	char mark[MB_KEY_ROOM + 16];
	char value[MB_KEY_ROOM + 32];
	struct ol_db *db;
	unsigned at;
	int length;

	/* Three moves, one after another. */
	test_path("chain", path, sizeof(path));
	db = test_open(path);
	test_put_item(db, TEST_MOVED, 'L');
	test_put_item(db, TEST_MOVED_AGAIN, 'L');
	test_put_item(db, TEST_MOVED_LAST, 'L');
	test_commit_move(db, TEST_KEY, TEST_MOVED);
	test_commit_move(db, TEST_MOVED, TEST_MOVED_AGAIN);
	test_commit_move(db, TEST_MOVED_AGAIN, TEST_MOVED_LAST);
	test_moved_one(db, TEST_KEY, TEST_MOVED_LAST);

	/* Ten marks in a row: eight are followed. */
	for (at = 0U; at < 11U; at++) {
		snprintf(key[at], sizeof(key[at]), "i/" TEST_INBOX "/k%u", at);
		test_put_item(db, key[at], 'L');
	}
	for (at = 0U; at < 10U; at++) {
		snprintf(mark, sizeof(mark), "k/moved/%.480s", key[at]);
		length = snprintf(value, sizeof(value), "{\"v\":1,\"to\":\"%.480s\"}", key[at + 1U]);
		test_put_raw(db, mark, value, (size_t)length);
	}
	test_moved_one(db, key[0], key[8]);

	/* A ring made by hand ends where it began. */
	test_put_raw(db, "k/moved/" TEST_KEY, "{\"v\":1,\"to\":\"" TEST_MOVED "\"}", strlen("{\"v\":1,\"to\":\"" TEST_MOVED "\"}"));
	test_put_raw(db, "k/moved/" TEST_MOVED, "{\"v\":1,\"to\":\"" TEST_KEY "\"}", strlen("{\"v\":1,\"to\":\"" TEST_KEY "\"}"));
	test_put_item(db, TEST_KEY, 'L');
	test_moved_one(db, TEST_KEY, TEST_KEY);

	/* A mark that cannot be read stops there. */
	test_put_raw(db, "k/moved/" TEST_KEY, "{\"v\":1}", strlen("{\"v\":1}"));
	test_moved_one(db, TEST_KEY, TEST_KEY);

	ol_db_close(db);
}

/* The mark of the first table after it is opened again. */
static void
test_moved_check(
	struct ol_db *db)
{
	test_moved_one(db, TEST_MOVED, TEST_KEY);
	test_moved_one(db, TEST_KEY, TEST_KEY);
}

/* Commits the state of one body. */
static void
test_body_put(
	struct ol_db *db,
	const char *key,
	unsigned state,
	const char *word,
	int64_t opened)
{
	struct ol_batch *batch;
	int error;

	batch = NULL;
	error = ol_batch_new(&batch);
	CHECK(error == 0);
	if (error != 0)
		return;
	error = mb_body_state_put(batch, key, state, word, opened);
	CHECK(error == 0);
	error = ol_db_commit(db, batch);
	CHECK(error == 0);
	ol_batch_free(batch);
}

/* Reads the state of one body and compares it. */
static void
test_body_one(
	struct ol_db *db,
	const char *key,
	unsigned state,
	const char *word,
	int64_t opened,
	int line)
{
	unsigned told_state;
	char told_word[33];
	int64_t told_opened;
	int error;
	int same;

	told_state = 99U;
	told_opened = 99;
	strcpy(told_word, "x");
	error = mb_body_state_read(db, key, &told_state, told_word, &told_opened);
	test_check(error == 0, line, "mb_body_state_read");
	test_check(told_state == state, line, "state");
	same = test_text_same(told_word, word);
	test_check(same, line, "word");
	test_check(told_opened == opened, line, "opened");
}

/* The states of bodies come back with their words and times. */
static void
test_body(
	const char *path)
{
	static const char later[] = "{\"v\":1,\"state\":\"later\",\"error\":\"\",\"opened\":5}";
	struct ol_db *db;
	struct ol_batch *batch;
	int error;

	db = test_open(path);
	test_body_one(db, TEST_KEY, MB_BODY_NOT_ASKED, "", 0, __LINE__);

	/* The four states. */
	test_body_put(db, "i/" TEST_INBOX "/b1", MB_BODY_ASKED, "", 100);
	test_body_put(db, "i/" TEST_INBOX "/b2", MB_BODY_THERE, NULL, 200);
	test_body_put(db, "i/" TEST_INBOX "/b3", MB_BODY_TEXT, "", 300);
	test_body_put(db, "i/" TEST_INBOX "/b4", MB_BODY_FAILED, "offline", 400);
	test_body_one(db, "i/" TEST_INBOX "/b1", MB_BODY_ASKED, "", 100, __LINE__);
	test_body_one(db, "i/" TEST_INBOX "/b2", MB_BODY_THERE, "", 200, __LINE__);
	test_body_one(db, "i/" TEST_INBOX "/b3", MB_BODY_TEXT, "", 300, __LINE__);
	test_body_one(db, "i/" TEST_INBOX "/b4", MB_BODY_FAILED, "offline", 400, __LINE__);

	/* A word nobody knows reads as not asked. */
	test_put_raw(db, "k/body/" TEST_KEY, later, sizeof(later) - 1U);
	test_body_one(db, TEST_KEY, MB_BODY_NOT_ASKED, "", 5, __LINE__);

	/* Not asked takes the record away. */
	test_body_put(db, TEST_KEY, MB_BODY_NOT_ASKED, "", 0);
	test_body_one(db, TEST_KEY, MB_BODY_NOT_ASKED, "", 0, __LINE__);

	/* A state that is none and a word too long are refused. */
	batch = NULL;
	error = ol_batch_new(&batch);
	CHECK(error == 0);
	error = mb_body_state_put(batch, TEST_KEY, 5U, "", 0);
	CHECK(error == EINVAL);
	error = mb_body_state_put(batch, TEST_KEY, MB_BODY_FAILED, "abcdefghijklmnopqrstuvwxyz0123456", 0);
	CHECK(error == EINVAL);
	ol_batch_free(batch);

	ol_db_close(db);
}

/* The states of the bodies after the table is opened again. */
static void
test_body_check(
	struct ol_db *db)
{
	test_body_one(db, "i/" TEST_INBOX "/b1", MB_BODY_ASKED, "", 100, __LINE__);
	test_body_one(db, "i/" TEST_INBOX "/b4", MB_BODY_FAILED, "offline", 400, __LINE__);
	test_body_one(db, TEST_KEY, MB_BODY_NOT_ASKED, "", 0, __LINE__);
}

/* The last search comes back, and only its results are kept. */
static void
test_found(
	const char *path)
{
	char long_key[MB_KEY_ROOM];
	char id[500];
	char found_key[600];
	char results[4][64];
	struct ol_db *db;
	struct ol_batch *batch;
	struct mb_found found;
	struct mb_found told;
	int64_t serials[4];
	const char *keys[4];
	size_t at;
	int error;

	/* A table without a search. */
	db = test_open(path);
	error = mb_found_read(db, &told);
	CHECK(error == 0);
	CHECK(told.serial == 0 && told.text == NULL && told.word == NULL && told.done == 0 && told.more == 0);
	mb_found_clear(&told);

	/* The search of serial 12, and results of 1, 12 and 2. */
	memset(&found, 0, sizeof(found));
	found.serial = 12;
	found.text = "\xe6\x97\xa5\xe6\x9c\xac\xe8\xaa\x9e";
	found.done = 1;
	found.more = 1;
	batch = NULL;
	error = ol_batch_new(&batch);
	CHECK(error == 0);
	error = mb_found_put(batch, &found);
	CHECK(error == 0);
	serials[0] = 1;
	keys[0] = TEST_KEY;
	serials[1] = 12;
	keys[1] = TEST_KEY;
	serials[2] = 2;
	keys[2] = TEST_KEY;
	serials[3] = 12;
	keys[3] = TEST_MOVED;
	for (at = 0U; at < 4U; at++) {
		error = mb_found_key(serials[at], keys[at], results[at], sizeof(results[at]));
		CHECK(error == 0);
		error = ol_batch_put(batch, results[at], "{\"v\":1}", 7U);
		CHECK(error == 0);
	}
	error = ol_db_commit(db, batch);
	CHECK(error == 0);
	ol_batch_free(batch);
	CHECK(strcmp(results[1], "k/found/12/" TEST_KEY) == 0);

	/* It is read back. */
	error = mb_found_read(db, &told);
	CHECK(error == 0);
	CHECK(told.serial == 12);
	CHECK(test_text_same(told.text, found.text));
	CHECK(told.word == NULL);
	CHECK(told.done == 1);
	CHECK(told.more == 1);
	mb_found_clear(&told);

	/* The others are forgotten. */
	batch = NULL;
	error = ol_batch_new(&batch);
	CHECK(error == 0);
	error = mb_found_forget(db, batch, 12);
	CHECK(error == 0);
	error = ol_db_commit(db, batch);
	CHECK(error == 0);
	ol_batch_free(batch);
	CHECK(ol_db_count(db, "k/found/") == 2U);
	CHECK(ol_db_count(db, "k/found/12/") == 2U);

	/* A failed search keeps its word. */
	found.serial = 12;
	found.done = 1;
	found.more = 0;
	found.word = "offline";
	batch = NULL;
	error = ol_batch_new(&batch);
	CHECK(error == 0);
	error = mb_found_put(batch, &found);
	CHECK(error == 0);
	error = ol_db_commit(db, batch);
	CHECK(error == 0);
	ol_batch_free(batch);

	/* A key of 480 bytes still fits under a search. */
	memset(id, 'a', 461U);
	id[461U] = '\0';
	error = mb_key("0123456789abcdef", id, long_key);
	CHECK(error == 0);
	CHECK(strlen(long_key) == 480U);
	error = mb_found_key(INT64_MAX, long_key, found_key, sizeof(found_key));
	CHECK(error == 0);
	CHECK(strlen(found_key) <= OL_DB_KEY_MAX);
	error = mb_found_key(12, long_key, found_key, 64U);
	CHECK(error == EMSGSIZE);
	CHECK(found_key[0] == '\0');

	ol_db_close(db);
}

/* The search after the table is opened again. */
static void
test_found_check(
	struct ol_db *db)
{
	struct mb_found told;
	int error;

	error = mb_found_read(db, &told);
	CHECK(error == 0);
	CHECK(told.serial == 12);
	CHECK(test_text_same(told.text, "\xe6\x97\xa5\xe6\x9c\xac\xe8\xaa\x9e"));
	CHECK(test_text_same(told.word, "offline"));
	CHECK(told.done == 1);
	CHECK(told.more == 0);
	mb_found_clear(&told);
	CHECK(ol_db_count(db, "k/found/") == 2U);
}

/* The marks are written, the tables closed, opened again and read. */
static void
test_marks(void)
{
	char moved_path[1100];
	char body_path[1100];
	char found_path[1100];
	struct ol_db *db;

	/* Writes each kind of mark into a table of its own. */
	test_path("moved", moved_path, sizeof(moved_path));
	test_moved(moved_path);
	test_moved_chains();
	test_path("body", body_path, sizeof(body_path));
	test_body(body_path);
	test_path("found", found_path, sizeof(found_path));
	test_found(found_path);

	/* They read the same after the table is opened again. */
	db = test_open(moved_path);
	test_moved_check(db);
	ol_db_close(db);
	db = test_open(body_path);
	test_body_check(db);
	ol_db_close(db);
	db = test_open(found_path);
	test_found_check(db);
	ol_db_close(db);
}
