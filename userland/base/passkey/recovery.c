/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The recovery code of an account without a password (recovery.h): making
 * one, reading one as a person typed it, and the account's line of
 * /etc/passkey, which keeps its hash.  It reads and writes no file, so the
 * host test runs it alone, and a program that writes a new system's
 * /etc/passkey can use it.
 */

#include "recovery.h"
#include "passkey.h"

#include "userland/base/common/account.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

/*
 * The 32 characters of a code: the digits, and the capital letters without
 * I, L, O and U.  The low five bits of a random byte pick one, so each is as
 * likely as every other.
 */
static const char recovery_characters[] = "0123456789ABCDEFGHJKMNPQRSTVWXYZ";

static int recovery_character(char typed, char *character);

/*
 * Makes a new recovery code from the system's random bytes.
 */
int
passkey_recovery_make(
	char *code)
{
	unsigned char random[PASSKEY_RECOVERY_LENGTH];
	size_t index;
	int status;
	int error;

	/* No code until a whole one is made. */
	passkey_wipe(code, PASSKEY_RECOVERY_SIZE);

	/* One random byte for each character. */
	status = getentropy(random, sizeof(random));
	if (status != 0) {
		error = errno;
		passkey_wipe(random, sizeof(random));
		return error;
	}

	/* Each byte's low five bits pick one of the 32 characters. */
	for (index = 0U; index < PASSKEY_RECOVERY_LENGTH; index++)
		code[index] = recovery_characters[random[index] & 0x1fU];

	/* The code ends, and its random bytes are kept nowhere else. */
	code[PASSKEY_RECOVERY_LENGTH] = '\0';
	passkey_wipe(random, sizeof(random));

	/* Succeeded: code holds a new code. */
	return 0;
}

/*
 * Reads a recovery code as a person typed it, into the form that is hashed.
 */
int
passkey_recovery_normalize(
	const char *text,
	char *code)
{
	size_t index;
	size_t count;
	char character;
	int error;

	/* No code until a whole one is read. */
	passkey_wipe(code, PASSKEY_RECOVERY_SIZE);

	/* Each typed character is left out, turned into one of a code's, or refuses the text. */
	count = 0U;
	error = 0;
	for (index = 0U; text[index] != '\0'; index++) {
		/* Spaces and hyphens only group the characters on paper. */
		if (text[index] == ' ' || text[index] == '-')
			continue;

		/* The character of a code it stands for. */
		error = recovery_character(text[index], &character);
		if (error != 0)
			break;

		/* A code has no more than its twenty characters. */
		if (count == PASSKEY_RECOVERY_LENGTH) {
			error = EINVAL;
			break;
		}
		code[count] = character;
		count++;
	}

	/* A code has all of its twenty. */
	if (error == 0 && count != PASSKEY_RECOVERY_LENGTH)
		error = EINVAL;

	/* A refused text leaves nothing of itself behind. */
	if (error != 0) {
		passkey_wipe(code, PASSKEY_RECOVERY_SIZE);
		return error;
	}

	/* Succeeded: the code ends after its twenty characters. */
	code[count] = '\0';
	return 0;
}

/*
 * Makes the line of /etc/passkey that keeps the hash of an account's code.
 */
int
passkey_recovery_line(
	const char *name,
	uid_t uid,
	const char *code,
	char *line,
	size_t size)
{
	char kept[PASSKEY_RECOVERY_SIZE];
	char hash[ACCOUNT_HASH_MAX];
	int length;
	int same;
	int error;

	/* The code as it would be read: a text with anything to leave out or turn is not one. */
	error = passkey_recovery_normalize(code, kept);
	if (error != 0)
		return error;
	same = strcmp(kept, code);
	passkey_wipe(kept, sizeof(kept));
	if (same != 0)
		return EINVAL;

	/* Hashed as a password and a PIN are. */
	error = account_password_hash(code, hash, sizeof(hash));
	if (error != 0) {
		passkey_wipe(hash, sizeof(hash));
		return error;
	}

	/* The account's line, "name:uid:recovery:hash". */
	length = snprintf(line, size, "%s:%u:recovery:%s", name, (unsigned)uid, hash);
	passkey_wipe(hash, sizeof(hash));
	if (length < 0 || (size_t)length >= size) {
		/* A part of a hash is no line. */
		passkey_wipe(line, size);
		return ENAMETOOLONG;
	}

	/* Succeeded: line holds the account's recovery line. */
	return 0;
}

/*
 * Turns one typed character into the character of a code it stands for: a
 * small letter is a large one, O is 0, I and L are 1.  EINVAL for one that
 * stands for none.
 */
static int
recovery_character(
	char typed,
	char *character)
{
	const char *found;
	char letter;

	/* A small letter as its large one, by the range alone, whatever the locale. */
	letter = typed;
	if (letter >= 'a' && letter <= 'z')
		letter = (char)(letter - 'a' + 'A');

	/* The letters a code leaves out because they look like digits are read as those digits. */
	if (letter == 'O')
		letter = '0';
	else if (letter == 'I' || letter == 'L')
		letter = '1';

	/* One of the 32 (the caller never gives the NUL that ends them). */
	found = strchr(recovery_characters, letter);
	if (found == NULL)
		return EINVAL;

	/* Succeeded. */
	*character = letter;
	return 0;
}
