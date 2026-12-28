/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host test of the account daemon's protocol module: round trips of every
 * tag, the limits, truncated and lying frames, repetition and nesting, the
 * items of every operation, text that is not UTF-8, writers too small and
 * random input.  The operation table below is written from the protocol's
 * definition, not from the module's own table.
 */

#include "userland/desktop/accountd/protocol.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The room of the frames the test builds: the largest a frame may be. */
#define ROOM		ACP_FRAME_MAX

/* A tag the protocol does not know. */
#define UNKNOWN_TAG	200U

/* An operation the protocol does not know. */
#define UNKNOWN_OP	999U

/* The number of random inputs. */
#define RANDOM_ROUNDS	1000000U

/* What one operation takes, each list ended by 0. */
struct row {
	const char *name;
	uint16_t op;
	uint16_t required[10];
	uint16_t optional[16];
};

/* The items of each operation and answer, as the protocol defines them. */
static const struct row rows[] = {
	{ "LIST", ACP_OP_LIST, { 0 }, { ACP_TAG_USES } },
	{ "TOKEN", ACP_OP_TOKEN, { ACP_TAG_ID, ACP_TAG_USES }, { ACP_TAG_SERIAL } },
	{ "SIGN_IN", ACP_OP_SIGN_IN, { ACP_TAG_SERVICE, ACP_TAG_USES },
	  { ACP_TAG_ID, ACP_TAG_PAGE, ACP_TAG_ADDRESS, ACP_TAG_SECRET } },
	{ "CANCEL", ACP_OP_CANCEL, { 0 }, { 0 } },
	{ "SET_USES", ACP_OP_SET_USES, { ACP_TAG_ID, ACP_TAG_USES }, { 0 } },
	{ "REMOVE", ACP_OP_REMOVE, { ACP_TAG_ID }, { 0 } },
	{ "SECRET_SAVE", ACP_OP_SECRET_SAVE, { ACP_TAG_LABEL, ACP_TAG_SECRET }, { 0 } },
	{ "SECRET_LOAD", ACP_OP_SECRET_LOAD, { ACP_TAG_LABEL }, { 0 } },
	{ "SECRET_ERASE", ACP_OP_SECRET_ERASE, { ACP_TAG_LABEL }, { 0 } },
	{ "ACCOUNTS", ACP_OP_ACCOUNTS, { ACP_TAG_RESULT, ACP_TAG_SERVICES }, { ACP_TAG_ACCOUNT } },
	{ "SECRET (token)", ACP_OP_SECRET,
	  { ACP_TAG_RESULT, ACP_TAG_SECRET, ACP_TAG_PASSWORD, ACP_TAG_SERIAL, ACP_TAG_VALID }, { ACP_TAG_USER } },
	{ "SECRET (load)", ACP_OP_SECRET, { ACP_TAG_ERRNO, ACP_TAG_SECRET }, { 0 } },
	{ "OPEN", ACP_OP_OPEN, { ACP_TAG_URL }, { ACP_TAG_ADMIN_URL } },
	{ "END", ACP_OP_END, { ACP_TAG_RESULT },
	  { ACP_TAG_ERRNO, ACP_TAG_ID, ACP_TAG_DETAIL, ACP_TAG_RETRY_AFTER, ACP_TAG_ADMIN_URL } },
	{ "CHANGED", ACP_OP_CHANGED, { 0 }, { 0 } },
	{ "JOB_REFRESH", ACP_OP_JOB_REFRESH, { ACP_TAG_SERVICE, ACP_TAG_REFRESH, ACP_TAG_SCOPES }, { 0 } },
	{ "JOB_SIGN_IN", ACP_OP_JOB_SIGN_IN, { ACP_TAG_SERVICE, ACP_TAG_USES },
	  { ACP_TAG_PAGE, ACP_TAG_SUBJECT, ACP_TAG_ADDRESS, ACP_TAG_CLAIMS } },
	{ "JOB_PASSWORD", ACP_OP_JOB_PASSWORD, { ACP_TAG_ADDRESS, ACP_TAG_SECRET }, { 0 } },
	{ "JOB_OPEN", ACP_OP_JOB_OPEN, { ACP_TAG_URL }, { ACP_TAG_ADMIN_URL } },
	{ "JOB_RESULT", ACP_OP_JOB_RESULT, { ACP_TAG_RESULT },
	  { ACP_TAG_SECRET, ACP_TAG_VALID, ACP_TAG_REFRESH, ACP_TAG_SCOPES, ACP_TAG_USES, ACP_TAG_SUBJECT,
	    ACP_TAG_ADDRESS, ACP_TAG_NAME, ACP_TAG_USER, ACP_TAG_CLAIMS, ACP_TAG_DETAIL, ACP_TAG_RETRY_AFTER,
	    ACP_TAG_ADMIN_URL, ACP_TAG_FORGET } }
};

/* The items of one account inside ACCOUNTS. */
static const uint16_t account_tags[] = {
	ACP_TAG_ID, ACP_TAG_SERVICE, ACP_TAG_USES, ACP_TAG_OFFERED,
	ACP_TAG_STATE, ACP_TAG_ADDRESS, ACP_TAG_NAME, ACP_TAG_USED
};

/* How many expectations failed; the exit status and the last line report it. */
static unsigned failures;

/* The frame under construction, large enough for the largest frame. */
static unsigned char frame[ROOM];

/* A long run of letters that the limit tests take prefixes of. */
static char letters[ACP_FRAME_MAX];

/* The state of the random generator; a fixed seed makes a failure repeatable. */
static uint32_t random_state = 0x2b5e1d97U;

static void expect(int good, const char *what);
static void expect_check(uint16_t op, const unsigned char *body, size_t length, int wanted, const char *what);
static void put_sample(struct acp_writer *writer, uint16_t tag);
static void put_account(struct acp_writer *writer, unsigned skip);
static size_t build_row(const struct row *row, int optional, uint16_t skip, uint16_t extra);
static int listed(const uint16_t *tags, size_t count, uint16_t tag);
static void test_round_trip(void);
static void test_header(void);
static void test_truncation(void);
static void test_items(void);
static void test_repetition(void);
static void test_rows(void);
static void test_account(void);
static void test_values(void);
static void test_limit(uint16_t tag, size_t maximum, int text);
static void test_limits(void);
static void test_text(void);
static void test_text_case(const char *bytes, size_t length, int wanted, const char *what);
static void test_small_writer(void);
static uint32_t random_next(void);
static void test_random(void);

/*
 * Runs every scenario and reports the number of failures.
 */
int
main(void)
{
	/* Fills the letters the limit tests use. */
	memset(letters, 'a', sizeof(letters));

	/* Runs the scenarios. */
	test_round_trip();
	test_header();
	test_truncation();
	test_items();
	test_repetition();
	test_rows();
	test_account();
	test_values();
	test_limits();
	test_text();
	test_small_writer();
	test_random();

	/* Reports the failures. */
	if (failures != 0) {
		printf("accountd-protocol: FAIL (%u)\n", failures);
		return 1;
	}

	printf("accountd-protocol: PASS\n");

	/* Succeeded. */
	return 0;
}

/* Counts one expectation, naming it when it fails. */
static void
expect(
	int good,
	const char *what)
{
	/* Reports a broken expectation. */
	if (good == 0) {
		printf("failed: %s\n", what);
		failures++;
	}
}

/* Checks a body for an operation and expects one answer. */
static void
expect_check(
	uint16_t op,
	const unsigned char *body,
	size_t length,
	int wanted,
	const char *what)
{
	int error;

	/* Runs the check and compares. */
	error = acp_check(op, body, length);
	if (error != wanted) {
		printf("failed: %s (got %d, wanted %d)\n", what, error, wanted);
		failures++;
	}
}

/* Appends a value the tag accepts. */
static void
put_sample(
	struct acp_writer *writer,
	uint16_t tag)
{
	/* Chooses the value by the tag's type. */
	switch (tag) {
	case ACP_TAG_ID:
		acp_put_text(writer, tag, "0123456789abcdef0123456789abcdef");
		break;
	case ACP_TAG_SERVICE:
	case ACP_TAG_USES:
	case ACP_TAG_OFFERED:
		acp_put_u32(writer, tag, 1);
		break;
	case ACP_TAG_RESULT:
	case ACP_TAG_STATE:
	case ACP_TAG_PASSWORD:
	case ACP_TAG_ERRNO:
	case ACP_TAG_FORGET:
		acp_put_u32(writer, tag, 0);
		break;
	case ACP_TAG_VALID:
	case ACP_TAG_SERVICES:
		acp_put_u32(writer, tag, 2);
		break;
	case ACP_TAG_RETRY_AFTER:
		acp_put_u32(writer, tag, 5);
		break;
	case ACP_TAG_USED:
	case ACP_TAG_SERIAL:
	case ACP_TAG_CREATED:
		acp_put_u64(writer, tag, 1);
		break;
	case ACP_TAG_SECRET:
		acp_put_bytes(writer, tag, "secret", 6);
		break;
	case ACP_TAG_ACCOUNT:
		put_account(writer, 0);
		break;
	default:
		acp_put_text(writer, tag, "text");
		break;
	}
}

/* Appends one account, leaving out the tag skip (0: none). */
static void
put_account(
	struct acp_writer *writer,
	unsigned skip)
{
	size_t i;
	size_t count;

	/* Puts each of the account's items inside one ACCOUNT. */
	acp_nest(writer, ACP_TAG_ACCOUNT);
	count = sizeof(account_tags) / sizeof(account_tags[0]);
	for (i = 0; i < count; i++) {
		if (account_tags[i] != skip)
			put_sample(writer, account_tags[i]);
	}
	acp_nest_end(writer);
}

/* Tells whether a list of tags holds one. */
static int
listed(
	const uint16_t *tags,
	size_t count,
	uint16_t tag)
{
	size_t i;

	/* Looks through the list up to its end mark. */
	for (i = 0; i < count; i++) {
		if (tags[i] == 0)
			break;
		if (tags[i] == tag)
			return 1;
	}

	/* The tag is not there. */
	return 0;
}

/*
 * Builds the body of one row into the frame: the required items (but skip),
 * with optional the optional ones too, then extra (0: none).  Returns the
 * body's length.
 */
static size_t
build_row(
	const struct row *row,
	int optional,
	uint16_t skip,
	uint16_t extra)
{
	struct acp_writer writer;
	size_t i;
	size_t count;
	size_t length;

	/* Starts the frame. */
	acp_begin(&writer, frame, sizeof(frame), row->op, 7);

	/* Puts the required items. */
	count = sizeof(row->required) / sizeof(row->required[0]);
	for (i = 0; i < count && row->required[i] != 0; i++) {
		if (row->required[i] != skip)
			put_sample(&writer, row->required[i]);
	}

	/* Puts the optional items when asked. */
	count = sizeof(row->optional) / sizeof(row->optional[0]);
	for (i = 0; optional != 0 && i < count && row->optional[i] != 0; i++)
		put_sample(&writer, row->optional[i]);

	/* Puts the extra item. */
	if (extra != 0)
		put_sample(&writer, extra);

	/* Finishes the frame and reports the body's length. */
	length = acp_end(&writer);
	expect(length >= ACP_HEADER_SIZE, "a row's frame fits");
	return length - ACP_HEADER_SIZE;
}

/* Writes one item of each type and reads it back. */
static void
test_round_trip(void)
{
	struct acp_writer writer;
	struct acp_header header;
	struct acp_reader reader;
	struct acp_reader inner;
	struct acp_item item;
	struct acp_item nested;
	char text[64];
	uint32_t number;
	uint64_t wide;
	size_t length;
	unsigned tag;
	int found;
	int error;
	int good;

	/* Writes a frame with every tag once, then an account. */
	acp_begin(&writer, frame, sizeof(frame), ACP_OP_JOB_RESULT, 0x01020304U);
	for (tag = 1; tag <= ACP_TAG_CREATED; tag++)
		put_sample(&writer, (uint16_t)tag);
	acp_put_u32(&writer, UNKNOWN_TAG, 0xfedcba98U);
	wide = ((uint64_t)0x11223344U << 32) | 0x55667788U;
	acp_put_u64(&writer, UNKNOWN_TAG, wide);
	acp_put_text(&writer, UNKNOWN_TAG, "hello");
	length = acp_end(&writer);
	expect(length != 0, "round trip: the frame fits");

	/* Reads the header back. */
	error = acp_header_read(frame, &header);
	expect(error == 0, "round trip: the header reads");
	expect(header.length == length, "round trip: the length");
	expect(header.op == ACP_OP_JOB_RESULT, "round trip: the operation");
	expect(header.request == 0x01020304U, "round trip: the request number");
	expect(frame[0] == (unsigned char)(length & 0xffU), "round trip: little endian length");
	expect(frame[6] == 1 && frame[7] == 0, "round trip: version 1");

	/* Reads every tag back in order. */
	acp_read(&reader, frame + ACP_HEADER_SIZE, length - ACP_HEADER_SIZE);
	for (tag = 1; tag <= ACP_TAG_CREATED; tag++) {
		found = acp_next(&reader, &item);
		good = 0;
		if (found == 1 && item.tag == tag)
			good = 1;
		expect(good, "round trip: every tag comes back in order");
		if (tag == ACP_TAG_ID) {
			error = acp_text(&item, text, sizeof(text));
			expect(error == 0, "round trip: the id is text");
			expect(strcmp(text, "0123456789abcdef0123456789abcdef") == 0, "round trip: the id's text");
		}
		if (tag == ACP_TAG_ACCOUNT) {
			acp_read(&inner, item.data, item.length);
			found = acp_next(&inner, &nested);
			good = 0;
			if (found == 1 && nested.tag == ACP_TAG_ID)
				good = 1;
			expect(good, "round trip: the account's first item");
		}
	}

	/* Reads the three unknown items. */
	found = acp_next(&reader, &item);
	expect(found == 1, "round trip: the u32");
	error = acp_u32(&item, &number);
	expect(error == 0, "round trip: the u32 reads");
	expect(number == 0xfedcba98U, "round trip: the u32 value");
	found = acp_next(&reader, &item);
	expect(found == 1, "round trip: the u64");
	error = acp_u64(&item, &wide);
	expect(error == 0, "round trip: the u64 reads");
	expect(wide == (((uint64_t)0x11223344U << 32) | 0x55667788U), "round trip: the u64 value");
	error = acp_u32(&item, &number);
	expect(error == EPROTO, "round trip: a u64 is not a u32");
	found = acp_next(&reader, &item);
	expect(found == 1, "round trip: the text");
	error = acp_text(&item, text, sizeof(text));
	expect(error == 0, "round trip: the text reads");
	expect(strcmp(text, "hello") == 0, "round trip: the text's value");
	error = acp_u64(&item, &wide);
	expect(error == EPROTO, "round trip: a text is not a u64");
	found = acp_next(&reader, &item);
	expect(found == 0, "round trip: the end");
}

/* Checks the header's lengths and version. */
static void
test_header(void)
{
	static const uint32_t bad[] = { 0, 11, 65537, 0xffffffffU };
	static const uint32_t good[] = { 12, 65536 };
	struct acp_header header;
	unsigned char bytes[ACP_HEADER_SIZE];
	size_t i;
	int error;

	/* Writes a header of version 1 and op 1. */
	memset(bytes, 0, sizeof(bytes));
	bytes[4] = 1;
	bytes[6] = 1;

	/* Refuses lengths no frame has. */
	for (i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
		bytes[0] = (unsigned char)bad[i];
		bytes[1] = (unsigned char)(bad[i] >> 8);
		bytes[2] = (unsigned char)(bad[i] >> 16);
		bytes[3] = (unsigned char)(bad[i] >> 24);
		error = acp_header_read(bytes, &header);
		expect(error == EPROTO, "header: a bad length is refused");
	}

	/* Takes the shortest and the longest. */
	for (i = 0; i < sizeof(good) / sizeof(good[0]); i++) {
		bytes[0] = (unsigned char)good[i];
		bytes[1] = (unsigned char)(good[i] >> 8);
		bytes[2] = (unsigned char)(good[i] >> 16);
		bytes[3] = (unsigned char)(good[i] >> 24);
		error = acp_header_read(bytes, &header);
		expect(error == 0, "header: a good length is taken");
		expect(header.length == good[i], "header: the length reads");
	}

	/* Refuses other versions. */
	bytes[6] = 0;
	error = acp_header_read(bytes, &header);
	expect(error == EPROTO, "header: version 0");
	bytes[6] = 2;
	error = acp_header_read(bytes, &header);
	expect(error == EPROTO, "header: version 2");
}

/* Cuts a full frame at every length; no cut body may pass. */
static void
test_truncation(void)
{
	struct acp_writer writer;
	unsigned char *copy;
	size_t length;
	size_t body;
	size_t cut;

	/* Writes an answer to TOKEN with a password, its user last. */
	acp_begin(&writer, frame, sizeof(frame), ACP_OP_SECRET, 1);
	put_sample(&writer, ACP_TAG_RESULT);
	put_sample(&writer, ACP_TAG_SECRET);
	acp_put_u32(&writer, ACP_TAG_PASSWORD, 1);
	put_sample(&writer, ACP_TAG_SERIAL);
	put_sample(&writer, ACP_TAG_VALID);
	put_sample(&writer, ACP_TAG_USER);
	length = acp_end(&writer);
	body = length - ACP_HEADER_SIZE;
	expect_check(ACP_OP_SECRET, frame + ACP_HEADER_SIZE, body, 0, "truncation: the whole body");

	/* Checks each shorter body in a buffer of just that size. */
	for (cut = 0; cut < body; cut++) {
		copy = malloc(cut + 1);
		if (copy == NULL) {
			expect(0, "truncation: memory");
			return;
		}
		memcpy(copy, frame + ACP_HEADER_SIZE, cut);
		expect_check(ACP_OP_SECRET, copy, cut, EPROTO, "truncation: a cut body is refused");
		free(copy);
	}
}

/* Checks item headers that lie about their length or their reserved field. */
static void
test_items(void)
{
	unsigned char body[16];
	struct acp_reader reader;
	struct acp_item item;
	int found;

	/* An item of 4 bytes with a length one past what remains. */
	memset(body, 0, sizeof(body));
	body[0] = UNKNOWN_TAG;
	body[4] = 5;
	acp_read(&reader, body, 12);
	found = acp_next(&reader, &item);
	expect(found == -1, "items: a length past the end");

	/* The same with a length that wraps any sum. */
	memset(body + 4, 0xff, 4);
	acp_read(&reader, body, 12);
	found = acp_next(&reader, &item);
	expect(found == -1, "items: the largest length");

	/* A length that fits exactly. */
	memset(body + 4, 0, 4);
	body[4] = 4;
	acp_read(&reader, body, 12);
	found = acp_next(&reader, &item);
	expect(found == 1, "items: a length that fits");

	/* A reserved field that is not zero. */
	body[2] = 1;
	acp_read(&reader, body, 12);
	found = acp_next(&reader, &item);
	expect(found == -1, "items: the reserved field");
	expect_check(UNKNOWN_OP, body, 12, EPROTO, "items: the check sees the reserved field");

	/* A body longer than a frame can carry. */
	expect_check(UNKNOWN_OP, frame, ACP_FRAME_MAX - ACP_HEADER_SIZE + 1, EPROTO, "items: a body too long");
}

/* Checks that a known tag comes once, and ACCOUNT at most 16 times. */
static void
test_repetition(void)
{
	struct acp_writer writer;
	unsigned tag;
	unsigned i;
	size_t length;

	/* Refuses each known tag but ACCOUNT twice. */
	for (tag = 1; tag <= ACP_TAG_CREATED; tag++) {
		if (tag == ACP_TAG_ACCOUNT)
			continue;
		acp_begin(&writer, frame, sizeof(frame), UNKNOWN_OP, 1);
		put_sample(&writer, (uint16_t)tag);
		put_sample(&writer, (uint16_t)tag);
		length = acp_end(&writer);
		expect_check(UNKNOWN_OP, frame + ACP_HEADER_SIZE, length - ACP_HEADER_SIZE, EPROTO, "repetition: a tag twice");
	}

	/* Takes an unknown tag twice. */
	acp_begin(&writer, frame, sizeof(frame), UNKNOWN_OP, 1);
	acp_put_u32(&writer, UNKNOWN_TAG, 1);
	acp_put_u32(&writer, UNKNOWN_TAG, 2);
	length = acp_end(&writer);
	expect_check(UNKNOWN_OP, frame + ACP_HEADER_SIZE, length - ACP_HEADER_SIZE, 0, "repetition: an unknown tag twice");

	/* Takes 16 accounts in ACCOUNTS. */
	acp_begin(&writer, frame, sizeof(frame), ACP_OP_ACCOUNTS, 1);
	put_sample(&writer, ACP_TAG_RESULT);
	put_sample(&writer, ACP_TAG_SERVICES);
	for (i = 0; i < ACP_ACCOUNTS_MAX; i++)
		put_account(&writer, 0);
	length = acp_end(&writer);
	expect_check(ACP_OP_ACCOUNTS, frame + ACP_HEADER_SIZE, length - ACP_HEADER_SIZE, 0, "repetition: 16 accounts");

	/* Refuses 17. */
	acp_begin(&writer, frame, sizeof(frame), ACP_OP_ACCOUNTS, 1);
	put_sample(&writer, ACP_TAG_RESULT);
	put_sample(&writer, ACP_TAG_SERVICES);
	for (i = 0; i < ACP_ACCOUNTS_MAX + 1U; i++)
		put_account(&writer, 0);
	length = acp_end(&writer);
	expect_check(ACP_OP_ACCOUNTS, frame + ACP_HEADER_SIZE, length - ACP_HEADER_SIZE, EPROTO, "repetition: 17 accounts");
}

/* Checks every row of the operation table. */
static void
test_rows(void)
{
	struct acp_writer writer;
	const struct row *row;
	size_t index;
	size_t length;
	size_t count;
	size_t i;
	unsigned tag;
	int in_row;

	/* Goes through the rows. */
	count = sizeof(rows) / sizeof(rows[0]);
	for (index = 0; index < count; index++) {
		row = &rows[index];

		/* The required items alone, and with every optional one. */
		length = build_row(row, 0, 0, 0);
		expect_check(row->op, frame + ACP_HEADER_SIZE, length, 0, row->name);
		length = build_row(row, 1, 0, 0);
		expect_check(row->op, frame + ACP_HEADER_SIZE, length, 0, row->name);

		/* Each required item taken away. */
		for (i = 0; i < sizeof(row->required) / sizeof(row->required[0]) && row->required[i] != 0; i++) {
			length = build_row(row, 0, row->required[i], 0);
			expect_check(row->op, frame + ACP_HEADER_SIZE, length, EPROTO, row->name);
		}

		/* Each known tag the row has no place for. */
		for (tag = 1; tag <= ACP_TAG_CREATED; tag++) {
			in_row = listed(row->required, sizeof(row->required) / sizeof(row->required[0]), (uint16_t)tag);
			if (in_row != 0)
				continue;
			in_row = listed(row->optional, sizeof(row->optional) / sizeof(row->optional[0]), (uint16_t)tag);
			if (in_row != 0)
				continue;
			length = build_row(row, 0, 0, (uint16_t)tag);
			expect_check(row->op, frame + ACP_HEADER_SIZE, length, EPROTO, row->name);
		}

		/* A tag the protocol does not know. */
		length = build_row(row, 0, 0, UNKNOWN_TAG);
		expect_check(row->op, frame + ACP_HEADER_SIZE, length, 0, row->name);
	}

	/* An unknown operation takes anything well formed. */
	acp_begin(&writer, frame, sizeof(frame), UNKNOWN_OP, 1);
	put_sample(&writer, ACP_TAG_CREATED);
	length = acp_end(&writer);
	expect_check(UNKNOWN_OP, frame + ACP_HEADER_SIZE, length - ACP_HEADER_SIZE, 0, "rows: an unknown operation");
}

/* Checks the items of an account and that nothing nests inside one. */
static void
test_account(void)
{
	struct acp_writer writer;
	size_t length;
	size_t count;
	size_t i;

	/* Refuses an account with one item missing. */
	count = sizeof(account_tags) / sizeof(account_tags[0]);
	for (i = 0; i < count; i++) {
		acp_begin(&writer, frame, sizeof(frame), ACP_OP_ACCOUNTS, 1);
		put_sample(&writer, ACP_TAG_RESULT);
		put_sample(&writer, ACP_TAG_SERVICES);
		put_account(&writer, account_tags[i]);
		length = acp_end(&writer);
		expect_check(ACP_OP_ACCOUNTS, frame + ACP_HEADER_SIZE, length - ACP_HEADER_SIZE, EPROTO, "account: an item missing");
	}

	/* Refuses a known item an account does not have. */
	acp_begin(&writer, frame, sizeof(frame), ACP_OP_ACCOUNTS, 1);
	put_sample(&writer, ACP_TAG_RESULT);
	put_sample(&writer, ACP_TAG_SERVICES);
	acp_nest(&writer, ACP_TAG_ACCOUNT);
	for (i = 0; i < count; i++)
		put_sample(&writer, account_tags[i]);
	put_sample(&writer, ACP_TAG_SECRET);
	acp_nest_end(&writer);
	length = acp_end(&writer);
	expect_check(ACP_OP_ACCOUNTS, frame + ACP_HEADER_SIZE, length - ACP_HEADER_SIZE, EPROTO, "account: a secret inside");

	/* Takes an unknown item inside an account. */
	acp_begin(&writer, frame, sizeof(frame), ACP_OP_ACCOUNTS, 1);
	put_sample(&writer, ACP_TAG_RESULT);
	put_sample(&writer, ACP_TAG_SERVICES);
	acp_nest(&writer, ACP_TAG_ACCOUNT);
	for (i = 0; i < count; i++)
		put_sample(&writer, account_tags[i]);
	acp_put_u32(&writer, UNKNOWN_TAG, 1);
	acp_nest_end(&writer);
	length = acp_end(&writer);
	expect_check(ACP_OP_ACCOUNTS, frame + ACP_HEADER_SIZE, length - ACP_HEADER_SIZE, 0, "account: an unknown item inside");

	/* Refuses an account inside an account, written by hand. */
	acp_begin(&writer, frame, sizeof(frame), ACP_OP_ACCOUNTS, 1);
	put_sample(&writer, ACP_TAG_RESULT);
	put_sample(&writer, ACP_TAG_SERVICES);
	acp_nest(&writer, ACP_TAG_ACCOUNT);
	for (i = 0; i < count; i++)
		put_sample(&writer, account_tags[i]);
	acp_put_bytes(&writer, ACP_TAG_ACCOUNT, NULL, 0);
	acp_nest_end(&writer);
	length = acp_end(&writer);
	expect_check(ACP_OP_ACCOUNTS, frame + ACP_HEADER_SIZE, length - ACP_HEADER_SIZE, EPROTO, "account: nested in an account");

	/* The writer refuses to nest twice, to end what it did not open, and to leave one open. */
	acp_begin(&writer, frame, sizeof(frame), ACP_OP_ACCOUNTS, 1);
	acp_nest(&writer, ACP_TAG_ACCOUNT);
	acp_nest(&writer, ACP_TAG_ACCOUNT);
	acp_nest_end(&writer);
	length = acp_end(&writer);
	expect(length == 0, "account: a second level");
	acp_begin(&writer, frame, sizeof(frame), ACP_OP_ACCOUNTS, 1);
	acp_nest_end(&writer);
	length = acp_end(&writer);
	expect(length == 0, "account: an end without a start");
	acp_begin(&writer, frame, sizeof(frame), ACP_OP_ACCOUNTS, 1);
	acp_nest(&writer, ACP_TAG_ACCOUNT);
	length = acp_end(&writer);
	expect(length == 0, "account: left open");
}

/* Checks the values the protocol restricts. */
static void
test_values(void)
{
	static const struct {
		uint16_t tag;
		uint32_t value;
		int wanted;
	} cases[] = {
		{ ACP_TAG_SERVICE, 0, EPROTO }, { ACP_TAG_SERVICE, 1, 0 }, { ACP_TAG_SERVICE, 4, 0 }, { ACP_TAG_SERVICE, 5, EPROTO },
		{ ACP_TAG_USES, 7, 0 }, { ACP_TAG_USES, 8, EPROTO }, { ACP_TAG_OFFERED, 7, 0 }, { ACP_TAG_OFFERED, 8, EPROTO },
		{ ACP_TAG_PASSWORD, 1, 0 }, { ACP_TAG_PASSWORD, 2, EPROTO }, { ACP_TAG_FORGET, 1, 0 }, { ACP_TAG_FORGET, 2, EPROTO },
		{ ACP_TAG_RETRY_AFTER, 0, EPROTO }, { ACP_TAG_RETRY_AFTER, 1, 0 }, { ACP_TAG_RETRY_AFTER, 600, 0 },
		{ ACP_TAG_RETRY_AFTER, 601, EPROTO }, { ACP_TAG_RESULT, 28, 0 }
	};
	static const uint16_t secret_ops[] = { ACP_OP_SIGN_IN, ACP_OP_SECRET_SAVE, ACP_OP_SECRET, ACP_OP_JOB_PASSWORD };
	static const char *const bad_ids[] = {
		"0123456789abcdef0123456789abcde", "0123456789abcdef0123456789abcdef0",
		"0123456789ABCDEF0123456789ABCDEF", "0123456789abcdeg0123456789abcdef"
	};
	struct acp_writer writer;
	size_t length;
	size_t size;
	size_t i;
	size_t k;
	uint32_t uses;
	int wanted;

	/* Checks each number's range on an unknown operation. */
	for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
		acp_begin(&writer, frame, sizeof(frame), UNKNOWN_OP, 1);
		acp_put_u32(&writer, cases[i].tag, cases[i].value);
		length = acp_end(&writer);
		expect_check(UNKNOWN_OP, frame + ACP_HEADER_SIZE, length - ACP_HEADER_SIZE, cases[i].wanted, "values: a range");
	}

	/* A token is asked for one use exactly. */
	for (uses = 0; uses <= 7; uses++) {
		wanted = EPROTO;
		if (uses == 1 || uses == 2 || uses == 4)
			wanted = 0;
		acp_begin(&writer, frame, sizeof(frame), ACP_OP_TOKEN, 1);
		put_sample(&writer, ACP_TAG_ID);
		acp_put_u32(&writer, ACP_TAG_USES, uses);
		length = acp_end(&writer);
		expect_check(ACP_OP_TOKEN, frame + ACP_HEADER_SIZE, length - ACP_HEADER_SIZE, wanted, "values: one use");
	}

	/* A list's answer that is not a success is END's. */
	acp_begin(&writer, frame, sizeof(frame), ACP_OP_ACCOUNTS, 1);
	acp_put_u32(&writer, ACP_TAG_RESULT, 1);
	put_sample(&writer, ACP_TAG_SERVICES);
	length = acp_end(&writer);
	expect_check(ACP_OP_ACCOUNTS, frame + ACP_HEADER_SIZE, length - ACP_HEADER_SIZE, EPROTO, "values: a failed ACCOUNTS");

	/* A password names its user. */
	acp_begin(&writer, frame, sizeof(frame), ACP_OP_SECRET, 1);
	put_sample(&writer, ACP_TAG_RESULT);
	put_sample(&writer, ACP_TAG_SECRET);
	acp_put_u32(&writer, ACP_TAG_PASSWORD, 1);
	put_sample(&writer, ACP_TAG_SERIAL);
	put_sample(&writer, ACP_TAG_VALID);
	length = acp_end(&writer);
	expect_check(ACP_OP_SECRET, frame + ACP_HEADER_SIZE, length - ACP_HEADER_SIZE, EPROTO, "values: a password without a user");

	/* A secret to keep or try is 1 to 8192 bytes. */
	for (k = 0; k < sizeof(secret_ops) / sizeof(secret_ops[0]); k++) {
		for (i = 0; i < 4; i++) {
			size = 0;
			wanted = EPROTO;
			if (i == 1) {
				size = 1;
				wanted = 0;
			} else if (i == 2) {
				size = ACP_NAMED_SECRET_MAX;
				wanted = 0;
			} else if (i == 3) {
				size = ACP_NAMED_SECRET_MAX + 1U;
			}
			acp_begin(&writer, frame, sizeof(frame), secret_ops[k], 1);
			if (secret_ops[k] == ACP_OP_SIGN_IN) {
				put_sample(&writer, ACP_TAG_SERVICE);
				put_sample(&writer, ACP_TAG_USES);
			} else if (secret_ops[k] == ACP_OP_SECRET_SAVE) {
				put_sample(&writer, ACP_TAG_LABEL);
			} else if (secret_ops[k] == ACP_OP_SECRET) {
				put_sample(&writer, ACP_TAG_ERRNO);
			} else {
				put_sample(&writer, ACP_TAG_ADDRESS);
			}
			acp_put_bytes(&writer, ACP_TAG_SECRET, letters, size);
			length = acp_end(&writer);
			expect_check(secret_ops[k], frame + ACP_HEADER_SIZE, length - ACP_HEADER_SIZE, wanted, "values: a named secret's size");
		}
	}

	/* A failed SECRET_LOAD is END's, not a SECRET with an error. */
	acp_begin(&writer, frame, sizeof(frame), ACP_OP_SECRET, 1);
	acp_put_u32(&writer, ACP_TAG_ERRNO, ACP_ERR_ENOENT);
	put_sample(&writer, ACP_TAG_SECRET);
	length = acp_end(&writer);
	expect_check(ACP_OP_SECRET, frame + ACP_HEADER_SIZE, length - ACP_HEADER_SIZE, EPROTO, "values: an error in SECRET");

	/* An access token may be 16384 bytes. */
	acp_begin(&writer, frame, sizeof(frame), ACP_OP_SECRET, 1);
	put_sample(&writer, ACP_TAG_RESULT);
	acp_put_bytes(&writer, ACP_TAG_SECRET, letters, ACP_SECRET_MAX);
	put_sample(&writer, ACP_TAG_PASSWORD);
	put_sample(&writer, ACP_TAG_SERIAL);
	put_sample(&writer, ACP_TAG_VALID);
	length = acp_end(&writer);
	expect_check(ACP_OP_SECRET, frame + ACP_HEADER_SIZE, length - ACP_HEADER_SIZE, 0, "values: a long token");

	/* An id is 32 lower-case hexadecimal digits. */
	for (i = 0; i < sizeof(bad_ids) / sizeof(bad_ids[0]); i++) {
		acp_begin(&writer, frame, sizeof(frame), ACP_OP_REMOVE, 1);
		acp_put_text(&writer, ACP_TAG_ID, bad_ids[i]);
		length = acp_end(&writer);
		expect_check(ACP_OP_REMOVE, frame + ACP_HEADER_SIZE, length - ACP_HEADER_SIZE, EPROTO, "values: an id");
	}
}

/*
 * Checks a text or byte tag at its limit and one past it.  text is 1 for a
 * tag whose content must be text.
 */
static void
test_limit(
	uint16_t tag,
	size_t maximum,
	int text)
{
	struct acp_writer writer;
	size_t length;

	/* Takes the largest content. */
	acp_begin(&writer, frame, sizeof(frame), UNKNOWN_OP, 1);
	acp_put_bytes(&writer, tag, letters, maximum);
	length = acp_end(&writer);
	expect(length != 0, "limits: the frame fits");
	expect_check(UNKNOWN_OP, frame + ACP_HEADER_SIZE, length - ACP_HEADER_SIZE, 0, "limits: the largest");

	/* Refuses one byte more. */
	acp_begin(&writer, frame, sizeof(frame), UNKNOWN_OP, 1);
	acp_put_bytes(&writer, tag, letters, maximum + 1);
	length = acp_end(&writer);
	expect(length != 0, "limits: the larger frame fits");
	expect_check(UNKNOWN_OP, frame + ACP_HEADER_SIZE, length - ACP_HEADER_SIZE, EPROTO, "limits: one past the largest");

	/* Refuses a zero byte in a text. */
	if (text != 0) {
		acp_begin(&writer, frame, sizeof(frame), UNKNOWN_OP, 1);
		acp_put_bytes(&writer, tag, "a\0b", 3);
		length = acp_end(&writer);
		expect_check(UNKNOWN_OP, frame + ACP_HEADER_SIZE, length - ACP_HEADER_SIZE, EPROTO, "limits: a zero in a text");
	}
}

/* Checks every tag that has a length limit. */
static void
test_limits(void)
{
	struct acp_writer writer;
	size_t length;

	/* The limits of the protocol's definition. */
	test_limit(ACP_TAG_ADDRESS, 255, 1);
	test_limit(ACP_TAG_NAME, 128, 1);
	test_limit(ACP_TAG_SECRET, 16384, 0);
	test_limit(ACP_TAG_USER, 255, 1);
	test_limit(ACP_TAG_URL, 16384, 1);
	test_limit(ACP_TAG_DETAIL, 128, 1);
	test_limit(ACP_TAG_PAGE, 200, 1);
	test_limit(ACP_TAG_LABEL, 639, 1);
	test_limit(ACP_TAG_REFRESH, 8192, 1);
	test_limit(ACP_TAG_SCOPES, 2047, 1);
	test_limit(ACP_TAG_CLAIMS, 4096, 1);
	test_limit(ACP_TAG_SUBJECT, 255, 1);
	test_limit(ACP_TAG_ADMIN_URL, 16384, 1);

	/* A label and a page to open are not empty; an address may be. */
	acp_begin(&writer, frame, sizeof(frame), UNKNOWN_OP, 1);
	acp_put_text(&writer, ACP_TAG_LABEL, "");
	length = acp_end(&writer);
	expect_check(UNKNOWN_OP, frame + ACP_HEADER_SIZE, length - ACP_HEADER_SIZE, EPROTO, "limits: an empty label");
	acp_begin(&writer, frame, sizeof(frame), UNKNOWN_OP, 1);
	acp_put_text(&writer, ACP_TAG_URL, "");
	length = acp_end(&writer);
	expect_check(UNKNOWN_OP, frame + ACP_HEADER_SIZE, length - ACP_HEADER_SIZE, EPROTO, "limits: an empty url");
	acp_begin(&writer, frame, sizeof(frame), UNKNOWN_OP, 1);
	acp_put_text(&writer, ACP_TAG_ADDRESS, "");
	length = acp_end(&writer);
	expect_check(UNKNOWN_OP, frame + ACP_HEADER_SIZE, length - ACP_HEADER_SIZE, 0, "limits: an empty address");
}

/* Checks one text against acp_text and against the check of a NAME. */
static void
test_text_case(
	const char *bytes,
	size_t length,
	int wanted,
	const char *what)
{
	struct acp_writer writer;
	struct acp_item item;
	char out[64];
	size_t total;
	int error;

	/* Reads it as a text. */
	item.tag = ACP_TAG_NAME;
	item.data = (const unsigned char *)bytes;
	item.length = length;
	error = acp_text(&item, out, sizeof(out));
	expect(error == wanted, what);

	/* Checks it in a frame. */
	acp_begin(&writer, frame, sizeof(frame), UNKNOWN_OP, 1);
	acp_put_bytes(&writer, ACP_TAG_NAME, bytes, length);
	total = acp_end(&writer);
	expect_check(UNKNOWN_OP, frame + ACP_HEADER_SIZE, total - ACP_HEADER_SIZE, wanted, what);
}

/* Checks UTF-8 and control characters. */
static void
test_text(void)
{
	struct acp_item item;
	char out[4];
	int error;

	/* Good text. */
	test_text_case("plain", 5, 0, "text: ASCII");
	test_text_case("\xc3\xa9", 2, 0, "text: two bytes");
	test_text_case("\xe6\x97\xa5", 3, 0, "text: three bytes");
	test_text_case("\xf4\x8f\xbf\xbf", 4, 0, "text: the last character");
	test_text_case("\xc2\xa0", 2, 0, "text: the first after the second controls");

	/* Controls. */
	test_text_case("a\0b", 3, EPROTO, "text: a zero");
	test_text_case("a\nb", 3, EPROTO, "text: a newline");
	test_text_case("\x1f", 1, EPROTO, "text: U+001F");
	test_text_case("\x7f", 1, EPROTO, "text: U+007F");
	test_text_case("\xc2\x80", 2, EPROTO, "text: U+0080");
	test_text_case("\xc2\x9f", 2, EPROTO, "text: U+009F");

	/* Broken UTF-8. */
	test_text_case("\x80", 1, EPROTO, "text: a lone continuation");
	test_text_case("\xc3", 1, EPROTO, "text: cut two bytes");
	test_text_case("\xe6\x97", 2, EPROTO, "text: cut three bytes");
	test_text_case("\xc3z", 2, EPROTO, "text: not a continuation");
	test_text_case("\xc0\xaf", 2, EPROTO, "text: overlong two");
	test_text_case("\xe0\x80\xaf", 3, EPROTO, "text: overlong three");
	test_text_case("\xf0\x80\x80\xaf", 4, EPROTO, "text: overlong four");
	test_text_case("\xed\xa0\x80", 3, EPROTO, "text: a surrogate");
	test_text_case("\xf4\x90\x80\x80", 4, EPROTO, "text: past U+10FFFF");
	test_text_case("\xff", 1, EPROTO, "text: a byte that is never UTF-8");

	/* The buffer must hold the zero too. */
	item.tag = ACP_TAG_NAME;
	item.data = (const unsigned char *)"abc";
	item.length = 3;
	error = acp_text(&item, out, 4);
	expect(error == 0, "text: exactly the room");
	error = acp_text(&item, out, 3);
	expect(error == EPROTO, "text: one byte short");
}

/* Writes a frame into every smaller buffer; nothing may pass the end. */
static void
test_small_writer(void)
{
	struct acp_writer writer;
	unsigned char *buffer;
	unsigned char *big;
	size_t full;
	size_t size;
	size_t length;

	/* Measures the frame. */
	acp_begin(&writer, frame, sizeof(frame), ACP_OP_ACCOUNTS, 1);
	put_sample(&writer, ACP_TAG_RESULT);
	put_sample(&writer, ACP_TAG_SERVICES);
	put_account(&writer, 0);
	full = acp_end(&writer);

	/* Writes it into buffers of exactly each smaller size. */
	for (size = 0; size < full; size++) {
		buffer = malloc(size + 1);
		if (buffer == NULL) {
			expect(0, "small writer: memory");
			return;
		}
		buffer[size] = 0x5a;
		acp_begin(&writer, buffer, size, ACP_OP_ACCOUNTS, 1);
		put_sample(&writer, ACP_TAG_RESULT);
		put_sample(&writer, ACP_TAG_SERVICES);
		put_account(&writer, 0);
		length = acp_end(&writer);
		expect(length == 0, "small writer: the frame is refused");
		expect(buffer[size] == 0x5a, "small writer: nothing past the end");
		free(buffer);
	}

	/* Refuses a frame longer than the largest even in a larger buffer. */
	big = malloc(2 * ACP_FRAME_MAX);
	if (big == NULL) {
		expect(0, "small writer: memory");
		return;
	}
	acp_begin(&writer, big, 2 * ACP_FRAME_MAX, UNKNOWN_OP, 1);
	acp_put_bytes(&writer, UNKNOWN_TAG, letters, 40000);
	acp_put_bytes(&writer, UNKNOWN_TAG, letters, 40000);
	length = acp_end(&writer);
	expect(length == 0, "small writer: past the largest frame");

	/* Takes exactly the largest. */
	acp_begin(&writer, big, 2 * ACP_FRAME_MAX, UNKNOWN_OP, 1);
	acp_put_bytes(&writer, UNKNOWN_TAG, letters, ACP_FRAME_MAX - ACP_HEADER_SIZE - ACP_ITEM_HEADER_SIZE);
	length = acp_end(&writer);
	expect(length == ACP_FRAME_MAX, "small writer: the largest frame");

	/* A missing string fails the frame. */
	acp_begin(&writer, big, 2 * ACP_FRAME_MAX, UNKNOWN_OP, 1);
	acp_put_text(&writer, ACP_TAG_NAME, NULL);
	length = acp_end(&writer);
	expect(length == 0, "small writer: a NULL string");
	free(big);
}

/* Returns the next pseudo-random number (xorshift). */
static uint32_t
random_next(void)
{
	random_state ^= random_state << 13;
	random_state ^= random_state >> 17;
	random_state ^= random_state << 5;

	/* Returns the state. */
	return random_state;
}

/* Feeds random bytes and random item runs to the readers. */
static void
test_random(void)
{
	unsigned char scratch[512];
	unsigned char *body;
	struct acp_reader reader;
	struct acp_item item;
	struct acp_header header;
	char out[32];
	unsigned round;
	size_t length;
	size_t size;
	size_t i;
	uint16_t op;
	int found;
	int error;

	/* Tries a million inputs, each in a buffer of just its size. */
	for (round = 0; round < RANDOM_ROUNDS; round++) {
		/* Half are raw bytes; half are items with random tags and lengths. */
		length = 0;
		if ((round & 1U) == 0) {
			length = random_next() % 64U;
			for (i = 0; i < length; i++)
				scratch[i] = (unsigned char)random_next();
		} else {
			while (length + ACP_ITEM_HEADER_SIZE + 40U < sizeof(scratch) && (random_next() & 7U) != 0) {
				size = random_next() % 40U;
				memset(scratch + length, 0, ACP_ITEM_HEADER_SIZE);
				scratch[length] = (unsigned char)(random_next() % 32U);
				scratch[length + 4] = (unsigned char)size;
				for (i = 0; i < size; i++) {
					scratch[length + ACP_ITEM_HEADER_SIZE + i] = (unsigned char)random_next();
					if ((random_next() & 3U) != 0)
						scratch[length + ACP_ITEM_HEADER_SIZE + i] &= 0x07U;
				}
				length += ACP_ITEM_HEADER_SIZE + size;
			}

			/* Sometimes cuts the end off. */
			if (length != 0 && (random_next() & 3U) == 0)
				length -= random_next() % length;
		}
		body = malloc(length + 1);
		if (body == NULL) {
			expect(0, "random: memory");
			return;
		}
		memcpy(body, scratch, length);

		/* Walks the items and checks them for a random operation. */
		acp_read(&reader, body, length);
		for (;;) {
			found = acp_next(&reader, &item);
			if (found != 1)
				break;
			error = acp_text(&item, out, sizeof(out));
			if (error == 0 && strlen(out) != item.length) {
				expect(0, "random: a text's length");
				break;
			}
		}
		op = (uint16_t)(random_next() % 240U);
		(void)acp_check(op, body, length);
		if (length >= ACP_HEADER_SIZE)
			(void)acp_header_read(body, &header);
		free(body);
	}
}
