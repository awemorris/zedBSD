/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Mail notification of an interactive shell (POSIX XCU sh: MAIL, MAILCHECK
 * and MAILPATH).
 *
 * Before the primary prompt the shell looks, at most every MAILCHECK seconds,
 * at the mail files named by MAILPATH (or, without it, by MAIL).  A file whose
 * modification time is newer than it was at the last look, and that is not
 * empty, makes the shell write the notice that goes with the file.
 */

#include "userland/base/sh/shell.h"
#include "userland/base/sh/expand.h"
#include "userland/base/sh/vars.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

/* How many mail files are watched; the ones past this are not looked at. */
#define MAIL_ENTRY_MAX 32

/* The seconds between looks when MAILCHECK is unset or not a number. */
#define MAIL_CHECK_DEFAULT 600L

/* The notice of a mail file that has none of its own. */
#define MAIL_DEFAULT_NOTICE "you have mail"

/*
 * What the shell remembers about one watched mail file.
 *
 * An entry is for the file at the same position in the list the last look
 * went through.  baseline is zero until the first look at it, which only
 * records; mtime and size are zero while the file is missing, so a file that
 * appears later counts as new.
 */
struct mail_entry {
	int baseline;
	time_t mtime;
	off_t size;
};

/* The remembered state of the watched files, indexed by position. */
static struct mail_entry mail_entries[MAIL_ENTRY_MAX];

/*
 * What the list of files was made from at the last look: a letter for
 * MAILPATH or MAIL, then its value.  A different value starts the table over.
 * It is NULL before the first look.
 */
static char *mail_key;

/* When the last look was made, and whether one has been made at all. */
static time_t mail_last_look;
static int mail_looked;

static long mail_interval(void);
static int mail_list_changed(const char *key);
static void mail_look(int position, const char *path, const char *notice);
static void mail_split(char *entry, char **notice);
static void mail_announce(const char *notice);

/*
 * Looks at the mail files and notices new mail, when it is time to.
 */
void
sh_mail_check(
	void)
{
	const char *mailpath;
	const char *mail;
	char *key;
	char *copy;
	char *entry;
	char *rest;
	char *separator;
	char *notice;
	time_t now;
	long interval;
	int position;
	int changed;

	/* Not yet time, when the last look was less than MAILCHECK seconds ago. */
	now = time(NULL);
	interval = mail_interval();
	if (mail_looked && now >= mail_last_look &&
	    (long)(now - mail_last_look) < interval)
		return;
	mail_looked = 1;
	mail_last_look = now;

	/* The files to watch: MAILPATH when it says anything, otherwise MAIL. */
	mailpath = sh_var_get("MAILPATH");
	mail = sh_var_get("MAIL");
	key = NULL;
	if (mailpath != NULL && mailpath[0] != '\0') {
		key = sh_malloc(strlen(mailpath) + 2U);
		key[0] = 'P';
		strcpy(key + 1, mailpath);
	} else if (mail != NULL && mail[0] != '\0') {
		key = sh_malloc(strlen(mail) + 2U);
		key[0] = 'M';
		strcpy(key + 1, mail);
	} else {
		key = sh_strdup("");
	}

	/* A new list of files forgets what was remembered of the old one. */
	changed = mail_list_changed(key);
	if (changed) {
		free(mail_key);
		mail_key = key;
		memset(mail_entries, 0, sizeof(mail_entries));
	} else {
		free(key);
	}

	/* No files, no notice. */
	if (mail_key[0] == '\0')
		return;

	/* MAIL names one file, with the default notice. */
	if (mail_key[0] == 'M') {
		mail_look(0, mail_key + 1, MAIL_DEFAULT_NOTICE);
		return;
	}

	/* MAILPATH names a list of files, each with a notice of its own. */
	copy = sh_strdup(mail_key + 1);
	rest = copy;
	position = 0;
	while (rest != NULL && position < MAIL_ENTRY_MAX) {
		/* The entry ends at the next colon. */
		entry = rest;
		separator = strchr(rest, ':');
		if (separator != NULL) {
			*separator = '\0';
			rest = separator + 1;
		} else {
			rest = NULL;
		}

		/* An empty entry names no file, and does not take a place. */
		if (entry[0] == '\0')
			continue;

		/* The path and the notice are told apart, then the file is looked at. */
		mail_split(entry, &notice);
		if (entry[0] != '\0') {
			if (notice == NULL)
				notice = MAIL_DEFAULT_NOTICE;

			/* The file is looked at, and its notice written if it is new. */
			mail_look(position, entry, notice);
		}

		/* The next entry takes the next place. */
		position++;
	}

	/* The copy was only for cutting up. */
	free(copy);
}

/*
 * Gives the seconds between looks: MAILCHECK when it is a number, otherwise a
 * default.  Zero means a look before every prompt.
 */
static long
mail_interval(
	void)
{
	const char *text;
	const char *cursor;
	long value;

	/* Unset or empty gives the default. */
	text = sh_var_get("MAILCHECK");
	if (text == NULL || text[0] == '\0')
		return MAIL_CHECK_DEFAULT;

	/* Only decimal digits make a number; anything else gives the default. */
	value = 0;
	for (cursor = text; *cursor != '\0'; cursor++) {
		if (*cursor < '0' || *cursor > '9')
			return MAIL_CHECK_DEFAULT;

		/* Too long a number is no number either. */
		if (value > 100000000L)
			return MAIL_CHECK_DEFAULT;

		/* The digit is the next place of the number. */
		value = value * 10L + (long)(*cursor - '0');
	}

	/* Succeeded: the seconds. */
	return value;
}

/*
 * Reports whether the list of files differs from the one remembered.
 */
static int
mail_list_changed(
	const char *key)
{
	int same;

	/* Before the first look there is nothing remembered. */
	if (mail_key == NULL)
		return 1;

	/* The same text is the same list. */
	same = strcmp(mail_key, key);
	if (same == 0)
		return 0;

	/* Succeeded: a different list. */
	return 1;
}

/*
 * Looks at one file, and writes its notice when it holds new mail.
 */
static void
mail_look(
	int position,
	const char *path,
	const char *notice)
{
	struct mail_entry *entry;
	struct stat info;
	time_t old_mtime;
	int missing;
	int first;
	int fresh;

	/* The state of this position, and a file that is not there is forgotten. */
	entry = &mail_entries[position];
	first = !entry->baseline;
	old_mtime = entry->mtime;
	missing = stat(path, &info) != 0;
	entry->baseline = 1;
	if (missing) {
		entry->mtime = 0;
		entry->size = 0;
		return;
	}

	/* New mail is a file that is newer than before and not empty. */
	fresh = info.st_mtime > old_mtime && info.st_size > 0;
	entry->mtime = info.st_mtime;
	entry->size = info.st_size;

	/* The first look only records. */
	if (first)
		return;

	/* New mail is announced. */
	if (fresh)
		mail_announce(notice);
}

/*
 * Cuts an entry of MAILPATH into the path and the notice, in place.
 *
 * The first % that has no backslash before it ends the path.  A backslash
 * before a % is dropped, and the % stays in the text.  The notice is NULL when
 * there is no such % (the entry is then only a path).
 */
static void
mail_split(
	char *entry,
	char **notice)
{
	char *source;
	char *target;
	char *start;
	int in_notice;

	/* Copies the text down over itself, unescaping as it goes. */
	source = entry;
	target = entry;
	start = NULL;
	in_notice = 0;
	*notice = NULL;
	while (*source != '\0') {
		/* A backslash and a % are a % in the text. */
		if (source[0] == '\\' && source[1] == '%') {
			*target++ = '%';
			source += 2;
			continue;
		}

		/* The first bare % ends the path; the notice starts after it. */
		if (source[0] == '%' && !in_notice) {
			*target++ = '\0';
			start = target;
			in_notice = 1;
			source++;
			continue;
		}

		/* Any other character stays. */
		*target++ = *source++;
	}

	/* The text, as cut, ends here. */
	*target = '\0';

	/* The notice, if a % was met. */
	*notice = start;
}

/*
 * Writes a notice to standard error, after expanding it as a word in double
 * quotes; text that does not expand is written as it is.
 */
static void
mail_announce(
	const char *notice)
{
	struct sh_expand_context context;
	struct sh_token token;
	const char *error_text;
	char *expanded;
	int expanded_ok;

	/* The notice is expanded as a word in double quotes would be. */
	memset(&token, 0, sizeof(token));
	token.raw = (char *)notice;
	token.raw_length = strlen(notice);
	token.heredoc = SH_HEREDOC_EXPAND;
	sh_expand_context_fill(&context);
	expanded_ok = sh_expand_word(&token, &context, &expanded, &error_text);

	/* Writes the expanded text, or the original when it did not expand. */
	fflush(stdout);
	if (expanded_ok) {
		fprintf(stderr, "%s\n", expanded);
		free(expanded);
	} else {
		fprintf(stderr, "%s\n", notice);
	}

	/* The notice is out before the prompt follows. */
	fflush(stderr);
}
