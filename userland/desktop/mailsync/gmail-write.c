/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The changes Gmail makes to one message: struct mail_remote's read, move and
 * where.  Nothing is removed for good.
 *
 * A folder is a label here, so a change of a message is a change of its
 * labels, which is one request and leaves the message's id as it was.  A move
 * takes the label of the folder it leaves off and puts that of the folder it
 * goes to on; the archive is no label, it is what is in none of the service's
 * own places.  A request that writes is never made again by the session: a cut
 * answer is OL_UNKNOWN, and change.c asks where the message is before it does
 * anything else.  A refusal's reason is the service's own and no word of
 * Mail's, so it is told as "refused".
 */

#include "userland/desktop/mailsync/gmail.h"

#include "userland/desktop/libonline/http.h"
#include "userland/desktop/libonline/json.h"
#include "userland/desktop/mailsync/gmail-internal.h"
#include "userland/desktop/mailsync/gmail-json.h"
#include "userland/desktop/mailsync/mailbox.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The most bytes of an answer to a change, which is not read. */
#define GM_WRITE_OUTPUT_MAX	(1024U * 1024U)

/* The most labels a move takes off: that of the folder left, and the inbox. */
#define GM_REMOVED_MAX		2U

static int move_labels(const char *from, const char *to, const char **add, const char *removed[GM_REMOVED_MAX], size_t *count);
static int id_is(const char *id, const char *name);
static void message_modify(struct mail_line *line, const char *id, const char *add, const char *const *removed, size_t removed_count, struct ol_outcome *outcome);
static int modify_body(const char *add, const char *const *removed, size_t removed_count, char **body, size_t *length);
static int labels_put(struct mj_value *root, const char *key, const char *const *labels, size_t count);
static int message_url(const struct mail_line *line, const char *id, const char *tail, char *url, size_t room);
static const struct mb_folder *folder_at(const struct mb_folder *folders, size_t count, const char *stream);
static int message_place(const struct gm_message *message, const struct mb_folder *folders, size_t count, const char *stream, char now[MB_STREAM_ROOM]);
static void outcome_word(struct ol_outcome *outcome);

/*
 * Marks a message read or unread (struct mail_remote's read): the label
 * UNREAD goes off or on.
 */
void
gm_read(
	struct mail_line *line,
	const char *stream,
	const char *id,
	int read,
	struct ol_outcome *outcome)
{
	static const char *const unread[1] = { "UNREAD" };

	/* The folder does not matter: the label is the message's own. */
	(void)stream;
	memset(outcome, 0, sizeof(*outcome));

	/* One change of the message's labels. */
	if (read != 0)
		message_modify(line, id, NULL, unread, 1U, outcome);
	else
		message_modify(line, id, "UNREAD", NULL, 0U, outcome);
}

/*
 * Moves a message into a folder (struct mail_remote's move).  The message
 * keeps its id, so *new_id is NULL.  A move the service does not allow (into
 * the sent or the drafts, or out of them anywhere but into the bin) is refused
 * with no request.
 */
void
gm_move(
	struct mail_line *line,
	const char *stream,
	const char *id,
	const struct mb_folder *to,
	char **new_id,
	struct ol_outcome *outcome)
{
	const struct mb_folder *from;
	struct mb_folder *folders;
	const char *removed[GM_REMOVED_MAX];
	const char *left;
	const char *add;
	size_t removed_count;
	size_t count;
	int error;

	*new_id = NULL;
	memset(outcome, 0, sizeof(*outcome));

	/* The folder it leaves, which may be gone from the table. */
	folders = NULL;
	count = 0U;
	error = mb_folders_read(line->db, &folders, &count);
	if (error != 0) {
		outcome->kind = OL_FAILED;
		return;
	}
	from = folder_at(folders, count, stream);
	left = NULL;
	if (from != NULL)
		left = from->id;

	/* The labels it gains and loses. */
	error = move_labels(left, to->id, &add, removed, &removed_count);
	if (error != 0) {
		outcome->kind = OL_REFUSED;
		outcome_word(outcome);
		mb_folders_free(folders, count);
		return;
	}

	/* Nothing to change is done; else one request. */
	if (add == NULL && removed_count == 0U)
		outcome->kind = OL_DONE;
	else
		message_modify(line, id, add, removed, removed_count, outcome);
	mb_folders_free(folders, count);
}

/*
 * Tells which folder a message is in (struct mail_remote's where): the one
 * the table has it in while it is there, else the first of the service's own
 * places or of the user's labels that has it, else the archive.
 */
void
gm_where(
	struct mail_line *line,
	const char *stream,
	const char *id,
	char now[MB_STREAM_ROOM],
	struct ol_outcome *outcome)
{
	char url[OL_HTTP_URL_MAX + 1U];
	struct gm_message message;
	struct mb_folder *folders;
	struct mj_value *root;
	size_t count;
	int error;

	now[0] = '\0';
	memset(outcome, 0, sizeof(*outcome));

	/* The message's labels, without its words. */
	error = message_url(line, id, "?format=minimal", url, sizeof(url));
	if (error != 0) {
		outcome->kind = OL_REFUSED;
		outcome_word(outcome);
		return;
	}
	root = NULL;
	gm_get(line, url, 0U, GM_COST_GET, &root, outcome);
	outcome_word(outcome);
	if (outcome->kind != OL_DONE)
		return;
	error = gm_message_read(root, &message);
	mj_free(root);
	if (error != 0) {
		outcome->kind = OL_BROKEN;
		if (error == ENOMEM)
			outcome->kind = OL_FAILED;
		return;
	}

	/* The folder those labels put it in. */
	folders = NULL;
	count = 0U;
	error = mb_folders_read(line->db, &folders, &count);
	if (error == 0)
		error = message_place(&message, folders, count, stream, now);
	mb_folders_free(folders, count);
	gm_message_clear(&message);
	if (error != 0)
		outcome->kind = OL_FAILED;
}

/*
 * Picks the label a move from the folder from to the folder to puts on (add,
 * NULL: none) and those it takes off; from is NULL when the folder is gone.
 * EPERM: the service does not let the message go there.
 */
static int
move_labels(
	const char *from,
	const char *to,
	const char **add,
	const char *removed[GM_REMOVED_MAX],
	size_t *count)
{
	int sent;
	int draft;
	int bin;
	int junk;
	int spam;
	int archive;
	int kept;
	size_t at;
	size_t used;

	*add = NULL;
	*count = 0U;

	/* The service puts nothing among the sent or the drafts. */
	sent = id_is(to, "SENT");
	draft = id_is(to, "DRAFT");
	if (sent != 0 || draft != 0)
		return EPERM;

	/* A sent message or a draft keeps its label, and only goes into the bin. */
	sent = id_is(from, "SENT");
	draft = id_is(from, "DRAFT");
	bin = id_is(to, "TRASH");
	if (sent != 0 || draft != 0) {
		if (bin == 0)
			return EPERM;
		*add = "TRASH";
		return 0;
	}

	/* The label of the folder it goes to; the archive has none. */
	archive = id_is(to, GM_ARCHIVE);
	junk = id_is(to, "SPAM");
	if (archive == 0)
		*add = to;

	/* Into the archive, the junk or the bin, it leaves the inbox. */
	used = 0U;
	if (archive != 0 || junk != 0 || bin != 0) {
		removed[used] = "INBOX";
		used++;
	}

	/*
	 * It leaves the label of the folder it was in, but into the bin a label
	 * of the user's stays on, so that it comes back there from it.
	 */
	spam = id_is(from, "SPAM");
	kept = id_is(from, GM_ARCHIVE);
	if (from != NULL && kept == 0 && (bin == 0 || spam != 0)) {
		kept = used != 0U && strcmp(removed[0], from) == 0;
		if (kept == 0) {
			removed[used] = from;
			used++;
		}
	}

	/* A label that is put on is not taken off too. */
	for (at = 0U; at < used; at++) {
		kept = id_is(*add, removed[at]);
		if (kept != 0)
			continue;
		removed[*count] = removed[at];
		(*count)++;
	}

	/* Succeeded: the labels of the one request. */
	return 0;
}

/* Tells whether a folder's id is that name; a NULL id is none. */
static int
id_is(
	const char *id,
	const char *name)
{
	int differs;

	if (id == NULL)
		return 0;
	differs = strcmp(id, name);
	if (differs != 0)
		return 0;

	/* Succeeded: the same label. */
	return 1;
}

/* Puts labels on a message and takes others off, in one request. */
static void
message_modify(
	struct mail_line *line,
	const char *id,
	const char *add,
	const char *const *removed,
	size_t removed_count,
	struct ol_outcome *outcome)
{
	char url[OL_HTTP_URL_MAX + 1U];
	struct ol_call call;
	char *body;
	size_t length;
	int succeeded;
	int error;

	/* The address and the labels. */
	error = message_url(line, id, "/modify", url, sizeof(url));
	if (error != 0) {
		outcome->kind = OL_REFUSED;
		outcome_word(outcome);
		return;
	}
	error = modify_body(add, removed, removed_count, &body, &length);
	if (error != 0) {
		outcome->kind = OL_FAILED;
		return;
	}

	/* The answer, the message as it now is, is not read. */
	gm_call_begin(line, &call, url, 0U, GM_COST_LIST);
	gm_call_write(&call, "POST", body, length);
	call.request.output_max = GM_WRITE_OUTPUT_MAX;
	ol_session_call(line->session, line->http, &call, outcome);
	free(body);
	succeeded = outcome->status >= 200 && outcome->status <= 299;
	if (succeeded != 0 && (outcome->kind == OL_BROKEN || outcome->kind == OL_UNKNOWN))
		outcome->kind = OL_DONE;
	ol_reply_clear(&outcome->reply);
	outcome_word(outcome);
}

/* Writes the JSON of a change of labels; the caller frees it. */
static int
modify_body(
	const char *add,
	const char *const *removed,
	size_t removed_count,
	char **body,
	size_t *length)
{
	const char *added[1];
	struct mj_value *root;
	size_t added_count;
	int error;

	*body = NULL;
	*length = 0U;
	root = mj_new(MJ_OBJECT);
	if (root == NULL)
		return ENOMEM;

	/* What goes on, then what comes off. */
	added_count = 0U;
	if (add != NULL) {
		added[0] = add;
		added_count = 1U;
	}
	error = labels_put(root, "addLabelIds", added, added_count);
	if (error == 0)
		error = labels_put(root, "removeLabelIds", removed, removed_count);
	if (error == 0)
		error = ol_json_write(root, body, length);
	mj_free(root);
	return error;
}

/* Adds an array of labels to the object; with none, nothing. */
static int
labels_put(
	struct mj_value *root,
	const char *key,
	const char *const *labels,
	size_t count)
{
	struct mj_value *array;
	struct mj_value *element;
	size_t at;
	int error;

	if (count == 0U)
		return 0;

	/* The array belongs to the object once it is attached. */
	array = mj_new(MJ_ARRAY);
	if (array == NULL)
		return ENOMEM;
	error = mj_attach(root, key, array);
	if (error != 0) {
		mj_free(array);
		return error;
	}
	for (at = 0U; at < count; at++) {
		element = mj_new(MJ_STRING);
		if (element == NULL)
			return ENOMEM;
		element->text = strdup(labels[at]);
		if (element->text == NULL) {
			mj_free(element);
			return ENOMEM;
		}
		mj_append(array, element);
	}

	/* Succeeded: the labels are in the object. */
	return 0;
}

/* Writes the address of a message's request; not 0: the id cannot be asked for. */
static int
message_url(
	const struct mail_line *line,
	const char *id,
	const char *tail,
	char *url,
	size_t room)
{
	char encoded[GM_ID_MAX * 3U + 1U];
	int error;

	error = gm_encode(id, encoded, sizeof(encoded));
	if (error != 0)
		return error;
	error = gm_url(line, url, room, GM_USER "/messages/%s%s", encoded, tail);
	return error;
}

/* The folder of a stream, or NULL. */
static const struct mb_folder *
folder_at(
	const struct mb_folder *folders,
	size_t count,
	const char *stream)
{
	size_t at;
	int differs;

	for (at = 0U; at < count; at++) {
		differs = strcmp(folders[at].stream, stream);
		if (differs == 0)
			return &folders[at];
	}

	/* Succeeded: the table has no folder of it. */
	return NULL;
}

/* Gives the stream of the folder a message is in, the one it was in first. */
static int
message_place(
	const struct gm_message *message,
	const struct mb_folder *folders,
	size_t count,
	const char *stream,
	char now[MB_STREAM_ROOM])
{
	static const char *const places[] = { "TRASH", "SPAM", "INBOX", "DRAFT", "SENT" };
	const struct mb_folder *was;
	size_t at;
	int in;
	int error;

	/* Still where the table has it. */
	was = folder_at(folders, count, stream);
	if (was != NULL) {
		in = gm_message_in(message, was->id);
		if (in != 0) {
			(void)snprintf(now, MB_STREAM_ROOM, "%s", stream);
			return 0;
		}
	}

	/* The service's own places, in their order. */
	for (at = 0U; at < sizeof(places) / sizeof(places[0]); at++) {
		in = gm_message_in(message, places[at]);
		if (in == 0)
			continue;
		error = mb_stream(places[at], now);
		return error;
	}

	/* The first of the user's labels the table lists. */
	for (at = 0U; at < count; at++) {
		if (folders[at].role != MB_ROLE_NONE)
			continue;
		in = gm_message_in(message, folders[at].id);
		if (in == 0)
			continue;
		(void)snprintf(now, MB_STREAM_ROOM, "%s", folders[at].stream);
		return 0;
	}

	/* Succeeded: it is in none, which is the archive. */
	error = mb_stream(GM_ARCHIVE, now);
	return error;
}

/* A refusal is told by Mail's word, not the service's reason. */
static void
outcome_word(
	struct ol_outcome *outcome)
{
	if (outcome->kind == OL_REFUSED || (outcome->status >= 400 && outcome->status <= 499 && outcome->status != 404))
		(void)snprintf(outcome->word, sizeof(outcome->word), "refused");
}
