/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The account checks of the sshd built for
 * tests/remote-sftp-connect-host-test.sh, which runs without root: the only
 * account is the one the test runs as, with a password of the test's own and
 * a home and a shell inside the test's directory.  sshd-login.c is built
 * with its two functions renamed, and sshd-session.c with getpwnam_r renamed,
 * so that these are used.
 */

#include <errno.h>
#include <pwd.h>
#include <string.h>
#include <sys/types.h>
#include <unistd.h>

#include "sshd.h"

#ifndef RF_TEST_HOME
#error "RF_TEST_HOME is the home the sessions of the test start in"
#endif

/* The password the test signs in with; the same text is in the test. */
#define RF_TEST_PASSWORD	"rf-test-password-7Qx"

int rf_test_getpwnam_r(const char *name, struct passwd *account, char *buffer, size_t size, struct passwd **found);

/*
 * Lets only the account the test runs as log in.
 */
int
sshd_account_allowed(
	const struct sshd_config *config,
	const char *user,
	int method,
	struct passwd *account,
	char *buffer,
	size_t size)
{
	struct passwd *found;
	int status;
	int differs;

	/* Every method is allowed for the one account. */
	(void)config;
	(void)method;
	found = NULL;
	status = getpwuid_r(getuid(), account, buffer, size, &found);
	if (status != 0 || found == NULL)
		return ENOENT;
	differs = strcmp(user, account->pw_name);
	if (differs != 0)
		return ENOENT;
	account->pw_dir = RF_TEST_HOME;
	account->pw_shell = "/bin/sh";
	return 0;
}

/*
 * Checks the test's password and wipes the one given.
 */
int
sshd_password_ok(
	const struct sshd_config *config,
	const char *user,
	char *password)
{
	int differs;

	/* The account was checked before. */
	(void)config;
	(void)user;
	differs = strcmp(password, RF_TEST_PASSWORD);
	memset(password, 0, strlen(password));
	if (differs != 0)
		return EACCES;
	return 0;
}

/*
 * The session process's look up, with the test's home and shell.
 */
int
rf_test_getpwnam_r(
	const char *name,
	struct passwd *account,
	char *buffer,
	size_t size,
	struct passwd **found)
{
	int status;

	status = getpwnam_r(name, account, buffer, size, found);
	if (status == 0 && *found != NULL) {
		account->pw_dir = RF_TEST_HOME;
		account->pw_shell = "/bin/sh";
	}
	return status;
}
