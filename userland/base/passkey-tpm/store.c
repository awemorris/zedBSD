/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * passkey-tpm's view of the system's files (tpm.h): the account, its line of
 * /etc/passkey and the file.
 *
 * Not implemented yet.
 */

#include "tpm.h"

#include <errno.h>

/*
 * Looks an account up.
 */
int
tpm_account_find(
	const char *name,
	struct tpm_account *account)
{
	(void)name;
	(void)account;

	/* Not implemented yet. */
	return ENOSYS;
}

/*
 * Reads /etc/passkey whole.
 */
int
tpm_store_load(
	void)
{
	/* Not implemented yet. */
	return ENOSYS;
}

/*
 * Gives the account's line of kind tpm.
 */
int
tpm_store_line(
	const char *name,
	uid_t uid,
	struct tpm_line *line)
{
	(void)name;
	(void)uid;
	(void)line;

	/* Not implemented yet. */
	return ENOSYS;
}

/*
 * Compares a parent's digest with the lines of the other accounts.
 */
int
tpm_store_parent(
	const char *name,
	const uint8_t *parent)
{
	(void)name;
	(void)parent;

	/* Not implemented yet. */
	return ENOSYS;
}

/*
 * Makes one hash of all that must not change while a key is being made.
 */
int
tpm_store_mark(
	const char *name,
	const struct tpm_account *account,
	uint8_t *mark)
{
	(void)name;
	(void)account;
	(void)mark;

	/* Not implemented yet. */
	return ENOSYS;
}

/*
 * Writes /etc/passkey with the account's new line.
 */
int
tpm_store_replace(
	const char *name,
	const char *line)
{
	(void)name;
	(void)line;

	/* Not implemented yet. */
	return ENOSYS;
}

/*
 * Removes what a cut-off change left beside the file.
 */
void
tpm_store_sweep(
	void)
{
	/* Not implemented yet. */
}

/*
 * Wipes the file's text kept in memory.
 */
void
tpm_store_wipe(
	void)
{
	/* Not implemented yet. */
}
