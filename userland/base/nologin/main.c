/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The nologin program: the login shell of an account that must not log in.
 *
 * login, su and sshd start the shell the account names in passwd.  For a
 * system account that shell is /sbin/nologin, which says the account is not
 * available, records the attempt in the system log (LOG_AUTH, which syslogd
 * keeps when it runs and which is dropped quietly when it does not) and
 * exits with status 1 without reading any input.
 */

#include <pwd.h>
#include <string.h>
#include <syslog.h>
#include <unistd.h>

/* The message the person who tried to log in sees. */
#define NOLOGIN_MESSAGE "This account is currently not available.\n"

/* What the log shows when a name or a terminal cannot be learned. */
#define NOLOGIN_UNKNOWN "?"

static const char *nologin_user(void);
static const char *nologin_terminal(void);

/*
 * Refuses the login and exits with status 1.
 */
int
main(
	void)
{
	const char *user;
	const char *terminal;
	ssize_t written;

	/* Learns who tried to log in and where, for the log. */
	user = nologin_user();
	terminal = nologin_terminal();

	/* Records the attempt as an authentication event. */
	openlog("nologin", LOG_PID, LOG_AUTH);
	syslog(LOG_NOTICE, "attempted login by %.64s on %.64s", user, terminal);
	closelog();

	/* Tells the person that the account does not log in; a failed write leaves only the status to say so. */
	written = write(STDERR_FILENO, NOLOGIN_MESSAGE, strlen(NOLOGIN_MESSAGE));
	if (written < 0)
		return 1;

	/* The account is not available, whatever was asked of the shell. */
	return 1;
}

/* Reports the name of the account that started nologin. */
static const char *
nologin_user(
	void)
{
	struct passwd *account;
	const char *name;
	uid_t uid;

	/* The account of the real user id is the one that was logged in to. */
	uid = getuid();
	account = getpwuid(uid);
	if (account != NULL && account->pw_name != NULL)
		return account->pw_name;

	/* Without a passwd entry, the login name of the session is the next best record. */
	name = getlogin();
	if (name == NULL)
		return NOLOGIN_UNKNOWN;

	/* Succeeded: the login name of the session. */
	return name;
}

/* Reports the terminal the login came from. */
static const char *
nologin_terminal(
	void)
{
	const char *name;

	/* A login without a terminal (a command over ssh, a pipe) has none to name. */
	name = ttyname(STDIN_FILENO);
	if (name == NULL)
		return NOLOGIN_UNKNOWN;

	/* Succeeded: the terminal on standard input. */
	return name;
}
