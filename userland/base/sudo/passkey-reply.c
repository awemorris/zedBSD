/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What sudo reads of /usr/sbin/passkey's answer, on its arguments alone:
 *
 *   status touch          zero or more: the key waits for a touch
 *   ok uid=N ...          or
 *   fail REASON           the last line, and nothing after it
 *
 * Any other line, anything after the last one, an end without one and an
 * answer longer than SUDO_PASSKEY_ANSWER_MAX bytes are no answer.
 */

#include "userland/base/passkey/passkey.h"
#include "userland/base/sudo/sudo.h"

#include <stdio.h>
#include <string.h>

/* The words that begin the lines, and the line of a touch. */
#define REPLY_TOUCH		"status touch"
#define REPLY_OK		"ok "
#define REPLY_FAIL		"fail "

/* The largest count of keys and methods read, far above any passkey writes. */
#define REPLY_NUMBER_MOST	1000000UL

static int reply_field(const char *line, const char *name, const char **value, size_t *length);
static int reply_number(const char *value, size_t length, unsigned long *number);

/*
 * Reads what passkey wrote so far.
 */
int
passkey_reply_read(
	const char *text,
	size_t length,
	int ended,
	int *touch,
	char *line,
	size_t size)
{
	const char *end;
	const char *nul;
	size_t position;
	size_t next;
	size_t count;
	int ok_differs;
	int fail_differs;
	int touch_differs;

	/* Nothing seen yet. */
	*touch = 0;
	if (length > SUDO_PASSKEY_ANSWER_MAX)
		return PASSKEY_ANSWER_BAD;

	/* Each whole line. */
	position = 0U;
	while (position < length) {
		end = memchr(text + position, '\n', length - position);
		if (end == NULL)
			break;

		/* The line without its newline. */
		count = (size_t)(end - (text + position));
		next = position + count + 1U;

		/* A NUL is never passkey's. */
		nul = memchr(text + position, '\0', count);
		if (nul != NULL)
			return PASSKEY_ANSWER_BAD;

		/* A touch waited for. */
		touch_differs = 1;
		if (count == sizeof(REPLY_TOUCH) - 1U)
			touch_differs = memcmp(text + position, REPLY_TOUCH, count);

		/* A touch asked for; the answer goes on. */
		if (touch_differs == 0) {
			*touch = 1;
			position = next;
			continue;
		}

		/* The last line: "ok ..." or "fail ...". */
		ok_differs = 1;
		if (count >= sizeof(REPLY_OK) - 1U)
			ok_differs = memcmp(text + position, REPLY_OK, sizeof(REPLY_OK) - 1U);

		/* Whether it says it failed. */
		fail_differs = 1;
		if (count >= sizeof(REPLY_FAIL) - 1U)
			fail_differs = memcmp(text + position, REPLY_FAIL, sizeof(REPLY_FAIL) - 1U);

		/* Any other line is not passkey's. */
		if (ok_differs != 0 && fail_differs != 0)
			return PASSKEY_ANSWER_BAD;

		/* Nothing may follow it, and it is whole only when passkey is done writing. */
		if (next != length)
			return PASSKEY_ANSWER_BAD;

		/* A line that may still grow is not the answer yet. */
		if (!ended)
			return PASSKEY_ANSWER_MORE;

		/* A line too long for the room is not an answer. */
		if (count + 1U > size)
			return PASSKEY_ANSWER_BAD;

		/* The line is given whole. */
		memcpy(line, text + position, count);
		line[count] = '\0';
		if (ok_differs == 0)
			return PASSKEY_ANSWER_OK;

		/* A failure with its reason. */
		return PASSKEY_ANSWER_FAIL;
	}

	/* An end without a last line is no answer. */
	if (ended)
		return PASSKEY_ANSWER_BAD;

	/* Succeeded: more is to come. */
	return PASSKEY_ANSWER_MORE;
}

/*
 * Tells whether an "ok" line says the caller was signed in.
 */
int
passkey_reply_signed(
	const char *line,
	uid_t uid)
{
	char expected[32];
	int differs;

	/* The caller's own user ID, and nothing more. */
	(void)snprintf(expected, sizeof(expected), "ok uid=%u", (unsigned)uid);
	differs = strcmp(line, expected);
	if (differs != 0)
		return 0;

	/* Succeeded: the caller was signed in. */
	return 1;
}

/*
 * Reads the answer of "enrolled": tells whether the caller has a security key
 * to sign in with, and whether the account asks for the key's PIN.
 */
int
passkey_reply_enrolled(
	const char *line,
	uid_t uid,
	int *key_pin)
{
	const char *value;
	char expected[32];
	unsigned long keys;
	unsigned long methods;
	unsigned long pin;
	size_t prefix;
	size_t length;
	int differs;
	int found;
	int good;

	/* About the caller. */
	(void)snprintf(expected, sizeof(expected), "ok uid=%u ", (unsigned)uid);
	prefix = strlen(expected);
	differs = strncmp(line, expected, prefix);
	if (differs != 0)
		return 0;

	/* At least one key. */
	found = reply_field(line, "fido2=", &value, &length);
	if (!found)
		return 0;

	/* At least one key. */
	good = reply_number(value, length, &keys);
	if (!good || keys == 0UL)
		return 0;

	/* The security key among the account's sign-in methods. */
	found = reply_field(line, "methods=", &value, &length);
	if (!found)
		return 0;

	/* The methods are a number. */
	good = reply_number(value, length, &methods);
	if (!good || (methods & PASSKEY_METHOD_FIDO2) == 0UL)
		return 0;

	/* Whether the key's PIN is asked, 0 or 1 and nothing else. */
	found = reply_field(line, "key-pin=", &value, &length);
	if (!found)
		return 0;

	/* The choice is 0 or 1. */
	good = reply_number(value, length, &pin);
	if (!good || length != 1U || pin > 1UL)
		return 0;

	/* The account's choice. */
	*key_pin = (int)pin;

	/* Succeeded: a key to sign in with. */
	return 1;
}

/*
 * Reads the answer of "enrolled": tells whether the caller has a PIN that the
 * sign-in methods take.
 */
int
passkey_reply_pin(
	const char *line,
	uid_t uid)
{
	const char *value;
	char expected[32];
	unsigned long methods;
	size_t prefix;
	size_t length;
	int differs;
	int found;
	int good;

	/* About the caller. */
	(void)snprintf(expected, sizeof(expected), "ok uid=%u ", (unsigned)uid);
	prefix = strlen(expected);
	differs = strncmp(line, expected, prefix);
	if (differs != 0)
		return 0;

	/* The account's PIN, set: "1", or "3" for a Secure PIN, and nothing else. */
	found = reply_field(line, "pin=", &value, &length);
	if (!found || length != 1U)
		return 0;
	if (value[0] != '1' && value[0] != '3')
		return 0;

	/* The PIN among the account's sign-in methods. */
	found = reply_field(line, "methods=", &value, &length);
	if (!found)
		return 0;
	good = reply_number(value, length, &methods);
	if (!good || (methods & PASSKEY_METHOD_PIN) == 0UL)
		return 0;

	/* Succeeded: a PIN to sign in with. */
	return 1;
}

/*
 * Gives the word of a "fail" line.
 */
int
passkey_reply_word(
	const char *line,
	char *word,
	size_t size)
{
	const char *start;
	size_t length;

	/* What follows "fail ". */
	start = line + sizeof(REPLY_FAIL) - 1U;
	length = strlen(start);
	if (length == 0U || length + 1U > size) {
		if (size != 0U)
			word[0] = '\0';

		/* No word to give. */
		return 0;
	}

	/* Its own text. */
	memcpy(word, start, length + 1U);

	/* Succeeded: the word. */
	return 1;
}

/*
 * Gives what sudo says of passkey's reason.
 */
const char *
passkey_reply_reason(
	const char *word)
{
	static const struct {
		const char *word;
		const char *reason;
	} reasons[] = {
		{ "bad-key-pin", "the PIN of the security key was wrong" },
		{ "key-locked", "the security key is locked, or must be plugged in again" },
		{ "key-replug", "the security key is locked, or must be plugged in again" },
		{ "no-key", "no registered security key was touched" },
		{ "many-keys", "no registered security key was touched" },
		{ "timeout", "no registered security key was touched" }
	};
	size_t index;
	int differs;

	/* The words with a sentence of their own. */
	for (index = 0U; index < sizeof(reasons) / sizeof(reasons[0]); index++) {
		differs = strcmp(word, reasons[index].word);
		if (differs == 0)
			return reasons[index].reason;
	}

	/* Succeeded: any other word, one unknown too. */
	return "the security key could not be used";
}

/*
 * Finds the value of the first field NAME= (name ends in "=") after a space.
 * Returns 1 with the value and its length, or 0.
 */
static int
reply_field(
	const char *line,
	const char *name,
	const char **value,
	size_t *length)
{
	const char *cursor;
	const char *space;
	size_t name_length;
	int differs;

	/* Each field starts after a space. */
	name_length = strlen(name);
	cursor = strchr(line, ' ');
	while (cursor != NULL) {
		cursor++;
		differs = strncmp(cursor, name, name_length);
		if (differs == 0) {
			*value = cursor + name_length;
			space = strchr(*value, ' ');
			if (space == NULL)
				*length = strlen(*value);
			else
				*length = (size_t)(space - *value);

			/* Succeeded: the value and its length. */
			return 1;
		}

		/* The next field. */
		cursor = strchr(cursor, ' ');
	}

	/* Not there. */
	return 0;
}

/* Reads a number in decimal digits alone.  Returns 1, or 0 when it is not one or is larger than any passkey writes. */
static int
reply_number(
	const char *value,
	size_t length,
	unsigned long *number)
{
	unsigned long total;
	size_t index;

	/* At least one digit. */
	if (length == 0U)
		return 0;

	/* Each digit. */
	total = 0UL;
	for (index = 0U; index < length; index++) {
		if (value[index] < '0' || value[index] > '9')
			return 0;

		/* A digit joins the number. */
		total = total * 10UL + (unsigned long)(value[index] - '0');
		if (total > REPLY_NUMBER_MOST)
			return 0;
	}

	/* Succeeded: the number. */
	*number = total;
	return 1;
}
