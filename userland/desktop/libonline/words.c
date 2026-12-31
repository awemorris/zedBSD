/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Lookup table for synchronization failure reason words (words.h).
 *
 * Each entry pairs a fixed machine-readable reason word with its handling
 * class (automatic retry, user action, or account-level trouble) and short
 * English message keys aligned with the desktop vocabulary.
 */

#include "userland/desktop/libonline/words.h"

#include <stddef.h>
#include <string.h>

/*
 * Immutable table of all known failure reason words.
 *
 * Slot 0 holds "refused" so ol_word_find can always return &words_table[0] as
 * the fallback for NULL, empty or unrecognized words without risking an index
 * mismatch.
 */
static const struct ol_word words_table[] = {
	{
		"refused",
		OL_WORD_USER,
		"The service gave an unexpected reply.",
		"Check the details and try again."
	},
	{
		"name",
		OL_WORD_USER,
		"This name cannot be used at the service.",
		"Rename it."
	},
	{
		"long",
		OL_WORD_USER,
		"The folder path and name are too long.",
		"Shorten the name or move it to a higher folder."
	},
	{
		"large",
		OL_WORD_USER,
		"This is larger than the service allows.",
		"Split it or move it to a local folder."
	},
	{
		"read_only",
		OL_WORD_USER,
		"Changes cannot be saved in this location.",
		"Move it to another folder."
	},
	{
		"gone",
		OL_WORD_USER,
		"The destination folder was deleted at the service.",
		"Move it to another folder."
	},
	{
		"source",
		OL_WORD_USER,
		"The file on this computer cannot be read.",
		"Check the original file."
	},
	{
		"conflict",
		OL_WORD_USER,
		"This was also changed elsewhere.",
		"Choose which version to keep."
	},
	{
		"needs",
		OL_WORD_USER,
		"An earlier change this depends on was discarded.",
		"Try again or discard this change."
	},
	{
		"returned",
		OL_WORD_USER,
		"This change was made while the account was removed.",
		"Choose whether to send or discard it."
	},
	{
		"unknown",
		OL_WORD_USER,
		"It is not known whether it was sent.",
		"Check the service. Sending again may send it twice."
	},
	{
		"unreadable",
		OL_WORD_USER,
		"The saved record is damaged.",
		"Check the contents and save again."
	},
	{
		"damaged",
		OL_WORD_USER,
		"The saved record is damaged.",
		"Check the contents and save again."
	},
	{
		"address",
		OL_WORD_USER,
		"The address was refused.",
		"Check the address."
	},
	{
		"crossing",
		OL_WORD_USER,
		"This occurrence cannot cross a neighboring one.",
		"Choose another date or time."
	},
	{
		"rule",
		OL_WORD_USER,
		"This repeat rule cannot be used at the service.",
		"Change how it repeats."
	},
	{
		"not_invited",
		OL_WORD_USER,
		"You are not invited to this event.",
		"Check with the organizer."
	},
	{
		"unsafe",
		OL_WORD_USER,
		"The service will not share this file.",
		"Check it at the service."
	},
	{
		"stalled",
		OL_WORD_AUTO,
		"No progress for 5 minutes.",
		"Sync will try again automatically. You can also start over."
	},
	{
		"failing",
		OL_WORD_AUTO,
		"Failed repeatedly.",
		"Sync will try again automatically. You can also start over."
	},
	{
		"busy",
		OL_WORD_AUTO,
		"This item is still in use.",
		"Close the application using it to sync."
	},
	{
		"locked",
		OL_WORD_AUTO,
		"Another person has this open.",
		"Sync will continue automatically once it is closed."
	},
	{
		"disk",
		OL_WORD_AUTO,
		"This computer is out of storage.",
		"Free up some space on this computer."
	},
	{
		"full",
		OL_WORD_ACCOUNT,
		"The service is out of storage.",
		"Free up some space."
	},
	{
		"sign_in",
		OL_WORD_ACCOUNT,
		"You need to sign in again.",
		"Sign in."
	},
	{
		"denied",
		OL_WORD_ACCOUNT,
		"This cannot be used with this account.",
		"Check with your administrator."
	},
	{
		"offline",
		OL_WORD_ACCOUNT,
		"Offline.",
		"Sync will continue when connected."
	},
	{
		"newer",
		OL_WORD_ACCOUNT,
		"This record was created by a newer version and cannot sync here.",
		"Update the system to continue. Nothing was erased."
	},
	{
		"mount",
		OL_WORD_ACCOUNT,
		"A folder cannot be created in this location.",
		"Check Settings."
	},
	{
		"cloud_folder",
		OL_WORD_ACCOUNT,
		"~/Cloud is a link or a file, not a folder, so the cloud files cannot be shown.",
		"Rename it or move it to another folder."
	},
	{
		"cloud_access",
		OL_WORD_ACCOUNT,
		"The folder ~/Cloud cannot be created or changed, so the cloud files cannot be shown.",
		"Check the permissions of the home folder and of ~/Cloud."
	},
	{
		"crowded",
		OL_WORD_ACCOUNT,
		"There are too many files, so only some are shown.",
		""
	},
	{
		"service",
		OL_WORD_ACCOUNT,
		"The service is having trouble.",
		"Sync will try again automatically."
	}
};

/*
 * Looks up the descriptor for a failure reason word.
 *
 * Returns a pointer to static storage and never returns NULL.  When word is
 * NULL, empty or not in the table, returns the "refused" descriptor.
 */
const struct ol_word *
ol_word_find(
	const char *word)
{
	size_t count;
	size_t i;
	int cmp;

	/* Falls back to "refused" when no word was supplied. */
	if (word == NULL || word[0] == '\0')
		return &words_table[0];

	/* Searches the static table for an exact match. */
	count = sizeof(words_table) / sizeof(words_table[0]);
	for (i = 0U; i < count; i++) {
		cmp = strcmp(words_table[i].word, word);
		if (cmp == 0)
			return &words_table[i];
	}

	/* Falls back to "refused" for any unrecognized word. */
	return &words_table[0];
}
