/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * passkey-tpm's pure parts (tpm.h): the value made from a PIN, the account's
 * line, the helper's records, the reasons' words and the clock.  Nothing here
 * touches a file or a device, so the host test runs it alone.
 *
 * The helper's records are not implemented yet.
 */

#include "tpm.h"

#include "userland/base/passkey-fido2/fido2.h"
#include "userland/base/passkey/passkey.h"

#include <errno.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

/* Room for the base64url of the parent's digest, of the public part and of the private part, each with its NUL. */
#define WIRE_PARENT_TEXT	48U
#define WIRE_PUBLIC_TEXT	176U
#define WIRE_PRIVATE_TEXT	688U

/* The place of the field behind the last one of a line of kind tpm, counted from 0. */
#define WIRE_LINE_FIELDS	9U

/* What the value made from a PIN starts with; its NUL is hashed too. */
static const char wire_secret_label[] = "zedBSD passkey-tpm 1";

/* The words of the reasons, at their numbers (tpm.h); the table is never changed. */
static const char *const wire_reason_words[TPM_REASON_MAX + 1] = {
	"internal",
	"bad-secret",
	"internal",
	"chip-gone",
	"chip-changed",
	"chip-locked",
	"chip-owned",
	"chip-unfit",
	"chip-none",
	"changed-meanwhile",
	"device",
	"busy",
	"device"
};

static int wire_line_word(const char *text, unsigned index, const char *word);
static int wire_line_uid(const char *text, uid_t *uid);
static int wire_line_parent(const char *text, uint8_t *parent);
static int wire_line_public(const char *text, struct tpm2_public *public_part);
static int wire_line_private(const char *text, struct tpm2_private *private_part);
static int wire_line_date(const char *text, char *date, size_t capacity);

/*
 * Makes the value that opens the key from the account and the PIN.
 */
int
tpm_secret_make(
	uid_t uid,
	const char *pin,
	uint8_t *secret)
{
	struct pk_crypto_part parts[3];
	uint8_t identity[4];
	uint8_t digest[PK_SHA256_SIZE];
	uint32_t number;
	int error;

	/* The user ID as 4 bytes, big endian. */
	number = (uint32_t)uid;
	identity[0] = (uint8_t)(number >> 24);
	identity[1] = (uint8_t)(number >> 16);
	identity[2] = (uint8_t)(number >> 8);
	identity[3] = (uint8_t)number;

	/* The label with its NUL, the user ID, and the PIN's characters. */
	parts[0].data = (const uint8_t *)wire_secret_label;
	parts[0].size = sizeof(wire_secret_label);
	parts[1].data = identity;
	parts[1].size = sizeof(identity);
	parts[2].data = (const uint8_t *)pin;
	parts[2].size = strlen(pin);
	error = pk_crypto_sha256(parts, 3U, digest);
	if (error != 0) {
		pk_crypto_wipe(digest, sizeof(digest));
		return error;
	}

	/* The last byte is never zero, which the chip would drop. */
	digest[PK_SHA256_SIZE - 1U] |= 0x01U;
	memcpy(secret, digest, TPM_SECRET_SIZE);
	pk_crypto_wipe(digest, sizeof(digest));

	/* Succeeded: the value is in the caller's buffer. */
	return 0;
}

/*
 * Writes an account's line.
 */
int
tpm_line_write(
	const char *name,
	const struct tpm_line *line,
	char *text,
	size_t capacity)
{
	char parent_text[WIRE_PARENT_TEXT];
	char public_text[WIRE_PUBLIC_TEXT];
	char private_text[WIRE_PRIVATE_TEXT];
	const char *found;
	int written;
	int error;

	/* A line that fails leaves an empty text behind. */
	if (capacity == 0U)
		return ENOSPC;
	text[0] = '\0';

	/* Neither the name nor the date may split a field or the line. */
	found = strpbrk(name, ":\n");
	if (found != NULL)
		return EINVAL;
	found = strpbrk(line->date, ":\n");
	if (found != NULL)
		return EINVAL;

	/* A line has a date. */
	if (line->date[0] == '\0')
		return EINVAL;

	/* The parent's digest, the public part and the private part in base64url. */
	error = fido2_base64_encode(line->parent, sizeof(line->parent), parent_text, sizeof(parent_text));
	if (error != 0)
		return error;
	error = fido2_base64_encode(line->public_part.bytes, line->public_part.size, public_text, sizeof(public_text));
	if (error != 0)
		return error;
	error = fido2_base64_encode(line->private_part.bytes, line->private_part.size, private_text, sizeof(private_text));
	if (error != 0)
		return error;

	/* The fields in their order: the kind, the version and the way to the parent are fixed. */
	written = snprintf(text, capacity, "%s:%u:tpm:1:o:%s:%s:%s:%s", name, (unsigned)line->uid, parent_text, public_text,
	    private_text, line->date);
	if (written < 0 || (size_t)written >= capacity) {
		text[0] = '\0';
		return ENOSPC;
	}

	/* Succeeded: the line. */
	return 0;
}

/*
 * Takes an account's line apart.
 */
int
tpm_line_read(
	const char *text,
	struct tpm_line *line)
{
	struct tpm_line read;
	char field[PASSKEY_FIELD_MAX];
	int error;

	/* A line has no tenth field. */
	error = passkey_record_field(text, WIRE_LINE_FIELDS, field, sizeof(field));
	if (error != ENOENT)
		return EINVAL;

	/* The kind, the version of the templates and the way to the parent. */
	error = wire_line_word(text, 2U, "tpm");
	if (error != 0)
		return error;
	error = wire_line_word(text, 3U, "1");
	if (error != 0)
		return error;
	error = wire_line_word(text, 4U, "o");
	if (error != 0)
		return error;

	/* The fields of the kind, into a copy that the caller's struct gets only when all of them are right. */
	memset(&read, 0, sizeof(read));
	error = wire_line_uid(text, &read.uid);
	if (error != 0)
		return error;
	error = wire_line_parent(text, read.parent);
	if (error != 0)
		return error;
	error = wire_line_public(text, &read.public_part);
	if (error != 0)
		return error;
	error = wire_line_private(text, &read.private_part);
	if (error != 0)
		return error;
	error = wire_line_date(text, read.date, sizeof(read.date));
	if (error != 0)
		return error;

	/* Succeeded: the line's values. */
	*line = read;
	return 0;
}

/*
 * Makes the bytes of a record.
 */
int
tpm_record_write(
	const struct tpm_record *record,
	uint8_t *bytes)
{
	(void)record;
	(void)bytes;

	/* Not implemented yet. */
	return ENOSYS;
}

/*
 * Takes the bytes of a record apart.
 */
int
tpm_record_read(
	const uint8_t *bytes,
	struct tpm_record *record)
{
	(void)bytes;
	(void)record;

	/* Not implemented yet. */
	return ENOSYS;
}

/*
 * Gives a reason's word.
 */
const char *
tpm_reason_word(
	int reason)
{
	/* A number that is no reason is an internal error. */
	if (reason < 0 || reason > TPM_REASON_MAX)
		return "internal";

	/* The word of the number. */
	return wire_reason_words[reason];
}

/*
 * Gives CLOCK_MONOTONIC in milliseconds.
 */
uint64_t
tpm_now_ms(
	void)
{
	struct timespec now;
	uint64_t milliseconds;

	/* The clock that never goes back. */
	memset(&now, 0, sizeof(now));
	(void)clock_gettime(CLOCK_MONOTONIC, &now);
	milliseconds = (uint64_t)now.tv_sec * 1000U + (uint64_t)now.tv_nsec / 1000000U;

	/* The time in milliseconds. */
	return milliseconds;
}

/* Checks that a line's field is exactly one word. */
static int
wire_line_word(
	const char *text,
	unsigned index,
	const char *word)
{
	char field[PASSKEY_FIELD_MAX];
	int same;
	int error;

	/* The field. */
	error = passkey_record_field(text, index, field, sizeof(field));
	if (error != 0)
		return EINVAL;

	/* Another word is another kind, version or way. */
	same = strcmp(field, word);
	if (same != 0)
		return EINVAL;

	/* Succeeded: the word. */
	return 0;
}

/* Reads a line's user ID: digits only, and a number of 32 bits. */
static int
wire_line_uid(
	const char *text,
	uid_t *uid)
{
	char field[PASSKEY_FIELD_MAX];
	uint64_t number;
	size_t index;
	int error;

	/* The field, which has a digit at least. */
	error = passkey_record_field(text, 1U, field, sizeof(field));
	if (error != 0)
		return EINVAL;
	if (field[0] == '\0')
		return EINVAL;

	/* One digit at a time, so that a number too large is seen before it wraps. */
	number = 0U;
	for (index = 0U; field[index] != '\0'; index++) {
		if (field[index] < '0' || field[index] > '9')
			return EINVAL;
		number = number * 10U + (uint64_t)(field[index] - '0');
		if (number > 0xffffffffU)
			return EINVAL;
	}

	/* Succeeded: the user ID. */
	*uid = (uid_t)number;
	return 0;
}

/* Reads a line's parent digest, which is exactly as long as a SHA-256. */
static int
wire_line_parent(
	const char *text,
	uint8_t *parent)
{
	char field[PASSKEY_FIELD_MAX];
	size_t size;
	int error;

	/* The field, and its bytes. */
	error = passkey_record_field(text, 5U, field, sizeof(field));
	if (error != 0)
		return EINVAL;
	error = fido2_base64_decode(field, parent, TPM_PARENT_SIZE, &size);
	if (error != 0)
		return EINVAL;

	/* Fewer bytes are no digest. */
	if (size != TPM_PARENT_SIZE)
		return EINVAL;

	/* Succeeded: the digest. */
	return 0;
}

/* Reads a line's public part, which must be a signing key of the template. */
static int
wire_line_public(
	const char *text,
	struct tpm2_public *public_part)
{
	char field[PASSKEY_FIELD_MAX];
	uint8_t bytes[TPM2_PUBLIC_MAX];
	size_t size;
	int error;

	/* The field, and its bytes. */
	error = passkey_record_field(text, 6U, field, sizeof(field));
	if (error != 0)
		return EINVAL;
	error = fido2_base64_decode(field, bytes, sizeof(bytes), &size);
	if (error != 0)
		return EINVAL;

	/* The library checks the template and the point, and computes the name. */
	error = tpm2_public_read(bytes, size, TPM2_TEMPLATE_KEY, public_part);
	if (error != 0)
		return EINVAL;

	/* Succeeded: the public part. */
	return 0;
}

/* Reads a line's private part, whose first two bytes give the length of the rest. */
static int
wire_line_private(
	const char *text,
	struct tpm2_private *private_part)
{
	char field[PASSKEY_FIELD_MAX];
	size_t size;
	size_t inside;
	int error;

	/* The field, and its bytes. */
	error = passkey_record_field(text, 7U, field, sizeof(field));
	if (error != 0)
		return EINVAL;
	error = fido2_base64_decode(field, private_part->bytes, sizeof(private_part->bytes), &size);
	if (error != 0)
		return EINVAL;

	/* The length alone is no private part. */
	if (size < 3U)
		return EINVAL;

	/* The length it says, big endian, is the length of the rest. */
	inside = (size_t)private_part->bytes[0] << 8 | (size_t)private_part->bytes[1];
	if (inside + 2U != size)
		return EINVAL;

	/* Succeeded: the private part. */
	private_part->size = size;
	return 0;
}

/* Reads a line's date, which is not empty and fits. */
static int
wire_line_date(
	const char *text,
	char *date,
	size_t capacity)
{
	int error;

	/* The field, which must fit with its NUL. */
	error = passkey_record_field(text, 8U, date, capacity);
	if (error != 0)
		return EINVAL;

	/* A line has a date. */
	if (date[0] == '\0')
		return EINVAL;

	/* Succeeded: the date. */
	return 0;
}
