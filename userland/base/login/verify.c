/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The password check that login, su, sudo, sshd and others share.
 *
 * An account logs in when passwd and shadow both know it, its shadow entry
 * is not locked ("!" or "*" at the front), its expiry day has not come, and
 * the password matches: an empty shadow password takes only an empty
 * password, any other takes the password whose crypt() is the stored hash.
 * The password is overwritten before the check returns, whatever it answers.
 */

#include "verify.h"

#include <crypt.h>
#include <shadow.h>
#include <string.h>
#include <strings.h>
#include <syslog.h>
#include <time.h>

static int verify_hash(const char *stored, char *password);

/*
 * Checks a user's password against the shadow file.
 *
 * Returns 0 and fills account (its strings in buffer) when the account may
 * log in with the password, -1 when it may not.  The password is erased in
 * either case.
 */
int
login_verify(
	const char *name,
	char *password,
	struct passwd *account,
	char *buffer,
	size_t size)
{
	struct passwd *found;
	struct spwd shadow;
	struct spwd *shadow_found;
	char shadow_buffer[LOGIN_VERIFY_BUFFER];
	int error;
	int expired;
	int matched;

	/* Looks the account up in passwd. */
	found = NULL;
	error = getpwnam_r(name, account, buffer, size, &found);
	if (error != 0 || found == NULL) {
		explicit_bzero(password, strlen(password));
		return -1;
	}

	/* Looks its password up in shadow. */
	shadow_found = NULL;
	error = getspnam_r(name, &shadow, shadow_buffer, sizeof(shadow_buffer), &shadow_found);
	if (error != 0 || shadow_found == NULL) {
		explicit_bzero(password, strlen(password));
		return -1;
	}

	/* Compares the password with the stored one, which erases it; an expired account's too. */
	expired = login_expired(&shadow);
	matched = verify_hash(shadow.sp_pwdp, password);
	explicit_bzero(shadow_buffer, sizeof(shadow_buffer));

	/* An expired account takes no password; only the log says why. */
	if (expired) {
		syslog(LOG_AUTH | LOG_NOTICE, "refused: the account %s has expired", name);
		return -1;
	}

	/* A wrong password, or a locked account. */
	if (!matched)
		return -1;

	/* Succeeded: the account may log in. */
	return 0;
}

/*
 * Tells whether an account's expiry day has come.
 *
 * The account is refused from that day (days since 1970, UTC) on; an empty
 * field (read as -1), 0 or a negative number is no expiry.
 */
int
login_expired(
	const struct spwd *shadow)
{
	long today;

	/* Compares the day, when there is one, with today. */
	today = (long)(time(NULL) / 86400);
	if (shadow->sp_expire > 0 && today >= shadow->sp_expire)
		return 1;

	/* No expiry, or the day is still ahead. */
	return 0;
}

/* Compares a password with a stored shadow hash and erases the password. */
static int
verify_hash(
	const char *stored,
	char *password)
{
	char *hash;
	int empty;
	int equal;

	/* A locked account ("!" or "*" in front of its hash) takes no password. */
	if (stored[0] == '!' || stored[0] == '*') {
		explicit_bzero(password, strlen(password));
		return 0;
	}

	/* An empty stored password takes only an empty password; erased like any other. */
	if (stored[0] == '\0') {
		empty = 0;
		if (password[0] == '\0')
			empty = 1;
		explicit_bzero(password, strlen(password));
		return empty;
	}

	/* Hashes the password with the stored salt, then erases it. */
	hash = crypt(password, stored);
	explicit_bzero(password, strlen(password));
	if (hash == NULL)
		return 0;

	/* The password matches when its hash is the stored one; crypt()'s buffer is cleared before returning. */
	equal = strcmp(hash, stored);
	explicit_bzero(hash, strlen(hash));
	if (equal != 0)
		return 0;

	/* Succeeded: the password is the account's. */
	return 1;
}
