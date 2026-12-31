/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Who sudo's caller is: what the caller's shadow line says, and the caller's
 * own password.
 *
 * The shadow line is read before any way of knowing the caller, so that an
 * account an administrator has locked or let expire is not let through.  Each
 * failed password is written to the log before the pause after it, so that
 * stopping sudo during the pause does not lose the line.
 */

#include "userland/base/common/account.h"
#include "userland/base/login/verify.h"
#include "userland/base/sudo/sudo.h"

#include <errno.h>
#include <pwd.h>
#include <readpassphrase.h>
#include <shadow.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

/* The tries on the terminal, and the pause after a wrong one (seconds). */
#define AUTHENTICATE_TRIES	3
#define AUTHENTICATE_PAUSE	2U

/* The signals that must end the prompt, not sudo, so that the log gets its line. */
static const int authenticate_signals[] = { SIGINT, SIGQUIT, SIGHUP, SIGTERM };

#define AUTHENTICATE_SIGNALS	(sizeof(authenticate_signals) / sizeof(authenticate_signals[0]))

static void authenticate_hold(struct sigaction *saved);
static void authenticate_release(const struct sigaction *saved);
static void authenticate_failed(struct sudo_record *record, const char *reason);

/*
 * Reads what the caller's shadow line says into *state.
 */
int
account_state(
	const char *name,
	int *state)
{
	struct spwd shadow;
	struct spwd *found;
	char buffer[SUDO_ACCOUNT_BUFFER];
	int error;

	/* Refused, until the line says more. */
	*state = ACCOUNT_STATE_REFUSED;
	found = NULL;
	error = getspnam_r(name, &shadow, buffer, sizeof(buffer), &found);
	if (error != 0) {
		explicit_bzero(buffer, sizeof(buffer));
		return error;
	}

	/* What the line, or its absence, says; then the hash is gone. */
	*state = account_state_of(found);
	explicit_bzero(buffer, sizeof(buffer));

	/* Succeeded: the file was read. */
	return 0;
}

/*
 * What one shadow entry says.
 */
int
account_state_of(
	const struct spwd *shadow)
{
	enum account_kind kind;
	int expired;

	/* No line at all. */
	if (shadow == NULL)
		return ACCOUNT_STATE_NO_PASSWORD;

	/* An expired account is refused, locked or not. */
	expired = login_expired(shadow);
	if (expired)
		return ACCOUNT_STATE_REFUSED;

	/* What the password field stands for, *passkey told apart from the locks. */
	kind = account_password_kind(shadow->sp_pwdp, strlen(shadow->sp_pwdp));

	/* A locked password takes nothing. */
	if (kind == ACCOUNT_KIND_LOCKED)
		return ACCOUNT_STATE_NO_PASSWORD;

	/* No password at all: a PIN or a security key alone signs it in. */
	if (kind == ACCOUNT_KIND_PASSKEY)
		return ACCOUNT_STATE_PASSKEY;

	/* Succeeded: a hash, or the empty password, which the account may give. */
	return ACCOUNT_STATE_GOOD;
}

/*
 * Asks for and checks the caller's own password.
 */
int
authenticate(
	const char *name,
	const char *prompt,
	int from_stdin,
	struct sudo_record *record)
{
	char password[ACCOUNT_PASSWORD_MAX + 2U];
	char buffer[LOGIN_VERIFY_BUFFER];
	struct passwd account;
	const char *answer;
	const char *reason;
	int tries;
	int flags;
	int index;
	int empty;
	int failure;
	int error;

	/* Where the password is read from, and how often. */
	tries = AUTHENTICATE_TRIES;
	flags = RPP_ECHO_OFF | RPP_REQUIRE_TTY;
	if (from_stdin) {
		tries = 1;
		flags = RPP_ECHO_OFF | RPP_STDIN;
	}

	/* Each try. */
	for (index = 0; index < tries; index++) {
		/* A signal ends the prompt rather than sudo. */
		answer = authenticate_ask(prompt, password, sizeof(password), flags);
		failure = errno;

		/* Nothing was read: no terminal, or the prompt was given up. */
		if (answer == NULL) {
			explicit_bzero(password, sizeof(password));
			authenticate_failed(record, "no password given");
			if (failure == ENOTTY)
				return ENOTTY;

			/* Any other failure to read refuses. */
			return EACCES;
		}

		/* The check erases the password whatever it answers. */
		empty = 0;
		if (password[0] == '\0')
			empty = 1;

		/* Checked, and both copies of the secret erased. */
		error = login_verify(name, password, &account, buffer, sizeof(buffer));
		explicit_bzero(buffer, sizeof(buffer));
		explicit_bzero(password, sizeof(password));
		if (error == 0)
			return 0;

		/* A wrong one, or an end of the input: the log, a pause, and the next try. */
		reason = "wrong password";
		if (empty)
			reason = "no password given";

		/* The log says which it was. */
		authenticate_failed(record, reason);
		(void)sleep(AUTHENTICATE_PAUSE);
		if (index + 1 < tries)
			fprintf(stderr, "Sorry, try again.\n");
	}

	/* No try matched. */
	return EACCES;
}

/*
 * Reads a secret at a prompt whose signals are held.
 */
char *
authenticate_ask(
	const char *prompt,
	char *buffer,
	size_t size,
	int flags)
{
	struct sigaction saved[AUTHENTICATE_SIGNALS];
	char *answer;
	int failure;

	/* The signals ignored over the read, which still ends at one of them. */
	authenticate_hold(saved);
	answer = readpassphrase(prompt, buffer, size, flags);
	failure = errno;
	authenticate_release(saved);
	errno = failure;

	/* Succeeded: what was read, or why not. */
	return answer;
}

/* Ignores the signals of the prompt, keeping what they did before. */
static void
authenticate_hold(
	struct sigaction *saved)
{
	struct sigaction ignore;
	size_t index;

	/* Ignored: readpassphrase still sees them end its read. */
	memset(&ignore, 0, sizeof(ignore));
	(void)sigemptyset(&ignore.sa_mask);
	ignore.sa_handler = SIG_IGN;
	for (index = 0; index < AUTHENTICATE_SIGNALS; index++)
		(void)sigaction(authenticate_signals[index], &ignore, &saved[index]);
}

/* Puts the signals of the prompt back as they were. */
static void
authenticate_release(
	const struct sigaction *saved)
{
	size_t index;

	/* Each as before. */
	for (index = 0; index < AUTHENTICATE_SIGNALS; index++)
		(void)sigaction(authenticate_signals[index], &saved[index], NULL);
}

/* Writes a refusal for reason to the log. */
static void
authenticate_failed(
	struct sudo_record *record,
	const char *reason)
{
	/* The record stays the caller's; only its reason is this one's. */
	record->refused = reason;
	record_write(record);
	record->refused = NULL;
}
