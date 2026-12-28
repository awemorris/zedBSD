/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Puts accounts into the file of the user who runs it, in the directory of an
 * accountd started by the host tests, with the daemon's own functions for the
 * machine key and the users' files.  The accounts and their secrets are made
 * up.
 *
 *   accountd-seed DIRECTORY accounts   three accounts: a Google one for mail
 *                                      and storage, an Apple one for mail, and
 *                                      a Microsoft one for the calendar that
 *                                      has to sign in again
 *   accountd-seed DIRECTORY one        one more account, for mail
 *   accountd-seed DIRECTORY many       accounts up to 16, with the longest
 *                                      addresses and names
 */

#include "userland/desktop/accountd/key.h"
#include "userland/desktop/accountd/records.h"
#include "userland/desktop/accountd/vault.h"

#include <errno.h>
#include <fcntl.h>
#include <pwd.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include <keiland/keiland_online_account.h>

/* Adds one account with the given fields. */
static int
add(
	struct ac_user *user,
	unsigned service,
	unsigned uses,
	unsigned state,
	const char *address,
	const char *name,
	const char *login,
	const char *secret)
{
	struct ac_account *account;
	int error;

	error = ac_account_add(user, &account);
	if (error != 0)
		return error;
	account->service = service;
	account->uses = uses;
	account->state = state;
	account->used = 1234;
	account->created = 1000;
	(void)snprintf(account->subject, sizeof(account->subject), "subject of %s", address);
	(void)snprintf(account->address, sizeof(account->address), "%s", address);
	(void)snprintf(account->name, sizeof(account->name), "%s", name);
	(void)snprintf(account->user, sizeof(account->user), "%s", login);
	(void)snprintf(account->secret, sizeof(account->secret), "%s", secret);
	return 0;
}

/* Fills the user's state as the mode asks. */
static int
fill(
	struct ac_user *user,
	const char *mode)
{
	char address[256];
	char name[129];
	int differs;
	int error;

	differs = strcmp(mode, "accounts");
	if (differs == 0) {
		error = add(user, KL_ONLINE_SERVICE_GOOGLE, KL_ONLINE_USE_MAIL | KL_ONLINE_USE_STORAGE, KL_ONLINE_OK,
			    "gee@example.com", "Gee", "", "refresh-token-google");
		if (error == 0)
			error = add(user, KL_ONLINE_SERVICE_APPLE, KL_ONLINE_USE_MAIL, KL_ONLINE_OK,
				    "ay@example.org", "Ay", "ay", "app-password");
		if (error == 0)
			error = add(user, KL_ONLINE_SERVICE_MICROSOFT_PERSONAL, KL_ONLINE_USE_CALENDAR, KL_ONLINE_SIGN_IN,
				    "em@example.net", "Em", "", "");
		return error;
	}

	differs = strcmp(mode, "one");
	if (differs == 0) {
		(void)snprintf(address, sizeof(address), "more%u@example.com", (unsigned)user->account_count);
		return add(user, KL_ONLINE_SERVICE_MICROSOFT_WORK, KL_ONLINE_USE_MAIL, KL_ONLINE_OK,
			   address, "More", "", "refresh-token-more");
	}

	differs = strcmp(mode, "many");
	if (differs == 0) {
		memset(address, 'a', sizeof(address) - 1U);
		address[sizeof(address) - 1U] = '\0';
		memset(name, 'n', sizeof(name) - 1U);
		name[sizeof(name) - 1U] = '\0';
		error = 0;
		while (error == 0 && user->account_count < AC_ACCOUNTS_MAX)
			error = add(user, KL_ONLINE_SERVICE_GOOGLE, KL_ONLINE_USE_MAIL, KL_ONLINE_OK,
				    address, name, "", "refresh-token-many");
		return error;
	}

	return EINVAL;
}

/* Reads the user's file, changes it and writes it back. */
int
main(
	int argc,
	char **argv)
{
	static struct ac_user user;
	unsigned char key[AC_KEY_SIZE];
	struct passwd *account;
	int base;
	int users;
	int error;

	if (argc != 3)
		return 2;
	account = getpwuid(getuid());
	base = open(argv[1], O_RDONLY | O_DIRECTORY);
	users = openat(base, "users", O_RDONLY | O_DIRECTORY);
	if (account == NULL || base < 0 || users < 0) {
		fprintf(stderr, "accountd-seed: cannot open %s\n", argv[1]);
		return 1;
	}
	error = ac_key_open(base, key);
	if (error == 0)
		error = ac_vault_read(users, key, getuid(), account->pw_name, &user);
	if (error == 0)
		error = fill(&user, argv[2]);
	if (error == 0)
		error = ac_vault_write(users, key, &user, 1);
	ac_user_free(&user);
	if (error != 0) {
		fprintf(stderr, "accountd-seed: %s\n", strerror(error));
		return 1;
	}
	return 0;
}
