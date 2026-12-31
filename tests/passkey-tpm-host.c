/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The stand-ins of tests/passkey-tpm-host.h.  This file is compiled without
 * the header's replacements, so its calls are the host's.
 */

#define TPM_HOST_NO_REPLACE
#include "passkey-tpm-host.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The most bytes of a line of the file of accounts, and of one of its words. */
#define HOST_LINE_MAX	1024U
#define HOST_WORD_MAX	256U

/* One line of the file of accounts: how many words it had, and the words. */
struct host_account {
	unsigned words;
	char name[HOST_WORD_MAX];
	char field[HOST_WORD_MAX];
	unsigned long uid;
	long expire;
};

static int host_account_find(const char *name, struct host_account *account);
static void host_account_read(char *line, struct host_account *account);
static char *host_copy(char **place, size_t *room, const char *text);
static int host_marked(const char *name);
static void host_owner(struct stat *status);

/*
 * Stands for root, who passkey-tpm is, or for a person while the test says so.
 */
uid_t
tpm_host_getuid(
	void)
{
	struct stat mark;
	int result;

	/* The test makes "not-root" non-empty to have a caller that is not root. */
	result = stat(TPM_TEST_DIR "/not-root", &mark);
	if (result == 0 && mark.st_size != 0)
		return 1000;

	/* Root. */
	return 0;
}

/*
 * Looks an account up in the test's file.
 */
int
tpm_host_getpwnam_r(
	const char *name,
	struct passwd *account,
	char *buffer,
	size_t size,
	struct passwd **found)
{
	struct host_account line;
	char *place;
	size_t room;
	int error;

	/* No account until one is read. */
	*found = NULL;
	error = host_account_find(name, &line);
	if (error == ENOENT)
		return 0;
	if (error != 0)
		return error;

	/* Its strings go into the caller's buffer. */
	place = buffer;
	room = size;
	memset(account, 0, sizeof(*account));
	account->pw_name = host_copy(&place, &room, line.name);
	account->pw_passwd = host_copy(&place, &room, "x");
	account->pw_gecos = host_copy(&place, &room, "");
	account->pw_dir = host_copy(&place, &room, "/");
	account->pw_shell = host_copy(&place, &room, "/bin/sh");
	if (account->pw_name == NULL || account->pw_passwd == NULL || account->pw_gecos == NULL)
		return ERANGE;
	if (account->pw_dir == NULL || account->pw_shell == NULL)
		return ERANGE;

	/* The numbers: the group is the user's own. */
	account->pw_uid = (uid_t)line.uid;
	account->pw_gid = (gid_t)line.uid;

	/* Succeeded: the account. */
	*found = account;
	return 0;
}

/*
 * Looks an account's shadow line up in the test's file.
 */
int
tpm_host_getspnam_r(
	const char *name,
	struct spwd *shadow,
	char *buffer,
	size_t size,
	struct spwd **found)
{
	struct host_account line;
	const char *field;
	char *place;
	size_t room;
	int compared;
	int error;

	/* No line until one is read. */
	*found = NULL;
	error = host_account_find(name, &line);
	if (error == ENOENT)
		return 0;
	if (error != 0)
		return error;

	/* An account without a shadow line, or with one that cannot be read. */
	if (line.words < 3U)
		return 0;
	compared = strcmp(line.field, "?");
	if (compared == 0)
		return EACCES;

	/* "-" stands for an empty field. */
	field = line.field;
	compared = strcmp(line.field, "-");
	if (compared == 0)
		field = "";

	/* The line's strings go into the caller's buffer. */
	place = buffer;
	room = size;
	memset(shadow, 0, sizeof(*shadow));
	shadow->sp_namp = host_copy(&place, &room, line.name);
	shadow->sp_pwdp = host_copy(&place, &room, field);
	if (shadow->sp_namp == NULL || shadow->sp_pwdp == NULL)
		return ERANGE;

	/* The numbers: only the day of expiry is the test's. */
	shadow->sp_lstchg = -1;
	shadow->sp_min = -1;
	shadow->sp_max = -1;
	shadow->sp_warn = -1;
	shadow->sp_inact = -1;
	shadow->sp_expire = line.expire;
	shadow->sp_flag = (unsigned long)-1;

	/* Succeeded: the line. */
	*found = shadow;
	return 0;
}

/*
 * Gives a file's status with the test's own user as root.
 */
int
tpm_host_stat(
	const char *path,
	struct stat *status)
{
	int result;

	/* The host's answer. */
	result = stat(path, status);
	if (result != 0)
		return result;

	/* With the owner the test wants. */
	host_owner(status);
	return 0;
}

/*
 * Gives a link's status with the test's own user as root.
 */
int
tpm_host_lstat(
	const char *path,
	struct stat *status)
{
	int result;

	/* The host's answer. */
	result = lstat(path, status);
	if (result != 0)
		return result;

	/* With the owner the test wants. */
	host_owner(status);
	return 0;
}

/*
 * Takes no empty root: the test is not root.
 */
int
tpm_host_chroot(
	const char *path)
{
	(void)path;

	/* As if done. */
	return 0;
}

/*
 * Keeps the working directory, from which the test's paths are taken.
 */
int
tpm_host_chdir(
	const char *path)
{
	(void)path;

	/* As if done. */
	return 0;
}

/*
 * Keeps the groups.
 */
int
tpm_host_setgroups(
	size_t count,
	const gid_t *groups)
{
	(void)count;
	(void)groups;

	/* As if done. */
	return 0;
}

/*
 * Keeps the group.
 */
int
tpm_host_setgid(
	gid_t group)
{
	(void)group;

	/* As if done. */
	return 0;
}

/*
 * Keeps the user.
 */
int
tpm_host_setuid(
	uid_t user)
{
	(void)user;

	/* As if done. */
	return 0;
}

/*
 * Locks no memory.
 */
int
tpm_host_mlock(
	const void *address,
	size_t size)
{
	(void)address;
	(void)size;

	/* As if done. */
	return 0;
}

/*
 * Renames a file, or ends the process where the test says the power went.
 */
int
tpm_host_rename(
	const char *from,
	const char *to)
{
	int marked;
	int result;

	/* The power goes before the change. */
	marked = host_marked("die-before-rename");
	if (marked != 0)
		_exit(9);

	/* The change. */
	result = rename(from, to);

	/* The power goes right after it. */
	marked = host_marked("die-after-rename");
	if (marked != 0)
		_exit(9);

	/* The host's answer. */
	return result;
}

/* Reads the line of one name from the file of accounts; ENOENT when it has none. */
static int
host_account_find(
	const char *name,
	struct host_account *account)
{
	char line[HOST_LINE_MAX];
	FILE *file;
	char *got;
	int compared;

	/* The test's own file of accounts. */
	file = fopen(TPM_TEST_DIR "/accounts", "r");
	if (file == NULL)
		return errno;

	/* The first line of the name. */
	for (;;) {
		got = fgets(line, (int)sizeof(line), file);
		if (got == NULL)
			break;
		host_account_read(line, account);
		if (account->words < 2U)
			continue;
		compared = strcmp(account->name, name);
		if (compared == 0) {
			(void)fclose(file);
			return 0;
		}
	}

	/* No account of the name. */
	(void)fclose(file);
	return ENOENT;
}

/* Takes one line of the file of accounts apart. */
static void
host_account_read(
	char *line,
	struct host_account *account)
{
	char *word;

	/* No words yet, and no day of expiry. */
	memset(account, 0, sizeof(*account));
	account->expire = -1;

	/* The name. */
	word = strtok(line, " \n");
	if (word == NULL)
		return;
	(void)snprintf(account->name, sizeof(account->name), "%s", word);
	account->words = 1U;

	/* The user ID. */
	word = strtok(NULL, " \n");
	if (word == NULL)
		return;
	account->uid = strtoul(word, NULL, 10);
	account->words = 2U;

	/* The shadow field. */
	word = strtok(NULL, " \n");
	if (word == NULL)
		return;
	(void)snprintf(account->field, sizeof(account->field), "%s", word);
	account->words = 3U;

	/* The day of expiry. */
	word = strtok(NULL, " \n");
	if (word == NULL)
		return;
	account->expire = strtol(word, NULL, 10);
	account->words = 4U;
}

/* Copies a string into what is left of a buffer; NULL when it does not fit. */
static char *
host_copy(
	char **place,
	size_t *room,
	const char *text)
{
	char *copy;
	size_t size;

	/* The string and its NUL. */
	size = strlen(text) + 1U;
	if (size > *room)
		return NULL;
	copy = *place;
	memcpy(copy, text, size);

	/* The room behind it. */
	*place += size;
	*room -= size;
	return copy;
}

/* Tells whether a file of the test's directory is there. */
static int
host_marked(
	const char *name)
{
	char path[HOST_LINE_MAX];
	int result;

	/* The file's path. */
	(void)snprintf(path, sizeof(path), "%s/%s", TPM_TEST_DIR, name);
	result = access(path, F_OK);
	if (result != 0)
		return 0;

	/* It is there. */
	return 1;
}

/* Sets the owner a status shows: root for the test's own user, another one while the test says so. */
static void
host_owner(
	struct stat *status)
{
	struct stat mark;
	int result;

	/* The test makes "owner-other" non-empty to have an owner that is not root. */
	result = stat(TPM_TEST_DIR "/owner-other", &mark);
	if (result == 0 && mark.st_size != 0) {
		status->st_uid = getuid() + 1U;
		return;
	}

	/* A file of the test's own user stands for one of root's. */
	if (status->st_uid == getuid())
		status->st_uid = 0;
}
