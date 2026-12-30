/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What the calendar daemon says when the synchronization does not work
 * (trouble.h).  The file holds one JSON object; each account is a member
 * named by a part of the digest of its id, with the number of waiting
 * changes last told ("choices"), the days the two kinds were last told
 * ("choicesDay", "lateDay"), the last success ever seen ("last", as the
 * daemon knows only those since it started), when the account last came back
 * from being quiet ("awake") and whether it was quiet at the last look
 * ("quiet").  Accounts that are no longer seen are left out when the file is
 * written.
 */

#include "userland/desktop/calendarsync/trouble.h"

#include "userland/desktop/libonline/json.h"

#include <errno.h>
#include <fcntl.h>
#include <sha2.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

/* The longest file read. */
#define TROUBLE_FILE_MAX	(64U * 1024U)

/* How long without a success before it is said. */
#define TROUBLE_LATE_SECONDS	86400

/* The part of the digest of an account's id that names its member, and its end. */
#define TROUBLE_KEY_SIZE	17U

/* One account's record. */
struct trouble_record {
	int64_t choices;	/* the number last told */
	int64_t choices_day;	/* the day it was told; 0: none */
	int64_t late_day;	/* the day lateness was told; 0: none */
	int64_t last;		/* the last success seen; 0: never */
	int64_t awake;		/* when it last came back from being quiet; 0: never */
	int quiet;		/* quiet at the last look */
};

static struct mj_value *trouble_read(const char *file, char **bytes, size_t *length);
static int trouble_write(const char *file, const struct mj_value *root, const char *bytes, size_t length);
static int trouble_save(const char *path, const char *text, size_t length);
static void trouble_key(const char *id, char key[TROUBLE_KEY_SIZE]);
static int64_t trouble_day(int64_t when);
static void trouble_record_read(struct mj_value *record, struct trouble_record *out);
static int trouble_record_put(struct mj_value *root, const char *key, const struct trouble_record *record);
static void trouble_record_look(struct trouble_record *record, const struct cs_trouble_seen *seen, int known, int64_t now);
static int trouble_late(const struct trouble_record *record, const struct cs_trouble_seen *seen, int64_t now);

/*
 * Looks at the accounts and gives what is to be said now: at most one thing,
 * the changes that wait before the accounts that are behind.  It also keeps
 * what it sees (the numbers that went down, the time an account came back),
 * so it writes the file when that changed.  Returns 1 when something is to
 * be said, with its kind, the account's place and, for the changes, their
 * number; 0 when there is nothing.
 */
int
cs_trouble_look(
	const char *file,
	const struct cs_trouble_seen *seen,
	size_t count,
	int64_t now,
	unsigned *what,
	size_t *which,
	size_t *changes)
{
	struct trouble_record record;
	struct mj_value *old;
	struct mj_value *kept;
	struct mj_value *member;
	char key[TROUBLE_KEY_SIZE];
	char *bytes;
	size_t length;
	size_t index;
	size_t late;
	int64_t today;
	int behind;
	int say;
	int error;

	/* What the file says, and an empty one for the accounts seen now. */
	old = trouble_read(file, &bytes, &length);
	kept = mj_new(MJ_OBJECT);
	if (old == NULL || kept == NULL) {
		mj_free(old);
		mj_free(kept);
		free(bytes);
		return 0;
	}

	/* Brings each account's record up to this look and finds what is news. */
	today = trouble_day(now);
	say = 0;
	late = count;
	error = 0;
	for (index = 0U; index < count && error == 0; index++) {
		trouble_key(seen[index].id, key);
		member = ol_json_object(old, key);
		trouble_record_read(member, &record);
		trouble_record_look(&record, &seen[index], member != NULL, now);
		error = trouble_record_put(kept, key, &record);

		/* The first account with more changes than told, not told today. */
		if (say == 0 &&
		    (int64_t)seen[index].choices > record.choices &&
		    record.choices_day != today) {
			say = 1;
			*what = CS_TROUBLE_CHOICES;
			*which = index;
			*changes = seen[index].choices;
		}

		/* The first account behind, told when no changes are news. */
		behind = trouble_late(&record, &seen[index], now);
		if (late == count && behind != 0 && record.late_day != today)
			late = index;
	}

	/* Lateness is said when no changes are. */
	if (say == 0 && late < count) {
		say = 1;
		*what = CS_TROUBLE_LATE;
		*which = late;
		*changes = 0U;
	}

	/* Keeps what was seen; a failure to write only means it is said again. */
	if (error == 0)
		(void)trouble_write(file, kept, bytes, length);

	mj_free(old);
	mj_free(kept);
	free(bytes);
	return say;
}

/*
 * Records that one kind was said about an account, so that it is not said
 * again that day.  Returns 0 or an errno value.
 */
int
cs_trouble_said(
	const char *file,
	const struct cs_trouble_seen *seen,
	unsigned what,
	int64_t now)
{
	struct trouble_record record;
	struct mj_value *root;
	struct mj_value *member;
	char key[TROUBLE_KEY_SIZE];
	char *bytes;
	size_t length;
	int64_t today;
	int error;

	/* What the file says now. */
	root = trouble_read(file, &bytes, &length);
	if (root == NULL) {
		free(bytes);
		return ENOMEM;
	}

	/* The account's record, made when the file has none. */
	trouble_key(seen->id, key);
	member = ol_json_object(root, key);
	trouble_record_read(member, &record);
	if (member == NULL)
		trouble_record_look(&record, seen, 0, now);

	/* The day of the kind said. */
	today = trouble_day(now);
	if (what == CS_TROUBLE_CHOICES) {
		record.choices = (int64_t)seen->choices;
		record.choices_day = today;
	} else {
		record.late_day = today;
	}

	/* Writes it back with the other accounts' records. */
	error = trouble_record_put(root, key, &record);
	if (error == 0)
		error = trouble_write(file, root, bytes, length);

	mj_free(root);
	free(bytes);
	if (error != 0)
		return error;

	/* Succeeded: recorded. */
	return 0;
}

/*
 * Gives the time an account is behind since: its last success, or the time
 * it has been counted from when it never succeeded.  now is used for an
 * account the file does not know.
 */
int64_t
cs_trouble_since(
	const char *file,
	const struct cs_trouble_seen *seen,
	int64_t now)
{
	struct trouble_record record;
	struct mj_value *root;
	struct mj_value *member;
	char key[TROUBLE_KEY_SIZE];
	char *bytes;
	size_t length;
	int64_t since;

	/* The account's record. */
	root = trouble_read(file, &bytes, &length);
	if (root == NULL) {
		free(bytes);
		return now;
	}
	trouble_key(seen->id, key);
	member = ol_json_object(root, key);
	trouble_record_read(member, &record);
	mj_free(root);
	free(bytes);

	/* The later of the two successes, else the time counted from. */
	since = record.last;
	if (seen->last > since)
		since = seen->last;
	if (since == 0)
		since = record.awake;
	if (since == 0)
		since = now;

	/* Succeeded: the time. */
	return since;
}

/*
 * Reads the file's object and its bytes.  A file that is missing, damaged or
 * too long gives an empty object; NULL only when memory runs out.
 */
static struct mj_value *
trouble_read(
	const char *file,
	char **bytes,
	size_t *length)
{
	struct mj_value *root;
	FILE *stream;
	char *text;
	size_t got;
	int error;

	*bytes = NULL;
	*length = 0U;

	/* The file's bytes, when there is a file. */
	root = NULL;
	stream = fopen(file, "rb");
	if (stream != NULL) {
		text = malloc(TROUBLE_FILE_MAX + 1U);
		if (text != NULL) {
			got = fread(text, 1U, TROUBLE_FILE_MAX + 1U, stream);
			if (got > 0U && got <= TROUBLE_FILE_MAX) {
				*bytes = text;
				*length = got;
				error = ol_json_parse(text, got, &root);
				if (error != 0)
					root = NULL;
			} else {
				free(text);
			}
		}
		(void)fclose(stream);
	}

	/* Anything but an object is as good as no file. */
	if (root != NULL && root->type != MJ_OBJECT) {
		mj_free(root);
		root = NULL;
	}
	if (root == NULL)
		root = mj_new(MJ_OBJECT);

	/* Succeeded: an object, or NULL without memory. */
	return root;
}

/* Writes the object to the file when its text differs from the bytes read. */
static int
trouble_write(
	const char *file,
	const struct mj_value *root,
	const char *bytes,
	size_t length)
{
	char *text;
	size_t written;
	int differs;
	int error;

	/* The new text. */
	text = NULL;
	error = ol_json_write(root, &text, &written);
	if (error != 0)
		return error;

	/* The same text as before is left alone. */
	differs = 1;
	if (bytes != NULL && written == length)
		differs = memcmp(text, bytes, length);
	if (differs != 0)
		error = trouble_save(file, text, written);

	free(text);
	if (error != 0)
		return error;

	/* Succeeded: the file holds the object. */
	return 0;
}

/* Puts a text in place of a file, readable by the user alone. */
static int
trouble_save(
	const char *path,
	const char *text,
	size_t length)
{
	char temporary[4096];
	ssize_t done;
	size_t at;
	int descriptor;
	int written;
	int status;
	int error;

	/* The temporary file beside it. */
	written = snprintf(temporary, sizeof(temporary), "%s.tmp", path);
	if (written < 0 || (size_t)written >= sizeof(temporary))
		return ENAMETOOLONG;
	descriptor = open(temporary, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
	if (descriptor < 0)
		return errno;

	/* A file left over keeps its old mode otherwise. */
	error = 0;
	status = fchmod(descriptor, 0600);
	if (status != 0)
		error = errno;

	/* Writes the whole text. */
	at = 0U;
	while (error == 0 && at < length) {
		done = write(descriptor, text + at, length - at);
		if (done < 0) {
			if (errno != EINTR)
				error = errno;
		} else {
			at += (size_t)done;
		}
	}

	/* The text is on the disk before the name moves to it. */
	if (error == 0) {
		status = fsync(descriptor);
		if (status != 0)
			error = errno;
	}
	status = close(descriptor);
	if (status != 0 && error == 0)
		error = errno;

	/* The rename replaces the file in one step. */
	if (error == 0) {
		status = rename(temporary, path);
		if (status != 0)
			error = errno;
	}
	if (error != 0)
		return error;

	/* Succeeded: the file is replaced. */
	return 0;
}

/* The member's name for an account: a part of the digest of its id. */
static void
trouble_key(
	const char *id,
	char key[TROUBLE_KEY_SIZE])
{
	char digest[SHA256_DIGEST_STRING_LENGTH];

	SHA256Data((const uint8_t *)id, strlen(id), digest);
	memcpy(key, digest, TROUBLE_KEY_SIZE - 1U);
	key[TROUBLE_KEY_SIZE - 1U] = '\0';
}

/* The local day of a time, as year, month and day in one number. */
static int64_t
trouble_day(
	int64_t when)
{
	struct tm broken;
	struct tm *got;
	time_t seconds;

	seconds = (time_t)when;
	got = localtime_r(&seconds, &broken);
	if (got == NULL)
		return when / 86400;

	/* Succeeded: the day. */
	return ((int64_t)broken.tm_year + 1900) * 10000 + ((int64_t)broken.tm_mon + 1) * 100 + broken.tm_mday;
}

/* Reads a member into a record; what is not there is zero. */
static void
trouble_record_read(
	struct mj_value *record,
	struct trouble_record *out)
{
	int error;

	memset(out, 0, sizeof(*out));
	if (record == NULL)
		return;

	/* Each value that is not a number stays zero. */
	error = ol_json_integer(record, "choices", &out->choices);
	if (error != 0)
		out->choices = 0;
	error = ol_json_integer(record, "choicesDay", &out->choices_day);
	if (error != 0)
		out->choices_day = 0;
	error = ol_json_integer(record, "lateDay", &out->late_day);
	if (error != 0)
		out->late_day = 0;
	error = ol_json_integer(record, "last", &out->last);
	if (error != 0)
		out->last = 0;
	error = ol_json_integer(record, "awake", &out->awake);
	if (error != 0)
		out->awake = 0;
	error = ol_json_boolean(record, "quiet", &out->quiet);
	if (error != 0)
		out->quiet = 0;
}

/* Puts a record in an object under an account's name, replacing the one there. */
static int
trouble_record_put(
	struct mj_value *root,
	const char *key,
	const struct trouble_record *record)
{
	struct mj_value *member;
	int error;

	/* The member there, or a new one. */
	member = ol_json_object(root, key);
	if (member == NULL) {
		member = mj_new(MJ_OBJECT);
		if (member == NULL)
			return ENOMEM;
		error = mj_attach(root, key, member);
		if (error != 0) {
			mj_free(member);
			return error;
		}
	}

	/* Its values. */
	error = ol_json_set_integer(member, "choices", record->choices);
	if (error == 0)
		error = ol_json_set_integer(member, "choicesDay", record->choices_day);
	if (error == 0)
		error = ol_json_set_integer(member, "lateDay", record->late_day);
	if (error == 0)
		error = ol_json_set_integer(member, "last", record->last);
	if (error == 0)
		error = ol_json_set_integer(member, "awake", record->awake);
	if (error == 0)
		error = ol_json_set_boolean(member, "quiet", record->quiet);
	if (error != 0)
		return error;

	/* Succeeded: the member holds the record. */
	return 0;
}

/* Brings a record up to what is seen now. */
static void
trouble_record_look(
	struct trouble_record *record,
	const struct cs_trouble_seen *seen,
	int known,
	int64_t now)
{
	/* A new account that never succeeded counts its day from now. */
	if (known == 0 && seen->last == 0)
		record->awake = now;

	/* One back from being quiet counts from now, not from before. */
	if (known != 0 && record->quiet != 0 && seen->quiet == 0)
		record->awake = now;
	record->quiet = seen->quiet;
	if (seen->last > record->last)
		record->last = seen->last;

	/* A number that went down is remembered, so that a rise is news; none waiting is forgotten. */
	if ((int64_t)seen->choices < record->choices)
		record->choices = (int64_t)seen->choices;
	if (seen->choices == 0U)
		record->choices_day = 0;

	/* A success within the day ends the lateness. */
	if (record->last > 0 && now - record->last < TROUBLE_LATE_SECONDS)
		record->late_day = 0;
}

/* Tells whether an account is a day without a success while it could have had one. */
static int
trouble_late(
	const struct trouble_record *record,
	const struct cs_trouble_seen *seen,
	int64_t now)
{
	int64_t since;

	if (seen->quiet != 0)
		return 0;

	/* The later of the last success and the time it came back. */
	since = seen->last;
	if (record->last > since)
		since = record->last;
	if (record->awake > since)
		since = record->awake;

	/* Succeeded: whether a day passed. */
	return now - since >= TROUBLE_LATE_SECONDS;
}
