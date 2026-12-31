/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the reading of Microsoft Graph's JSON of mail
 * (mailsync/graph-json.c): messages and their changes, folders, the links of
 * a page, and text made fit for a URL.
 *
 * Run by tests/mail-graph-json-host-test.sh.
 */

#include "userland/desktop/mailsync/graph-json.h"
#include "userland/desktop/libonline/json.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The first element of the example. */
static const char test_example[] =
	"{\"id\":\"AAMk1\",\"subject\":\"Plan\",\"receivedDateTime\":\"2026-12-29T01:00:00Z\",\"isRead\":false,\"isDraft\":false,\"hasAttachments\":true,"
	"\"internetMessageId\":\"<a@example.com>\",\"bodyPreview\":\"Hello\\r\\nWorld\",\"parentFolderId\":\"AQMkInbox\","
	"\"from\":{\"emailAddress\":{\"name\":\"Aiko\",\"address\":\"aiko@example.com\"}},"
	"\"toRecipients\":[{\"emailAddress\":{\"name\":\"Ben\",\"address\":\"ben@example.com\"}}],\"ccRecipients\":[]}";

/* The base of the service the links are checked against. */
static const char test_base[] = "https://127.0.0.1:4433/v1.0";

/* How many checks failed. */
static int failures;

static void check(int condition, const char *label);
static int text_is(const char *text, const char *expected);
static struct mj_value *parse(const char *text);
static void item_from(struct mb_item *item, const char *text);
static int item_same(const struct mb_item *left, const struct mb_item *right);
static int person_same(const struct mb_person *left, const struct mb_person *right);
static void refused(const char *text, const char *label);
static void test_message(void);
static void test_changes(void);
static void test_empty_values(void);
static void test_refusals(void);
static void test_folders(void);
static void test_links(void);
static void test_encoding(void);
static void check_links(const char *page_text, int expected_error, const char *expected_next, const char *expected_delta, const char *label);

/*
 * Runs every group of checks and prints the verdict.
 */
int
main(void)
{
	/* Each group of checks. */
	test_message();
	test_changes();
	test_empty_values();
	test_refusals();
	test_folders();
	test_links();
	test_encoding();

	/* The verdict. */
	if (failures != 0) {
		printf("mail-graph-json: FAIL (%d)\n", failures);
		return 1;
	}

	/* Succeeded: every check held. */
	printf("mail-graph-json: PASS\n");
	return 0;
}

/* Records a check that did not hold. */
static void
check(
	int condition,
	const char *label)
{
	/* A check that held says nothing. */
	if (condition)
		return;

	/* A failed one is counted and named. */
	failures++;
	printf("FAIL %s\n", label);
}

/* Tells whether a text is there and is the expected one; NULL expected means none. */
static int
text_is(
	const char *text,
	const char *expected)
{
	int differs;

	/* None expected. */
	if (expected == NULL) {
		if (text == NULL)
			return 1;
		return 0;
	}

	/* The same text. */
	if (text == NULL)
		return 0;
	differs = strcmp(text, expected);
	if (differs != 0)
		return 0;

	/* The same. */
	return 1;
}

/* Parses a JSON text; the test stops when it cannot. */
static struct mj_value *
parse(
	const char *text)
{
	struct mj_value *value;
	int error;

	/* The tree of the text. */
	value = NULL;
	error = ol_json_parse(text, strlen(text), &value);
	if (error != 0)
		exit(2);
	return value;
}

/* Lays one element over an empty item. */
static void
item_from(
	struct mb_item *item,
	const char *text)
{
	struct mj_value *json;
	char *folder;
	int whole;
	int error;

	/* An empty item with the element laid over it. */
	mb_item_init(item);
	json = parse(text);
	error = mg_message_read(json, item, &whole, &folder);
	check(error == 0, "read");
	free(folder);
	mj_free(json);
}

/* Tells whether two people are the same. */
static int
person_same(
	const struct mb_person *left,
	const struct mb_person *right)
{
	int name;
	int address;

	/* Both texts. */
	name = text_is(left->name, right->name);
	address = text_is(left->address, right->address);
	if (name && address)
		return 1;

	/* Different. */
	return 0;
}

/* Tells whether two items hold the same. */
static int
item_same(
	const struct mb_item *left,
	const struct mb_item *right)
{
	size_t at;
	int same;

	/* The single values. */
	same = person_same(&left->from, &right->from);
	if (!same || left->to_count != right->to_count || left->cc_count != right->cc_count)
		return 0;
	if (!text_is(left->subject, right->subject) || !text_is(left->message_id, right->message_id) || !text_is(left->preview, right->preview))
		return 0;
	if (left->date != right->date || left->read != right->read || left->draft != right->draft || left->file != right->file || left->size != right->size)
		return 0;

	/* The receivers. */
	for (at = 0; at < left->to_count; at++) {
		same = person_same(&left->to[at], &right->to[at]);
		if (!same)
			return 0;
	}

	/* Those in copy. */
	for (at = 0; at < left->cc_count; at++) {
		same = person_same(&left->cc[at], &right->cc[at]);
		if (!same)
			return 0;
	}

	/* The same. */
	return 1;
}

/* G1: the example. */
static void
test_message(void)
{
	struct mb_item item;
	struct mj_value *json;
	const char *id;
	char *folder;
	int removed;
	int whole;
	int error;

	/* The element's id. */
	json = parse(test_example);
	error = mg_message_id(json, &id, &removed);
	check(error == 0 && text_is(id, "AAMk1") && removed == 0, "G1 id");

	/* Every field over an empty item. */
	mb_item_init(&item);
	error = mg_message_read(json, &item, &whole, &folder);
	check(error == 0, "G1 read");
	check(whole == 1, "G1 whole");
	check(text_is(folder, "AQMkInbox"), "G1 folder");
	check(text_is(item.from.name, "Aiko") && text_is(item.from.address, "aiko@example.com"), "G1 from");
	check(item.to_count == 1U, "G1 to count");
	if (item.to_count == 1U)
		check(text_is(item.to[0].name, "Ben") && text_is(item.to[0].address, "ben@example.com"), "G1 to");
	check(item.cc_count == 0U, "G1 cc");
	check(text_is(item.subject, "Plan"), "G1 subject");
	check(item.date == 1798506000, "G1 date");
	check(item.read == 0 && item.draft == 0 && item.file == 1, "G1 flags");
	check(text_is(item.message_id, "<a@example.com>"), "G1 message id");
	check(text_is(item.preview, "Hello\r\nWorld"), "G1 preview");

	/* What was allocated. */
	free(folder);
	mb_item_clear(&item);
	mj_free(json);
}

/* G2: a change brings only what changed. */
static void
test_changes(void)
{
	struct mb_item item;
	struct mb_item before;
	struct mj_value *json;
	char *folder;
	int whole;
	int error;

	/* The example, then "read" alone. */
	item_from(&item, test_example);
	item_from(&before, test_example);
	json = parse("{\"id\":\"AAMk1\",\"isRead\":true}");
	error = mg_message_read(json, &item, &whole, &folder);
	check(error == 0, "G2 read");
	check(whole == 0 && folder == NULL, "G2 not whole, no folder");
	check(item.read == 1, "G2 read set");
	before.read = 1;
	check(item_same(&item, &before), "G2 others stay");
	mj_free(json);

	/* An empty list of receivers replaces the old one. */
	json = parse("{\"id\":\"AAMk1\",\"toRecipients\":[]}");
	error = mg_message_read(json, &item, &whole, &folder);
	check(error == 0, "G2 to empty");
	check(item.to_count == 0U && item.to == NULL, "G2 no receivers");
	check(item.cc_count == before.cc_count && text_is(item.subject, "Plan"), "G2 rest stays");
	mj_free(json);
	mb_item_clear(&item);
	mb_item_clear(&before);

	/* The subject alone is enough to say a message. */
	item_from(&item, "{\"id\":\"x\",\"subject\":\"only\"}");
	mb_item_clear(&item);
	mb_item_init(&item);
	json = parse("{\"id\":\"x\",\"subject\":null}");
	error = mg_message_read(json, &item, &whole, &folder);
	check(error == 0 && whole == 1 && item.subject == NULL, "G2 whole by subject");
	mj_free(json);
	mb_item_clear(&item);
}

/* G3: null, missing and empty values. */
static void
test_empty_values(void)
{
	static char many[65536];
	struct mb_item item;
	struct mb_item before;
	struct mj_value *json;
	char *folder;
	size_t used;
	unsigned index;
	int whole;
	int error;

	/* Null empties texts and people, and keeps flags and the date. */
	item_from(&item, test_example);
	json = parse("{\"id\":\"AAMk1\",\"subject\":null,\"from\":null,\"toRecipients\":null,\"isRead\":null,\"receivedDateTime\":null,\"parentFolderId\":null}");
	item.read = 1;
	error = mg_message_read(json, &item, &whole, &folder);
	check(error == 0, "G3 read");
	check(item.subject == NULL && item.from.name == NULL && item.from.address == NULL, "G3 texts empty");
	check(item.to_count == 0U, "G3 no receivers");
	check(item.read == 1 && item.date == 1798506000 && folder == NULL, "G3 kept");
	mj_free(json);
	mb_item_clear(&item);

	/* Without "from", the sender of "sender" is taken. */
	item_from(&item, "{\"id\":\"x\",\"sender\":{\"emailAddress\":{\"name\":\"S\",\"address\":\"s@example.com\"}}}");
	check(text_is(item.from.name, "S") && text_is(item.from.address, "s@example.com"), "G3 sender");
	mb_item_clear(&item);

	/* A sender with only a name is kept; a receiver without an address is passed over. */
	item_from(&item, "{\"id\":\"x\",\"from\":{\"emailAddress\":{\"name\":\"N\"}},\"toRecipients\":[{},{\"emailAddress\":{\"name\":\"A\"}},{\"emailAddress\":{\"address\":\"b@example.com\"}},null]}");
	check(text_is(item.from.name, "N") && item.from.address == NULL, "G3 name only");
	check(item.to_count == 1U, "G3 one receiver");
	if (item.to_count == 1U)
		check(item.to[0].name == NULL && text_is(item.to[0].address, "b@example.com"), "G3 that receiver");
	mb_item_clear(&item);

	/* 300 receivers are all kept. */
	used = (size_t)snprintf(many, sizeof(many), "{\"id\":\"x\",\"toRecipients\":[");
	for (index = 0; index < 300U; index++) {
		used += (size_t)snprintf(many + used, sizeof(many) - used, "%s{\"emailAddress\":{\"address\":\"p%u@example.com\"}}",
		    index == 0U ? "" : ",", index);
	}
	(void)snprintf(many + used, sizeof(many) - used, "]}");
	item_from(&item, many);
	check(item.to_count == 300U, "G3 many count");
	if (item.to_count == 300U)
		check(text_is(item.to[299].address, "p299@example.com"), "G3 last of many");
	mb_item_clear(&item);
	mb_item_init(&before);
}

/* Checks that an element of a wrong type is refused and leaves the item as it was. */
static void
refused(
	const char *text,
	const char *label)
{
	struct mb_item item;
	struct mb_item before;
	struct mj_value *json;
	char *folder;
	int whole;
	int error;

	/* The example in two places, so that one stays as it was. */
	item_from(&item, test_example);
	item_from(&before, test_example);
	json = parse(text);
	folder = NULL;
	error = mg_message_read(json, &item, &whole, &folder);
	check(error == EINVAL, label);
	check(folder == NULL, label);
	check(item_same(&item, &before), label);
	mj_free(json);
	mb_item_clear(&item);
	mb_item_clear(&before);
}

/* G4: wrong types, removals and ids that cannot be used. */
static void
test_refusals(void)
{
	static char long_id[1200];
	struct mj_value *json;
	const char *id;
	int removed;
	int error;

	/* Each wrong type, after a right one that must not stick. */
	refused("{\"id\":\"x\",\"subject\":5}", "G4 subject number");
	refused("{\"id\":\"x\",\"subject\":\"new\",\"isRead\":\"yes\"}", "G4 isRead text");
	refused("{\"id\":\"x\",\"subject\":\"new\",\"toRecipients\":{}}", "G4 recipients object");
	refused("{\"id\":\"x\",\"subject\":\"new\",\"receivedDateTime\":\"soon\"}", "G4 date");
	refused("{\"id\":\"x\",\"subject\":\"new\",\"from\":5}", "G4 from number");
	refused("{\"id\":\"x\",\"toRecipients\":[{\"emailAddress\":{\"address\":\"a@b\"}},5]}", "G4 recipient number");

	/* A removal. */
	json = parse("{\"id\":\"x\",\"@removed\":{\"reason\":\"changed\"}}");
	error = mg_message_id(json, &id, &removed);
	check(error == 0 && removed == 1 && text_is(id, "x"), "G4 removed");
	mj_free(json);

	/* No id, an empty one, and one of 1,025 bytes. */
	json = parse("{\"subject\":\"a\"}");
	error = mg_message_id(json, &id, &removed);
	check(error == EINVAL, "G4 no id");
	mj_free(json);
	json = parse("{\"id\":\"\"}");
	error = mg_message_id(json, &id, &removed);
	check(error == EINVAL, "G4 empty id");
	mj_free(json);
	(void)snprintf(long_id, sizeof(long_id), "{\"id\":\"%01025d\"}", 0);
	json = parse(long_id);
	error = mg_message_id(json, &id, &removed);
	check(error == EINVAL, "G4 long id");
	mj_free(json);
	(void)snprintf(long_id, sizeof(long_id), "{\"id\":\"%01024d\"}", 0);
	json = parse(long_id);
	error = mg_message_id(json, &id, &removed);
	check(error == 0, "G4 longest id");
	mj_free(json);
}

/* G5: folders. */
static void
test_folders(void)
{
	struct mb_folder folder;
	struct mj_value *json;
	const char *parent;
	char stream[MB_STREAM_ROOM];
	int64_t children;
	int error;

	/* Every field. */
	json = parse("{\"id\":\"F1\",\"displayName\":\"Projects\",\"parentFolderId\":\"R\",\"childFolderCount\":2,\"unreadItemCount\":7}");
	error = mg_folder_read(json, &folder, &parent, &children);
	check(error == 0, "G5 read");
	(void)mb_stream("F1", stream);
	check(text_is(folder.id, "F1") && text_is(folder.name, "Projects"), "G5 texts");
	check(text_is(folder.stream, stream), "G5 stream");
	check(folder.parent[0] == '\0' && folder.role == MB_ROLE_NONE, "G5 parent and role left");
	check(folder.unread == 7 && children == 2 && text_is(parent, "R"), "G5 numbers");
	free(folder.id);
	free(folder.name);
	mj_free(json);

	/* Nothing but the id. */
	json = parse("{\"id\":\"F2\",\"displayName\":null}");
	error = mg_folder_read(json, &folder, &parent, &children);
	check(error == 0 && folder.name == NULL && folder.unread == -1 && children == 0 && parent == NULL, "G5 defaults");
	free(folder.id);
	free(folder.name);
	mj_free(json);

	/* An empty name is no name; a folder without an id is refused. */
	json = parse("{\"id\":\"F3\",\"displayName\":\"\"}");
	error = mg_folder_read(json, &folder, &parent, &children);
	check(error == 0 && folder.name == NULL, "G5 empty name");
	free(folder.id);
	free(folder.name);
	mj_free(json);
	json = parse("{\"displayName\":\"x\"}");
	error = mg_folder_read(json, &folder, &parent, &children);
	check(error == EINVAL, "G5 no id");
	mj_free(json);
}

/* Checks what mg_links gives for a page with these links. */
static void
check_links(
	const char *page_text,
	int expected_error,
	const char *expected_next,
	const char *expected_delta,
	const char *label)
{
	struct mj_value *page;
	char *next;
	char *delta;
	int error;

	/* The links of the page. */
	page = parse(page_text);
	next = NULL;
	delta = NULL;
	error = mg_links(page, test_base, &next, &delta);
	check(error == expected_error, label);
	check(text_is(next, expected_next), label);
	check(text_is(delta, expected_delta), label);
	free(next);
	free(delta);
	mj_free(page);
}

/* G6: links. */
static void
test_links(void)
{
	static char page[20000];
	static char link[18000];
	size_t used;

	/* The same host and port. */
	check_links("{\"@odata.nextLink\":\"https://127.0.0.1:4433/v1.0/a?$skiptoken=1\"}", 0, "https://127.0.0.1:4433/v1.0/a?$skiptoken=1", NULL, "G6 next");
	check_links("{\"@odata.deltaLink\":\"https://127.0.0.1:4433?d=1\"}", 0, NULL, "https://127.0.0.1:4433?d=1", "G6 delta");

	/* Anywhere else. */
	check_links("{\"@odata.nextLink\":\"http://127.0.0.1:4433/v1.0/a\"}", EBADMSG, NULL, NULL, "G6 http");
	check_links("{\"@odata.nextLink\":\"https://127.0.0.1:4434/v1.0/a\"}", EBADMSG, NULL, NULL, "G6 port");
	check_links("{\"@odata.nextLink\":\"https://127.0.0.1:4433.evil/a\"}", EBADMSG, NULL, NULL, "G6 suffix");
	check_links("{\"@odata.nextLink\":\"https://127.0.0.1:4433@evil/a\"}", EBADMSG, NULL, NULL, "G6 user");
	check_links("{\"@odata.nextLink\":\"https://127.0.0.1:4433/v1.0/a b\"}", EBADMSG, NULL, NULL, "G6 space");
	check_links("{\"@odata.deltaLink\":\"https://127.0.0.1:4433/v1.0/a\\nb\"}", EBADMSG, NULL, NULL, "G6 control");

	/* Too long. */
	used = (size_t)snprintf(link, sizeof(link), "https://127.0.0.1:4433/");
	memset(link + used, 'a', 17000U - used);
	link[17000] = '\0';
	(void)snprintf(page, sizeof(page), "{\"@odata.nextLink\":\"%s\"}", link);
	check_links(page, EBADMSG, NULL, NULL, "G6 long");

	/* Both: the next page only.  Neither: nothing. */
	check_links("{\"@odata.nextLink\":\"https://127.0.0.1:4433/n\",\"@odata.deltaLink\":\"https://127.0.0.1:4433/d\"}", 0, "https://127.0.0.1:4433/n", NULL, "G6 both");
	check_links("{}", 0, NULL, NULL, "G6 none");
}

/* G7: text made fit for a URL. */
static void
test_encoding(void)
{
	char encoded[1024];
	int error;

	/* Everything but the unreserved bytes. */
	error = mg_encode("a b/\xc3\xa9%", encoded, sizeof(encoded));
	check(error == 0 && text_is(encoded, "a%20b%2F%C3%A9%25"), "G7 encode");
	error = mg_encode("a b", encoded, 5U);
	check(error == EMSGSIZE, "G7 room");
	error = mg_encode("Az09-._~", encoded, sizeof(encoded));
	check(error == 0 && text_is(encoded, "Az09-._~"), "G7 unreserved");

	/* A search in quotes with its quotes and backslashes escaped. */
	error = mg_search_words(" say \"hi\\\" ", encoded, sizeof(encoded));
	check(error == 0 && text_is(encoded, "%22say%20%5C%22hi%5C%5C%5C%22%22"), "G7 search");
	error = mg_search_words("   ", encoded, sizeof(encoded));
	check(error == EINVAL, "G7 blank");
}
