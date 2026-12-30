/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * passkey-tpm's pure parts (tpm.h): the value made from a PIN, the account's
 * line, the helper's records and the reasons' words.  Nothing here touches a
 * file or a device, so the host test runs it alone.
 *
 * Not implemented yet.
 */

#include "tpm.h"

#include <errno.h>
#include <stddef.h>

/*
 * Makes the value that opens the key from the account and the PIN.
 */
int
tpm_secret_make(
	uid_t uid,
	const char *pin,
	uint8_t *secret)
{
	(void)uid;
	(void)pin;
	(void)secret;

	/* Not implemented yet. */
	return ENOSYS;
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
	(void)name;
	(void)line;
	(void)text;
	(void)capacity;

	/* Not implemented yet. */
	return ENOSYS;
}

/*
 * Takes an account's line apart.
 */
int
tpm_line_read(
	const char *text,
	struct tpm_line *line)
{
	(void)text;
	(void)line;

	/* Not implemented yet. */
	return ENOSYS;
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
	(void)reason;

	/* Not implemented yet. */
	return "internal";
}
