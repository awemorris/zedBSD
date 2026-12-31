/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Mail's accounts on the disk: ~/.config/keiland/mailer.conf holds what is
 * not secret, an "account" line starting each account and its "key=value"
 * lines after (name, address, user, imap, smtp, and imap_pin and smtp_pin
 * for the certificates the user trusts though they do not verify); the
 * passwords are secret.c's.  The file holds other lines too (the window's
 * pane widths), which a save of the accounts keeps.  The file is written
 * anew beside the old one and renamed over it.
 */

#include "mailer.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

/* The folder under the home, and the file's names. */
#define ACCOUNT_FOLDER		".config/keiland"
#define ACCOUNT_NAME		"mailer.conf"
#define ACCOUNT_NEW_NAME	"mailer.conf.new"

/* The most bytes of the file that a save reads back; a larger file is left as it is. */
#define ACCOUNT_FILE_MAX	65536U

/*
 * The keys of an account's lines, which a save writes itself and so does
 * not copy from the old file.  It is constant and kept consistent with
 * account_set and the writing in ml_accounts_save_settings.
 */
static const char *const account_keys[] = {
	"name", "address", "user", "imap", "smtp", "imap_pin", "smtp_pin"
};

static int account_read_file(const char *path, char *text, size_t capacity, size_t *length);
static void account_write_kept(FILE *file, const char *text, size_t length, int in_account);
static int account_line_replaced(const char *line, size_t length, int in_account);
static void account_server_text(const struct ml_server *server, char *text, size_t size);
static void account_set(struct ml_account_config *account, const char *key, const char *value);

/*
 * Gives the folder of the desktop's settings in the home (made when it is
 * not there).  Returns 0, or ENOENT without a home.
 */
int
ml_config_folder(
	char *folder,
	size_t size)
{
	const char *home;

	/* The home. */
	home = getenv("HOME");
	if (home == NULL || home[0] == '\0')
		return ENOENT;

	/* Its .config and the desktop's folder in it (they may be there already). */
	(void)snprintf(folder, size, "%s/.config", home);
	(void)mkdir(folder, 0700);
	(void)snprintf(folder, size, "%s/%s", home, ACCOUNT_FOLDER);
	(void)mkdir(folder, 0700);

	/* Succeeded: the folder's path. */
	return 0;
}

/*
 * Reads the accounts and their passwords.  Returns 0 (none when the file
 * is not there) or an errno value of the file.
 */
int
ml_accounts_load(
	const char *folder,
	struct ml_account_config *accounts,
	size_t capacity,
	size_t *count)
{
	char path[ML_PATH_MAX];
	char line[ML_TEXT_MAX * 2U];
	char *equals;
	char *end;
	FILE *file;
	int same;
	int error;

	/* A plain-text password file a stopped removal left goes first. */
	ml_secret_tidy(folder);

	/* The file; none is no account. */
	*count = 0;
	(void)snprintf(path, sizeof(path), "%s/%s", folder, ACCOUNT_NAME);
	file = fopen(path, "r");
	if (file == NULL) {
		error = errno;
		if (error == ENOENT)
			return 0;
		return error;
	}

	/* Each line. */
	for (;;) {
		end = fgets(line, (int)sizeof(line), file);
		if (end == NULL)
			break;

		/* Without its line end. */
		end = strchr(line, '\n');
		if (end != NULL)
			*end = '\0';

		/* "account" starts the next account. */
		same = strcmp(line, "account");
		if (same == 0) {
			if (*count == capacity)
				break;
			memset(&accounts[*count], 0, sizeof(accounts[*count]));
			(*count)++;
			continue;
		}

		/* A key and its value, of the account being read. */
		equals = strchr(line, '=');
		if (equals == NULL || *count == 0U)
			continue;
		*equals = '\0';
		account_set(&accounts[*count - 1U], line, equals + 1);
	}

	/* The file is read. */
	fclose(file);

	/* Loads each account's password and marks accounts whose password could not be read. */
	error = ml_accounts_passwords(folder, accounts, *count);
	if (error != 0)
		return error;

	/* Succeeded: the accounts and their passwords are read. */
	return 0;
}

/*
 * Loads the saved password for each account.
 *
 * Accounts whose password loads or is absent (ENOENT) have password_unread
 * cleared.  Any other error marks password_unread and empties the password;
 * after the first ETIMEDOUT or EIO the remaining accounts are marked without
 * querying further.  Returns 0 when no account is marked, or the last error.
 */
int
ml_accounts_passwords(
	const char *folder,
	struct ml_account_config *accounts,
	size_t count)
{
	size_t index;
	int error;
	int last_error;
	int stopped_error;

	/* Loads each account's password until a transport or timeout failure stops further queries. */
	last_error = 0;
	stopped_error = 0;
	for (index = 0; index < count; index++) {
		explicit_bzero(accounts[index].password, sizeof(accounts[index].password));
		if (stopped_error != 0) {
			/* Marks the remaining accounts unreadable without waiting on a broken store. */
			accounts[index].password_unread = 1;
			last_error = stopped_error;
			continue;
		}

		error = ml_secret_load(folder, accounts[index].address, accounts[index].password, sizeof(accounts[index].password));
		if (error == 0 || error == ENOENT) {
			/* Clears the unreadable mark once the password is read or confirmed absent. */
			accounts[index].password_unread = 0;
			continue;
		}

		/* Keeps the password empty and marks the account so saves will not erase the secret. */
		explicit_bzero(accounts[index].password, sizeof(accounts[index].password));
		accounts[index].password_unread = 1;
		last_error = error;

		/* Stops querying further accounts once the daemon times out or hits I/O failure. */
		if (error == ETIMEDOUT || error == EIO)
			stopped_error = error;
	}

	/* Reports the last error when at least one account could not read its password. */
	if (last_error != 0)
		return last_error;

	/* Succeeded: every account's password was read or confirmed absent. */
	return 0;
}

/*
 * Writes the accounts and then their passwords; the passwords are left alone
 * when the settings cannot be written.  Returns 0 or the errno value of
 * whichever failed.
 */
int
ml_accounts_save(
	const char *folder,
	const struct ml_account_config *accounts,
	size_t count)
{
	int error;

	/* What is not secret first. */
	error = ml_accounts_save_settings(folder, accounts, count);
	if (error != 0)
		return error;

	/* Then each password. */
	error = ml_accounts_save_passwords(folder, accounts, count);
	if (error != 0)
		return error;

	/* Succeeded: the accounts are kept. */
	return 0;
}

/*
 * Writes the accounts to the settings file, keeping the file's lines that are
 * not an account's.  Returns 0 or an errno value of the files; a file that
 * cannot be read whole is left as it is.
 */
int
ml_accounts_save_settings(
	const char *folder,
	const struct ml_account_config *accounts,
	size_t count)
{
	char path[ML_PATH_MAX];
	char fresh[ML_PATH_MAX];
	char imap[ML_TEXT_MAX + 16U];
	char smtp[ML_TEXT_MAX + 16U];
	char *before;
	FILE *file;
	size_t before_length;
	size_t index;
	int failed;
	int status;
	int error;

	/* The names of the file and of the new one. */
	(void)snprintf(path, sizeof(path), "%s/%s", folder, ACCOUNT_NAME);
	(void)snprintf(fresh, sizeof(fresh), "%s/%s", folder, ACCOUNT_NEW_NAME);

	/* Allocates room for the file as it is. */
	before = malloc(ACCOUNT_FILE_MAX);
	if (before == NULL)
		return ENOMEM;

	/* Reads the file as it is; one that cannot be read is not replaced. */
	error = account_read_file(path, before, ACCOUNT_FILE_MAX, &before_length);
	if (error != 0)
		goto release;

	/* Opens the new file. */
	file = fopen(fresh, "w");
	if (file == NULL) {
		error = errno;
		goto release;
	}

	/* Keeps the lines before the first account first, where they belong to no account. */
	account_write_kept(file, before, before_length, 0);

	/* Each account, what is not secret. */
	for (index = 0; index < count; index++) {
		account_server_text(&accounts[index].imap, imap, sizeof(imap));
		account_server_text(&accounts[index].smtp, smtp, sizeof(smtp));
		(void)fprintf(file, "account\nname=%s\naddress=%s\nuser=%s\nimap=%s\nsmtp=%s\n",
		    accounts[index].name, accounts[index].address, accounts[index].user, imap, smtp);

		/* The certificates the user trusts. */
		if (accounts[index].imap.pin[0] != '\0')
			(void)fprintf(file, "imap_pin=%s\n", accounts[index].imap.pin);
		if (accounts[index].smtp.pin[0] != '\0')
			(void)fprintf(file, "smtp_pin=%s\n", accounts[index].smtp.pin);
	}

	/* Keeps the other lines that stood among the accounts after them. */
	account_write_kept(file, before, before_length, 1);

	/* Writes the new file out; a write that failed leaves the old file. */
	failed = ferror(file);
	status = fclose(file);
	if (status != 0 || failed != 0) {
		error = EIO;
		goto release;
	}

	/* Puts the new file in place of the old one. */
	status = rename(fresh, path);
	if (status != 0) {
		error = errno;
		goto release;
	}

release:
	/* Wipes the old text, which an earlier version may have left a password in. */
	explicit_bzero(before, ACCOUNT_FILE_MAX);
	free(before);

	/* Reports why the file was not replaced. */
	if (error != 0)
		return error;

	/* Succeeded: the new file is in place. */
	return 0;
}

/*
 * Saves the accounts' passwords to secret.c's stores.  Returns 0, or the
 * last errno value of an account whose password could not be saved.
 */
int
ml_accounts_save_passwords(
	const char *folder,
	const struct ml_account_config *accounts,
	size_t count)
{
	size_t index;
	int error;
	int last_error;

	/*
	 * Saves each account's non-empty readable password so an empty entry
	 * never erases a password saved by another window; explicit removal
	 * calls ml_secret_save with an empty string directly.  Continues past
	 * per-account errors, stopping immediately on transport or timeout
	 * failures from the daemon.
	 */
	last_error = 0;
	for (index = 0; index < count; index++) {
		if (accounts[index].password_unread || accounts[index].password[0] == '\0')
			continue;
		error = ml_secret_save(folder, accounts[index].address, accounts[index].password);
		if (error != 0) {
			last_error = error;
			if (error == ETIMEDOUT || error == EIO)
				break;
		}
	}

	/* Reports the last error when any account's password could not be saved. */
	if (last_error != 0)
		return last_error;

	/* Succeeded: every password is kept. */
	return 0;
}

/* Reads the file's whole text (a missing file is empty); returns 0, E2BIG or an errno value. */
static int
account_read_file(
	const char *path,
	char *text,
	size_t capacity,
	size_t *length)
{
	FILE *file;
	int failed;
	int error;

	/* Opens the file; none is an empty text. */
	*length = 0;
	file = fopen(path, "r");
	if (file == NULL) {
		error = errno;
		if (error == ENOENT)
			return 0;
		return error;
	}

	/* Reads up to the room there is, noting why a read failed. */
	*length = fread(text, 1U, capacity, file);
	error = errno;
	failed = ferror(file);
	(void)fclose(file);

	/* Refuses a text read only in part. */
	if (failed != 0)
		return error;

	/* Refuses a file that fills the room, which may hold more. */
	if (*length == capacity)
		return E2BIG;

	/* Succeeded: the text is read. */
	return 0;
}

/*
 * Copies to the new file the old text's lines that a save does not write
 * itself: those before the first account (in_account 0) or those after it
 * (in_account 1), in their order.
 */
static void
account_write_kept(
	FILE *file,
	const char *text,
	size_t length,
	int in_account)
{
	const char *newline;
	size_t start;
	size_t end;
	int inside;
	int replaced;
	int same;

	/* Takes each line, the last one with or without its newline. */
	inside = 0;
	for (start = 0; start < length; start = end + 1U) {
		/* Finds the line's end. */
		newline = memchr(text + start, '\n', length - start);
		end = length;
		if (newline != NULL)
			end = (size_t)(newline - text);

		/* An "account" line starts an account, as ml_accounts_load reads it. */
		if (end - start == 7U) {
			same = memcmp(text + start, "account", 7U);
			if (same == 0) {
				inside = 1;
				continue;
			}
		}

		/* The lines of the other place are copied by the other call. */
		if (inside != in_account)
			continue;

		/* The save writes this line anew or drops it. */
		replaced = account_line_replaced(text + start, end - start, inside);
		if (replaced)
			continue;

		/* Copies the line as it was. */
		(void)fwrite(text + start, 1U, end - start, file);
		(void)fputc('\n', file);
	}
}

/*
 * Tells whether a save leaves an old line out: a password line wherever it
 * stands, and an account's key within an account.
 */
static int
account_line_replaced(
	const char *line,
	size_t length,
	int in_account)
{
	const char *equals;
	size_t key_length;
	size_t name_length;
	size_t index;
	int same;

	/* A line without '=' has no key. */
	equals = memchr(line, '=', length);
	if (equals == NULL)
		return 0;
	key_length = (size_t)(equals - line);

	/* A password is never kept in this file. */
	if (key_length == 8U) {
		same = memcmp(line, "password", 8U);
		if (same == 0)
			return 1;
	}

	/* Before the first account no key is an account's. */
	if (!in_account)
		return 0;

	/* Looks for the key among an account's. */
	for (index = 0; index < sizeof(account_keys) / sizeof(account_keys[0]); index++) {
		name_length = strlen(account_keys[index]);
		if (name_length != key_length)
			continue;
		same = memcmp(line, account_keys[index], key_length);
		if (same == 0)
			return 1;
	}

	/* A key of something else is kept. */
	return 0;
}

/* Writes a server as "host:port". */
static void
account_server_text(
	const struct ml_server *server,
	char *text,
	size_t size)
{
	/* The host and its port. */
	(void)snprintf(text, size, "%s:%u", server->host, server->port);
}

/* Sets one key of an account read from the file. */
static void
account_set(
	struct ml_account_config *account,
	const char *key,
	const char *value)
{
	char pin[ML_PIN_MAX];
	int same;

	/* The user's name. */
	same = strcmp(key, "name");
	if (same == 0) {
		(void)snprintf(account->name, sizeof(account->name), "%s", value);
		return;
	}

	/* The address. */
	same = strcmp(key, "address");
	if (same == 0) {
		(void)snprintf(account->address, sizeof(account->address), "%s", value);
		return;
	}

	/* The user name the servers take. */
	same = strcmp(key, "user");
	if (same == 0) {
		(void)snprintf(account->user, sizeof(account->user), "%s", value);
		return;
	}

	/* The IMAP server (its pin, read before or after it, is kept). */
	same = strcmp(key, "imap");
	if (same == 0) {
		(void)snprintf(pin, sizeof(pin), "%s", account->imap.pin);
		(void)ml_server_parse(value, 993U, &account->imap);
		(void)snprintf(account->imap.pin, sizeof(account->imap.pin), "%s", pin);
		return;
	}

	/* The SMTP server (likewise). */
	same = strcmp(key, "smtp");
	if (same == 0) {
		(void)snprintf(pin, sizeof(pin), "%s", account->smtp.pin);
		(void)ml_server_parse(value, 465U, &account->smtp);
		(void)snprintf(account->smtp.pin, sizeof(account->smtp.pin), "%s", pin);
		return;
	}

	/* The IMAP server's trusted certificate. */
	same = strcmp(key, "imap_pin");
	if (same == 0) {
		(void)snprintf(account->imap.pin, sizeof(account->imap.pin), "%s", value);
		return;
	}

	/* The SMTP server's. */
	same = strcmp(key, "smtp_pin");
	if (same == 0)
		(void)snprintf(account->smtp.pin, sizeof(account->smtp.pin), "%s", value);
}
