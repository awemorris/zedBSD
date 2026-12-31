/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of passkey-tpm's pure parts (userland/base/passkey-tpm/wire.c):
 * the value made from a PIN, the account's line, the helper's records, the
 * reasons' words, and the three requests of passkey-tpm in passkey's parser.  The expected bytes are
 * worked out from the description of the formats, not from the code under
 * test.  No file and no chip is used.
 */

#include "userland/base/passkey-tpm/tpm.h"

#include "userland/base/passkey-fido2/fido2.h"
#include "userland/base/passkey/passkey.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>

/* The fields of an account's line of kind tpm. */
#define TEST_FIELDS	9U

/* The decided line: the generator of P-256 as the public point. */
#define TEST_LINE \
	"awe:1000:tpm:1:o:5HEllos7cQSfvEgC0eQKceoTWd7Pq6z3CzRYgDfU_ww:AFgAIwALAAQAcgAAABAAGAALAAMAEAAgaxfR8uEsQkf4vOblY6RA8ncDfYEt6zOg9KE5RdiYwpYAIE_jQuL-Gn-bjufrSnwPnhYrzjNXazFezsu2QGg3v1H1:AAQBAgME:2026-01-02"

/* The decided public part, 90 bytes. */
#define TEST_PUBLIC \
	"00580023000b00040072000000100018000b0003001000206b17d1f2e12c4247f8bce6e563a440f277037d812deb33a0f4a13945d898c29600204fe342e2fe1a7f9b8ee7eb4a7c0f9e162bce33576b315ececbb6406837bf51f5"

/* The generator's coordinates. */
#define TEST_X	"6b17d1f2e12c4247f8bce6e563a440f277037d812deb33a0f4a13945d898c296"
#define TEST_Y	"4fe342e2fe1a7f9b8ee7eb4a7c0f9e162bce33576b315ececbb6406837bf51f5"

/* The checks made and the ones that failed, for the last line of the run. */
static unsigned test_checks;
static unsigned test_failures;

static void test_check(int holds, const char *what);
static size_t test_hex(const char *text, uint8_t *bytes);
static void test_expected_line(struct tpm_line *line);
static void test_fields(char fields[TEST_FIELDS][1024]);
static void test_join(char fields[TEST_FIELDS][1024], unsigned count, char *text, size_t capacity);
static void test_refused(const char *text, const char *what);
static void test_refused_field(unsigned index, const char *value, const char *what);
static void test_refused_public(size_t offset, const char *what);
static void test_refused_private(const uint8_t *bytes, size_t size, const char *what);
static void test_refused_digest(size_t size, const char *what);
static void test_secret(void);
static void test_line_write(void);
static void test_line_read(void);
static void test_line_refusals(void);
static void test_full_record(struct tpm_record *record);
static void test_kind_record(const struct tpm_record *full, unsigned kind, struct tpm_record *record);
static void test_same_record(const struct tpm_record *left, const struct tpm_record *right, const char *what);
static void test_unwritable(const struct tpm_record *record, const char *what);
static void test_unreadable(const uint8_t *bytes, const char *what);
static void test_record_round(void);
static void test_record_places(void);
static void test_record_write_refusals(void);
static void test_record_read_refusals(void);
static void test_record_unused_bytes(void);
static void test_words(void);
static void test_requests(void);
static void test_request(const char *text, int operation, int parsed, const char *what);

/*
 * Runs every section and tells how many checks failed.
 */
int
main(
	void)
{
	/* The sections, one for each thing wire.c and the parser do. */
	test_secret();
	test_line_write();
	test_line_read();
	test_line_refusals();
	test_record_round();
	test_record_places();
	test_record_write_refusals();
	test_record_read_refusals();
	test_record_unused_bytes();
	test_words();
	test_requests();

	/* The count of the run. */
	(void)printf("passkey-tpm-wire-host-test: %u checks, %u failures\n", test_checks, test_failures);
	if (test_failures != 0U)
		return 1;

	/* Succeeded: every check held. */
	(void)printf("passkey-tpm-wire-host-test: PASS\n");
	return 0;
}

/* Counts one check and names it when it does not hold. */
static void
test_check(
	int holds,
	const char *what)
{
	/* Counted, and named when it failed. */
	test_checks++;
	if (!holds) {
		test_failures++;
		(void)printf("FAIL: %s\n", what);
	}
}

/* Turns hexadecimal text into bytes and gives how many there are. */
static size_t
test_hex(
	const char *text,
	uint8_t *bytes)
{
	size_t index;
	size_t count;
	unsigned value;

	/* Two digits a byte. */
	count = strlen(text) / 2U;
	for (index = 0U; index < count; index++) {
		value = 0U;
		(void)sscanf(text + 2U * index, "%2x", &value);
		bytes[index] = (uint8_t)value;
	}

	/* How many bytes came out. */
	return count;
}

/* Builds the struct that the decided line stands for. */
static void
test_expected_line(
	struct tpm_line *line)
{
	uint8_t public_bytes[TPM2_PUBLIC_MAX];
	uint8_t private_bytes[6];
	struct pk_crypto_part part;
	size_t public_size;
	size_t private_size;
	int error;

	/* The account, and the parent's digest of the word "parent". */
	memset(line, 0, sizeof(*line));
	line->uid = 1000;
	part.data = (const uint8_t *)"parent";
	part.size = 6U;
	error = pk_crypto_sha256(&part, 1U, line->parent);
	test_check(error == 0, "the parent's digest is computed");

	/* The public part, taken apart by the library. */
	public_size = test_hex(TEST_PUBLIC, public_bytes);
	test_check(public_size == 90U, "the decided public part has 90 bytes");
	error = tpm2_public_read(public_bytes, public_size, TPM2_TEMPLATE_KEY, &line->public_part);
	test_check(error == 0, "the decided public part is a key of the template");

	/* The private part and the date. */
	private_size = test_hex("000401020304", private_bytes);
	memcpy(line->private_part.bytes, private_bytes, private_size);
	line->private_part.size = private_size;
	(void)snprintf(line->date, sizeof(line->date), "%s", "2026-01-02");
}

/* Splits the decided line into its nine fields. */
static void
test_fields(
	char fields[TEST_FIELDS][1024])
{
	unsigned index;
	int error;

	/* Each field, with the parser of passkey's records. */
	for (index = 0U; index < TEST_FIELDS; index++) {
		error = passkey_record_field(TEST_LINE, index, fields[index], sizeof(fields[index]));
		test_check(error == 0, "the decided line has nine fields");
	}
}

/* Writes count fields with colons between them. */
static void
test_join(
	char fields[TEST_FIELDS][1024],
	unsigned count,
	char *text,
	size_t capacity)
{
	unsigned index;
	size_t used;

	/* The first field, then a colon and each of the rest. */
	used = 0U;
	text[0] = '\0';
	for (index = 0U; index < count; index++) {
		if (index != 0U)
			used += (size_t)snprintf(text + used, capacity - used, ":");
		used += (size_t)snprintf(text + used, capacity - used, "%s", fields[index]);
	}
}

/* Expects a line to be refused and the struct to stay as it was. */
static void
test_refused(
	const char *text,
	const char *what)
{
	struct tpm_line line;
	struct tpm_line before;
	int error;
	int same;

	/* A pattern that any write to the struct would change. */
	memset(&line, 0xa5, sizeof(line));
	memset(&before, 0xa5, sizeof(before));

	/* Refused as not a line. */
	error = tpm_line_read(text, &line);
	test_check(error == EINVAL, what);

	/* And nothing was written. */
	same = memcmp(&line, &before, sizeof(line));
	test_check(same == 0, what);
}

/* Expects the decided line with one field replaced to be refused. */
static void
test_refused_field(
	unsigned index,
	const char *value,
	const char *what)
{
	char fields[TEST_FIELDS][1024];
	char text[TPM_LINE_MAX];

	/* The line with that field changed. */
	test_fields(fields);
	(void)snprintf(fields[index], sizeof(fields[index]), "%s", value);
	test_join(fields, TEST_FIELDS, text, sizeof(text));
	test_refused(text, what);
}

/* Expects the line with one byte of the public part flipped to be refused. */
static void
test_refused_public(
	size_t offset,
	const char *what)
{
	uint8_t bytes[TPM2_PUBLIC_MAX];
	char encoded[1024];
	size_t size;
	int error;

	/* The public part with that byte changed, in base64url again. */
	size = test_hex(TEST_PUBLIC, bytes);
	bytes[offset] ^= 0x01U;
	error = fido2_base64_encode(bytes, size, encoded, sizeof(encoded));
	test_check(error == 0, "the changed public part is encoded");
	test_refused_field(6U, encoded, what);
}

/* Expects the line with another private part to be refused. */
static void
test_refused_private(
	const uint8_t *bytes,
	size_t size,
	const char *what)
{
	char encoded[1024];
	int error;

	/* The bytes in base64url. */
	error = fido2_base64_encode(bytes, size, encoded, sizeof(encoded));
	test_check(error == 0, "the other private part is encoded");
	test_refused_field(7U, encoded, what);
}

/* Expects the line with a parent's digest of another size to be refused. */
static void
test_refused_digest(
	size_t size,
	const char *what)
{
	uint8_t bytes[64];
	char encoded[128];
	int error;

	/* That many bytes of anything. */
	memset(bytes, 0x11, sizeof(bytes));
	error = fido2_base64_encode(bytes, size, encoded, sizeof(encoded));
	test_check(error == 0, "the other digest is encoded");
	test_refused_field(5U, encoded, what);
}

/* The value made from a PIN. */
static void
test_secret(
	void)
{
	static const struct {
		uid_t uid;
		const char *pin;
		const char *hex;
	} rows[] = {
		{ 1000, "123456", "3b5560c16b92be6a5cf27db54538f3e28fdc27f69e6912ff5da67bdc2c192b21" },
		{ 1000, "0000", "aba28659800bee54b7cf6886fd24f612be4ec80c80d9ca7f1af549e08c6baac1" },
		{ 1001, "123456", "c4edf77cfb24c00bef6e243a21b4d1c27f5c15b6441fd38600387bbf7732fac5" },
		{ 4294967294U, "98765", "69f87f0aaaa03a36cb05f8252147f21f6524b800804191de27b0b66a847c95c5" },
	};
	uint8_t expected[TPM_SECRET_SIZE];
	uint8_t secret[TPM_SECRET_SIZE];
	size_t index;
	int same;
	int error;

	/* The four decided values. */
	for (index = 0U; index < sizeof(rows) / sizeof(rows[0]); index++) {
		(void)test_hex(rows[index].hex, expected);
		memset(secret, 0, sizeof(secret));
		error = tpm_secret_make(rows[index].uid, rows[index].pin, secret);
		test_check(error == 0, "a value is made");
		same = memcmp(secret, expected, sizeof(secret));
		test_check(same == 0, "the value is the decided one");
	}
}

/* Writing a line. */
static void
test_line_write(
	void)
{
	struct tpm_line line;
	struct tpm_line changed;
	char text[TPM_LINE_MAX];
	size_t length;
	int error;
	int same;

	test_expected_line(&line);

	/* The decided line, into a buffer of exactly its size. */
	length = strlen(TEST_LINE);
	memset(text, 'x', sizeof(text));
	error = tpm_line_write("awe", &line, text, length + 1U);
	test_check(error == 0, "a line is written into the exact size");
	same = strcmp(text, TEST_LINE);
	test_check(same == 0, "the written line is the decided one");

	/* One byte too few. */
	memset(text, 'x', sizeof(text));
	error = tpm_line_write("awe", &line, text, length);
	test_check(error == ENOSPC, "one byte too few is ENOSPC");
	test_check(text[0] == '\0', "the text is left empty");

	/* No room at all. */
	error = tpm_line_write("awe", &line, text, 0U);
	test_check(error == ENOSPC, "no room is ENOSPC");

	/* A name with a colon or a line end. */
	memset(text, 'x', sizeof(text));
	error = tpm_line_write("a:e", &line, text, sizeof(text));
	test_check(error == EINVAL, "a name with a colon is refused");
	error = tpm_line_write("a\ne", &line, text, sizeof(text));
	test_check(error == EINVAL, "a name with a line end is refused");

	/* A date with a colon or a line end, and an empty one. */
	changed = line;
	(void)snprintf(changed.date, sizeof(changed.date), "%s", "2026:01:02");
	error = tpm_line_write("awe", &changed, text, sizeof(text));
	test_check(error == EINVAL, "a date with a colon is refused");
	(void)snprintf(changed.date, sizeof(changed.date), "%s", "2026\n");
	error = tpm_line_write("awe", &changed, text, sizeof(text));
	test_check(error == EINVAL, "a date with a line end is refused");
	changed.date[0] = '\0';
	error = tpm_line_write("awe", &changed, text, sizeof(text));
	test_check(error == EINVAL, "an empty date is refused");
}

/* Reading the decided line, and the ones at the edges of what is right. */
static void
test_line_read(
	void)
{
	struct tpm_line line;
	struct tpm_line expected;
	uint8_t private_bytes[TPM2_PRIVATE_MAX];
	uint8_t x[PK_P256_SIZE];
	uint8_t y[PK_P256_SIZE];
	uint8_t public_bytes[TPM2_PUBLIC_MAX];
	uint8_t name[TPM2_NAME_SIZE];
	char fields[TEST_FIELDS][1024];
	char text[TPM_LINE_MAX];
	struct pk_crypto_part part;
	size_t size;
	int error;
	int same;

	test_expected_line(&expected);

	/* The decided line. */
	memset(&line, 0, sizeof(line));
	error = tpm_line_read(TEST_LINE, &line);
	test_check(error == 0, "the decided line reads");
	test_check(line.uid == 1000, "its user ID");
	same = memcmp(line.parent, expected.parent, sizeof(line.parent));
	test_check(same == 0, "its parent's digest");
	same = strcmp(line.date, "2026-01-02");
	test_check(same == 0, "its date");
	size = test_hex(TEST_PUBLIC, public_bytes);
	test_check(line.public_part.size == size, "its public part's size");
	same = memcmp(line.public_part.bytes, public_bytes, size);
	test_check(same == 0, "its public part");
	test_check(line.private_part.size == 6U, "its private part's size");
	same = memcmp(line.private_part.bytes, expected.private_part.bytes, 6U);
	test_check(same == 0, "its private part");

	/* The point is the generator, and the name the SHA-256 of the public part behind its size. */
	(void)test_hex(TEST_X, x);
	(void)test_hex(TEST_Y, y);
	same = memcmp(line.public_part.x, x, sizeof(x));
	test_check(same == 0, "its point's x");
	same = memcmp(line.public_part.y, y, sizeof(y));
	test_check(same == 0, "its point's y");
	name[0] = 0x00U;
	name[1] = 0x0bU;
	part.data = public_bytes + 2U;
	part.size = size - 2U;
	error = pk_crypto_sha256(&part, 1U, name + 2U);
	test_check(error == 0, "the name is computed");
	same = memcmp(line.public_part.name, name, sizeof(name));
	test_check(same == 0, "its name");

	/* The largest private part, and the largest user ID and date. */
	memset(private_bytes, 0x22, sizeof(private_bytes));
	private_bytes[0] = (uint8_t)((TPM2_PRIVATE_MAX - 2U) >> 8);
	private_bytes[1] = (uint8_t)(TPM2_PRIVATE_MAX - 2U);
	test_fields(fields);
	error = fido2_base64_encode(private_bytes, sizeof(private_bytes), fields[7], sizeof(fields[7]));
	test_check(error == 0, "the largest private part is encoded");
	(void)snprintf(fields[1], sizeof(fields[1]), "%s", "4294967295");
	(void)snprintf(fields[8], sizeof(fields[8]), "%s", "123456789012345");
	test_join(fields, TEST_FIELDS, text, sizeof(text));
	error = tpm_line_read(text, &line);
	test_check(error == 0, "the largest values read");
	test_check(line.uid == 4294967295U, "the largest user ID");
	test_check(line.private_part.size == TPM2_PRIVATE_MAX, "the largest private part's size");
	same = strcmp(line.date, "123456789012345");
	test_check(same == 0, "the longest date");
}

/* Lines that must not read. */
static void
test_line_refusals(
	void)
{
	uint8_t bytes[TPM2_PRIVATE_MAX + 1U];
	char fields[TEST_FIELDS][1024];
	char text[TPM_LINE_MAX];
	char number[128];
	size_t length;

	/* The version, the way and the kind. */
	test_refused_field(3U, "2", "version 2 is refused");
	test_refused_field(4U, "s", "way s is refused");
	test_refused_field(2U, "pin", "kind pin is refused");

	/* Eight fields, ten fields, and nothing. */
	test_fields(fields);
	test_join(fields, TEST_FIELDS - 1U, text, sizeof(text));
	test_refused(text, "eight fields are refused");
	(void)snprintf(text, sizeof(text), "%s:x", TEST_LINE);
	test_refused(text, "ten fields are refused");
	(void)snprintf(text, sizeof(text), "%s:", TEST_LINE);
	test_refused(text, "an empty tenth field is refused");
	test_refused("", "an empty line is refused");

	/* A parent's digest of 31 or 33 bytes, and characters that are not base64url. */
	test_refused_digest(31U, "a digest of 31 bytes is refused");
	test_refused_digest(33U, "a digest of 33 bytes is refused");
	test_refused_field(5U, "5HEllos7cQSfvEgC0eQKceoTWd7Pq6z3CzRYgDfU_w!", "a character outside base64url is refused");
	test_refused_field(5U, "5HEllos7cQSfvEgC0eQKceoTWd7Pq6z3CzRYgDfU_ww=", "padding is refused");
	test_refused_field(6U, "AFg=", "padding in the public part is refused");

	/* A public part with one byte changed: an attribute, and the point. */
	test_refused_public(9U, "another attribute is refused");
	test_refused_public(89U, "a point off the curve is refused");

	/* A private part whose own number is wrong. */
	test_refused_private((const uint8_t *)"\x00\x05\x01\x02\x03\x04", 6U, "a number larger than the rest is refused");
	test_refused_private((const uint8_t *)"\x00\x03\x01\x02\x03\x04", 6U, "a number smaller than the rest is refused");

	/* A private part of no bytes: an empty field, and only the number. */
	test_refused_field(7U, "", "an empty private part is refused");
	test_refused_private((const uint8_t *)"\x00\x00", 2U, "a private part of no bytes is refused");

	/* One byte more than the largest private part, its number right. */
	memset(bytes, 0x22, sizeof(bytes));
	length = sizeof(bytes) - 2U;
	bytes[0] = (uint8_t)(length >> 8);
	bytes[1] = (uint8_t)length;
	test_refused_private(bytes, sizeof(bytes), "a private part of 513 bytes is refused");

	/* User IDs that are no number of 32 bits. */
	test_refused_field(1U, "", "an empty user ID is refused");
	test_refused_field(1U, "+1", "a sign is refused");
	test_refused_field(1U, "1x", "a letter in the user ID is refused");
	test_refused_field(1U, "4294967296", "a user ID of 33 bits is refused");
	(void)snprintf(number, sizeof(number), "%s", "99999999999999999999999999");
	test_refused_field(1U, number, "a very long user ID is refused");

	/* Dates too long or empty. */
	test_refused_field(8U, "1234567890123456", "a date of 16 characters is refused");
	test_refused_field(8U, "", "an empty date is refused");
}

/* Fills a record with a value in every field, so that a field a kind does not use would show. */
static void
test_full_record(
	struct tpm_record *record)
{
	/* Every field, each with bytes of its own. */
	memset(record, 0, sizeof(*record));
	memset(record->parent, 0x11, sizeof(record->parent));
	memset(record->signature.r, 0x22, sizeof(record->signature.r));
	memset(record->signature.s, 0x33, sizeof(record->signature.s));
	memset(record->public_part, 0x44, 90U);
	record->public_size = 90U;
	memset(record->private_part, 0x55, 200U);
	record->private_size = 200U;
	record->lockout.tries = 0x01020304U;
	record->lockout.max = 0x05060708U;
	record->lockout.interval = 0x090a0b0cU;
	record->lockout.owner_auth = 1;
	record->lockout.lockout_auth = 0;
	record->lockout.owner_enabled = 1;
}

/* Builds the record that a kind keeps of a full one, from the table of the layout. */
static void
test_kind_record(
	const struct tpm_record *full,
	unsigned kind,
	struct tpm_record *record)
{
	/* The kind, and a reason for a failure only. */
	memset(record, 0, sizeof(*record));
	record->kind = kind;
	if (kind == TPM_RECORD_FAIL)
		record->reason = TPM_REASON_BUSY;

	/* The fields of the kind. */
	if (kind == TPM_RECORD_PARENT)
		memcpy(record->parent, full->parent, sizeof(record->parent));
	if (kind == TPM_RECORD_MADE || kind == TPM_RECORD_SIGNED)
		record->signature = full->signature;
	if (kind == TPM_RECORD_MADE) {
		memcpy(record->public_part, full->public_part, sizeof(record->public_part));
		record->public_size = full->public_size;
		memcpy(record->private_part, full->private_part, sizeof(record->private_part));
		record->private_size = full->private_size;
	}
	if (kind == TPM_RECORD_STATE)
		record->lockout = full->lockout;
}

/* Checks that two records have the same value in every field. */
static void
test_same_record(
	const struct tpm_record *left,
	const struct tpm_record *right,
	const char *what)
{
	int same;

	/* The kind and the reason. */
	test_check(left->kind == right->kind, what);
	test_check(left->reason == right->reason, what);

	/* The digest and the signature. */
	same = memcmp(left->parent, right->parent, sizeof(left->parent));
	test_check(same == 0, what);
	same = memcmp(left->signature.r, right->signature.r, sizeof(left->signature.r));
	test_check(same == 0, what);
	same = memcmp(left->signature.s, right->signature.s, sizeof(left->signature.s));
	test_check(same == 0, what);

	/* The two parts of a key. */
	test_check(left->public_size == right->public_size, what);
	same = memcmp(left->public_part, right->public_part, sizeof(left->public_part));
	test_check(same == 0, what);
	test_check(left->private_size == right->private_size, what);
	same = memcmp(left->private_part, right->private_part, sizeof(left->private_part));
	test_check(same == 0, what);

	/* The count of tries and the settings. */
	test_check(left->lockout.tries == right->lockout.tries, what);
	test_check(left->lockout.max == right->lockout.max, what);
	test_check(left->lockout.interval == right->lockout.interval, what);
	test_check(left->lockout.owner_auth == right->lockout.owner_auth, what);
	test_check(left->lockout.lockout_auth == right->lockout.lockout_auth, what);
	test_check(left->lockout.owner_enabled == right->lockout.owner_enabled, what);
}

/* Expects a record not to be written, and no byte of it to stay. */
static void
test_unwritable(
	const struct tpm_record *record,
	const char *what)
{
	static const uint8_t zeros[TPM_RECORD_SIZE];
	uint8_t bytes[TPM_RECORD_SIZE];
	int error;
	int same;

	/* Bytes that any leftover would show in. */
	memset(bytes, 0xa5, sizeof(bytes));
	error = tpm_record_write(record, bytes);
	test_check(error == EINVAL, what);
	same = memcmp(bytes, zeros, sizeof(bytes));
	test_check(same == 0, what);
}

/* Expects bytes not to read, and the record to be all zeros. */
static void
test_unreadable(
	const uint8_t *bytes,
	const char *what)
{
	struct tpm_record record;
	struct tpm_record zeros;
	int error;
	int same;

	/* A record that any leftover would show in. */
	memset(&record, 0xa5, sizeof(record));
	memset(&zeros, 0, sizeof(zeros));
	error = tpm_record_read(bytes, &record);
	test_check(error == EINVAL, what);
	same = memcmp(&record, &zeros, sizeof(record));
	test_check(same == 0, what);
}

/* Every kind written and read back, from a record with a value in every field. */
static void
test_record_round(
	void)
{
	struct tpm_record full;
	struct tpm_record written;
	struct tpm_record expected;
	struct tpm_record read_back;
	uint8_t bytes[TPM_RECORD_SIZE];
	unsigned kind;
	int error;

	test_full_record(&full);

	/* The seven kinds, each with all the other fields filled too. */
	for (kind = TPM_RECORD_PARENT; kind <= TPM_RECORD_SIGNING; kind++) {
		written = full;
		written.kind = kind;
		if (kind == TPM_RECORD_FAIL)
			written.reason = TPM_REASON_BUSY;
		error = tpm_record_write(&written, bytes);
		test_check(error == 0, "a record is written");
		memset(&read_back, 0xa5, sizeof(read_back));
		error = tpm_record_read(bytes, &read_back);
		test_check(error == 0, "a written record reads");
		test_kind_record(&full, kind, &expected);
		test_same_record(&read_back, &expected, "the fields of the kind alone come back");
	}

	/* The largest parts of a key, and the largest reason. */
	test_full_record(&full);
	full.kind = TPM_RECORD_MADE;
	memset(full.public_part, 0x66, sizeof(full.public_part));
	full.public_size = TPM2_PUBLIC_MAX;
	memset(full.private_part, 0x77, sizeof(full.private_part));
	full.private_size = TPM2_PRIVATE_MAX;
	error = tpm_record_write(&full, bytes);
	test_check(error == 0, "the largest parts are written");
	error = tpm_record_read(bytes, &read_back);
	test_check(error == 0, "the largest parts read");
	test_check(read_back.public_size == TPM2_PUBLIC_MAX, "the largest public part's size");
	test_check(read_back.private_size == TPM2_PRIVATE_MAX, "the largest private part's size");
	memset(&written, 0, sizeof(written));
	written.kind = TPM_RECORD_FAIL;
	written.reason = TPM_REASON_MAX;
	error = tpm_record_write(&written, bytes);
	test_check(error == 0, "the largest reason is written");
	error = tpm_record_read(bytes, &read_back);
	test_check(error == 0, "the largest reason reads");
	test_check(read_back.reason == TPM_REASON_MAX, "the largest reason");
}

/* The bytes of records, at the places of the layout and big endian. */
static void
test_record_places(
	void)
{
	struct tpm_record record;
	uint8_t expected[TPM_RECORD_SIZE];
	uint8_t bytes[TPM_RECORD_SIZE];
	int error;
	int same;

	/* A failure with the reason busy: version, kind, reason, zero, and nothing else. */
	test_full_record(&record);
	record.kind = TPM_RECORD_FAIL;
	record.reason = TPM_REASON_BUSY;
	memset(expected, 0, sizeof(expected));
	expected[0] = 0x01U;
	expected[1] = 0x06U;
	expected[2] = 0x0bU;
	error = tpm_record_write(&record, bytes);
	test_check(error == 0, "a failure is written");
	same = memcmp(bytes, expected, sizeof(bytes));
	test_check(same == 0, "the bytes of a failure");

	/* The parent's digest. */
	record.kind = TPM_RECORD_PARENT;
	record.reason = TPM_REASON_NONE;
	memset(expected, 0, sizeof(expected));
	expected[0] = 0x01U;
	expected[1] = 0x01U;
	memset(expected + 4, 0x11, 32U);
	error = tpm_record_write(&record, bytes);
	test_check(error == 0, "a parent is written");
	same = memcmp(bytes, expected, sizeof(bytes));
	test_check(same == 0, "the bytes of a parent");

	/* A key that was made: the signature, the two sizes and the two parts. */
	record.kind = TPM_RECORD_MADE;
	memset(expected, 0, sizeof(expected));
	expected[0] = 0x01U;
	expected[1] = 0x03U;
	memset(expected + 36, 0x22, 32U);
	memset(expected + 68, 0x33, 32U);
	expected[124] = 0x00U;
	expected[125] = 90U;
	expected[126] = 0x00U;
	expected[127] = 200U;
	memset(expected + 128, 0x44, 90U);
	memset(expected + 256, 0x55, 200U);
	error = tpm_record_write(&record, bytes);
	test_check(error == 0, "a made key is written");
	same = memcmp(bytes, expected, sizeof(bytes));
	test_check(same == 0, "the bytes of a made key");

	/* The count of tries, and 1 for a setting that is any number but 0. */
	record.kind = TPM_RECORD_STATE;
	record.lockout.owner_auth = 5;
	record.lockout.lockout_auth = 5;
	record.lockout.owner_enabled = 5;
	memset(expected, 0, sizeof(expected));
	expected[0] = 0x01U;
	expected[1] = 0x05U;
	(void)test_hex("0102030405060708090a0b0c000000010000000100000001", expected + 100);
	error = tpm_record_write(&record, bytes);
	test_check(error == 0, "a state is written");
	same = memcmp(bytes, expected, sizeof(bytes));
	test_check(same == 0, "the bytes of a state");
}

/* Records that must not be written. */
static void
test_record_write_refusals(
	void)
{
	struct tpm_record record;

	/* A kind that is none. */
	test_full_record(&record);
	record.kind = 0U;
	test_unwritable(&record, "kind 0 is not written");
	record.kind = 8U;
	test_unwritable(&record, "kind 8 is not written");

	/* A failure without a reason or with one too large, and a reason where none may be. */
	record.kind = TPM_RECORD_FAIL;
	record.reason = 0;
	test_unwritable(&record, "a failure without a reason is not written");
	record.reason = 13;
	test_unwritable(&record, "reason 13 is not written");
	record.kind = TPM_RECORD_GO;
	record.reason = TPM_REASON_BUSY;
	test_unwritable(&record, "a go with a reason is not written");

	/* A made key whose parts are empty or too large. */
	record.kind = TPM_RECORD_MADE;
	record.reason = TPM_REASON_NONE;
	record.public_size = 0U;
	test_unwritable(&record, "an empty public part is not written");
	record.public_size = TPM2_PUBLIC_MAX + 1U;
	test_unwritable(&record, "a public part too large is not written");
	record.public_size = 90U;
	record.private_size = 0U;
	test_unwritable(&record, "an empty private part is not written");
	record.private_size = TPM2_PRIVATE_MAX + 1U;
	test_unwritable(&record, "a private part too large is not written");
}

/* Bytes that must not read because of their head, their sizes or their settings. */
static void
test_record_read_refusals(
	void)
{
	struct tpm_record record;
	uint8_t good[TPM_RECORD_SIZE];
	uint8_t bytes[TPM_RECORD_SIZE];
	size_t offset;
	int error;

	/* A go record that reads, to change one thing at a time. */
	memset(&record, 0, sizeof(record));
	record.kind = TPM_RECORD_GO;
	error = tpm_record_write(&record, good);
	test_check(error == 0, "a go record is written");

	/* The version, the kind and the fourth byte. */
	memcpy(bytes, good, sizeof(bytes));
	bytes[0] = 0U;
	test_unreadable(bytes, "version 0 does not read");
	bytes[0] = 2U;
	test_unreadable(bytes, "version 2 does not read");
	memcpy(bytes, good, sizeof(bytes));
	bytes[1] = 0U;
	test_unreadable(bytes, "kind 0 does not read");
	bytes[1] = 8U;
	test_unreadable(bytes, "kind 8 does not read");
	memcpy(bytes, good, sizeof(bytes));
	bytes[3] = 1U;
	test_unreadable(bytes, "a fourth byte does not read");

	/* A failure without a reason or with one too large, and a reason where none may be. */
	memcpy(bytes, good, sizeof(bytes));
	bytes[1] = TPM_RECORD_FAIL;
	test_unreadable(bytes, "a failure without a reason does not read");
	bytes[2] = 13U;
	test_unreadable(bytes, "reason 13 does not read");
	memcpy(bytes, good, sizeof(bytes));
	bytes[2] = TPM_REASON_BUSY;
	test_unreadable(bytes, "a go with a reason does not read");

	/* A made key whose sizes are 0 or too large: 129 and 513. */
	test_full_record(&record);
	record.kind = TPM_RECORD_MADE;
	error = tpm_record_write(&record, good);
	test_check(error == 0, "a made record is written");
	memcpy(bytes, good, sizeof(bytes));
	bytes[125] = 0U;
	test_unreadable(bytes, "a public size of 0 does not read");
	bytes[125] = 129U;
	test_unreadable(bytes, "a public size of 129 does not read");
	bytes[124] = 0xffU;
	bytes[125] = 0xffU;
	test_unreadable(bytes, "a public size of 65535 does not read");
	memcpy(bytes, good, sizeof(bytes));
	bytes[127] = 0U;
	test_unreadable(bytes, "a private size of 0 does not read");
	bytes[126] = 0x02U;
	bytes[127] = 0x01U;
	test_unreadable(bytes, "a private size of 513 does not read");
	bytes[126] = 0xffU;
	bytes[127] = 0xffU;
	test_unreadable(bytes, "a private size of 65535 does not read");

	/* The three settings are 0 or 1: their last bytes are at 115, 119 and 123. */
	test_full_record(&record);
	record.kind = TPM_RECORD_STATE;
	error = tpm_record_write(&record, good);
	test_check(error == 0, "a state record is written");
	for (offset = 115U; offset <= 123U; offset += 4U) {
		memcpy(bytes, good, sizeof(bytes));
		bytes[offset] = 2U;
		test_unreadable(bytes, "a setting of 2 does not read");
		bytes[offset] = 0U;
		bytes[offset - 3U] = 0x80U;
		test_unreadable(bytes, "a large setting does not read");
	}
}

/* A byte that the kind does not use must be 0. */
static void
test_record_unused_bytes(
	void)
{
	static const size_t made_offsets[] = { 4U, 35U, 100U, 123U, 128U + 90U, 255U, 256U + 200U, 767U, 768U, 1023U };
	struct tpm_record record;
	uint8_t good[TPM_RECORD_SIZE];
	uint8_t bytes[TPM_RECORD_SIZE];
	size_t offset;
	size_t index;
	int error;

	/* A go record uses nothing behind its head: every byte from the fourth on. */
	memset(&record, 0, sizeof(record));
	record.kind = TPM_RECORD_GO;
	error = tpm_record_write(&record, good);
	test_check(error == 0, "a go record is written");
	for (offset = 2U; offset < TPM_RECORD_SIZE; offset++) {
		memcpy(bytes, good, sizeof(bytes));
		bytes[offset] = 1U;
		test_unreadable(bytes, "a byte a go record does not use does not read");
	}

	/* A made record: the digest, the settings, behind each part's size and behind the last part. */
	test_full_record(&record);
	record.kind = TPM_RECORD_MADE;
	error = tpm_record_write(&record, good);
	test_check(error == 0, "a made record is written");
	for (index = 0U; index < sizeof(made_offsets) / sizeof(made_offsets[0]); index++) {
		memcpy(bytes, good, sizeof(bytes));
		bytes[made_offsets[index]] = 1U;
		test_unreadable(bytes, "a byte a made record does not use does not read");
	}
}

/* The words of the reasons. */
static void
test_words(
	void)
{
	static const struct {
		int reason;
		const char *word;
	} rows[] = {
		{ -1, "internal" },
		{ 0, "internal" },
		{ 1, "bad-secret" },
		{ 2, "internal" },
		{ 3, "chip-gone" },
		{ 4, "chip-changed" },
		{ 5, "chip-locked" },
		{ 6, "chip-owned" },
		{ 7, "chip-unfit" },
		{ 8, "chip-none" },
		{ 9, "changed-meanwhile" },
		{ 10, "device" },
		{ 11, "busy" },
		{ 12, "device" },
		{ 13, "internal" },
	};
	const char *word;
	size_t index;
	int same;

	/* Each number and its word. */
	for (index = 0U; index < sizeof(rows) / sizeof(rows[0]); index++) {
		word = tpm_reason_word(rows[index].reason);
		same = strcmp(word, rows[index].word);
		test_check(same == 0, rows[index].word);
	}
}

/* The three requests of passkey-tpm in passkey's parser. */
static void
test_requests(
	void)
{
	/* The right number of fields. */
	test_request("enroll-tpm\nawe\n123456\nsame\n", 17, 1, "enroll-tpm has four fields");
	test_request("make-line\nawe\n1000\n123456\n", 18, 1, "make-line has four fields");
	test_request("chip-state\nawe\n", 19, 1, "chip-state has two fields");

	/* One field more. */
	test_request("enroll-tpm\nawe\n123456\nsame\nx\n", 17, 0, "enroll-tpm with five fields is refused");
	test_request("make-line\nawe\n1000\n123456\nx\n", 18, 0, "make-line with five fields is refused");
	test_request("chip-state\nawe\nx\n", 19, 0, "chip-state with three fields is refused");

	/* One field less. */
	test_request("enroll-tpm\nawe\n123456\n", 17, 0, "enroll-tpm with three fields is refused");
	test_request("make-line\nawe\n1000\n", 18, 0, "make-line with three fields is refused");
	test_request("chip-state\n", 19, 0, "chip-state with one field is refused");
}

/* Parses one request and checks the operation or the refusal. */
static void
test_request(
	const char *text,
	int operation,
	int parsed,
	const char *what)
{
	struct passkey_request request;
	char copy[256];
	int error;

	/* The parser takes the text apart in place. */
	(void)snprintf(copy, sizeof(copy), "%s", text);
	error = passkey_request_parse(copy, strlen(copy), &request);
	if (!parsed) {
		test_check(error == EINVAL, what);
		return;
	}
	test_check(error == 0, what);
	test_check(request.operation == operation, what);
}
