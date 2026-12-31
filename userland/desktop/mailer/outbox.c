/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The Outbox of an account the resident keeps: the words that say why a
 * message was not sent and what can be done with it, the message of a uuid,
 * and which messages that wait for the user were already shown (seen.json in
 * the directory of the mail), so that one never shown opens the Outbox when
 * Mail starts.
 */

#include "userland/desktop/mailer/account-read.h"
#include "userland/desktop/mailer/mailer.h"
#include "userland/desktop/libonline/json.h"
#include "userland/desktop/libonline/words.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* The file of the messages the Outbox has shown, in the directory of the mail, and the most read of it. */
#define OUTBOX_SEEN_FILE	"seen.json"
#define OUTBOX_SEEN_BYTES	16384U

/* What Mail says in its own words for a reason a message was not sent. */
struct outbox_word {
	const char *word;
	const char *reason;
	const char *next;
};

/* The reasons Mail words itself; the others come from ol_word_find.  Constant. */
static const struct outbox_word outbox_words[] = {
	{ "address", "The address was refused.", "Check it in Drafts." },
	{ "large", "The message is too large for this service.", "Take out attachments in Drafts." },
	{ "unknown", "It is not known whether this was sent.", "If it is sent again, it may arrive twice." },
	{ "returned", "The account came back.", "Send this message?" }
};

static int outbox_seen_add(struct ml_seen *seen, const char *uuid);
static int outbox_seen_json(const struct ml_seen *seen, char **text, size_t *length);

/*
 * Says why a message to send was not sent, and what can be done with it.
 * The texts are constant.
 */
void
ml_send_reason(
	const struct mr_send *send,
	const char **reason,
	const char **next)
{
	const struct ol_word *word;
	size_t index;
	int differs;

	/* One Mail words itself. */
	for (index = 0U; index < sizeof(outbox_words) / sizeof(outbox_words[0]); index++) {
		differs = strcmp(send->word, outbox_words[index].word);
		if (differs != 0)
			continue;
		*reason = outbox_words[index].reason;
		*next = outbox_words[index].next;
		return;
	}

	/* The words every application says. */
	word = ol_word_find(send->word);
	*reason = word->reason;
	*next = word->next;
}

/*
 * The message to send of a uuid among those of an account's Outbox, or NULL.
 */
const struct mr_send *
ml_send_find(
	const struct ml_shown *shown,
	const char *uuid)
{
	size_t index;
	int differs;

	for (index = 0U; index < shown->send_count; index++) {
		differs = strcmp(shown->sends[index].uuid, uuid);
		if (differs == 0)
			return &shown->sends[index];
	}

	/* It is not there. */
	return NULL;
}

/*
 * Reads the messages the Outbox has shown from the directory of the mail.
 * A file that is not there or cannot be read is as one with none: the Outbox
 * is then only opened at the start once more.
 */
void
ml_seen_read(
	struct ml_seen *seen,
	const char *directory)
{
	static char bytes[OUTBOX_SEEN_BYTES];
	struct mj_value *root;
	struct mj_value *array;
	struct mj_value *item;
	char path[1024];
	size_t length;
	size_t sized;
	int written;
	int failed;
	int error;
	FILE *file;

	memset(seen, 0, sizeof(*seen));
	written = snprintf(path, sizeof(path), "%s/%s", directory, OUTBOX_SEEN_FILE);
	if (written < 0 || (size_t)written >= sizeof(path))
		return;
	file = fopen(path, "r");
	if (file == NULL)
		return;
	length = fread(bytes, 1U, sizeof(bytes), file);
	failed = ferror(file);
	(void)fclose(file);
	if (failed || length == sizeof(bytes))
		return;

	/* {"v":1,"seen":[uuid, ...]} */
	error = ol_json_parse(bytes, length, &root);
	if (error != 0)
		return;
	array = ol_json_array(root, "seen");
	item = NULL;
	if (array != NULL)
		item = array->child;
	for (; item != NULL; item = item->next) {
		if (item->type != MJ_STRING || item->text == NULL)
			continue;
		/* A uuid's 36 characters; another word is no message's. */
		sized = strlen(item->text);
		if (sized == 36U)
			(void)outbox_seen_add(seen, item->text);
	}
	mj_free(root);
}

/*
 * Notes the messages of an account's Outbox that wait for the user as seen.
 * Returns 1 when one was not seen before.
 */
int
ml_seen_note(
	struct ml_seen *seen,
	const struct ml_shown *shown)
{
	size_t index;
	int added;
	int one;

	added = 0;
	for (index = 0U; index < shown->send_count; index++) {
		if (shown->sends[index].state != MR_SEND_BLOCKED)
			continue;
		one = outbox_seen_add(seen, shown->sends[index].uuid);
		if (one)
			added = 1;
	}

	return added;
}

/*
 * Tells whether an account's Outbox has a message that waits for the user
 * and was never shown.
 */
int
ml_seen_new(
	const struct ml_seen *seen,
	const struct ml_shown *shown)
{
	size_t index;
	size_t at;
	int differs;

	for (index = 0U; index < shown->send_count; index++) {
		if (shown->sends[index].state != MR_SEND_BLOCKED)
			continue;
		differs = 1;
		for (at = 0U; at < seen->count && differs != 0; at++)
			differs = strcmp(seen->uuids[at], shown->sends[index].uuid);
		if (differs != 0)
			return 1;
	}

	return 0;
}

/*
 * Writes the messages seen, under another name first so that a stop leaves a
 * whole file.  Returns 0 or an errno.
 */
int
ml_seen_write(
	const struct ml_seen *seen,
	const char *directory)
{
	char path[1024];
	char other[1100];
	char *text;
	size_t length;
	size_t wrote;
	int written;
	int failed;
	int error;
	FILE *file;

	written = snprintf(path, sizeof(path), "%s/%s", directory, OUTBOX_SEEN_FILE);
	if (written < 0 || (size_t)written >= sizeof(path))
		return ENAMETOOLONG;
	(void)snprintf(other, sizeof(other), "%s.tmp-%ld", path, (long)getpid());
	error = outbox_seen_json(seen, &text, &length);
	if (error != 0)
		return error;

	/* Under the other name, readable by the user alone. */
	file = fopen(other, "w");
	if (file == NULL) {
		error = errno;
		free(text);
		return error;
	}
	(void)chmod(other, S_IRUSR | S_IWUSR);
	wrote = fwrite(text, 1U, length, file);
	free(text);
	failed = fclose(file);
	if (wrote != length || failed != 0) {
		(void)unlink(other);
		return EIO;
	}

	/* In place of the one before. */
	failed = rename(other, path);
	if (failed != 0) {
		error = errno;
		(void)unlink(other);
		return error;
	}

	/* Succeeded: it is kept. */
	return 0;
}

/* Puts a uuid at the end of those seen, the oldest going when there is no room; 1 when it was not there. */
static int
outbox_seen_add(
	struct ml_seen *seen,
	const char *uuid)
{
	size_t index;
	int differs;

	for (index = 0U; index < seen->count; index++) {
		differs = strcmp(seen->uuids[index], uuid);
		if (differs == 0)
			return 0;
	}

	if (seen->count == ML_SEEN_MAX) {
		memmove(seen->uuids[0], seen->uuids[1], (ML_SEEN_MAX - 1U) * sizeof(seen->uuids[0]));
		seen->count--;
	}
	(void)snprintf(seen->uuids[seen->count], sizeof(seen->uuids[0]), "%s", uuid);
	seen->count++;

	return 1;
}

/* Makes the file's text of those seen. */
static int
outbox_seen_json(
	const struct ml_seen *seen,
	char **text,
	size_t *length)
{
	struct mj_value *root;
	struct mj_value *array;
	struct mj_value *item;
	size_t index;
	int error;

	*text = NULL;
	*length = 0U;
	root = mj_new(MJ_OBJECT);
	if (root == NULL)
		return ENOMEM;
	error = ol_json_set_integer(root, "v", 1);
	array = NULL;
	if (error == 0) {
		array = mj_new(MJ_ARRAY);
		if (array == NULL)
			error = ENOMEM;
	}
	if (error == 0) {
		error = mj_attach(root, "seen", array);
		if (error != 0)
			mj_free(array);
	}
	for (index = 0U; error == 0 && index < seen->count; index++) {
		item = mj_new(MJ_STRING);
		if (item == NULL) {
			error = ENOMEM;
			break;
		}
		mj_append(array, item);
		item->text = strdup(seen->uuids[index]);
		if (item->text == NULL)
			error = ENOMEM;
	}
	if (error == 0)
		error = ol_json_write(root, text, length);
	mj_free(root);

	return error;
}
